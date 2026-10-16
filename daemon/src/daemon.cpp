#include "daemon.h"
#include "ipc_server.h"
#include "config.h"
#include "model_manager.h"
#include "whisper_engine.h"
#include "audio_capture.h"
#include "audio_device.h"
#include "recording_session.h"
#include "transcription_store.h"
#include "audio_file.h"
#include "cloud_transcriber.h"
#include "stream_transcriber.h"
#include "text_injector.h"
#include "microphone_permission.h"
#include "voz_engine.h"
#include <iostream>
#include <cstring>
#include <csignal>
#include <thread>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <system_error>
#include <charconv>
#include <vector>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/resource.h>
#include <mach-o/dyld.h>
#endif

namespace saxon {

namespace {

// Size of a model file, following symlinks so a linked model still reports the
// bytes it costs. Unreadable files report zero rather than failing the request.
int64_t fileSizeOrZero(const std::filesystem::path& path) {
    std::error_code error;
    auto size = std::filesystem::file_size(path, error);
    if (error) return 0;
    return static_cast<int64_t>(size);
}

int64_t directorySizeOrZero(const std::filesystem::path& dir) {
    std::error_code error;
    if (!std::filesystem::is_directory(dir, error)) return 0;
    int64_t total = 0;
    std::filesystem::recursive_directory_iterator it(dir, error);
    std::filesystem::recursive_directory_iterator end;
    for (; it != end && !error; it.increment(error)) {
        std::error_code entry_error;
        if (it->is_regular_file(entry_error)) {
            total += fileSizeOrZero(it->path());
        }
    }
    return total;
}

int64_t availableDiskBytesOrZero(const std::filesystem::path& dir) {
    std::error_code error;
    auto space = std::filesystem::space(dir, error);
    if (error) return 0;
    return static_cast<int64_t>(space.available);
}

} // namespace

std::string stateToString(ModelState s) {
    switch (s) {
        case ModelState::UNLOADED: return "unloaded";
        case ModelState::LOADING: return "loading";
        case ModelState::UNLOADING: return "unloading";
        case ModelState::LOADED: return "loaded";
        case ModelState::INFERENCE: return "inference";
        case ModelState::IDLE: return "idle";
    }
    return "unknown";
}

std::string jsonEscape(const std::string& s) {
    std::string result;
    for (char c : s) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default: result += c;
        }
    }
    return result;
}

