#include "app/daemon.h"
#include "app/command_support.h"
#include "models/disk_usage.h"
#include "backends/voz/voz_engine.h"
#include "session/dictation_session.h"
#include <iostream>
#include <filesystem>
#include <cstdlib>

namespace saxon {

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

bool Daemon::warmModeEnabled() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return state_.config->model_management.warm_mode;
}

bool Daemon::automaticMemoryManagementEnabled() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return state_.config->model_management.automatic_memory_management;
}

bool Daemon::persistWarmMode(bool enabled) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    auto& settings = state_.config->model_management;
    if (!state_.config->config_path.empty() &&
        !Config::updateSetting(state_.config->config_path, "model_management", "warm_mode",
                               enabled ? "true" : "false")) return false;
    const bool was_enabled = settings.warm_mode;
    settings.warm_mode = enabled;
    state_.model_manager->setWarmMode(enabled && !engineIsVozLocked()
        ? WarmMode::WARM : WarmMode::OFFLOAD_ALLOWED);
    if (was_enabled && !enabled) state_.voz->resetInactivityTimer();
    return true;
}

bool Daemon::loadWarmModel(std::string* error, const std::string& engine) {
    const bool voz = engine.empty() ? engineIsVoz() : engine == "voz";
    if (automaticMemoryManagementEnabled() && memory_pressure_.load()) {
        *error = "Memory pressure is high. Try loading the model when it has eased";
        return false;
    }
    if (voz) return state_.voz->loadModel(error);
    const std::string selected = state_.model_manager->getSelectedModelName();
    if (selected.empty()) {
        *error = "Select a Whisper model before enabling Keep Model Warm";
        return false;
    }
    try {
        if (state_.model_manager->loadModel(selected)) return true;
        *error = "Could not load " + selected;
    } catch (const std::exception& failure) {
        *error = "Could not load " + selected + ": " + failure.what();
    }
    return false;
}

std::string Daemon::vozStatusJson() const {
    const auto availability = state_.voz->availability();
    std::string result = "{\"available\":";
    result += std::string(availability.helper_present ? "true" : "false");
    result += ",\"downloaded\":";
    result += std::string(availability.model_downloaded ? "true" : "false");
    result += ",\"loaded\":" + std::string(state_.voz->isModelLoaded() ? "true" : "false");
    result += ",\"loading\":" + std::string(state_.voz->isLoading() ? "true" : "false");
    result += ",\"engine\":\"voz\"}";
    return result;
}

