#include "backends/voz/voz_engine.h"

#include "backends/recognition_delta.h"
#include "ipc/json_response.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef _WIN32
#include <signal.h>
extern char** environ;
#endif

namespace saxon {

namespace {

// Helpers operate on the already-parsed top-level object. A nested word's
// "text" must never stand in for the complete transcript.
using ResponseFields = std::map<std::string, JsonValue>;
std::string stringField(const ResponseFields& fields, const std::string& key) {
    auto it = fields.find(key);
    return it != fields.end() && it->second.type == JsonValue::String ? it->second.text : "";
}
double numberField(const ResponseFields& fields, const std::string& key) {
    auto it = fields.find(key);
    if (it == fields.end() || it->second.type != JsonValue::Number) return 0;
    try { return std::stod(it->second.text); } catch (...) { return 0; }
}
bool boolField(const ResponseFields& fields, const std::string& key) {
    auto it = fields.find(key);
    return it != fields.end() && it->second.type == JsonValue::Boolean && it->second.boolean;
}

std::string requestLine(int id, const std::string& op,
                          int sample_rate = 0,
                          size_t bytes = static_cast<size_t>(-1)) {
    std::string line = "{\"id\":" + std::to_string(id) +
                         ",\"op\":\"" + op + "\"";
    if (sample_rate > 0) {
        line += ",\"sample_rate\":" + std::to_string(sample_rate);
    }
    if (bytes != static_cast<size_t>(-1)) {
        line += ",\"bytes\":" + std::to_string(bytes);
    }
    line += "}\n";
    return line;
}

} // namespace

VozEngine::VozEngine(AudioCapture& capture) : capture_(capture) {}

VozEngine::~VozEngine() {
    shutdown();
}

void VozEngine::setHelperPath(const std::string& path) {
    std::lock_guard<std::mutex> lock(path_mutex_);
    helper_path_ = path;
}

VozEngine::Availability VozEngine::availability() const {
    Availability availability;
    struct stat info;
    {
        // The path is assigned once, before the engine is
        // used, so a plain lock is enough for the status
        // polls that read it from several threads.
        std::lock_guard<std::mutex> lock(path_mutex_);
        availability.helper_present =
            !helper_path_.empty() &&
            stat(helper_path_.c_str(), &info) == 0 &&
            (info.st_mode & S_IXUSR);
    }
    if (!availability.helper_present) return availability;

    // The pinned SDK's Core ML revision writes its manifest only after the
    // download completes. A parent directory alone also exists during a failed
    // or interrupted download. The helper verifies hashes on actual use.
    if (const char* home = std::getenv("HOME")) {
        const char* configured = std::getenv("SAXON_VOZ_CACHE_ROOT");
        const std::string root = configured && *configured ? configured :
            std::string(home) + "/Library/Caches/desert-ant-models";
        const std::string cache = root + "/desert-ant-labs/voz/v0.3.0/.dal-meta/manifest";
        availability.model_downloaded =
            stat(cache.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0;
    }
    return availability;
}

TranscriptionResult VozEngine::transcribe(const std::vector<int16_t>& samples,
                                               int sample_rate) {
    TranscriptionResult result;
    const int rate = sample_rate > 0 ? sample_rate : 16000;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ensureHelperLocked()) {
            result.success = false;
            result.error_message = last_error_;
            return result;
        }
    }

    // The header announces the PCM that follows it, so the
    // helper reads exactly one frame without delimiters
    // inside the audio.
    const std::string header = requestLine(
        next_id_++, "transcribe", rate, samples.size() * sizeof(int16_t));
    {
        std::lock_guard<std::mutex> lock(response_mutex_);
        response_ready_ = false;
    }
    if (!writeLine(header) ||
          !writeRaw(samples.data(), samples.size())) {
        result.success = false;
        result.error_message = "The Voz helper stopped during the request";
        return result;
    }

    // Generous by design: the first transcription after a
    // download pays a one-time Neural Engine specialization
    // of roughly 20 s, and long recordings still run far
    // faster than realtime.
    const double seconds = samples.size() / static_cast<double>(rate);
    const auto timeout = std::chrono::seconds(
        std::clamp(static_cast<int>(seconds / 5) + 60, 90, 3600));
    Response response;
    if (!waitResponse(&response, timeout)) {
        result.success = false;
        result.error_message = "The Voz helper did not answer";
        return result;
    }