namespace {

// Text arriving from a text field. Surrounding whitespace is almost always an
// artefact of how it was typed rather than part of the value, and a stray space
// in a URL or a key is a failure that is hard to see.
std::string trimmed(const std::string& value) {
    size_t start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

// The provider name as the settings picker shows it, so a history entry reads
// the same way the picker does. An unknown id is shown as typed.
std::string cloudProviderLabel(const std::string& provider) {    for (const auto& known : cloudProviders()) {
        if (known.id == provider) return known.label;
    }
    return provider.empty() ? "Custom" : provider;
}

// What the settings window needs to render the provider, the endpoint it
// resolves to, and whether a key is present. The key itself never leaves the
// daemon: the response reports only whether one is saved.
std::string cloudSettingsJson(const DaemonConfig::CloudConfig& cloud) {
    std::string result = "{";
    result += "\"enabled\":" + std::string(cloud.enabled ? "true" : "false") + ",";
    result += "\"provider\":\"" + jsonEscape(cloud.provider) + "\",";
    result += "\"base_url\":\"" + jsonEscape(cloud.base_url) + "\",";
    result += "\"endpoint\":\"" + jsonEscape(cloudTranscriptionEndpoint(cloud.provider, cloud.base_url)) + "\",";
    result += "\"model\":\"" + jsonEscape(cloud.model) + "\",";
    result += "\"long_model\":\"" + jsonEscape(cloud.long_model) + "\",";
    result += "\"long_recording_seconds\":" + std::to_string(cloud.long_recording_seconds) + ",";
    result += "\"prompt\":\"" + jsonEscape(cloud.prompt) + "\",";
    result += "\"timeout_seconds\":" + std::to_string(cloud.timeout_seconds) + ",";
    result += "\"has_api_key\":" + std::string(cloud.api_key.empty() ? "false" : "true");
    result += "}";
    return result;
}

std::string captureDiagnosticsJson(const AudioCaptureDiagnostics& report) {
    const auto timing = [](const std::optional<double>& value) {
        return value ? std::to_string(*value) : "null";
    };
    return "{\"session_id\":" + std::to_string(report.session_id) +
        ",\"backend\":\"" + jsonEscape(report.backend) + "\"" +
        ",\"input_device_uid\":\"" + jsonEscape(report.input_device_uid) + "\"" +
        ",\"health\":\"" + report.health + "\"" +
        ",\"backend_running\":" + (report.backend_running ? "true" : "false") +
        ",\"finished\":" + (report.finished ? "true" : "false") +
        ",\"elapsed_ms\":" + std::to_string(report.elapsed_ms) +
        ",\"idle_before_start_ms\":" + timing(report.idle_before_start_ms) +
        ",\"backend_start_ms\":" + timing(report.backend_start_ms) +
        ",\"first_audio_ms\":" + timing(report.first_audio_ms) +
        ",\"last_audio_age_ms\":" + timing(report.last_audio_age_ms) +
        ",\"max_audio_gap_ms\":" + std::to_string(report.max_audio_gap_ms) +
        ",\"received_samples\":" + std::to_string(report.received_samples) + "}";
}

} // namespace

// One shape for a history row, including whether a recording survived retention
// so clients only offer playback where audio actually exists.
std::string entryJson(const TranscriptionEntry& entry) {
    std::string result = "{\"id\":" + std::to_string(entry.id) + ",";
    result += "\"timestamp\":\"" + jsonEscape(entry.timestamp) + "\",";
    result += "\"duration_ms\":" + std::to_string(entry.duration_ms) + ",";
    result += "\"model\":\"" + jsonEscape(entry.model) + "\",";
    result += "\"language\":\"" + jsonEscape(entry.language) + "\",";
    result += "\"text\":\"" + jsonEscape(entry.text) + "\",";
    result += "\"has_audio\":" + std::string(entry.audio_path.empty() ? "false" : "true");
    result += "}";
    return result;
}

std::string okResponse(const std::string& data = "") {    if (data.empty()) {
        return "{\"ok\":true}\n";
    }
    return "{\"ok\":true," + data + "}\n";
}

std::string errorResponse(const std::string& error, const std::string& message) {
    return "{\"ok\":false,\"error\":\"" + error + "\",\"message\":\"" + jsonEscape(message) + "\"}\n";
}

namespace {

// Find the colon that introduces this key's value. A quoted key can also appear
// as a string value elsewhere in the document -- {"mode":"count","count":5} has
// "count" twice -- so only an occurrence followed by a colon is the key.
size_t findKeyColon(const std::string& json, const std::string& key) {
    const std::string quoted = "\"" + key + "\"";
    size_t pos = json.find(quoted);
    while (pos != std::string::npos) {
        size_t after = pos + quoted.size();
        size_t next = json.find_first_not_of(" \t\n\r", after);
        if (next != std::string::npos && json[next] == ':') {
            return next;
        }
        pos = json.find(quoted, pos + 1);
    }
    return std::string::npos;
}

} // namespace

std::string getJsonValue(const std::string& json, const std::string& key) {
    size_t colon_pos = findKeyColon(json, key);
    if (colon_pos == std::string::npos) return "";

    size_t start = json.find_first_not_of(" \t\n", colon_pos + 1);
    if (start == std::string::npos) return "";

    if (json[start] == '"') {
        size_t end = json.find('"', start + 1);
        if (end == std::string::npos) return "";
        return json.substr(start + 1, end - start - 1);
    }

    size_t end = json.find_first_of(",}\n]", start);
    if (end == std::string::npos) end = json.size();
    return json.substr(start, end - start);
}

bool getJsonBool(const std::string& json, const std::string& key, bool default_val) {
    std::string val = getJsonValue(json, key);
    return val == "true" || val == "1";
}

int getJsonInt(const std::string& json, const std::string& key, int default_val) {
    std::string val = getJsonValue(json, key);
    if (val.empty()) return default_val;
    try { return std::stoi(val); } catch (...) { return default_val; }
}

// Unlike getJsonInt, this refuses a fraction or trailing junk instead of
// quietly truncating, so a bad limit is reported rather than applied.
bool parseWholeNumber(const std::string& value, int& out) {
    if (value.empty()) return false;
    const char* begin = value.data();
    const char* end = begin + value.size();
    auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc() && result.ptr == end;
}

// Distinguishes "absent" from "present but false", which set_retention needs
// to change one field without disturbing the others.
bool hasJsonKey(const std::string& json, const std::string& key) {
    return findKeyColon(json, key) != std::string::npos;
}

Daemon::Daemon() = default;
Daemon::~Daemon() { stop(); }

bool Daemon::initialize(const std::string& config_path, bool debug_override) {
    DaemonConfig config;
    try {
        config = config_path.empty() ? Config::loadDefault() : Config::load(config_path);
    } catch (const std::exception& error) {
        std::cerr << "[daemon] " << error.what() << std::endl;
        return false;
    }
    if (!config.voz.cache_root.empty()) setenv("SAXON_VOZ_CACHE_ROOT", config.voz.cache_root.c_str(), 1);
    // The command line wins over the config file so a run can be made verbose
    // without editing anything that persists.
    if (debug_override) {
        config.debug = true;
        config.audio.rate_guard = true;
    }

    state_.engine = std::make_unique<WhisperEngine>();
    state_.cloud = std::make_unique<CloudTranscriber>();
    state_.cloud->configure(config.cloud);
    state_.model_manager = std::make_unique<ModelManager>(
        *state_.engine,
        config.whisper,
        config.models,
        config.model_management.warm_mode
            ? WarmMode::WARM
            : WarmMode::OFFLOAD_ALLOWED,
        std::chrono::seconds(config.model_management.inactivity_timeout_seconds));

    AudioCaptureConfig capture_config;
    capture_config.sample_rate = config.audio.sample_rate;
    capture_config.channels = config.audio.channels;
    capture_config.format = config.audio.format;
    capture_config.ffmpeg_path = config.audio.ffmpeg_path;
    // The saved value is a stable device id. The Core Audio backend wants the id
    // itself; FFmpeg's avfoundation input only accepts a name, so it is resolved.
    capture_config.input_device_uid = config.audio.input_device;
    capture_config.input_device = avfoundationInputSpec(config.audio.input_device);
    capture_config.backend = config.audio.backend;
    capture_config.rate_guard = config.audio.rate_guard;
    state_.audio_capture = std::make_unique<AudioCapture>(capture_config);
    state_.recording_session = std::make_unique<RecordingSession>(*state_.audio_capture);
    // Both stream drivers watch the capture buffer, so they are
    // constructed once the capture object exists.
    state_.stream = std::make_unique<StreamTranscriber>(*state_.engine, *state_.audio_capture);
    state_.voz = std::make_unique<VozEngine>(*state_.audio_capture);

    // The Voz helper sits beside the daemon unless the config
    // names it somewhere else.
    std::string voz_helper = config.voz.helper_path;
#ifdef __APPLE__
    if (voz_helper.empty()) {
        char executable[PATH_MAX];
        uint32_t size = sizeof(executable);
        if (_NSGetExecutablePath(executable, &size) == 0) {
            const std::string path(executable);
            const size_t slash = path.find_last_of('/');
            if (slash != std::string::npos) {
                voz_helper = path.substr(0, slash) + "/vozd";
            }
        }
    }
#endif
    if (voz_helper.empty()) {
        voz_helper = "vozd";
    }
    state_.voz->setHelperPath(voz_helper);

    state_.store = std::make_unique<TranscriptionStore>(config.history.database_path);
    if (!state_.store->initialize()) {
        std::cerr << "[store] Could not open or migrate history database" << std::endl;
        return false;
    }

    state_.config = new DaemonConfig(config);
    ipc_server_ = std::make_unique<IpcServer>(config.socket_path);

    // The saved selection is a preference and is restored whether or not the
    // model ends up resident.
    state_.model_manager->selectModel(config.model_management.selected_model);

    // Warm mode means holding a model at all times, so under it the daemon also
    // restores the choice as something loaded.
    if (config.model_management.warm_mode && !config.model_management.selected_model.empty()) {
        if (!state_.model_manager->loadModel(config.model_management.selected_model)) {
            std::cerr << "Could not load the saved model "
                      << config.model_management.selected_model << "; it stays selected but unloaded"
                      << std::endl;
        } else {
            // Re-applying warm mode is what puts a freshly loaded model into the
            // idle-but-resident state it should report.
            state_.model_manager->setWarmMode(WarmMode::WARM);
        }
    }

    running_ = true;
    return true;
}

bool Daemon::start() {
    if (!ipc_server_) return false;

    auto handler = [this](const std::string& request_json) -> std::string {
        return handleCommand(request_json);
    };

    if (!ipc_server_->start(handler)) {
        return false;
    }

    std::cout << "saxdictationd started, listening on " << state_.config->socket_path << std::endl;
    return true;
}

void Daemon::stop() {
    if (ipc_server_) {
        ipc_server_->stop();
    }
    if (state_.audio_capture) {
        state_.audio_capture->stopCapture();
        logCaptureDiagnostics();
    }
    if (state_.stream) state_.stream->stop();
    if (state_.engine) {
        state_.engine->unloadModel();
    }
    if (state_.voz) {
        state_.voz->shutdown();
    }
    delete state_.config;
    state_.config = nullptr;
    running_ = false;
}

std::string Daemon::recordingResponse() const {
    auto recording = state_.recording_session->status();
    return okResponse("\"recording\":" + std::string(recording.recording ? "true" : "false") +
        ",\"pending_recording\":" + std::string(recording.pending ? "true" : "false") +
        ",\"recorded_samples\":" + std::to_string(recording.sample_count) +
        ",\"capture_diagnostics\":" + captureDiagnosticsJson(state_.audio_capture->diagnostics()));
}

void Daemon::logCaptureDiagnostics() {
    if (!state_.audio_capture) return;
    std::lock_guard<std::mutex> lock(capture_log_mutex_);
    const auto report = state_.audio_capture->diagnostics();
    if (report.session_id == 0) return;
    const bool has_audio = report.first_audio_ms.has_value();
    if (report.session_id == logged_capture_session_ &&
        report.health == logged_capture_health_ && has_audio == logged_first_audio_ &&
        report.finished == logged_capture_finished_) return;
    logged_capture_session_ = report.session_id;
    logged_capture_health_ = report.health;
    logged_first_audio_ = has_audio;
    logged_capture_finished_ = report.finished;
    // Metadata only. Never emit PCM, levels, or transcription text, and never
    // log from the real-time capture callback.
    std::clog << "[audio_capture] " << captureDiagnosticsJson(report) << std::endl;
}

int Daemon::countInstalledModels() const {
    auto models = state_.model_manager->getAvailableModels();
    int installed = 0;
    for (const auto& model : models) {
        std::string path = resolveModelPath(state_.config->whisper, model);
        std::error_code error;
        if (!path.empty() && std::filesystem::exists(path, error) && !error) ++installed;
    }
    return installed;
}

std::string Daemon::listModelsResponse() const {
    auto models = state_.model_manager->getAvailableModels();
    std::string current = state_.model_manager->getCurrentModelName();
    std::filesystem::path model_dir(state_.config->whisper.model_dir);

    int64_t installed = 0;
    std::string result = "{\"ok\":true,\"models\":[";
    for (size_t i = 0; i < models.size(); ++i) {
        std::string path = resolveModelPath(state_.config->whisper, models[i]);
        std::error_code error;
        bool exists = !path.empty() && std::filesystem::exists(path, error) && !error;
        if (exists) ++installed;
        int64_t size = exists ? fileSizeOrZero(path) : 0;

        result += "{\"name\":\"" + jsonEscape(models[i].name) + "\",";
        result += "\"path\":\"" + jsonEscape(models[i].path) + "\",";
        result += "\"description\":\"" + jsonEscape(models[i].description) + "\",";
        result += "\"size_bytes\":" + std::to_string(size) + ",";
        result += "\"available\":" + std::string(exists ? "true" : "false") + ",";
        result += "\"loaded\":" + std::string(current == models[i].name ? "true" : "false") + "}";
        if (i + 1 < models.size()) result += ",";
    }

    int max_models = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        max_models = state_.config->model_management.max_models_on_disk;
    }

