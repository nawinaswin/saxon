#include "models/model_manager.h"
#include <cassert>
#include <chrono>
#include <iostream>

namespace saxon {

// These definitions satisfy ModelManager's engine dependencies before the static
// library's whisper_engine object is pulled in. Unit tests need no model or GPU.
static int model_load_count = 0;

WhisperEngine::WhisperEngine() = default;
WhisperEngine::~WhisperEngine() = default;

bool WhisperEngine::loadModel(const std::string& path, int threads) {
    ++model_load_count;
    model_path_ = path;
    threads_ = threads;
    loaded_ = path == "/models/small.bin" || path == "/models/large.bin";
    return loaded_;
}

bool WhisperEngine::unloadModel() {
    loaded_ = false;
    return true;
}

bool WhisperEngine::isLoaded() const {
    return loaded_;
}

// Streaming is not exercised here. The stub reports no stream so the daemon takes
// its ordinary one-shot path.
bool WhisperEngine::startStreaming(int, const std::string&, float, int) { return false; }
bool WhisperEngine::isStreaming() const { return false; }
void WhisperEngine::stopStreaming() {}
std::vector<StreamSegment> WhisperEngine::pumpStreaming(const int16_t*, size_t, bool) { return {}; }
size_t WhisperEngine::tailPaddingSamples(int) { return 0; }

struct Fixture {
    WhisperEngine engine;
    WhisperConfig config;
    std::vector<ModelConfig> models = {
        {"Small", "/models/small.bin", "Fast"},
        {"Large", "/models/large.bin", "Accurate"},
        {"Missing", "/models/missing.bin", "Unavailable"}
    };
    ModelManager manager;

    explicit Fixture(WarmMode mode = WarmMode::OFFLOAD_ALLOWED,
                     std::chrono::seconds timeout = std::chrono::seconds(300))
        : manager(engine, config, models, mode, timeout) {}
};

void test_initial_state_and_lookup() {
    Fixture f;
    assert(f.manager.getState() == ModelState::UNLOADED);
    assert(!f.manager.isModelLoaded());
    assert(f.manager.getCurrentModelName().empty());
    assert(f.manager.getCurrentModelPath().empty());
    assert(f.manager.getWarmMode() == WarmMode::OFFLOAD_ALLOWED);
    assert(f.manager.findModel("Small")->name == "Small");
    assert(!f.manager.findModel("Unknown").has_value());
    assert(f.manager.getAvailableModels().size() == 3);

    f.manager.onInferenceStart();
    assert(f.manager.getState() == ModelState::UNLOADED);
    assert(f.manager.canChangeModel());
}

void test_load_switch_and_unload() {
    Fixture f;
    assert(f.manager.loadModel("Small"));
    assert(f.manager.getState() == ModelState::LOADED);
    assert(f.manager.isModelLoaded());
    assert(f.engine.isLoaded());
    assert(f.manager.getCurrentModelPath() == "/models/small.bin");

    assert(!f.manager.loadModel("Unknown"));
    assert(f.manager.getCurrentModelName() == "Small");
    assert(f.engine.isLoaded());

    assert(f.manager.loadModel("Large"));
    assert(f.manager.getCurrentModelName() == "Large");
    assert(f.manager.unloadModel());
    assert(!f.manager.isModelLoaded());
    assert(!f.engine.isLoaded());
    assert(f.manager.getCurrentModelName().empty());
    assert(f.manager.getCurrentModelPath().empty());
    assert(f.manager.unloadModel());
}

void test_failed_switch_clears_model_identity() {
    Fixture f;
    assert(f.manager.loadModel("Small"));
    assert(!f.manager.loadModel("Missing"));
    assert(f.manager.getState() == ModelState::UNLOADED);
    assert(!f.engine.isLoaded());
    assert(f.manager.getCurrentModelName().empty());
    assert(f.manager.getCurrentModelPath().empty());
}

void test_inference_guards_and_warm_transitions() {
    Fixture f;
    assert(f.manager.loadModel("Small"));
    f.manager.onInferenceStart();
    assert(f.manager.getState() == ModelState::INFERENCE);
    assert(!f.manager.canChangeModel());
    assert(!f.manager.loadModel("Large"));
    assert(!f.manager.unloadModel());

    f.manager.setWarmMode(WarmMode::WARM);
    assert(f.manager.getState() == ModelState::INFERENCE);
    f.manager.onInferenceEnd();
    assert(f.manager.getState() == ModelState::IDLE);
    assert(f.manager.canChangeModel());
    assert(f.engine.isLoaded());

    int loads_before = model_load_count;
    assert(f.manager.loadModel("Small"));
    assert(model_load_count == loads_before);

    f.manager.onInferenceStart();
    assert(f.manager.getState() == ModelState::INFERENCE);
    f.manager.setWarmMode(WarmMode::OFFLOAD_ALLOWED);
    assert(f.manager.getState() == ModelState::INFERENCE);
    assert(f.engine.isLoaded());
    f.manager.onInferenceEnd();
    assert(f.manager.getState() == ModelState::LOADED);
    assert(f.engine.isLoaded());
    assert(f.manager.loadModel("Large"));
}

void test_offload_waits_for_timeout() {
    Fixture f;
    assert(f.manager.loadModel("Small"));
    f.manager.onInferenceStart();
    f.manager.onInferenceEnd();
    f.manager.checkInactivityTimeout();
    assert(f.manager.getState() == ModelState::LOADED);
    assert(f.engine.isLoaded());

    f.manager.setWarmMode(WarmMode::WARM);
    assert(f.manager.getState() == ModelState::IDLE);
    f.manager.setWarmMode(WarmMode::OFFLOAD_ALLOWED);
    assert(f.manager.getState() == ModelState::LOADED);
    assert(f.engine.isLoaded());
}

void test_timeout_releases_engine_and_preserves_active_inference() {
    Fixture f(WarmMode::OFFLOAD_ALLOWED, std::chrono::seconds(0));
    assert(f.manager.loadModel("Small"));
    f.manager.onInferenceStart();
    f.manager.checkInactivityTimeout();
    assert(f.manager.getState() == ModelState::INFERENCE);
    assert(f.engine.isLoaded());

    f.manager.onInferenceEnd();
    f.manager.checkInactivityTimeout();
    assert(f.manager.getState() == ModelState::UNLOADED);
    assert(!f.engine.isLoaded());
    assert(f.manager.getCurrentModelName().empty());
    assert(f.manager.getCurrentModelPath().empty());
}

void test_warm_mode_prevents_timeout() {
    Fixture f(WarmMode::WARM, std::chrono::seconds(0));
    assert(f.manager.loadModel("Small"));
    f.manager.checkInactivityTimeout();
    assert(f.engine.isLoaded());
    f.manager.onInferenceStart();
    f.manager.onInferenceEnd();
    assert(f.manager.getState() == ModelState::IDLE);
    f.manager.checkInactivityTimeout();
    assert(f.engine.isLoaded());

    f.manager.setWarmMode(WarmMode::OFFLOAD_ALLOWED);
    assert(f.engine.isLoaded());
    f.manager.checkInactivityTimeout();
    assert(!f.engine.isLoaded());
}

}

int main() {
    saxon::test_initial_state_and_lookup();
    saxon::test_load_switch_and_unload();
    saxon::test_failed_switch_clears_model_identity();
    saxon::test_inference_guards_and_warm_transitions();
    saxon::test_offload_waits_for_timeout();
    saxon::test_timeout_releases_engine_and_preserves_active_inference();
    saxon::test_warm_mode_prevents_timeout();
    std::cout << "All ModelManager tests passed (no model files or GPU required).\n";
}
