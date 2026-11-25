#include "app/daemon.h"
#include "app/command_support.h"
#include "backends/cloud/cloud_transcriber.h"
#include "audio/audio_file.h"
#include <iostream>
#include <filesystem>

namespace saxon {

std::string Daemon::cloudConfigResponse() const {
    DaemonConfig::CloudConfig cloud;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cloud = state_.config->cloud;
    }
    return "\"cloud\":" + cloudSettingsJson(cloud) +
           ",\"cloud_configured\":" + std::string(state_.cloud->isConfigured() ? "true" : "false");
}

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

std::optional<std::string> Daemon::handleCloudCommand(
    const std::string& command, const std::string& request_json) {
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
    return std::nullopt;
}

}