    result.success = response.ok;
    result.text = response.text;
    // The audio's own length, which is what the history entry
    // records; the work the model did travels alongside it.
    result.duration_ms = static_cast<float>(response.duration * 1000);
    if (!response.ok) result.error_message = response.error;
    return result;
}

bool VozEngine::downloadModel(std::string* error,
                                std::function<void(double)> progress) {
    {
        std::lock_guard<std::mutex> lock(progress_mutex_);
        progress_callback_ = std::move(progress);
    }

    std::string failure;
    bool ok = false;
    bool started = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        started = ensureHelperLocked();
        if (!started) failure = last_error_;
    }
    if (started) {
        // The reader needs mutex_ to report helper exit. Waiting while holding
        // it would turn a crash into a thirty-minute deadlock.
        Response response;
        if (sendRequest(requestLine(next_id_++, "download"),
                          &response, std::chrono::minutes(30))) {
            ok = response.ok;
            failure = response.error;
        } else {
            failure = "The Voz helper did not answer the download";
        }
    }

    {
        std::lock_guard<std::mutex> lock(progress_mutex_);
        progress_callback_ = nullptr;
    }
    if (!ok && error) *error = failure;
    return ok;
}

bool VozEngine::deleteModel(std::string* error) {
    if (streaming_.load() || loading_.load()) {
        if (error) *error = "Wait until Voz finishes before deleting its model";
        return false;
    }
    unloadModel();

    const char* configured = std::getenv("SAXON_VOZ_CACHE_ROOT");
    const char* home = std::getenv("HOME");
    std::filesystem::path root;
    if (configured && *configured) root = configured;
    else if (home && *home) root = std::filesystem::path(home) / "Library/Caches/desert-ant-models";
    else {
        if (error) *error = "The Voz model cache location is unavailable";
        return false;
    }
    if (!root.is_absolute()) {
        if (error) *error = "The Voz model cache location must be an absolute path";
        return false;
    }

    root = root.lexically_normal();
    const auto model_cache = (root / "desert-ant-labs" / "voz").lexically_normal();
    if (model_cache == root || model_cache == model_cache.root_path()) {
        if (error) *error = "Refusing to delete an unsafe Voz model cache path";
        return false;
    }
    std::error_code filesystem_error;
    std::filesystem::remove_all(model_cache, filesystem_error);
    if (filesystem_error) {
        if (error) *error = "Could not delete the Voz model: " + filesystem_error.message();
        return false;
    }
    return true;
}

bool VozEngine::startStreaming(const TranscriptionOptions& options, TextSink sink, std::string* error) {
    if (streaming_.load()) {
        if (error) *error = "A Voz stream is already running";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ensureHelperLocked()) {
            if (error) *error = last_error_;
            return false;
        }
        recognized_text_.clear();
        last_error_.clear();
        next_sample_offset_ = 0;
        sample_rate_ = options.sample_rate > 0 ? options.sample_rate : 16000;
        // One second chunks, matching the session's own update
        // interval; smaller pieces would only multiply passes.
        chunk_samples_ = static_cast<size_t>(sample_rate_);
        if (chunk_samples_ < static_cast<size_t>(sample_rate_ / 5)) {
            chunk_samples_ = static_cast<size_t>(sample_rate_ / 5);
        }
    }

    live_session_open_ = true;
    Response response;
    if (!sendRequest(
                requestLine(next_id_++, "live_start", sample_rate_),
                &response, std::chrono::seconds(120))) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "The Voz helper did not start a live session";
        if (error) *error = last_error_;
        return false;
    }
    if (!response.ok) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = response.error.empty()
                          ? "Voz refused the live session"
                          : response.error;
        if (error) *error = last_error_;
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(sink_mutex_);
        sink_ = std::move(sink);
    }
    stopping_.store(false);
    streaming_.store(true);
    try {
        pump_thread_ = std::thread(&VozEngine::pumpLoop, this);
    } catch (const std::system_error& system_error) {
        streaming_.store(false);
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "Failed to start the Voz pump thread: " +
                         std::string(system_error.what());
        if (error) *error = last_error_;
        return false;
    }
    return true;
}

