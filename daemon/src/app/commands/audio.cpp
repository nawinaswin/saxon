#include "app/daemon.h"
#include "app/command_support.h"
#include "audio/audio_capture.h"
#include "audio/audio_device.h"
#include "audio/microphone_permission.h"
#include "session/dictation_session.h"

namespace saxon {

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
        result += "\"is_default\":" + std::string(devices[i].is_default ? "true" : "false") + ",";
        result += "\"is_built_in\":" + std::string(devices[i].is_built_in ? "true" : "false") + "}";
        if (i + 1 < devices.size()) result += ",";
    }
    result += "],\"input_device\":\"" + jsonEscape(current) + "\"";
    return result;
}

std::optional<std::string> Daemon::handleAudioCommand(
    const std::string& command, const std::string& request_json) {
    if (command == "list_audio_devices") {
        return okResponse(audioDeviceResponse());
    }

    if (command == "request_microphone_access") {
        requestMicrophoneAccess();
        return okResponse("\"microphone_authorization\":\"" +
            std::string(microphoneAuthorizationName(microphoneAuthorization())) + "\"");
    }

    if (command == "set_keep_mic_warm") {
        const auto value = trimmed(getJsonValue(request_json, "enabled"));
        if (value != "true" && value != "false") {
            return errorResponse("invalid_params", "enabled must be true or false");
        }
        const bool enabled = value == "true";
        std::unique_lock<std::mutex> recording_lock(recording_operation_mutex_, std::try_to_lock);
        if (!recording_lock.owns_lock()) {
            return errorResponse("recording_in_progress", "Wait until the recording operation finishes");
        }
        const auto recording = state_.session->status();
        if (recording.recording || state_.session->isStreaming()) {
            return errorResponse("recording_in_progress", "Finish the active dictation before changing Keep Mic Warm");
        }
        if (enabled && microphoneAuthorization() != MicrophoneAuthorization::authorized) {
            return errorResponse("microphone_permission_required",
                "Grant Saxon Engine microphone access in General > Permissions first");
        }

        bool previous = false;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            previous = state_.config->audio.keep_mic_warm;
        }
        if (previous == enabled && (!enabled || state_.audio_capture->keepWarmActive())) {
            return statusResponse();
        }

        std::string error;
        if (!state_.audio_capture->setKeepWarm(enabled, &error)) {
            return errorResponse("microphone_warm_failed", error);
        }
        bool saved = true;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            if (!state_.config->config_path.empty() &&
                !Config::updateBoolSetting(state_.config->config_path, "audio", "keep_mic_warm", enabled)) {
                saved = false;
            } else {
                state_.config->audio.keep_mic_warm = enabled;
            }
        }
        if (!saved) {
            state_.audio_capture->setKeepWarm(previous, nullptr);
            return errorResponse("config_write_failed", "Could not save Keep Mic Warm; the setting is unchanged");
        }
        return statusResponse();
    }

    if (command == "set_input_device") {
        if (!hasJsonKey(request_json, "id")) {
            return errorResponse("invalid_params", "id required");
        }
        std::unique_lock<std::mutex> recording_lock(recording_operation_mutex_, std::try_to_lock);
        if (!recording_lock.owns_lock()) {
            return errorResponse("recording_in_progress", "Wait until the recording operation finishes");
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

        auto recording = state_.session->status();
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
    return std::nullopt;
}

}