    result += "],\"current\":\"" + jsonEscape(current) + "\",";
    result += "\"storage\":{";
    result += "\"model_dir\":\"" + jsonEscape(state_.config->whisper.model_dir) + "\",";
    result += "\"models_installed\":" + std::to_string(installed) + ",";
    result += "\"models_total\":" + std::to_string(models.size()) + ",";
    result += "\"max_models_on_disk\":" + std::to_string(max_models) + ",";
    result += "\"over_limit\":" + std::string(installed > max_models ? "true" : "false") + ",";
    result += "\"size_bytes\":" + std::to_string(directorySizeOrZero(model_dir)) + ",";
    result += "\"free_bytes\":" + std::to_string(availableDiskBytesOrZero(model_dir));
    result += "}}\n";
    return result;
}

std::string Daemon::activeEngine() const {
    if (!isStreamingOutput() && state_.cloud->isConfigured()) return "cloud";
    // Streaming still runs a local model; it is the delivery that differs.
    if (engineIsVoz()) return "voz";
    if (isStreamingOutput()) return "stream";
    return "local";
}

bool Daemon::engineIsVozLocked() const {
    return state_.config && state_.config->transcription.engine == "voz";
}

bool Daemon::engineIsVoz() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return engineIsVozLocked();
}

std::string Daemon::vozStatusJson() const {
    const auto availability = state_.voz->availability();
    std::string result = "{\"available\":";
    result += std::string(availability.helper_present ? "true" : "false");
    result += ",\"downloaded\":";
    result += std::string(availability.model_downloaded ? "true" : "false");
    result += ",\"engine\":\"voz\"}";
    return result;
}

bool Daemon::isStreamingOutput() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return state_.config->transcription.output_mode == "stream";
}

// Get a local model ready for a recording. Refuses while a stream is running,
// because the stream and the one-shot transcription drive the same whisper
// context and whisper.cpp is not safe to run on one from two threads.
bool Daemon::prepareLocalModel(std::string* error) {
    if (state_.model_manager->isModelLoaded()) return true;

    std::string selected = state_.model_manager->getSelectedModelName();
    if (selected.empty()) {
        *error = "Choose a model, then record again";
        return false;
    }
    try {
        if (!state_.model_manager->loadModel(selected)) {
            *error = "Loading " + selected + " failed; load it manually, then record again";
            return false;
        }
    } catch (const std::exception& failure) {
        *error = "Loading " + selected + " failed: " + failure.what();
        return false;
    }
    return true;
}

// Close out a stream and build the response both stop commands share in stream
// mode. The text was typed as it arrived, so there is nothing left to copy or
// paste: the final pass commits the tail, the result is stored in history, and
// the recording is consumed rather than left waiting for a transcription that
// would only duplicate what is already in the document.
std::string Daemon::finishStreamingResponse() {
    // The capture buffer has already been emptied into the pending recording by
    // this point, so the final pass is handed that instead.
    std::shared_ptr<const std::vector<int16_t>> audio;
    if (state_.recording_session->status().pending) {
        audio = state_.recording_session->beginTranscription();
    }

    std::string text;
    std::string injection_error;
    if (engineIsVoz()) {
        // The final pass over the finished recording, which
        // is what commits everything the session is still
        // holding. It runs here rather than at stop time
        // because the capture buffer is gone by then.
        if (audio) {
            state_.voz->finishStreaming(*audio);
            state_.recording_session->finishTranscription(state_.voz->lastError().empty());
        }
        text = state_.voz->typedText();
        injection_error = state_.voz->lastError();
    } else {
        if (audio) {
            // One last pass over the whole recording: whisper decides how the
            // audio ends from the audio that follows it, and this is the only pass
            // that sees the final word with a tail to judge it by.
            state_.stream->pump(*audio, true);
            state_.recording_session->finishTranscription(state_.stream->lastError().empty());
        }
        text = state_.stream->typedText();
        injection_error = state_.stream->lastError();
        state_.stream->stop();
    }
    // Model changes must remain blocked through the final decode and teardown.
    if (!engineIsVoz()) state_.model_manager->onInferenceEnd();

    const int sample_rate = state_.config->audio.sample_rate > 0
        ? state_.config->audio.sample_rate
        : 16000;
    int64_t duration_ms = audio
        ? static_cast<int64_t>(audio->size()) * 1000 / sample_rate
        : 0;

    if (!text.empty()) {
        TranscriptionEntry entry;
        entry.duration_ms = duration_ms;
        entry.model = engineIsVoz() ? "Voz"
                                    : state_.model_manager->getCurrentModelName();
        entry.text = text;
        entry.metadata = "{\"output_mode\":\"stream\"}";
        int64_t entry_id = state_.store->saveTranscription(entry);
        if (entry_id > 0 && state_.config->history.retain_audio && audio) {
            state_.store->saveAudio(entry_id, *audio, sample_rate);
        }
        applyRetentionPolicy();
    }

    if (!injection_error.empty()) {
        return "{\"ok\":false,\"error\":\"streaming_failed\",\"message\":\"" +
            jsonEscape(injection_error + ". Recording kept for recovery; some text may already have been typed.") +
            "\",\"transcription\":\"" + jsonEscape(text) +
            "\",\"delivery\":\"partial\",\"recording\":false,\"pending_recording\":" +
            std::string(state_.recording_session->status().pending ? "true" : "false") + "}\n";
    }
    std::string response = "\"transcription\":\"" + jsonEscape(text) +
        "\",\"text\":\"" + jsonEscape(text) +
        "\",\"duration_ms\":" + std::to_string(duration_ms) +
        ",\"delivery\":\"typed\"";
    response += ",\"recording\":false,\"pending_recording\":false,\"recorded_samples\":0";
    return okResponse(response);
}