void VozEngine::stopStreaming() {
    stopping_.store(true);
    if (pump_thread_.joinable()) pump_thread_.join();
}

void VozEngine::finishStreaming(const std::vector<int16_t>& recording) {
    if (!streaming_.load()) return;
    // The pump thread stops first so no append lands after the
    // final pass, then whatever is left of the recording is
    // flushed before the session is asked to commit.
    stopStreaming();
    // RecordingSession already moved and cleared the capture buffer. Flush the
    // remaining samples from its saved recording, including short utterances
    // that ended before the first one-second live chunk.
    appendAudio(recording);

    Response response;
    if (!sendRequest(requestLine(next_id_++, "live_finish"),
                       &response, std::chrono::seconds(90))) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "The Voz helper did not finish the session";
    } else if (!response.ok) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = response.error.empty()
                          ? "The Voz live session did not finish"
                          : response.error;
    } else {
        live_session_open_ = false;
    }
    // Reader processes live updates before the live_finish response.
    // DictationSession quiesces callbacks and drains delivery after this returns.
}

void VozEngine::cancelStreaming() {
    streaming_.store(false);
    stopStreaming();
    {
        std::lock_guard<std::mutex> lock(sink_mutex_);
        sink_ = {};
    }
    if (live_session_open_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            killHelperLocked();
        }
        for (auto& reader : reader_threads_) {
            if (reader.joinable()) reader.join();
        }
        reader_threads_.clear();
        live_session_open_ = false;
    }
}

void VozEngine::shutdown() {
    cancelStreaming();
    stopping_.store(true);
    if (pump_thread_.joinable()) pump_thread_.join();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        killHelperLocked();
    }
    for (auto& reader : reader_threads_) {
        if (reader.joinable()) reader.join();
    }
}

std::string VozEngine::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

bool VozEngine::ensureHelperLocked() {
    // Requires mutex_.
    last_activity_ = Clock::now();
    if (helper_alive_.load()) return true;
    // A retired helper may still be winding down; clear it
    // before starting a replacement.
    killHelperLocked();
    return spawnHelperLocked();
}

bool VozEngine::spawnHelperLocked() {
    // Requires mutex_.
    if (helper_path_.empty()) {
        last_error_ = "No Voz helper path is configured";
        return false;
    }

    int stdin_pipe[2] = {-1, -1};   // the daemon writes
    int stdout_pipe[2] = {-1, -1};  // the helper writes
    int stderr_pipe[2] = {-1, -1};  // the helper writes
    auto close_pipes = [&] {
        for (int fd : {stdin_pipe[0], stdin_pipe[1],
                         stdout_pipe[0], stdout_pipe[1],
                         stderr_pipe[0], stderr_pipe[1]}) {
            if (fd >= 0) close(fd);
        }
    };
    if (pipe(stdin_pipe) != 0 || pipe(stdout_pipe) != 0 ||
          pipe(stderr_pipe) != 0) {
        last_error_ = "Failed to create the Voz helper pipes: " +
                         std::string(strerror(errno));
        close_pipes();
        return false;
    }
    for (int fd : {stdin_pipe[0], stdin_pipe[1],
                     stdout_pipe[0], stdout_pipe[1],
                     stderr_pipe[0], stderr_pipe[1]}) {
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
            last_error_ = "Failed to configure the Voz helper pipes: " +
                             std::string(strerror(errno));
            close_pipes();
            return false;
        }
    }
#ifdef __APPLE__
    // A helper crash must fail the request, not terminate the daemon via SIGPIPE.
    if (fcntl(stdin_pipe[1], F_SETNOSIGPIPE, 1) < 0) {
        last_error_ = "Failed to configure the Voz input pipe";
        close_pipes();
        return false;
    }