std::optional<std::string> Daemon::handleModelsCommand(
    const std::string& command, const std::string& request_json) {
    if (command == "load_model") {
        if (state_.session->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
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
        if (state_.session->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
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
            std::string error;
            if (!loadWarmModel(&error)) return errorResponse("model_load_failed", error);
        }
        return okResponse();
    }

    if (command == "unload_model") {
        if (state_.session->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) return errorResponse("model_busy", "A model operation or transcription is in progress");
        bool ok = state_.model_manager->unloadModel();

        if (!ok) {
            return errorResponse("model_unload_failed", "Failed to unload model");
        }
        return okResponse();
    }

    if (command == "set_warm_mode") {
        const auto value = trimmed(getJsonValue(request_json, "enabled"));
        if (value != "true" && value != "false")
            return errorResponse("invalid_params", "enabled must be true or false");
        const bool enabled = value == "true";
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock() || state_.session->isStreaming())
            return errorResponse("model_busy", "Wait until the model operation or transcription finishes");
        const bool voz = engineIsVoz();
        const bool loaded = voz ? state_.voz->isModelLoaded() : state_.model_manager->isModelLoaded();
        if (enabled && !loaded) {
            std::string error;
            if (!loadWarmModel(&error)) return errorResponse("model_load_failed", error);
        }
        if (!persistWarmMode(enabled)) {
            if (enabled && !loaded) {
                if (voz) state_.voz->unloadModel();
                else state_.model_manager->unloadModel();
            }
            return errorResponse("config_write_failed", "Could not save Keep Model Warm; the setting is unchanged");
        }
        return statusResponse();
    }

    if (command == "eject_model") {
        std::unique_lock<std::mutex> recording(recording_operation_mutex_, std::try_to_lock);
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        const auto session = state_.session->status();
        if (!recording.owns_lock() || !operation.owns_lock() || session.recording ||
            session.transcribing || state_.session->isStreaming())
            return errorResponse("model_busy", "Finish dictation before ejecting the model");
        if (!persistWarmMode(false))
            return errorResponse("config_write_failed", "Could not save Keep Model Warm; the model was not ejected");
        state_.model_manager->unloadModel();
        state_.voz->unloadModel();
        return statusResponse();
    }

    if (command == "set_automatic_memory_management") {
        const auto value = trimmed(getJsonValue(request_json, "enabled"));
        if (value != "true" && value != "false")
            return errorResponse("invalid_params", "enabled must be true or false");
        const bool enabled = value == "true";
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) return errorResponse("model_busy", "A model operation or transcription is in progress");
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            const auto& path = state_.config->config_path;
            if (!path.empty() && !Config::updateBoolSetting(path, "model_management", "automatic_memory_management", enabled))
                return errorResponse("config_write_failed", "Could not save automatic model memory management; the setting is unchanged");
            auto& settings = state_.config->model_management;
            if (enabled && !settings.automatic_memory_management) {
                // Start a fresh idle countdown when automatic management resumes.
                state_.model_manager->setInactivityTimeout(std::chrono::seconds(settings.inactivity_timeout_seconds));
                state_.voz->resetInactivityTimer();
            }
            settings.automatic_memory_management = enabled;
        }
        return statusResponse();
    }

    if (command == "set_inactivity_timeout") {
        int seconds;
        if (!parseWholeNumber(trimmed(getJsonValue(request_json, "seconds")), seconds) || seconds < 60 || seconds > 3600)
            return errorResponse("invalid_params", "seconds must be a whole number between 60 and 3600");
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        if (!operation.owns_lock()) return errorResponse("model_busy", "A model operation is in progress");
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            const auto& path = state_.config->config_path;
            if (!path.empty() && !Config::updateIntSetting(path, "model_management", "inactivity_timeout_seconds", seconds))
                return errorResponse("config_write_failed", "Could not save the inactivity timeout");
            state_.config->model_management.inactivity_timeout_seconds = seconds;
        }
        state_.model_manager->setInactivityTimeout(std::chrono::seconds(seconds));
        state_.voz->resetInactivityTimer();
        return statusResponse();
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
        if (state_.session->isStreaming()) return errorResponse("model_busy", kStreamingInProgress);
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

    if (command == "get_engine") {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return okResponse("\"engine\":\"" +
                              jsonEscape(state_.config->transcription.engine) +
                              "\",\"voz\":" + vozStatusJson());
    }

    if (command == "set_engine") {
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        auto recording = state_.session->status();
        if (!operation.owns_lock() || recording.recording || recording.transcribing ||
            state_.session->isStreaming()) {
            return errorResponse("streaming_in_progress",
                "The engine cannot be changed while recording or transcription is running");
        }
        std::string engine = trimmed(getJsonValue(request_json, "engine"));
        if (engine != "whisper" && engine != "voz") {
            return errorResponse("invalid_params", "engine must be whisper or voz");
        }
        if (engine == (engineIsVoz() ? "voz" : "whisper"))
            return okResponse("\"engine\":\"" + engine + "\",\"voz\":" + vozStatusJson());
        const bool warm = warmModeEnabled();
        const bool target_loaded = engine == "voz" ? state_.voz->isModelLoaded() : state_.model_manager->isModelLoaded();
        if (warm) {
            std::string error;
            if (!loadWarmModel(&error, engine)) return errorResponse("model_load_failed", error);
        }
        // Clipboard capture can start while a model loads. Recheck before
        // committing the engine switch so that recording keeps its backend.
        std::unique_lock<std::mutex> capture(recording_operation_mutex_, std::try_to_lock);
        recording = state_.session->status();
        if (!capture.owns_lock() || recording.recording || recording.transcribing || state_.session->isStreaming()) {
            if (warm && !target_loaded) {
                if (engine == "voz") state_.voz->unloadModel();
                else state_.model_manager->unloadModel();
            }
            return errorResponse("model_busy", "Recording started while the model was loading; the engine is unchanged");
        }
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            const std::string& path = state_.config->config_path;
            // A config that cannot be written leaves the daemon on the
            // old engine rather than on a setting the user cannot keep.
            if (!path.empty() &&
                  !Config::updateStringSetting(path, "transcription",
                                                 "engine", engine)) {
                if (warm && !target_loaded) {
                    if (engine == "voz") state_.voz->unloadModel();
                    else state_.model_manager->unloadModel();
                }
                return errorResponse("config_write_failed",
                    "The config file could not be updated, so the engine is unchanged");
            }
            state_.config->transcription.engine = engine;
        }
        if (engine != "voz") {
            // Retire the helper so the Neural Engine session it
            // holds is freed while whisper is in use.
            state_.voz->unloadModel();
        } else {
            state_.model_manager->unloadModel();
        }
        state_.model_manager->setWarmMode(warm && engine == "whisper" ? WarmMode::WARM : WarmMode::OFFLOAD_ALLOWED);
        state_.voz->resetInactivityTimer();
        return okResponse("\"engine\":\"" + jsonEscape(engine) +
                              "\",\"voz\":" + vozStatusJson());
    }

    if (command == "voz_status") {
        return okResponse("\"voz\":" + vozStatusJson());
    }

    if (command == "voz_download") {
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        auto recording = state_.session->status();
        if (!operation.owns_lock() || recording.recording || recording.transcribing ||
            state_.session->isStreaming()) {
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
        if (warmModeEnabled() && engineIsVoz() &&
            (!automaticMemoryManagementEnabled() || !memory_pressure_.load()) && !loadWarmModel(&error))
            return errorResponse("model_load_failed", "Voz downloaded, but could not load: " + error);
        return okResponse("\"voz\":" + vozStatusJson() +
                              ",\"message\":\"The Voz model is downloaded\"");
    }

    if (command == "voz_delete") {
        std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
        auto recording = state_.session->status();
        if (!operation.owns_lock() || recording.recording || recording.transcribing ||
            state_.session->isStreaming()) {
            return errorResponse("model_busy", "Wait until dictation finishes before deleting Voz");
        }
        std::string error;
        if (!state_.voz->deleteModel(&error)) {
            return errorResponse("voz_delete_failed", error);
        }
        return okResponse("\"voz\":" + vozStatusJson() +
                          ",\"message\":\"The Voz model was deleted\"");
    }
    return std::nullopt;
}

}
