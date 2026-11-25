#pragma once

#include <string>
#include <unordered_map>
#include <mutex>
#include <chrono>
#include <optional>
#include <vector>
#include "config/config.h"
#include "backends/whisper/whisper_engine.h"

namespace saxon {

enum class ModelState {
    UNLOADED,
    LOADING,
    UNLOADING,
    LOADED,
    INFERENCE,
    IDLE
};

enum class WarmMode {
    OFFLOAD_ALLOWED,
    WARM
};

class ModelManager {
public:
    ModelManager(WhisperEngine& engine,
                 const WhisperConfig& whisper_config,
                 const std::vector<ModelConfig>& models,
                 WarmMode warm_mode = WarmMode::OFFLOAD_ALLOWED,
                 std::chrono::seconds inactivity_timeout = std::chrono::seconds(300));

    ~ModelManager();

    bool loadModel(const std::string& name);
    bool unloadModel();
    // Record the user's choice without loading it. A name outside the catalog
    // is refused so the saved selection always names a real model. Returns
    // false when the model is already loaded and cannot be swapped right now.
    bool selectModel(const std::string& name);
    bool setWarmMode(WarmMode mode);
    void setInactivityTimeout(std::chrono::seconds timeout);
    bool isModelLoaded() const;

    ModelState getState() const;
    WarmMode getWarmMode() const;
    // The model currently resident in memory, empty when nothing is loaded.
    std::string getCurrentModelName() const;
    std::string getCurrentModelPath() const;
    // The model the user chose, which persists whether or not it is loaded.
    std::string getSelectedModelName() const;
    bool isSelected(const std::string& name) const;
    std::vector<ModelConfig> getAvailableModels() const;
    std::optional<ModelConfig> findModel(const std::string& name) const;

    void onInferenceStart();
    void onInferenceEnd();
    void checkInactivityTimeout();

    bool canChangeModel() const;

private:
    void transitionTo(ModelState new_state);

    WhisperConfig whisper_config_;
    WhisperEngine& engine_;
    std::vector<ModelConfig> models_;
    ModelState state_ = ModelState::UNLOADED;
    WarmMode warm_mode_ = WarmMode::OFFLOAD_ALLOWED;
    std::string current_model_name_;
    std::string current_model_path_;
    // The user's saved choice. Deliberately separate from the loaded model so
    // unloading to free memory does not also erase the preference.
    std::string selected_model_name_;

    mutable std::mutex mutex_;
    std::chrono::seconds inactivity_timeout_;
    std::chrono::steady_clock::time_point last_activity_time_;
    bool inference_in_progress_ = false;
};

}