std::string Daemon::transcribeRecording() {
    auto recording = state_.recording_session->status();
    if (recording.recording) return errorResponse("recording_in_progress", "Stop microphone capture before transcribing");
    // Capture may already be closed while the streaming worker/final pass still
    // owns the decoder. A second client must not start one-shot inference then.
    if (state_.stream->isStreaming())
        return errorResponse("model_busy", "Streaming is still finishing this recording");
    if (!recording.pending) return errorResponse("no_pending_recording", "No recording is waiting for transcription");

    std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) {
        return errorResponse("model_busy", "Model is busy; your recording is kept in memory. Retry transcription when ready");
    }

    // A ready cloud provider replaces the local engine outright, so a recording
    // can be transcribed with no local model selected or resident at all.
    const bool use_cloud = state_.cloud->isConfigured();
    // Voz runs in the helper on the Neural Engine, so it needs no
    // local model selected or resident either.
    const bool use_voz = !use_cloud && engineIsVoz();

    if (!use_cloud && !use_voz && !state_.model_manager->isModelLoaded()) {
        // A selected model that is not resident is the normal state when warm
        // mode is off, so transcription loads it here instead of failing. The
        // recording stays in memory either way if this cannot be done.
        std::string selected = state_.model_manager->getSelectedModelName();
        if (selected.empty()) {
            return errorResponse("model_not_loaded", "Recording stopped and kept in memory. Choose a model, then transcribe the recording");
        }
        try {
            if (!state_.model_manager->loadModel(selected)) {
                return errorResponse("model_not_loaded",
                    "Recording stopped and kept in memory. Loading " + selected + " failed; load it manually, then transcribe");
            }
        } catch (const std::exception& error) {
            return errorResponse("model_not_loaded",
                "Recording stopped and kept in memory. Loading " + selected + " failed: " + error.what());
        }
    }
    auto audio = state_.recording_session->beginTranscription();
    if (!audio) return errorResponse("no_pending_recording", "No recording is available for transcription");

    const int sample_rate = state_.config->audio.sample_rate > 0
        ? state_.config->audio.sample_rate
        : 16000;

    TranscriptionResult result;
    // Recorded so a history row says which engine produced it, not just which
    // local model happened to be resident.
    std::string model_label;
    std::string language;

    if (use_cloud) {
        CloudConfig settings = state_.cloud->config();
        int seconds = static_cast<int>(audio->size() / static_cast<size_t>(sample_rate));
        model_label = cloudProviderLabel(settings.provider) + " " +
                      cloudModelForDuration(settings, seconds);
        try {
            result = state_.cloud->transcribe(*audio, sample_rate);
        } catch (const std::exception& error) {
            state_.recording_session->finishTranscription(false);
            return errorResponse("transcription_failed", error.what());
        } catch (...) {
            state_.recording_session->finishTranscription(false);
            return errorResponse("transcription_failed",
                "Cloud transcription failed; your recording is kept in memory");
        }
    } else if (use_voz) {
        // The helper owns the session, so there is no local
        // model to load and no inference state to report.
        model_label = "Voz";
        try {
            result = state_.voz->transcribe(*audio, sample_rate);
        } catch (const std::exception& error) {
            state_.recording_session->finishTranscription(false);
            return errorResponse("transcription_failed", error.what());
        } catch (...) {
            state_.recording_session->finishTranscription(false);
            return errorResponse("transcription_failed",
                "Voz transcription failed; your recording is kept in memory");
        }
    } else {
        model_label = state_.model_manager->getCurrentModelName();
        state_.model_manager->onInferenceStart();
        try {
            result = state_.engine->transcribe(
                audio->data(), audio->size(), sample_rate,
                state_.config->whisper.language, state_.config->whisper.temperature,
                state_.config->whisper.max_tokens);
        } catch (const std::exception& error) {
            state_.model_manager->onInferenceEnd();
            state_.recording_session->finishTranscription(false);
            return errorResponse("transcription_failed", error.what());
        } catch (...) {
            state_.model_manager->onInferenceEnd();
            state_.recording_session->finishTranscription(false);
            return errorResponse("transcription_failed", "Transcription failed; your recording is kept in memory");
        }
        state_.model_manager->onInferenceEnd();
        language = result.language;
    }

    if (!result.success) {
        state_.recording_session->finishTranscription(false);
        return errorResponse("transcription_failed", result.error_message);
    }

    TranscriptionEntry entry;
    entry.duration_ms = static_cast<int64_t>(result.duration_ms);
    entry.model = model_label;
    entry.language = language;
    entry.text = result.text;
    entry.metadata = "{\"inference_ms\":" + std::to_string(static_cast<int>(result.duration_ms)) + "}";
    int64_t entry_id = state_.store->saveTranscription(entry);

    // Audio is kept only when asked for; the raw samples are otherwise dropped.
    if (entry_id > 0 && state_.config->history.retain_audio) {
        state_.store->saveAudio(entry_id, *audio, sample_rate);
    }
    // Keep the stored history within the policy the user chose.
    applyRetentionPolicy();

    std::string response = okResponse("\"transcription\":\"" + jsonEscape(result.text) +
        "\",\"text\":\"" + jsonEscape(result.text) +
        "\",\"duration_ms\":" + std::to_string(static_cast<int>(result.duration_ms)) +
        ",\"recording\":false,\"pending_recording\":false,\"recorded_samples\":0");
    state_.recording_session->finishTranscription(true);
    return response;
}

// Record the selected model in memory and on disk. A config file that cannot be
// written leaves the previous selection in place, so the preference the user
// sees always survives a restart. A daemon running on built-in defaults has no
// file to write, so it keeps the selection in memory and still accepts it.
bool Daemon::persistSelectedModel(const std::string& name) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    std::string previous = state_.config->model_management.selected_model;
    bool written = state_.config->config_path.empty() ||
                   Config::updateStringSetting(state_.config->config_path, "model_management",
                                               "selected_model", name);
    if (written) {
        state_.config->model_management.selected_model = name;
        state_.model_manager->selectModel(name);
        return true;
    }
    state_.model_manager->selectModel(previous);
    return false;
}

std::string Daemon::retentionResponse() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    const auto& history = state_.config->history;
    std::string result = "\"retention\":{";
    result += "\"mode\":\"" + jsonEscape(history.retention_mode) + "\",";
    result += "\"days\":" + std::to_string(history.retention_days) + ",";
    result += "\"count\":" + std::to_string(history.retention_count) + ",";
    result += "\"retain_audio\":" + std::string(history.retain_audio ? "true" : "false") + ",";
    result += "\"stored\":" + std::to_string(state_.store->countEntries()) + ",";
    result += "\"with_audio\":" + std::to_string(state_.store->countEntriesWithAudio());
    result += "}";
    return result;
}

// The saved device id plus the microphones currently attached. Clients render
// the id and the label separately so a rename never rewrites the preference.
std::string Daemon::audioDeviceResponse() const {
    std::string current;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        current = state_.config->audio.input_device;
    }

    std::string result = "\"audio_devices\":[";
    auto devices = listAudioInputDevices();
    for (size_t i = 0; i < devices.size(); ++i) {
        result += "{\"id\":\"" + jsonEscape(devices[i].id) + "\",";
        result += "\"name\":\"" + jsonEscape(devices[i].name) + "\",";
        result += "\"is_default\":" + std::string(devices[i].is_default ? "true" : "false") + "}";
        if (i + 1 < devices.size()) result += ",";
    }
    result += "],\"input_device\":\"" + jsonEscape(current) + "\"";
    return result;
}

// The saved cloud settings, plus whether they add up to something the daemon can
// actually send with. The API key is never part of this.
std::string Daemon::cloudConfigResponse() const {
    DaemonConfig::CloudConfig cloud;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cloud = state_.config->cloud;
    }
    return "\"cloud\":" + cloudSettingsJson(cloud) +
           ",\"cloud_configured\":" + std::string(state_.cloud->isConfigured() ? "true" : "false");
}

// Only the fields that actually changed are written, so adjusting one setting
// does not rewrite the key or the rest of the section. A write that fails
// leaves the running configuration exactly as it was, which is why `live` is
// only assigned after every write succeeded.
bool Daemon::persistCloudConfig(const DaemonConfig::CloudConfig& previous,
                                const DaemonConfig::CloudConfig& updated) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    const std::string& path = state_.config->config_path;

    // A daemon on built-in defaults has no file to write, so the settings are
    // still accepted and applied for as long as it runs.
    if (path.empty()) {
        state_.config->cloud = updated;
        state_.cloud->configure(updated);
        return true;
    }

    auto writeString = [&path](const char* key, const std::string& from, const std::string& to) {
        return from == to || Config::updateStringSetting(path, "cloud", key, to);
    };
    auto writeInt = [&path](const char* key, int from, int to) {
        return from == to || Config::updateIntSetting(path, "cloud", key, to);
    };
    auto writeBool = [&path](const char* key, bool from, bool to) {
        return from == to || Config::updateBoolSetting(path, "cloud", key, to);
    };

    bool written =
        writeString("provider", previous.provider, updated.provider) &&
        writeString("base_url", previous.base_url, updated.base_url) &&
        writeString("api_key", previous.api_key, updated.api_key) &&
        writeString("model", previous.model, updated.model) &&
        writeString("long_model", previous.long_model, updated.long_model) &&
        writeString("prompt", previous.prompt, updated.prompt) &&
        writeInt("long_recording_seconds", previous.long_recording_seconds,
                 updated.long_recording_seconds) &&
        writeInt("timeout_seconds", previous.timeout_seconds, updated.timeout_seconds) &&
        writeBool("enabled", previous.enabled, updated.enabled);

    if (!written) return false;

    state_.config->cloud = updated;
    state_.cloud->configure(updated);
    return true;
}

// Apply a partial cloud settings change. Only the fields present in the request
// move, so one control cannot reset another back to a default.
// What a client needs to render the output-mode picker, and whether the daemon
// is permitted to type into other applications at all.
std::string Daemon::outputModeResponse() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return outputModeResponseLocked();
}

std::string Daemon::outputModeResponseLocked() const {
    const auto& transcription = state_.config->transcription;
    std::string result = "\"output_mode\":{";
    result += "\"mode\":\"" + jsonEscape(transcription.output_mode) + "\",";
    result += "\"streaming\":" + std::string(
        state_.stream->isStreaming() || state_.voz->isStreaming() ? "true" : "false") + ",";
    result += "\"stream_chunk_ms\":" + std::to_string(transcription.stream_chunk_ms) + ",";
    result += "\"stream_commit_ms\":0"; // Legacy field: eager output has no commit delay.
    result += "},";
    result += "\"injection\":" + injectionResponseLocked();
    return result;
}

