#include "models/model_manager.h"
#include "backends/whisper/whisper_engine.h"
#include <algorithm>
#include <cassert>

namespace saxon {

ModelManager::ModelManager(WhisperEngine& engine,
                           const WhisperConfig& whisper_config,
                           const std::vector<ModelConfig>& models,
                           WarmMode warm_mode,
                           std::chrono::seconds inactivity_timeout)
    : engine_(engine)
    , whisper_config_(whisper_config)
    , models_(models)
    , warm_mode_(warm_mode)
    , inactivity_timeout_(inactivity_timeout)
    , last_activity_time_(std::chrono::steady_clock::now()) {
}

ModelManager::~ModelManager() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == ModelState::LOADED || state_ == ModelState::IDLE) {
        engine_.unloadModel();
    }
}

bool ModelManager::loadModel(const std::string& name) {
    std::unique_lock<std::mutex> lock(mutex_);

    if (inference_in_progress_ || state_ == ModelState::LOADING || state_ == ModelState::UNLOADING) {
        return false;
    }

    auto it = std::find_if(models_.begin(), models_.end(),
                           [&name](const ModelConfig& m) { return m.name == name; });
    if (it == models_.end()) {
        return false;
    }

    // Asking to load a model is also choosing it, and the choice survives a
    // load that fails: the user picked this one, the file just could not load.
    selected_model_name_ = name;

    if ((state_ == ModelState::LOADED || state_ == ModelState::IDLE) &&
        current_model_name_ == name) {
        last_activity_time_ = std::chrono::steady_clock::now();
        return true;
    }

    bool previously_loaded = state_ == ModelState::LOADED || state_ == ModelState::IDLE;
    transitionTo(ModelState::LOADING);
    current_model_name_.clear();
    current_model_path_.clear();

    std::string model_path = resolveModelPath(whisper_config_, *it);

    // Loading may take seconds. Status and microphone commands must remain
    // responsive while the engine performs this independent operation.
    lock.unlock();
    bool success = false;
    try {
        if (previously_loaded) engine_.unloadModel();
        success = engine_.loadModel(model_path, whisper_config_.threads);
    } catch (...) {
        lock.lock();
        transitionTo(ModelState::UNLOADED);
        throw;
    }
    lock.lock();

    if (success) {
        current_model_name_ = name;
        current_model_path_ = model_path;
        transitionTo(warm_mode_ == WarmMode::WARM ? ModelState::IDLE : ModelState::LOADED);
        last_activity_time_ = std::chrono::steady_clock::now();
    } else {
        current_model_name_.clear();
        current_model_path_.clear();
        transitionTo(ModelState::UNLOADED);
    }

    return success;
}

bool ModelManager::selectModel(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (inference_in_progress_ || state_ == ModelState::LOADING || state_ == ModelState::UNLOADING) {
        return false;
    }
    if (!name.empty()) {
        bool known = std::any_of(models_.begin(), models_.end(),
                                 [&name](const ModelConfig& m) { return m.name == name; });
        if (!known) return false;
    }
    selected_model_name_ = name;
    return true;
}

bool ModelManager::unloadModel() {
    std::unique_lock<std::mutex> lock(mutex_);

    if (inference_in_progress_ || state_ == ModelState::LOADING || state_ == ModelState::UNLOADING) {
        return false;
    }

    if (state_ == ModelState::UNLOADED) {
        return true;
    }

    transitionTo(ModelState::UNLOADING);
    current_model_name_.clear();
    current_model_path_.clear();
    lock.unlock();
    try {
        engine_.unloadModel();
    } catch (...) {
        lock.lock();
        transitionTo(ModelState::UNLOADED);
        throw;
    }
    lock.lock();
    transitionTo(ModelState::UNLOADED);
    return true;
}

bool ModelManager::setWarmMode(WarmMode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (warm_mode_ != mode && mode == WarmMode::OFFLOAD_ALLOWED) {
        last_activity_time_ = std::chrono::steady_clock::now();
    }
    warm_mode_ = mode;

    if (mode == WarmMode::OFFLOAD_ALLOWED && state_ == ModelState::IDLE) {
        transitionTo(ModelState::LOADED);
    } else if (mode == WarmMode::WARM && state_ == ModelState::LOADED) {
        transitionTo(ModelState::IDLE);
    }

    return true;
}

void ModelManager::setInactivityTimeout(std::chrono::seconds timeout) {
    std::lock_guard<std::mutex> lock(mutex_);
    inactivity_timeout_ = timeout;
    last_activity_time_ = std::chrono::steady_clock::now();
}

bool ModelManager::isModelLoaded() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_ == ModelState::LOADED || state_ == ModelState::INFERENCE || state_ == ModelState::IDLE;
}

ModelState ModelManager::getState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

WarmMode ModelManager::getWarmMode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return warm_mode_;
}

std::string ModelManager::getCurrentModelName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_model_name_;
}

std::string ModelManager::getSelectedModelName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selected_model_name_;
}

bool ModelManager::isSelected(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selected_model_name_ == name;
}

std::string ModelManager::getCurrentModelPath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_model_path_;
}

std::vector<ModelConfig> ModelManager::getAvailableModels() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return models_;
}

std::optional<ModelConfig> ModelManager::findModel(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(models_.begin(), models_.end(),
                           [&name](const ModelConfig& m) { return m.name == name; });
    if (it != models_.end()) {
        return *it;
    }
    return std::nullopt;
}

void ModelManager::onInferenceStart() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == ModelState::LOADED || state_ == ModelState::IDLE) {
        inference_in_progress_ = true;
        transitionTo(ModelState::INFERENCE);
    }
}

void ModelManager::onInferenceEnd() {
    std::lock_guard<std::mutex> lock(mutex_);
    inference_in_progress_ = false;
    last_activity_time_ = std::chrono::steady_clock::now();

    if (state_ == ModelState::INFERENCE) {
        if (warm_mode_ == WarmMode::WARM) {
            transitionTo(ModelState::IDLE);
        } else {
            transitionTo(ModelState::LOADED);
        }
    }
}

void ModelManager::checkInactivityTimeout() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (warm_mode_ == WarmMode::WARM || inference_in_progress_) {
        return;
    }

    if (state_ != ModelState::IDLE && state_ != ModelState::LOADED) {
        return;
    }

    auto now = std::chrono::steady_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_activity_time_);

    if (elapsed >= inactivity_timeout_) {
        engine_.unloadModel();
        current_model_name_.clear();
        current_model_path_.clear();
        transitionTo(ModelState::UNLOADED);
    }
}

bool ModelManager::canChangeModel() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !inference_in_progress_ && state_ != ModelState::LOADING && state_ != ModelState::UNLOADING;
}

void ModelManager::transitionTo(ModelState new_state) {
    state_ = new_state;
}

}