#endif
    // Non-blocking reads, so a helper that stays quiet cannot
    // hold the reader thread open.
    for (int fd : {stdout_pipe[0], stderr_pipe[0]}) {
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0 ||
              fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            last_error_ = "Failed to configure the Voz helper pipes: " +
                             std::string(strerror(errno));
            close_pipes();
            return false;
        }
    }

    // Keep the path as one argument; it is never shell code.
    std::vector<char*> arguments = {helper_path_.data(), nullptr};
    posix_spawn_file_actions_t actions;
    int result = posix_spawn_file_actions_init(&actions);
    if (result == 0) {
        result = posix_spawn_file_actions_adddup2(
            &actions, stdin_pipe[0], STDIN_FILENO);
    }
    if (result == 0) {
        result = posix_spawn_file_actions_adddup2(
            &actions, stdout_pipe[1], STDOUT_FILENO);
    }
    if (result == 0) {
        result = posix_spawn_file_actions_adddup2(
            &actions, stderr_pipe[1], STDERR_FILENO);
    }
    for (int fd : {stdin_pipe[0], stdin_pipe[1],
                     stdout_pipe[0], stdout_pipe[1],
                     stderr_pipe[0], stderr_pipe[1]}) {
        if (result == 0) {
            result = posix_spawn_file_actions_addclose(&actions, fd);
        }
    }
    if (result == 0) {
        result = posix_spawnp(&helper_pid_, helper_path_.c_str(),
                                  &actions, nullptr, arguments.data(),
                                  environ);
    }
    posix_spawn_file_actions_destroy(&actions);
    if (result != 0) {
        last_error_ = "Failed to start the Voz helper: " +
                         std::string(strerror(result));
        close_pipes();
        helper_pid_ = -1;
        return false;
    }

    close(stdin_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[1]);
    stdin_fd_ = stdin_pipe[1];
    const uint64_t generation = ++generation_;
    helper_alive_.store(true);
    last_activity_ = Clock::now();

    // Each reader owns its pipe ends and closes them when the
    // helper is gone, so a retired helper's reader cannot
    // touch the replacement's pipes.
    try {
        reader_threads_.emplace_back(&VozEngine::readOutput, this,
                                        stdout_pipe[0], stderr_pipe[0],
                                        helper_pid_, generation);
    } catch (const std::system_error& system_error) {
        close(stdout_pipe[0]);
        close(stderr_pipe[0]);
        kill(helper_pid_, SIGKILL);
        while (waitpid(helper_pid_, nullptr, 0) < 0 && errno == EINTR) {}
        helper_pid_ = -1;
        close(stdin_fd_);
        stdin_fd_ = -1;
        helper_alive_.store(false);
        last_error_ = "Failed to start the Voz reader thread: " +
                         std::string(system_error.what());
        return false;
    }
    return true;
}

