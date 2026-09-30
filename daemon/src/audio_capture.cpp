#include "audio_capture.h"

#include <chrono>
#include <cstring>
#include <system_error>
#include <utility>

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace saxon {

AudioCapture::AudioCapture(const AudioCaptureConfig& config) : config_(config) {}

AudioCapture::~AudioCapture() {
    stopCapture();
}

bool AudioCapture::startCapture() {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (capturing_) {
            return true;
        }
    }
    // A failed or naturally exited process still leaves a joinable reader.
    if (read_thread_ && read_thread_->joinable()) {
        read_thread_->join();
    }
    read_thread_.reset();

    std::unique_lock<std::mutex> lock(mutex_);
    audio_buffer_.clear();
    last_error_.clear();
    stop_requested_ = false;
    if (!spawnFFmpeg()) {
        return false;
    }
    capturing_ = true;
    try {
        read_thread_ = std::make_unique<std::thread>(&AudioCapture::readAudioData, this);
    } catch (const std::system_error& error) {
        killFFmpeg();
        capturing_ = false;
        last_error_ = "Failed to start audio reader: " + std::string(error.what());
        return false;
    }

    // Report immediate device/permission errors without waiting indefinitely for
    // first audio: macOS can keep FFmpeg alive while the permission prompt is open.
    capture_changed_.wait_for(lock, std::chrono::milliseconds(200), [this] {
        return !capturing_ || !audio_buffer_.empty();
    });
    return capturing_;
}

void AudioCapture::stopCapture() {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_ = true;
    }
    if (read_thread_ && read_thread_->joinable()) {
        read_thread_->join();
    }
    read_thread_.reset();
}

bool AudioCapture::isCapturing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capturing_;
}

void AudioCapture::setInputDevice(const std::string& input_device) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.input_device = input_device;
}

std::string AudioCapture::getInputDevice() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_.input_device;
}

std::vector<int16_t> AudioCapture::getCapturedAudio() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return audio_buffer_;
}

void AudioCapture::clearCapturedAudio() {
    std::lock_guard<std::mutex> lock(mutex_);
    audio_buffer_.clear();
}

std::string AudioCapture::getLastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

bool AudioCapture::spawnFFmpeg() {
#ifdef _WIN32
    last_error_ = "Audio capture not implemented on Windows";
    return false;
#else
    int output_pipe[2] = {-1, -1};
    int error_pipe[2] = {-1, -1};
    auto close_pipes = [&] {
        for (int fd : {output_pipe[0], output_pipe[1], error_pipe[0], error_pipe[1]}) {
            if (fd >= 0) close(fd);
        }
    };
    if (pipe(output_pipe) != 0 || pipe(error_pipe) != 0) {
        last_error_ = "Failed to create audio pipes: " + std::string(strerror(errno));
        close_pipes();
        return false;
    }
    for (int fd : {output_pipe[0], output_pipe[1], error_pipe[0], error_pipe[1]}) {
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
            last_error_ = "Failed to configure audio pipe: " + std::string(strerror(errno));
            close_pipes();
            return false;
        }
    }
    for (int fd : {output_pipe[0], error_pipe[0]}) {
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            last_error_ = "Failed to configure audio pipe: " + std::string(strerror(errno));
            close_pipes();
            return false;
        }
    }

    // Keep each argument separate; paths and device names are never shell code.
    std::vector<std::string> arguments = {
        config_.ffmpeg_path, "-nostdin", "-hide_banner", "-loglevel", "error",
        "-f", "avfoundation", "-i", config_.input_device.empty() ? ":0" : config_.input_device,
        "-ar", std::to_string(config_.sample_rate), "-ac", std::to_string(config_.channels),
        "-f", "s16le", "-"
    };
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    int result = posix_spawn_file_actions_init(&actions);
    if (result != 0) {
        last_error_ = "Failed to prepare FFmpeg: " + std::string(strerror(result));
        close_pipes();
        return false;
    }
    for (auto pair : {std::pair<int, int>{output_pipe[1], STDOUT_FILENO},
                      std::pair<int, int>{error_pipe[1], STDERR_FILENO}}) {
        if (result == 0) result = posix_spawn_file_actions_adddup2(&actions, pair.first, pair.second);
    }
    for (int fd : {output_pipe[0], output_pipe[1], error_pipe[0], error_pipe[1]}) {
        if (result == 0) result = posix_spawn_file_actions_addclose(&actions, fd);
    }
    if (result == 0) {
        result = posix_spawnp(&ffmpeg_pid_, config_.ffmpeg_path.c_str(), &actions,
                              nullptr, argv.data(), environ);
    }
    posix_spawn_file_actions_destroy(&actions);
    if (result != 0) {
        last_error_ = "Failed to start FFmpeg: " + std::string(strerror(result));
        ffmpeg_pid_ = -1;
        close_pipes();
        return false;
    }
    close(output_pipe[1]);
    close(error_pipe[1]);
    ffmpeg_stdout_ = output_pipe[0];
    ffmpeg_stderr_ = error_pipe[0];
    return true;
#endif
}