// Accessibility is the only thing that stops the daemon typing into another
// application, so it is reported rather than discovered by nothing appearing.
std::string Daemon::injectionResponseLocked() const {
    std::string reason;
    const auto status = TextInjector::permissionStatus();
    bool available = status.available;
    if (!available) TextInjector::isAvailable(&reason);
    std::string result = "{\"available\":";
    result += std::string(available ? "true" : "false");
    result += ",\"authorization\":\"" + jsonEscape(status.authorization) + "\"";
    result += ",\"executable_path\":\"" + jsonEscape(status.executable_path) + "\"";
    result += ",\"accessibility_trusted\":" + std::string(status.accessibility_trusted ? "true" : "false");
    result += ",\"event_posting_preflight\":" + std::string(status.event_posting_preflight ? "true" : "false");
    if (!available) result += ",\"reason\":\"" + jsonEscape(reason) + "\"";
    result += "}";
    return result;
}

std::string Daemon::setCloudConfig(const std::string& request_json) {
    DaemonConfig::CloudConfig previous;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        previous = state_.config->cloud;
    }
    DaemonConfig::CloudConfig updated = previous;
    bool changed = false;

    if (hasJsonKey(request_json, "enabled")) {
        updated.enabled = getJsonBool(request_json, "enabled", previous.enabled);
        changed = true;
    }

    if (hasJsonKey(request_json, "provider")) {
        std::string provider = trimmed(getJsonValue(request_json, "provider"));
        bool known = false;
        for (const auto& candidate : cloudProviders()) {
            if (candidate.id == provider) known = true;
        }
        if (!known) {
            std::string names;
            for (const auto& candidate : cloudProviders()) {
                if (!names.empty()) names += ", ";
                names += candidate.id;
            }
            return errorResponse("invalid_params", "Unknown cloud provider: " + provider +
                                                       ". Choose one of: " + names);
        }
        updated.provider = provider;
        changed = true;
    }

    if (hasJsonKey(request_json, "base_url")) {
        updated.base_url = trimmed(getJsonValue(request_json, "base_url"));
        changed = true;
    }

    if (hasJsonKey(request_json, "api_key")) {
        std::string key = trimmed(getJsonValue(request_json, "api_key"));
        // A provider key can contain an interior space, so only the edges go.
        updated.api_key = key;
        changed = true;
    }

    if (hasJsonKey(request_json, "model")) {
        std::string model = trimmed(getJsonValue(request_json, "model"));
        if (model.empty()) {
            return errorResponse("invalid_params", "The cloud model name cannot be empty");
        }
        updated.model = model;
        changed = true;
    }

    if (hasJsonKey(request_json, "long_model")) {
        std::string model = trimmed(getJsonValue(request_json, "long_model"));
        if (model.empty()) {
            return errorResponse("invalid_params", "The long-recording model name cannot be empty");
        }
        updated.long_model = model;
        changed = true;
    }

    if (hasJsonKey(request_json, "prompt")) {
        updated.prompt = getJsonValue(request_json, "prompt");
        changed = true;
    }

    if (hasJsonKey(request_json, "long_recording_seconds")) {
        int seconds = 0;
        if (!parseWholeNumber(trimmed(getJsonValue(request_json, "long_recording_seconds")), seconds) ||
            seconds < 0 || seconds > 86400) {
            return errorResponse("invalid_params",
                "long_recording_seconds must be a whole number of seconds between 0 and 86400");
        }
        updated.long_recording_seconds = seconds;
        changed = true;
    }

    if (hasJsonKey(request_json, "timeout_seconds")) {
        int seconds = 0;
        if (!parseWholeNumber(trimmed(getJsonValue(request_json, "timeout_seconds")), seconds) ||
            seconds < 5 || seconds > 3600) {
            return errorResponse("invalid_params",
                "timeout_seconds must be a whole number of seconds between 5 and 3600");
        }
        updated.timeout_seconds = seconds;
        changed = true;
    }

    if (!changed) {
        return errorResponse("invalid_params", "No cloud settings were supplied");
    }

    // Turning cloud transcription on without a usable endpoint or key is
    // refused here rather than left to fail on the next recording.
    if (updated.enabled && updated.api_key.empty()) {
        return errorResponse("cloud_not_configured",
            "Save an API key before turning cloud transcription on");
    }
    if (updated.enabled && cloudTranscriptionEndpoint(updated.provider, updated.base_url).empty()) {
        return errorResponse("cloud_not_configured",
            "Enter a base URL for a custom provider before turning cloud transcription on");
    }

    if (!persistCloudConfig(previous, updated)) {
        return errorResponse("config_write_failed",
            "The config file could not be updated, so the cloud settings are unchanged");
    }
    return okResponse(cloudConfigResponse());
}

// Send a tenth of a second of silence to the configured endpoint. It produces no
// transcription, but it does exercise the URL, the key, the model name, and the
// whole request path, which is exactly what a user wants to know before
// dictating with it.
std::string Daemon::testCloudConfig() {
    CloudConfig settings = state_.cloud->config();

    if (cloudTranscriptionEndpoint(settings.provider, settings.base_url).empty()) {
        return errorResponse("cloud_not_configured",
            "No cloud endpoint is set. Choose a provider or enter a base URL, then test again");
    }
    if (settings.api_key.empty()) {
        return errorResponse("cloud_not_configured",
            "Save an API key first, then test the connection");
    }

    const int probe_rate = 16000;
    std::vector<int16_t> probe(static_cast<size_t>(probe_rate) / 10, 0);
    std::vector<uint8_t> wav = encodeWav(probe, probe_rate);

    CloudConfig probe_config = settings;
    // The hint would only skew the result of a request that returns nothing.
    probe_config.prompt.clear();

    TranscriptionResult result = sendTranscriptionRequest(probe_config, wav);
    if (!result.success) {
        return errorResponse("cloud_test_failed", result.error_message);
    }
    return okResponse(cloudConfigResponse() + ",\"message\":\"The provider accepted the request\"");
}

void Daemon::applyRetentionPolicy() {
    std::string mode;
    int days = 0;
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        mode = state_.config->history.retention_mode;
        days = state_.config->history.retention_days;
        count = state_.config->history.retention_count;
    }
    if (mode == "count") {
        state_.store->pruneToCount(count);
    } else {
        state_.store->pruneOldEntries(days);
    }
}

// Refuse a model change while a stream is running. The stream and the one-shot
// transcription share the same whisper context, and unloading under a running
// decode would free memory it is reading.
static const char* kStreamingInProgress =
    "A model cannot be changed while a stream is running";

