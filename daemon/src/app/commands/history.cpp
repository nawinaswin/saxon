#include "app/daemon.h"
#include "app/command_support.h"
#include "audio/audio_file.h"
#include <filesystem>

namespace saxon {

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

std::optional<std::string> Daemon::handleHistoryCommand(
    const std::string& command, const std::string& request_json) {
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
    return std::nullopt;
}

}