void AudioCapture::killFFmpeg() {
#ifndef _WIN32
    if (ffmpeg_pid_ > 0) {
        kill(ffmpeg_pid_, SIGKILL);
        while (waitpid(ffmpeg_pid_, nullptr, 0) < 0 && errno == EINTR) {}
        ffmpeg_pid_ = -1;
    }
    if (ffmpeg_stdout_ >= 0) close(ffmpeg_stdout_);
    if (ffmpeg_stderr_ >= 0) close(ffmpeg_stderr_);
    ffmpeg_stdout_ = -1;
    ffmpeg_stderr_ = -1;
#endif
}

void AudioCapture::readAudioData() {
#ifndef _WIN32
    using Clock = std::chrono::steady_clock;
    bool output_closed = false;
    bool error_closed = false;
    bool child_exited = false;
    bool terminating = false;
    bool force_killed = false;
    int child_status = 0;
    int pending_byte = -1;
    std::string stderr_text;
    std::string read_error;
    Clock::time_point termination_time;
    Clock::time_point exit_time;
    constexpr size_t MAX_STDERR_BYTES = 16384;

    while (true) {
        bool stop_requested;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_requested = stop_requested_;
        }
        if ((stop_requested || !read_error.empty()) && !terminating && !child_exited) {
            kill(ffmpeg_pid_, SIGTERM);
            termination_time = Clock::now();
            terminating = true;
        }
        if (terminating && !force_killed && !child_exited &&
            Clock::now() - termination_time >= std::chrono::seconds(1)) {
            kill(ffmpeg_pid_, SIGKILL);
            force_killed = true;
        }

        for (bool audio : {true, false}) {
            bool& closed = audio ? output_closed : error_closed;
            int fd = audio ? ffmpeg_stdout_ : ffmpeg_stderr_;
            // Bound each pass so noisy stderr cannot starve stop/exit handling.
            for (int chunk = 0; !closed && chunk < 64; ++chunk) {
                uint8_t bytes[4096];
                ssize_t count = read(fd, bytes, sizeof(bytes));
                if (count == 0) {
                    closed = true;
                    break;
                }
                if (count < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    read_error = "Failed to read FFmpeg output: " + std::string(strerror(errno));
                    closed = true;
                    break;
                }
                if (!audio) {
                    stderr_text.append(reinterpret_cast<const char*>(bytes), static_cast<size_t>(count));
                    if (stderr_text.size() > MAX_STDERR_BYTES) {
                        stderr_text.erase(0, stderr_text.size() - MAX_STDERR_BYTES);
                    }
                    continue;
                }

                std::vector<int16_t> samples;
                samples.reserve((static_cast<size_t>(count) + 1) / 2);
                // Pipes can split a 16-bit sample at any byte boundary.
                for (ssize_t index = 0; index < count; ++index) {
                    if (pending_byte < 0) {
                        pending_byte = bytes[index];
                    } else {
                        uint16_t value = static_cast<uint16_t>(pending_byte | (bytes[index] << 8));
                        samples.push_back(static_cast<int16_t>(value));
                        pending_byte = -1;
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    audio_buffer_.insert(audio_buffer_.end(), samples.begin(), samples.end());
                }
                capture_changed_.notify_all();
            }
        }
        if (!child_exited) {
            pid_t result = waitpid(ffmpeg_pid_, &child_status, WNOHANG);
            if (result == ffmpeg_pid_ || (result < 0 && errno != EINTR)) {
                if (result < 0) read_error = "Failed to wait for FFmpeg: " + std::string(strerror(errno));
                child_exited = true;
                exit_time = Clock::now();
                ffmpeg_pid_ = -1;
            }
        }
        if (child_exited && ((output_closed && error_closed) ||
                             Clock::now() - exit_time >= std::chrono::milliseconds(200))) {
            break;
        }
        if (output_closed && !child_exited && !stop_requested && read_error.empty()) {
            read_error = "FFmpeg closed the audio stream";
        }
        pollfd descriptors[] = {
            {output_closed ? -1 : ffmpeg_stdout_, POLLIN, 0},
            {error_closed ? -1 : ffmpeg_stderr_, POLLIN, 0}
        };
        poll(descriptors, 2, 20);
    }
    killFFmpeg();

    while (!stderr_text.empty() && (stderr_text.back() == '\n' || stderr_text.back() == '\r')) {
        stderr_text.pop_back();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stop_requested_ || !read_error.empty()) {
            if (!read_error.empty()) {
                last_error_ = read_error;
            } else if (WIFEXITED(child_status)) {
                last_error_ = WEXITSTATUS(child_status) == 0 ? "FFmpeg stopped unexpectedly" :
                    "FFmpeg exited with code " + std::to_string(WEXITSTATUS(child_status));
            } else if (WIFSIGNALED(child_status)) {
                last_error_ = "FFmpeg terminated by signal " + std::to_string(WTERMSIG(child_status));
            } else {
                last_error_ = "FFmpeg stopped unexpectedly";
            }
            if (!stderr_text.empty()) last_error_ += ": " + stderr_text;
        }
        capturing_ = false;
    }
    capture_changed_.notify_all();
#endif
}

}
