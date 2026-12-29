#include "app/daemon.h"
#include "ipc/ipc_server.h"
#include "config/config.h"
#include "models/model_manager.h"
#include "backends/whisper/whisper_engine.h"
#include "audio/audio_capture.h"
#include "audio/audio_device.h"
#include "session/dictation_session.h"
#include "storage/transcription_store.h"
#include "audio/audio_file.h"
#include "backends/cloud/cloud_transcriber.h"
#include "backends/whisper/whisper_backend.h"
#include "output/text_injector.h"
#include "output/microphone_key_monitor.h"
#include "audio/microphone_permission.h"
#include "backends/voz/voz_engine.h"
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

#include "app/command_support.h"
#include "models/disk_usage.h"

namespace saxon {

Daemon::Daemon() = default;
Daemon::~Daemon() { stop(); }

bool Daemon::initialize(const std::string& config_path, bool debug_override, bool memory_pressure) {
    memory_pressure_ = memory_pressure;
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
        config.model_management.warm_mode && config.transcription.engine == "whisper"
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
    state_.session = std::make_unique<DictationSession>(*state_.audio_capture);
    // Both stream drivers watch the capture buffer, so they are
    // constructed once the capture object exists.
    state_.whisper = std::make_unique<WhisperBackend>(*state_.engine, *state_.audio_capture);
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

    // Restore the opt-in idle microphone stream only after permission has
    // already been granted. Starting Saxon never raises a microphone prompt.
    if (config.audio.keep_mic_warm &&
        microphoneAuthorization() == MicrophoneAuthorization::authorized) {
        std::string error;
        if (!state_.audio_capture->setKeepWarm(true, &error)) {
            std::cerr << "[audio] Keep Mic Warm could not start: " << error << std::endl;
        }
    }

    // The saved selection is a preference and is restored whether or not the
    // model ends up resident.
    state_.model_manager->selectModel(config.model_management.selected_model);

    // Warm mode means holding a model at all times, so under it the daemon also
    // restores the choice as something loaded.
    if (config.model_management.warm_mode &&
        (!config.model_management.automatic_memory_management || !memory_pressure) &&
        (engineIsVoz() || !config.model_management.selected_model.empty())) {
        std::string error;
        if (!loadWarmModel(&error)) std::cerr << "[model] " << error << std::endl;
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

    microphone_key_monitor_ = std::make_unique<MicrophoneKeyMonitor>(
        [this](bool down, uint64_t timestamp_ns) {
            const std::string request = down
                ? "{\"command\":\"start_recording\",\"key_down_timestamp_ns\":\"" +
                    std::to_string(timestamp_ns) + "\"}"
                : "{\"command\":\"stop_recording\"}";
            const std::string response = handleCommand(request);
            if (response.find("\"ok\":false") != std::string::npos) {
                std::cerr << "[device_control] microphone key action failed: " << response << std::endl;
            }
        });
    microphone_key_monitor_->refresh();

    std::cout << "saxdictationd started, listening on " << state_.config->socket_path << std::endl;
    return true;
}

void Daemon::stop() {
    if (ipc_server_) {
        ipc_server_->stop();
    }
    microphone_key_monitor_.reset();
    if (state_.audio_capture) {
        state_.audio_capture->shutdown();
        logCaptureDiagnostics();
    }
    if (state_.session) state_.session->cancelStreaming();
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

void Daemon::runMicrophoneKeyLoopIteration(std::chrono::milliseconds timeout) {
    if (microphone_key_monitor_) {
        microphone_key_monitor_->runMainLoopIteration(timeout);
        return;
    }
    std::this_thread::sleep_for(timeout);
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

void Daemon::maintainModels(bool memory_pressure) {
    memory_pressure_.store(memory_pressure);
    // Recording commands acquire these in the same order. Try-locks keep the
    // maintenance loop from delaying capture or waiting for an inference.
    std::unique_lock<std::mutex> recording(recording_operation_mutex_, std::try_to_lock);
    if (!recording.owns_lock()) return;
    std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock() || !state_.config) return;
    if (!automaticMemoryManagementEnabled()) return;
    const auto session = state_.session->status();
    if (session.recording || session.transcribing || state_.session->isStreaming()) return;
    if (memory_pressure) {
        // Keep the preference, but leave a released model unloaded until the
        // next real use or an explicit load. There is no automatic reload loop.
        state_.model_manager->unloadModel();
        state_.voz->unloadModel();
        return;
    }
    state_.model_manager->checkInactivityTimeout();
    int timeout;
    bool keep_voz;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        timeout = state_.config->model_management.inactivity_timeout_seconds;
        keep_voz = state_.config->model_management.warm_mode && engineIsVozLocked();
    }
    if (!keep_voz) state_.voz->checkInactivityTimeout(std::chrono::seconds(timeout));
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

bool Daemon::isStreamingOutput() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return state_.config->transcription.output_mode == "stream";
}

std::string Daemon::handleCommand(const std::string& request_json) {
    const auto command = getJsonValue(request_json, "command");
    if (command.empty()) return errorResponse("invalid_command", "No command specified");
    const auto shortcut_event = getJsonValue(request_json, "shortcut_event");
    if ((command == "start_recording" && shortcut_event == "f5_down") ||
        (command == "stop_recording" && shortcut_event == "f5_up")) {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
        std::lock_guard<std::mutex> lock(shortcut_event_mutex_);
        shortcut_event_ = shortcut_event;
        shortcut_event_ms_ = timestamp > shortcut_event_ms_ ? timestamp : shortcut_event_ms_ + 1;
    }
    if (command == "status") return statusResponse();
    if (command == "shutdown") {
        should_shutdown_ = true;
        return okResponse();
    }
    // Adapters return nullopt only for commands outside their domain.
    static constexpr auto handlers = {
        &Daemon::handleRecordingCommand,
        &Daemon::handleModelsCommand,
        &Daemon::handleAudioCommand,
        &Daemon::handleOutputCommand,
        &Daemon::handleCloudCommand,
        &Daemon::handleHistoryCommand,
    };
    for (auto handler : handlers) {
        if (auto response = (this->*handler)(command, request_json)) return *response;
    }
    return errorResponse("invalid_command", "Unknown command: " + command);
}

}
