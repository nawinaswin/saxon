#include "app/daemon.h"
#include "app/command_support.h"
#include "output/text_injector.h"
#include "output/microphone_key_monitor.h"
#include "session/dictation_session.h"
#include <iostream>

namespace saxon {

std::string Daemon::outputModeResponse() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return outputModeResponseLocked();
}

std::string Daemon::outputModeResponseLocked() const {
    const auto& transcription = state_.config->transcription;
    std::string result = "\"output_mode\":{";
    result += "\"mode\":\"" + jsonEscape(transcription.output_mode) + "\",";
    result += "\"streaming\":" + std::string(
        state_.session->isStreaming() ? "true" : "false") + ",";
    result += "\"stream_chunk_ms\":" + std::to_string(transcription.stream_chunk_ms) + ",";
    result += "\"stream_commit_ms\":0"; // Legacy field: eager output has no commit delay.
    result += "},";
    result += "\"injection\":" + injectionResponseLocked();
    return result;
}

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
    if (microphone_key_monitor_) {
        const auto device = microphone_key_monitor_->snapshot();
        result += ",\"device_control\":{\"permission_granted\":" +
            std::string(device.permission_granted ? "true" : "false") +
            ",\"enabled\":" + std::string(device.enabled ? "true" : "false") +
            ",\"listener_active\":" + std::string(device.active ? "true" : "false") +
            ",\"listener_starting\":" + std::string(device.starting ? "true" : "false") +
            ",\"listener_error\":\"" + jsonEscape(device.listener_error) + "\"" +
            ",\"testing\":" + std::string(device.testing ? "true" : "false") +
            ",\"test_passed\":" + std::string(device.test_passed ? "true" : "false") +
            ",\"keyboard_events\":" + std::to_string(device.keyboard_events) +
            ",\"microphone_key_events\":" + std::to_string(device.microphone_key_events) +
            ",\"last_key_code\":" + std::to_string(device.last_key_code) +
            ",\"last_event_type\":\"" + device.last_event_type + "\"}";
    }
    if (!available) result += ",\"reason\":\"" + jsonEscape(reason) + "\"";
    result += "}";
    return result;
}

std::optional<std::string> Daemon::handleOutputCommand(
    const std::string& command, const std::string& request_json) {
    if (command == "get_output_mode") {
        if (microphone_key_monitor_) microphone_key_monitor_->refresh();
        return okResponse(outputModeResponse());
    }

    if (command == "set_output_mode") {
        auto recording = state_.session->status();
        if (recording.recording || recording.transcribing ||
            state_.session->isStreaming()) {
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
        if (microphone_key_monitor_) microphone_key_monitor_->refresh();
        // The status object needs a key of its own: okResponse splices what it is
        // given straight after "ok":true, so a bare object here would produce
        // invalid JSON that no client can parse.
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "request_input_injection") {
        // Only ever reached from an explicit button: the prompt is modal, and
        // asking for permission nobody asked for is hostile.
        TextInjector::requestPermission();
        if (microphone_key_monitor_) microphone_key_monitor_->refresh();
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "set_microphone_key_enabled") {
        if (!microphone_key_monitor_) return errorResponse("device_control_unavailable", "The device-control listener is not running");
        microphone_key_monitor_->setEnabled(getJsonValue(request_json, "enabled") == "true");
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "begin_microphone_key_test") {
        if (!microphone_key_monitor_) return errorResponse("device_control_unavailable", "The device-control listener is not running");
        microphone_key_monitor_->refresh();
        microphone_key_monitor_->beginTest();
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "stop_microphone_key_test") {
        if (microphone_key_monitor_) microphone_key_monitor_->stopTest();
        return okResponse("\"injection\":" + injectionResponseLocked());
    }

    if (command == "paste_clipboard") {
        std::string error;
        if (!TextInjector::pasteClipboard(&error)) {
            return errorResponse("input_injection_unavailable", error);
        }
        return okResponse();
    }
    return std::nullopt;
}

}
