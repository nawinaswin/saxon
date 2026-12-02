#include "app/daemon.h"
#include "app/command_support.h"
#include "audio/audio_capture.h"
#include "audio/microphone_permission.h"
#include "session/dictation_session.h"
#include "backends/cloud/cloud_transcriber.h"
#include "backends/voz/voz_engine.h"
#include "output/text_injector.h"
#include <unistd.h>

namespace saxon {

std::string Daemon::statusResponse() const {

    auto recording = state_.session->status();
    auto model_state = state_.model_manager->getState();
    std::string model_name = state_.model_manager->getCurrentModelName();
    std::string model_path = state_.model_manager->getCurrentModelPath();
    const bool warm = warmModeEnabled();

    std::string result = "{\"ok\":true,";
    result += "\"pid\":" + std::to_string(getpid()) + ",\"protocol_version\":1,";
    result += "\"microphone_authorization\":\"" + std::string(microphoneAuthorizationName(microphoneAuthorization())) + "\",";
    result += "\"downloading_voz\":" + std::string(downloading_voz_ ? "true" : "false") + ",";
    std::string activity = recording.recording ? "recording" : recording.transcribing ? "transcribing" :
        model_state == ModelState::LOADING || state_.voz->isLoading() ? "loading" :
        model_state == ModelState::UNLOADING ? "unloading" : "ready";
    result += "\"state\":\"" + activity + "\",";
    result += "\"model_state\":\"" + stateToString(model_state) + "\",";
    result += "\"model\":\"" + jsonEscape(model_name) + "\",";
    // The selection is reported separately from the loaded model so a
    // client can show "Whisper Small, not loaded" without having to infer
    // the preference from the load state.
    result += "\"selected_model\":\"" + jsonEscape(state_.model_manager->getSelectedModelName()) + "\",";
    result += "\"model_path\":\"" + jsonEscape(model_path) + "\",";
    result += "\"warm\":" + std::string(warm ? "true" : "false") + ",";
    result += "\"memory_pressure\":" + std::string(memory_pressure_.load() ? "true" : "false") + ",";
    result += "\"recording\":" + std::string(recording.recording ? "true" : "false") + ",";
    result += "\"pending_recording\":" + std::string(recording.pending ? "true" : "false") + ",";
    result += "\"recorded_samples\":" + std::to_string(recording.sample_count);
    {
        std::lock_guard<std::mutex> lock(shortcut_event_mutex_);
        result += ",\"shortcut_event\":\"" + jsonEscape(shortcut_event_) + "\"";
        result += ",\"shortcut_event_ms\":" + std::to_string(shortcut_event_ms_);
    }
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
        result += ",\"inactivity_timeout_seconds\":" + std::to_string(state_.config->model_management.inactivity_timeout_seconds);
        result += ",\"automatic_memory_management\":" + std::string(state_.config->model_management.automatic_memory_management ? "true" : "false");
        result += ",\"keep_mic_warm\":" + std::string(state_.config->audio.keep_mic_warm ? "true" : "false");
        // Keep the schema identical to get_output_mode. A scalar here
        // prevented the Swift app from decoding status at all.
        result += "," + outputModeResponseLocked();
    }
    result += ",\"mic_warm_active\":" + std::string(state_.audio_capture->keepWarmActive() ? "true" : "false");
    result += ",\"streaming\":" + std::string(
        state_.session->isStreaming() ? "true" : "false");
    result += ",\"stream_has_typed_text\":" + std::string(
        state_.session->isStreaming() && state_.session->hasTypedText() ? "true" : "false");
    result += ",\"stream_error\":\"" + jsonEscape(state_.session->lastError()) + "\"";
    result += ",\"stream_passes\":" + std::to_string(state_.session->passes());
    result += ",\"injection_available\":" + std::string(
        TextInjector::isAvailable(nullptr) ? "true" : "false");
    result += "}\n";
    return result;
}

}
