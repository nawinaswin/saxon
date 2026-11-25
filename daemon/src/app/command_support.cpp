#include "app/command_support.h"
#include "providers/transcription_request.h"

namespace saxon {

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

std::string cloudProviderLabel(const std::string& provider) {    for (const auto& known : cloudProviders()) {
        if (known.id == provider) return known.label;
    }
    return provider.empty() ? "Custom" : provider;
}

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

}
