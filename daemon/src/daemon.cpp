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

#ifdef __APPLE__
#include <sys/resource.h>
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

bool Daemon::initialize(const std::string& config_path) {
    DaemonConfig config = config_path.empty() ? Config::loadDefault() : Config::load(config_path);

    state_.engine = std::make_unique<WhisperEngine>();
    state_.model_manager = std::make_unique<ModelManager>(
        *state_.engine,
        config.whisper,
        config.models,
        config.model_management.warm_mode
            ? WarmMode::WARM
            : WarmMode::OFFLOAD_ALLOWED,
        std::chrono::seconds(config.model_management.inactivity_timeout_seconds));

    state_.audio_capture = std::make_unique<AudioCapture>(
        AudioCaptureConfig{
            config.audio.sample_rate,
            config.audio.channels,
            config.audio.format,
            config.audio.ffmpeg_path,
            // The saved value is a stable device id; FFmpeg needs the name.
            avfoundationInputSpec(config.audio.input_device)
        });
    state_.recording_session = std::make_unique<RecordingSession>(*state_.audio_capture);

    state_.store = std::make_unique<TranscriptionStore>(config.history.database_path);
    state_.store->initialize();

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
    }
    if (state_.engine) {
        state_.engine->unloadModel();
    }
    delete state_.config;
    state_.config = nullptr;
    running_ = false;
}

std::string Daemon::recordingResponse() const {
    auto recording = state_.recording_session->status();
    return okResponse("\"recording\":" + std::string(recording.recording ? "true" : "false") +
        ",\"pending_recording\":" + std::string(recording.pending ? "true" : "false") +
        ",\"recorded_samples\":" + std::to_string(recording.sample_count));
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

std::string Daemon::transcribeRecording() {
    auto recording = state_.recording_session->status();
    if (recording.recording) return errorResponse("recording_in_progress", "Stop microphone capture before transcribing");
    if (!recording.pending) return errorResponse("no_pending_recording", "No recording is waiting for transcription");

    std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) {
        return errorResponse("model_busy", "Model is busy; your recording is kept in memory. Retry transcription when ready");
    }
    if (!state_.model_manager->isModelLoaded()) {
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

    TranscriptionResult result;
    state_.model_manager->onInferenceStart();
    try {
        result = state_.engine->transcribe(
            audio->data(), audio->size(), state_.config->audio.sample_rate,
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
    if (!result.success) {
        state_.recording_session->finishTranscription(false);
        return errorResponse("transcription_failed", result.error_message);
    }

    TranscriptionEntry entry;
    entry.duration_ms = static_cast<int64_t>(result.duration_ms);
    entry.model = state_.model_manager->getCurrentModelName();
    entry.language = result.language;
    entry.text = result.text;
    entry.metadata = "{\"inference_ms\":" + std::to_string(static_cast<int>(result.duration_ms)) + "}";
    int64_t entry_id = state_.store->saveTranscription(entry);

    // Audio is kept only when asked for; the raw samples are otherwise dropped.
    if (entry_id > 0 && state_.config->history.retain_audio) {
        state_.store->saveAudio(entry_id, *audio, state_.config->audio.sample_rate);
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
        result += "}\n";
        return result;
    }

    if (command == "start_recording") {
        auto result = state_.recording_session->start();
        if (!result.ok) return errorResponse(result.error, result.message);
        return recordingResponse();
    }

    if (command == "stop_capture" || command == "stop_recording") {
        auto result = state_.recording_session->stop();
        if (!result.ok) return errorResponse(result.error, result.message);
        // Preserve the existing dictation shortcut while exposing capture and
        // transcription independently to clients that need separate controls.
        return command == "stop_capture" ? recordingResponse() : transcribeRecording();
    }

    if (command == "transcribe_recording") {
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
        state_.audio_capture->setInputDevice(avfoundationInputSpec(id));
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

    if (command == "shutdown") {
        should_shutdown_ = true;
        return okResponse();
    }

    return errorResponse("invalid_command", "Unknown command: " + command);
}

}