void VozEngine::killHelperLocked() {
    // Requires mutex_.
    if (helper_pid_ > 0) {
        // The helper exits on SIGTERM, and closing stdin ends
        // its read loop the same way; either path closes the
        // pipes and retires the reader.
        kill(helper_pid_, SIGTERM);
        for (int i = 0; i < 20; ++i) {
            if (waitpid(helper_pid_, nullptr, WNOHANG) != 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        kill(helper_pid_, SIGKILL);
        while (waitpid(helper_pid_, nullptr, 0) < 0 && errno == EINTR) {}
        helper_pid_ = -1;
    }
    if (stdin_fd_ >= 0) close(stdin_fd_);
    stdin_fd_ = -1;
    helper_alive_.store(false);
    model_loaded_.store(false);
    // A helper that died on its own is reaped by its reader,
    // so this may already be a newer generation; bumping here
    // covers the ones the lifecycle retired.
    ++generation_;
    response_cv_.notify_all();
}

void VozEngine::readOutput(int stdout_fd, int stderr_fd, pid_t pid,
                                uint64_t generation) {
    std::string stdout_buffer;
    std::string stderr_text;
    bool output_closed = false;
    bool error_closed = false;

    while (!output_closed || !error_closed) {
        pollfd descriptors[2];
        int descriptor_count = 0;
        if (!output_closed) {
            descriptors[descriptor_count++] = {stdout_fd, POLLIN, 0};
        }
        if (!error_closed) {
            descriptors[descriptor_count++] = {stderr_fd, POLLIN, 0};
        }
        poll(descriptors, descriptor_count, 100);

        for (bool is_stdout : {true, false}) {
            bool& closed = is_stdout ? output_closed : error_closed;
            const int fd = is_stdout ? stdout_fd : stderr_fd;
            if (closed || fd < 0) continue;
            char bytes[4096];
            const ssize_t count = read(fd, bytes, sizeof(bytes));
            if (count == 0) {
                closed = true;
                continue;
            }
            if (count < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
                closed = true;
                continue;
            }
            if (!is_stdout) {
                stderr_text.append(bytes, static_cast<size_t>(count));
                if (stderr_text.size() > 16384) {
                    stderr_text.erase(0, stderr_text.size() - 16384);
                }
                continue;
            }

            stdout_buffer.append(bytes, static_cast<size_t>(count));
            size_t newline;
            while ((newline = stdout_buffer.find('\n')) !=
                     std::string::npos) {
                handleLine(stdout_buffer.substr(0, newline));
                stdout_buffer.erase(0, newline + 1);
            }
        }
    }

    close(stdout_fd);
    close(stderr_fd);
    // Reap the helper this thread was reading for, unless the
    // lifecycle code already did.
    waitpid(pid, nullptr, 0);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Only the current generation's exit counts: a helper
        // that was retired while its pipe drained must not
        // mark the replacement as dead.
        if (generation_ == generation) {
            helper_alive_.store(false);
        }
    }
    response_cv_.notify_all();
}

void VozEngine::handleLine(const std::string& line) {
    ResponseFields fields;
    try {
        fields = JsonReader(line).object();
    } catch (const std::exception& error) {
        std::lock_guard<std::mutex> lock(response_mutex_);
        response_ = {};
        response_.error = "Invalid Voz helper response: " + std::string(error.what());
        response_ready_ = true;
        response_cv_.notify_all();
        return;
    }
    const std::string op = stringField(fields, "op");
    if (op == "progress") {
        ProgressCallback callback;
        {
            std::lock_guard<std::mutex> lock(progress_mutex_);
            callback = progress_callback_;
        }
        if (callback) {
            callback(numberField(fields, "fraction"));
        }
        return;
    }
    if (op == "live_update") {
        handleLiveUpdate(stringField(fields, "committed_text"));
        return;
    }

    // Anything else answers the request that is in flight.
    Response response;
    response.op = op;
    response.ok = boolField(fields, "ok");
    response.error = stringField(fields, "error");
    response.text = stringField(fields, "text");
    response.duration = numberField(fields, "duration");
    response.processing_time = numberField(fields, "processing_time");
    if (response.ok && (op == "load" || op == "transcribe" || op == "live_start")) {
        model_loaded_.store(true);
    }
    resetInactivityTimer();
    {
        std::lock_guard<std::mutex> lock(response_mutex_);
        response_ = response;
        response_ready_ = true;
    }
    response_cv_.notify_all();
}

void VozEngine::handleLiveUpdate(const std::string& committed) {
    std::lock_guard<std::mutex> sink_lock(sink_mutex_);
    if (!streaming_.load() || !sink_) return;
    std::string typed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        typed = recognized_text_;
    }
    // The words Voz has settled on, diffed against what was
    // already accepted, so slow delivery cannot queue the same words twice.
    const std::string delta = newlyCommittedText(typed, committed);
    if (delta.empty()) return;

    std::string injection_error;
    const bool queued = sink_(delta, &injection_error);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queued) recognized_text_ += delta;
        else last_error_ = injection_error;
    }
}

bool VozEngine::sendRequest(const std::string& line, Response* response,
                                  std::chrono::milliseconds timeout) {
    {
        std::lock_guard<std::mutex> lock(response_mutex_);
        response_ready_ = false;
    }
    if (!writeLine(line)) return false;
    return waitResponse(response, timeout);
}

bool VozEngine::waitResponse(Response* response,
                                 std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(response_mutex_);
    if (!response_cv_.wait_for(lock, timeout,
                                 [this] {
                                     return response_ready_ ||
                                            !helper_alive_.load();
                                 })) {
        return false;
    }
    if (!helper_alive_.load()) return false;
    if (response) *response = response_;
    return true;
}