std::string Daemon::handleCommand(const std::string& request_json) {
    std::string command = getJsonValue(request_json, "command");

    if (command.empty()) {
        return errorResponse("invalid_command", "No command specified");
    }

    if (command == "status") {
        auto recording = state_.recording_session->status();
        auto model_state = state_.model_manager->getState();
        std::string model_name = state_.model_manager->getCurrentModelName();
        std::string model_path = state_.model_manager->getCurrentModelPath();
        WarmMode warm_mode = state_.model_manager->getWarmMode();

        std::string result = "{\"ok\":true,";
        result += "\"pid\":" + std::to_string(getpid()) + ",\"protocol_version\":1,";
        result += "\"microphone_authorization\":\"" + std::string(microphoneAuthorizationName(microphoneAuthorization())) + "\",";
        result += "\"downloading_voz\":" + std::string(downloading_voz_ ? "true" : "false") + ",";
        std::string activity = recording.recording ? "recording" : recording.transcribing ? "transcribing" :
            model_state == ModelState::LOADING ? "loading" : model_state == ModelState::UNLOADING ? "unloading" : "ready";
        result += "\"state\":\"" + activity + "\",";
        result += "\"model_state\":\"" + stateToString(model_state) + "\",";
        result += "\"model\":\"" + jsonEscape(model_name) + "\",";
        // The selection is reported separately from the loaded model so a
        // client can show "Whisper Small, not loaded" without having to infer
        // the preference from the load state.
        result += "\"selected_model\":\"" + jsonEscape(state_.model_manager->getSelectedModelName()) + "\",";
        result += "\"model_path\":\"" + jsonEscape(model_path) + "\",";
        result += "\"warm\":" + std::string(warm_mode == WarmMode::WARM ? "true" : "false") + ",";
        result += "\"recording\":" + std::string(recording.recording ? "true" : "false") + ",";
        result += "\"pending_recording\":" + std::string(recording.pending ? "true" : "false") + ",";
        result += "\"recorded_samples\":" + std::to_string(recording.sample_count);
        result += ",\"capture_diagnostics\":" + captureDiagnosticsJson(state_.audio_capture->diagnostics());
        // Whether cloud transcription will be used, so a client can explain why
        // dictation works without any local model loaded.
        result += ",\"cloud_configured\":" + std::string(state_.cloud->isConfigured() ? "true" : "false");
        // How the text will be delivered, and whether the daemon is allowed to
        // type it somewhere.
        result += ",\"engine\":\"" + jsonEscape(activeEngine()) + "\"";
        result += ",\"voz\":" + vozStatusJson();
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            result += ",\"local_engine\":\"" + jsonEscape(state_.config->transcription.engine) + "\"";
            // Keep the schema identical to get_output_mode. A scalar here
            // prevented the Swift app from decoding status at all.
            result += "," + outputModeResponseLocked();
        }
        result += ",\"streaming\":" + std::string(
            state_.stream->isStreaming() || state_.voz->isStreaming() ? "true" : "false");
        result += ",\"stream_error\":\"" + jsonEscape(engineIsVoz()
            ? state_.voz->lastError() : state_.stream->lastError()) + "\"";
        result += ",\"stream_passes\":" + std::to_string(state_.stream->passes());
        result += ",\"injection_available\":" + std::string(
            TextInjector::isAvailable(nullptr) ? "true" : "false");
        result += "}\n";
        return result;
    }

    if (command == "start_recording") {
        std::lock_guard<std::mutex> recording_lock(recording_operation_mutex_);
        std::unique_lock<std::mutex> model_lock(model_operation_mutex_, std::defer_lock);
        if (isStreamingOutput() && !model_lock.try_lock())
            return errorResponse("model_busy", "A model operation or transcription is in progress");
        // Stream mode has to refuse before the microphone opens. A recording that
        // cannot be delivered anywhere is worse than one that never started.
        if (isStreamingOutput()) {
            std::string reason;
            if (!TextInjector::isAvailable(&reason)) {
                return errorResponse("input_injection_unavailable", reason);
            }
        }
        if (isStreamingOutput()) {
            if (engineIsVoz()) {
                // Voz has no model to load; the helper is
                // what has to be there, and the typing
                // permission is checked when the session
                // starts.
                if (!state_.voz->availability().helper_present) {
                    return errorResponse("voz_helper_missing",
                        "Recording not started. The Voz helper is not installed");
                }
            } else {
                std::string error;
                if (!prepareLocalModel(&error)) {
                    return errorResponse("model_not_loaded",
                        "Recording not started. Streaming needs a local model: " + error);
                }
            }
        }

        auto result = state_.recording_session->start();
        logCaptureDiagnostics();
        if (!result.ok) return errorResponse(result.error, result.message);

        if (isStreamingOutput()) {
            std::string error;
            bool started = false;
            if (engineIsVoz()) {
                started = state_.voz->startStreaming(
                    state_.config->audio.sample_rate, &error);
            } else {
                state_.model_manager->onInferenceStart();
                started = state_.stream->start(state_.config->whisper,
                    state_.config->transcription,
                    state_.config->audio.sample_rate, &error);
            }
            if (!started) {
                if (!engineIsVoz()) state_.model_manager->onInferenceEnd();
                // Leaving a recording running that can never be delivered would
                // leave the user talking into a void, so it is undone.
                state_.recording_session->stop();
                state_.recording_session->discard();
                return errorResponse("input_injection_unavailable", error);
            }
        }
        return recordingResponse();
    }

    if (command == "stop_capture" || command == "stop_recording") {
        std::lock_guard<std::mutex> recording_lock(recording_operation_mutex_);
        const bool voz_streaming = engineIsVoz() && state_.voz->isStreaming();
        const bool streaming = isStreamingOutput() &&
                                   (voz_streaming || state_.stream->isStreaming());
        if (streaming && !voz_streaming) {
            // Stop accepting passes, then close the microphone immediately.
            // Joining the worker must not destroy the decoder before finalizing.
            state_.stream->requestStop();
        } else if (voz_streaming) {
            // Same contract: appending stops here, and the
            // final pass runs once the recording is complete.
            state_.voz->stopStreaming();
        }

        auto result = state_.recording_session->stop();
        if (streaming && !voz_streaming) state_.stream->stopPumping();
        logCaptureDiagnostics();
        if (!result.ok) {
            if (streaming && !voz_streaming) {
                state_.stream->stop();
                state_.model_manager->onInferenceEnd();
            }
            return errorResponse(result.error, result.message);
        }

        if (streaming) {
            // Both stop commands land here. The text is already in the document,
            // so there is nothing left to keep for a later transcription.
            return finishStreamingResponse();
        }

        // Preserve the existing dictation shortcut while exposing capture and
        // transcription independently to clients that need separate controls.
        return command == "stop_capture" ? recordingResponse() : transcribeRecording();
    }

    if (command == "transcribe_recording") {
        // In stream mode the text was typed as it arrived, so transcribing again
        // would produce a second copy of a sentence that is already written.
        if (isStreamingOutput()) {
            auto recording = state_.recording_session->status();
            if (!recording.pending) {
                return errorResponse("no_pending_recording",
                    "Streaming has already typed this recording as it arrived");
            }
        }
        return transcribeRecording();
    }

    if (command == "discard_recording") {
        auto result = state_.recording_session->discard();
        if (!result.ok) return errorResponse(result.error, result.message);
        return recordingResponse();
    }

    if (command == "transcribe") {
        std::string audio_b64 = getJsonValue(request_json, "audio_base64");
        if (audio_b64.empty()) {
            return errorResponse("invalid_params", "audio_base64 required");
        }
        return errorResponse("not_implemented", "Base64 audio decoding not yet implemented");
    }

    if (command == "load_model") {
        if (state_.stream->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
        std::string name = getJsonValue(request_json, "name");
        if (name.empty()) {
            return errorResponse("invalid_params", "name required");
        }

        // Check the catalog and the file before the engine runs, so a missing or
        // mistyped path is reported in a second instead of a whisper failure.
        auto model = state_.model_manager->findModel(name);
        if (!model.has_value()) {
            return errorResponse("model_not_found", "Unknown model: " + name);
        }
        std::string model_path = resolveModelPath(state_.config->whisper, *model);
        std::error_code path_error;
        if (model_path.empty() || !std::filesystem::is_regular_file(model_path, path_error) || path_error) {
            return errorResponse("model_file_missing",
                "No model file at " + (model_path.empty() ? std::string("(unset path)") : model_path));
        }

        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) return errorResponse("model_busy", "A model operation or transcription is in progress");

        bool ok = false;
        try {
            ok = state_.model_manager->loadModel(name);
        } catch (const std::exception& error) {
            return errorResponse("model_load_failed", "Failed to load " + name + ": " + error.what());
        }

        if (!ok) {
            return errorResponse("model_load_failed", "Failed to load model: " + name);
        }
        // Choosing and loading are separate, but loading always implies
        // choosing, so the preference is written here too.
        if (!persistSelectedModel(name)) {
            state_.model_manager->unloadModel();
            return errorResponse("config_write_failed",
                "The config file could not be updated, so the model was unloaded again");
        }
        return okResponse();
    }

    if (command == "select_model") {
        if (state_.stream->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
        if (!hasJsonKey(request_json, "name")) {
            return errorResponse("invalid_params", "name required");
        }
        std::string name = getJsonValue(request_json, "name");
        if (!name.empty() && !state_.model_manager->findModel(name).has_value()) {
            return errorResponse("model_not_found", "Unknown model: " + name);
        }

        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) return errorResponse("model_busy", "A model operation or transcription is in progress");

        // A model that is no longer selected must not stay resident, or the
        // reported load state would describe a model the user has moved on from.
        std::string loaded = state_.model_manager->getCurrentModelName();
        if (!loaded.empty() && loaded != name) {
            state_.model_manager->unloadModel();
        }

        if (!persistSelectedModel(name)) {
            return errorResponse("config_write_failed",
                "The config file could not be updated, so the selection was left unchanged");
        }

        // Warm mode means holding a model at all times, so turning the selection
        // over under it loads the new model rather than leaving the daemon empty.
        if (state_.model_manager->getWarmMode() == WarmMode::WARM && !name.empty() &&
            !state_.model_manager->isModelLoaded()) {
            state_.model_manager->loadModel(name);
            state_.model_manager->setWarmMode(WarmMode::WARM);
        }
        return okResponse();
    }

    if (command == "unload_model") {
        if (state_.stream->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) return errorResponse("model_busy", "A model operation or transcription is in progress");
        bool ok = state_.model_manager->unloadModel();

        if (!ok) {
            return errorResponse("model_unload_failed", "Failed to unload model");
        }
        return okResponse();
    }

    if (command == "set_warm_mode") {
        bool enabled = getJsonBool(request_json, "enabled");

        // Turning warm mode on promises to hold a model at all times, so the
        // saved selection is loaded first and warm mode applied afterwards,
        // which is what puts it in the idle-but-resident state.
        std::string selected = state_.model_manager->getSelectedModelName();
        if (enabled && !selected.empty() && !state_.model_manager->isModelLoaded()) {
            std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
            if (operation.owns_lock()) {
                try { state_.model_manager->loadModel(selected); }
                catch (...) { /* The status command reports the model state anyway. */ }
            }
        }

        state_.model_manager->setWarmMode(enabled ? WarmMode::WARM : WarmMode::OFFLOAD_ALLOWED);
        return okResponse();
    }

    if (command == "list_audio_devices") {
        return okResponse(audioDeviceResponse());
    }

    if (command == "get_cloud") {
        return okResponse(cloudConfigResponse());
    }

    if (command == "set_cloud") {
        return setCloudConfig(request_json);
    }

    if (command == "clear_cloud_api_key") {
        // Explicit rather than set_cloud with an empty key, so the intent of
        // "forget the key" can never be confused with "the field was blank".
        DaemonConfig::CloudConfig previous;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            previous = state_.config->cloud;
        }
        DaemonConfig::CloudConfig updated = previous;
        updated.api_key.clear();
        // Leaving cloud transcription on with no key would fail every recording,
        // so it is turned off along with the key.
        updated.enabled = false;

        if (!persistCloudConfig(previous, updated)) {
            return errorResponse("config_write_failed",
                "The config file could not be updated, so the API key is unchanged");
        }
        return okResponse(cloudConfigResponse());
    }

    if (command == "test_cloud") {
        return testCloudConfig();
    }

    if (command == "get_output_mode") {
        return okResponse(outputModeResponse());
    }

    if (command == "set_output_mode") {
        auto recording = state_.recording_session->status();
        if (recording.recording || recording.transcribing ||
            state_.stream->isStreaming() || state_.voz->isStreaming()) {
            return errorResponse("streaming_in_progress",
                "The output mode cannot be changed while recording or transcription is running");
        }
        std::string mode = trimmed(getJsonValue(request_json, "mode"));
        if (mode != "clipboard" && mode != "stream") {
            return errorResponse("invalid_params",
                "mode must be clipboard or stream");
        }
        if (mode == "stream" && !TextInjector::isAvailable(nullptr)) {
            // Refused here as well as at record time, so the picker can explain
            // itself the moment it is used rather than at the next dictation.
            std::string reason;
            TextInjector::isAvailable(&reason);
            return errorResponse("input_injection_unavailable", reason);
        }

        std::lock_guard<std::mutex> lock(config_mutex_);
        std::string previous = state_.config->transcription.output_mode;
        if (previous == mode) return okResponse(outputModeResponseLocked());

        const std::string& path = state_.config->config_path;
        // A daemon on built-in defaults has no file to write, so the change still
        // applies for as long as it runs.
        if (!path.empty() && !Config::updateStringSetting(path, "transcription",
                                                          "output_mode", mode)) {
            return errorResponse("config_write_failed",
                "The config file could not be updated, so the output mode is unchanged");
        }
        state_.config->transcription.output_mode = mode;
        return okResponse(outputModeResponseLocked());
    }

    if (command == "get_input_injection") {
        // The status object needs a key of its own: okResponse splices what it is
        // given straight after "ok":true, so a bare object here would produce
        // invalid JSON that no client can parse.
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "request_input_injection") {
        // Only ever reached from an explicit button: the prompt is modal, and
        // asking for permission nobody asked for is hostile.
        TextInjector::requestPermission();
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "paste_clipboard") {
        std::string error;
        if (!TextInjector::pasteClipboard(&error)) {
            return errorResponse("input_injection_unavailable", error);
        }
        return okResponse();
    }

    if (command == "set_input_device") {
        if (!hasJsonKey(request_json, "id")) {
            return errorResponse("invalid_params", "id required");
        }
        std::string id = getJsonValue(request_json, "id");

        // An empty id means "follow the system default", which is always
        // valid. Any other id must name a microphone that is actually attached,
        // so a stale preference fails here instead of silently recording from
        // a different microphone.
        if (!id.empty() && audioInputDeviceName(id).empty()) {
            return errorResponse("unknown_input_device",
                "That microphone is not connected. Reconnect it or choose another one.");
        }

        auto recording = state_.recording_session->status();
        if (recording.recording) {
            return errorResponse("recording_in_progress",
                "Stop recording before changing the microphone");
        }

        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            std::string previous = state_.config->audio.input_device;
            state_.config->audio.input_device = id;
            // A config that cannot be written leaves the daemon on the old
            // microphone rather than on a preference the user cannot keep.
            if (!Config::updateStringSetting(state_.config->config_path, "audio", "input_device", id)) {
                state_.config->audio.input_device = previous;
                return errorResponse("config_write_failed",
                    "The config file could not be updated, so the microphone was left unchanged");
            }
        }
        // The capture takes the stable id and derives whatever its backend needs.
        state_.audio_capture->setInputDevice(id);
        return okResponse(audioDeviceResponse());
    }

    if (command == "list_models") {
        return listModelsResponse();
    }

    if (command == "set_max_models") {
        int max = getJsonInt(request_json, "max", -1);
        if (max < 1 || max > 16) {
            return errorResponse("invalid_params", "max must be a whole number between 1 and 16");
        }

        int installed = countInstalledModels();
        if (max < installed) {
            return errorResponse("max_models_below_installed",
                std::to_string(installed) + " models are on disk. Delete models before lowering the limit to " +
                std::to_string(max));
        }

        std::lock_guard<std::mutex> lock(config_mutex_);
        int previous = state_.config->model_management.max_models_on_disk;
        state_.config->model_management.max_models_on_disk = max;
        if (!Config::updateIntSetting(state_.config->config_path, "model_management", "max_models_on_disk", max)) {
            state_.config->model_management.max_models_on_disk = previous;
            return errorResponse("config_write_failed",
                "The config file could not be updated, so the limit was left at " +
                std::to_string(previous));
        }
        return okResponse("\"max_models_on_disk\":" + std::to_string(max));
    }

    if (command == "delete_model") {
        if (state_.stream->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
        std::string name = getJsonValue(request_json, "name");
        if (name.empty()) {
            return errorResponse("invalid_params", "name required");
        }

        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) {
            return errorResponse("model_busy", "A model operation or transcription is in progress");
        }

        auto model = state_.model_manager->findModel(name);
        if (!model.has_value()) {
            return errorResponse("model_not_found", "Unknown model: " + name);
        }
        if (state_.model_manager->getCurrentModelName() == name) {
            return errorResponse("model_in_use", "Unload " + name + " before deleting it from disk");
        }

        std::string model_dir = state_.config->whisper.model_dir;
        if (model->path.empty() || model->path[0] == '/') {
            return errorResponse("model_outside_storage", name + " is not stored in the model directory");
        }

        // A catalog entry may not point outside the model directory. Comparing
        // the lexical difference keeps a trailing separator on model_dir from
        // looking like a mismatch.
        std::filesystem::path base = std::filesystem::path(model_dir).lexically_normal();
        std::filesystem::path target = (base / model->path).lexically_normal();
        std::filesystem::path relative = target.lexically_relative(base);
        if (relative.empty() || *relative.begin() == "..") {
            return errorResponse("model_outside_storage", name + " resolves outside the model directory");
        }

        std::error_code error;
        if (!std::filesystem::exists(std::filesystem::symlink_status(target, error)) || error) {
            return errorResponse("model_not_found", name + " is not on disk");
        }

        // remove() unlinks the path itself, so a model linked from another
        // directory loses the link and leaves the original file untouched.
        if (!std::filesystem::remove(target, error) || error) {
            return errorResponse("model_delete_failed", "Could not delete " + name);
        }
        return listModelsResponse();
    }

    if (command == "list_history") {
        int limit = getJsonInt(request_json, "limit", 50);
        int offset = getJsonInt(request_json, "offset", 0);
        auto entries = state_.store->listHistory(limit, offset);

        std::string result = "{\"ok\":true,\"entries\":[";
        for (size_t i = 0; i < entries.size(); ++i) {
            result += entryJson(entries[i]);
            if (i + 1 < entries.size()) result += ",";
        }
        result += "],\"total\":" + std::to_string(state_.store->countEntries());
        result += "," + retentionResponse();
        result += "}\n";
        return result;
    }

    if (command == "search_history") {
        std::string query = getJsonValue(request_json, "query");
        if (query.empty()) {
            return errorResponse("invalid_params", "query required");
        }
        auto entries = state_.store->searchHistory(query, 50);

        std::string result = "{\"ok\":true,\"entries\":[";
        for (size_t i = 0; i < entries.size(); ++i) {
            result += entryJson(entries[i]);
            if (i + 1 < entries.size()) result += ",";
        }
        result += "],\"total\":" + std::to_string(state_.store->countEntries()) + "}\n";
        return result;
    }

    if (command == "get_history") {
        int id = getJsonInt(request_json, "id", -1);
        if (id < 0) {
            return errorResponse("invalid_params", "id required");
        }
        auto entry = state_.store->getTranscription(id);
        if (!entry.has_value()) {
            return errorResponse("history_not_found", "Entry not found");
        }
        return okResponse("\"entry\":" + entryJson(*entry));
    }

    if (command == "delete_history") {
        int id = getJsonInt(request_json, "id", -1);
        if (id < 0) {
            return errorResponse("invalid_params", "id required");
        }
        bool ok = state_.store->deleteTranscription(id);
        if (!ok) {
            return errorResponse("history_not_found", "Entry not found or delete failed");
        }
        return okResponse();
    }

    if (command == "clear_history") {
        state_.store->clearHistory();
        return okResponse();
    }

    if (command == "get_retention") {
        return okResponse(retentionResponse());
    }

    if (command == "set_retention") {
        std::string requested_mode = getJsonValue(request_json, "mode");
        int requested_days = -1;
        int requested_count = -1;
        std::string raw_days = getJsonValue(request_json, "days");
        std::string raw_count = getJsonValue(request_json, "count");
        bool sets_audio = hasJsonKey(request_json, "retain_audio");

        if (!raw_days.empty() && !parseWholeNumber(raw_days, requested_days)) {
            return errorResponse("invalid_params", "days must be a whole number");
        }
        if (!raw_count.empty() && !parseWholeNumber(raw_count, requested_count)) {
            return errorResponse("invalid_params", "count must be a whole number");
        }
        if (requested_mode.empty() && requested_days < 0 && requested_count < 0 && !sets_audio) {
            return errorResponse("invalid_params", "mode, days, count, or retain_audio required");
        }
        if (!requested_mode.empty() && requested_mode != "days" && requested_mode != "count") {
            return errorResponse("invalid_params", "mode must be days or count");
        }
        if (requested_days > 3650) {
            return errorResponse("invalid_params", "days must be between 0 and 3650");
        }
        if (requested_count > 100000) {
            return errorResponse("invalid_params", "count must be between 0 and 100000");
        }

        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            auto& history = state_.config->history;

            // Only the fields present in the request change, so a client can set
            // the policy and the audio flag independently.
            if (!requested_mode.empty()) history.retention_mode = requested_mode;
            if (requested_days >= 0) history.retention_days = requested_days;
            if (requested_count >= 0) history.retention_count = requested_count;
            if (sets_audio) {
                history.retain_audio = getJsonBool(request_json, "retain_audio", history.retain_audio);
            }

            // A config that cannot be written leaves the daemon on the old
            // policy rather than on a setting the user cannot keep.
            const std::string& path = state_.config->config_path;
            bool persisted = path.empty() ||
                (requested_mode.empty() || Config::updateStringSetting(path, "history", "retention_mode", history.retention_mode)) &&
                (requested_days < 0 || Config::updateIntSetting(path, "history", "retention_days", history.retention_days)) &&
                (requested_count < 0 || Config::updateIntSetting(path, "history", "retention_count", history.retention_count)) &&
                (!sets_audio || Config::updateBoolSetting(path, "history", "retain_audio", history.retain_audio));

            if (!persisted) {
                return errorResponse("config_write_failed",
                    "The config file could not be updated, so the retention policy is unchanged");
            }
        }

        // Pruning touches the store and can be slow, so it runs outside the
        // config lock that status and other commands need.
        applyRetentionPolicy();
        return okResponse(retentionResponse());
    }

    if (command == "get_recording") {
        int id = getJsonInt(request_json, "id", -1);
        if (id < 0) {
            return errorResponse("invalid_params", "id required");
        }
        auto audio = state_.store->loadAudio(id);
        if (audio.empty()) {
            return errorResponse("recording_not_found",
                "No audio was kept for this entry. Turn on Retain Audio to keep future recordings");
        }
        // The envelope reserves "id" for request correlation and clients decode
        // it as a string, so the entry's id is not echoed back as a number.
        return okResponse("\"audio_base64\":\"" + base64Encode(audio) +
            "\",\"sample_rate\":" + std::to_string(state_.config->audio.sample_rate));
    }

    if (command == "get_engine") {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return okResponse("\"engine\":\"" +
                              jsonEscape(state_.config->transcription.engine) +
                              "\",\"voz\":" + vozStatusJson());
    }

    if (command == "set_engine") {
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        auto recording = state_.recording_session->status();
        if (!operation.owns_lock() || recording.recording || recording.transcribing ||
            state_.stream->isStreaming() || state_.voz->isStreaming()) {
            return errorResponse("streaming_in_progress",
                "The engine cannot be changed while recording or transcription is running");
        }
        std::string engine = trimmed(getJsonValue(request_json, "engine"));
        if (engine != "whisper" && engine != "voz") {
            return errorResponse("invalid_params", "engine must be whisper or voz");
        }
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            if (state_.config->transcription.engine == engine) {
                return okResponse("\"engine\":\"" + jsonEscape(engine) +
                                      "\",\"voz\":" + vozStatusJson());
            }
            const std::string& path = state_.config->config_path;
            // A config that cannot be written leaves the daemon on the
            // old engine rather than on a setting the user cannot keep.
            if (!path.empty() &&
                  !Config::updateStringSetting(path, "transcription",
                                                 "engine", engine)) {
                return errorResponse("config_write_failed",
                    "The config file could not be updated, so the engine is unchanged");
            }
            state_.config->transcription.engine = engine;
        }
        if (engine != "voz") {
            // Retire the helper so the Neural Engine session it
            // holds is freed while whisper is in use.
            state_.voz->shutdown();
        }
        return okResponse("\"engine\":\"" + jsonEscape(engine) +
                              "\",\"voz\":" + vozStatusJson());
    }

    if (command == "voz_status") {
        return okResponse("\"voz\":" + vozStatusJson());
    }

    if (command == "voz_download") {
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        auto recording = state_.recording_session->status();
        if (!operation.owns_lock() || recording.recording || recording.transcribing ||
            state_.stream->isStreaming() || state_.voz->isStreaming()) {
            return errorResponse("model_busy", "Wait until dictation finishes before downloading Voz");
        }
        std::string error;
        struct DownloadGuard {
            std::atomic<bool>& active;
            explicit DownloadGuard(std::atomic<bool>& flag) : active(flag) { active = true; }
            ~DownloadGuard() { active = false; }
        } download_guard(downloading_voz_);
        // The helper reports its own progress on the log; the
        // response waits for the download to finish, the same
        // way a model load does.
        if (!state_.voz->downloadModel(&error, [](double fraction) {
            std::clog << "[voz] model download: "
                      << static_cast<int>(fraction * 100) << "%" << std::endl;
        })) {
            return errorResponse("voz_download_failed", error);
        }
        return okResponse("\"voz\":" + vozStatusJson() +
                              ",\"message\":\"The Voz model is downloaded\"");
    }

    if (command == "shutdown") {
        should_shutdown_ = true;
        return okResponse();
    }

    return errorResponse("invalid_command", "Unknown command: " + command);
}

}