bool VozEngine::writeLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (!helper_alive_.load() || stdin_fd_ < 0) return false;
    size_t remaining = line.size();
    const char* bytes = line.data();
    while (remaining > 0) {
        const ssize_t written = write(stdin_fd_, bytes, remaining);
        if (written > 0) {
            bytes += written;
            remaining -= static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) continue;
        // A closed pipe means the helper is gone; the caller
        // restarts it on the next request.
        return false;
    }
    return true;
}

bool VozEngine::writeRaw(const int16_t* samples, size_t count) {
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (!helper_alive_.load() || stdin_fd_ < 0) return false;
    const char* bytes = reinterpret_cast<const char*>(samples);
    size_t remaining = count * sizeof(int16_t);
    while (remaining > 0) {
        const ssize_t written = write(stdin_fd_, bytes, remaining);
        if (written > 0) {
            bytes += written;
            remaining -= static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

bool VozEngine::loadModel(std::string* error) {
    if (isModelLoaded()) return true;
    loading_.store(true);
    struct LoadingGuard {
        std::atomic<bool>& loading;
        ~LoadingGuard() { loading.store(false); }
    } guard{loading_};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ensureHelperLocked()) {
            if (error) *error = last_error_;
            return false;
        }
    }
    Response response;
    const bool answered = sendRequest(requestLine(next_id_++, "load"), &response,
                                      std::chrono::seconds(120));
    if (!answered || !response.ok) {
        if (error) *error = answered ? response.error : "The Voz helper did not answer the load request";
        unloadModel();
        return false;
    }
    if (isModelLoaded()) return true;
    if (error) *error = "The Voz helper stopped after loading the model";
    return false;
}

void VozEngine::unloadModel() {
    cancelStreaming();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killHelperLocked();
    }
    // Drain old responses before a replacement helper can be started.
    for (auto& reader : reader_threads_) {
        if (reader.joinable()) reader.join();
    }
    reader_threads_.clear();
}

void VozEngine::resetInactivityTimer() {
    std::lock_guard<std::mutex> lock(mutex_);
    last_activity_ = Clock::now();
}

void VozEngine::checkInactivityTimeout(std::chrono::seconds timeout) {
    bool expired;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        expired = helper_alive_.load() && !streaming_.load() && !loading_.load() &&
                  Clock::now() - last_activity_ >= timeout;
    }
    if (expired) unloadModel();
}

void VozEngine::pumpLoop() {
    std::vector<int16_t> observed_audio;
    while (!stopping_.load()) {
        size_t target = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const size_t initial_chunk = static_cast<size_t>(sample_rate_) * 300 / 1000;
            const size_t chunk = next_sample_offset_ == 0
                ? std::min(chunk_samples_, std::max<size_t>(initial_chunk, 1))
                : chunk_samples_;
            target = next_sample_offset_ + chunk;
        }

        // Woken either by enough audio arriving or by the
        // timeout, so a device that stops delivering cannot
        // pin this thread open.
        capture_.waitForSampleCount(target, std::chrono::milliseconds(250));
        if (stopping_.load()) break;

        const size_t available = capture_.capturedSampleCount();
        if (available == 0) break;
        // Still short of a full chunk but the device is alive,
        // so wait for the rest rather than sending a fragment.
        if (available < target && capture_.isCapturing()) continue;

        auto new_audio = capture_.copyCapturedAudioFrom(observed_audio.size());
        observed_audio.insert(observed_audio.end(), new_audio.begin(), new_audio.end());
        appendAudio(observed_audio);
    }
}

void VozEngine::appendAudio(const std::vector<int16_t>& audio) {
    std::vector<int16_t> pending;
    size_t offset = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!streaming_.load() || !helper_alive_.load()) return;
        const size_t available = audio.size();
        if (available <= next_sample_offset_) return;
        offset = next_sample_offset_;
        if (offset < audio.size()) {
            pending.assign(audio.begin() +
                               static_cast<std::ptrdiff_t>(offset),
                           audio.end());
        }
        next_sample_offset_ = available;
    }
    if (pending.empty()) return;

    const std::string header = requestLine(
        next_id_++, "live_append", sample_rate_,
        pending.size() * sizeof(int16_t));
    if (!writeLine(header)) return;
    writeRaw(pending.data(), pending.size());
}

} // namespace saxon
