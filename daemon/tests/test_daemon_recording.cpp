#include "daemon.h"
#include "whisper_engine.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <unistd.h>

using namespace std::chrono_literals;

namespace {
std::mutex engine_mutex;
std::condition_variable engine_changed;
bool block_load = false;
bool load_entered = false;
bool block_inference = false;
bool inference_entered = false;
bool fail_inference = false;
bool throw_inference = false;
std::atomic<int> inference_calls{0};
std::atomic<size_t> inferred_samples{0};
std::string executable;

bool has(const std::string& value, const std::string& field) {
    return value.find(field) != std::string::npos;
}
void expectOk(const std::string& value) {
    if (!has(value, "\"ok\":true")) std::cerr << value;
    assert(has(value, "\"ok\":true"));
}
}

namespace saxon {
// Substitute only inference. AudioCapture runs its actual subprocess lifecycle
// against this executable's deterministic PCM mode, without opening a microphone.
WhisperEngine::WhisperEngine() = default;
WhisperEngine::~WhisperEngine() = default;
bool WhisperEngine::loadModel(const std::string& path, int threads) {
    std::unique_lock<std::mutex> lock(engine_mutex);
    load_entered = true;
    engine_changed.notify_all();
    engine_changed.wait(lock, [] { return !block_load; });
    model_path_ = path;
    threads_ = threads;
    loaded_ = true;
    return true;
}
bool WhisperEngine::unloadModel() { loaded_ = false; return true; }
bool WhisperEngine::isLoaded() const { return loaded_; }
TranscriptionResult WhisperEngine::transcribe(const int16_t* samples, size_t count,
                                            int, const std::string& language, float, int) {
    assert(loaded_ && samples && count > 0);
    ++inference_calls;
    inferred_samples = count;
    std::unique_lock<std::mutex> lock(engine_mutex);
    inference_entered = true;
    engine_changed.notify_all();
    engine_changed.wait(lock, [] { return !block_inference; });
    if (throw_inference) throw std::runtime_error("test engine exception");
    return {"Test transcription", 1, language, !fail_inference, "test inference failure"};
}
}

struct Fixture {
    std::string directory;
    std::string config_path;
    saxon::Daemon daemon;
    Fixture() {
        char pattern[] = "/tmp/saxon-recording-test-XXXXXX";
        char* created = mkdtemp(pattern);
        assert(created);
        directory = created;
        config_path = directory + "/config.json";
        std::ofstream config(config_path);
        config << "{\"ffmpeg_path\":\"" << executable
               << "\",\"database_path\":\"" << directory
               << "/history.db\",\"model_dir\":\"" << directory << "\"}";
        config.close();
        // The daemon refuses to load a model whose file is absent, which is the
        // situation a real installation is in once a model is downloaded.
        std::ofstream model(directory + "/ggml-tiny.bin");
        model << "test model";
        model.close();
        assert(daemon.initialize(config_path));
    }
    ~Fixture() { daemon.stop(); std::filesystem::remove_all(directory); }
    std::string call(const std::string& command) {
        return daemon.handleCommand("{\"command\":\"" + command + "\"}");
    }
    std::string load() {
        return daemon.handleCommand("{\"command\":\"load_model\",\"params\":{\"name\":\"tiny\"}}");
    }
    std::string select(const std::string& name) {
        return daemon.handleCommand(
            "{\"command\":\"select_model\",\"params\":{\"name\":\"" + name + "\"}}");
    }
    std::string warm(bool enabled) {
        return daemon.handleCommand(
            std::string("{\"command\":\"set_warm_mode\",\"params\":{\"enabled\":") +
            (enabled ? "true" : "false") + "}}");
    }
    // Warm mode is read from the config at startup, so a restart test has to
    // put it there rather than flip the running switch.
    void enableWarmModeOnDisk() {
        std::ifstream in(config_path);
        std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        json.insert(json.find_last_of('}'), ",\"model_management\":{\"warm_mode\":true}");
        std::ofstream out(config_path, std::ios::trunc);
        out << json;
    }
};

void test_capture_without_model_and_retry() {
    Fixture f;
    int calls_before = inference_calls;
    assert(has(f.call("status"), "\"model_state\":\"unloaded\""));
    expectOk(f.call("start_recording"));
    assert(has(f.call("status"), "\"recording\":true"));
    assert(has(f.call("transcribe_recording"), "recording_in_progress"));
    expectOk(f.call("stop_capture"));
    assert(inference_calls == calls_before);
    assert(has(f.call("status"), "\"pending_recording\":true"));
    assert(has(f.call("transcribe_recording"), "model_not_loaded"));
    assert(has(f.call("start_recording"), "recording_pending"));
    expectOk(f.load());
    expectOk(f.call("transcribe_recording"));
    assert(inference_calls == calls_before + 1 && inferred_samples > 0);
    assert(has(f.call("status"), "\"pending_recording\":false"));
    assert(has(f.call("list_history"), "Test transcription"));
    assert(has(f.call("transcribe_recording"), "no_pending_recording"));
}

void test_capture_during_model_loading() {
    Fixture f;
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        block_load = true;
        load_entered = false;
    }
    auto loading = std::async(std::launch::async, [&] { return f.load(); });
    {
        std::unique_lock<std::mutex> lock(engine_mutex);
        assert(engine_changed.wait_for(lock, 2s, [] { return load_entered; }));
    }
    auto capture = std::async(std::launch::async, [&] {
        auto status = f.call("status");
        assert(has(status, "\"model_state\":\"loading\""));
        expectOk(f.call("start_recording"));
        expectOk(f.call("stop_capture"));
        assert(has(f.call("transcribe_recording"), "model_busy"));
        return f.call("status");
    });
    bool capture_completed = capture.wait_for(2s) == std::future_status::ready;
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        block_load = false;
    }
    engine_changed.notify_all();
    expectOk(loading.get());
    assert(capture_completed);
    assert(has(capture.get(), "\"pending_recording\":true"));
    expectOk(f.call("transcribe_recording"));
}

void test_failed_transcription_keeps_audio() {
    Fixture f;
    expectOk(f.load());
    expectOk(f.call("start_recording"));
    expectOk(f.call("stop_capture"));
    auto original_status = f.call("status");
    fail_inference = true;
    assert(has(f.call("transcribe_recording"), "transcription_failed"));
    fail_inference = false;
    assert(f.call("status") == original_status);
    throw_inference = true;
    assert(has(f.call("transcribe_recording"), "test engine exception"));
    throw_inference = false;
    assert(f.call("status") == original_status);
    expectOk(f.call("transcribe_recording"));
    assert(has(f.call("status"), "\"pending_recording\":false"));
}

void test_model_unload_does_not_stop_capture() {
    Fixture f;
    expectOk(f.load());
    expectOk(f.call("start_recording"));
    expectOk(f.call("unload_model"));
    assert(has(f.call("status"), "\"recording\":true"));
    // Unloading frees memory but leaves the selection alone, so the legacy stop
    // reloads the model rather than refusing to transcribe.
    expectOk(f.call("stop_recording"));
    auto status = f.call("status");
    assert(has(status, "\"recording\":false"));
    assert(has(status, "\"pending_recording\":false"));
    expectOk(f.call("discard_recording"));
    expectOk(f.load());
    expectOk(f.call("start_recording"));
    expectOk(f.call("stop_recording"));
    assert(has(f.call("status"), "\"pending_recording\":false"));
}

void test_selection_is_independent_of_loading() {
    Fixture f;
    // A fresh install has no selection at all.
    assert(has(f.call("status"), "\"selected_model\":\"\""));

    expectOk(f.select("tiny"));
    // Selected, persisted, and deliberately not resident.
    std::string status = f.call("status");
    assert(has(status, "\"selected_model\":\"tiny\""));
    assert(has(status, "\"model\":\"\""));
    assert(has(status, "\"model_state\":\"unloaded\""));

    // The choice outlives the daemon.
    saxon::Daemon restarted;
    assert(restarted.initialize(f.config_path));
    status = restarted.handleCommand("{\"command\":\"status\"}");
    assert(has(status, "\"selected_model\":\"tiny\""));
    assert(has(status, "\"model\":\"\""));
    restarted.stop();

    // Loading is a separate act that does not change the selection.
    expectOk(f.load());
    status = f.call("status");
    assert(has(status, "\"selected_model\":\"tiny\""));
    assert(has(status, "\"model\":\"tiny\""));

    // Unloading frees memory and keeps the choice.
    expectOk(f.call("unload_model"));
    status = f.call("status");
    assert(has(status, "\"selected_model\":\"tiny\""));
    assert(has(status, "\"model\":\"\""));
    assert(has(status, "\"model_state\":\"unloaded\""));

    // A name outside the catalog is refused and changes nothing.
    assert(has(f.select("nope"), "model_not_found"));
    assert(has(f.call("status"), "\"selected_model\":\"tiny\""));

    // Clearing the selection is how you go back to no model at all.
    expectOk(f.select(""));
    status = f.call("status");
    assert(has(status, "\"selected_model\":\"\""));
    assert(has(status, "\"model\":\"\""));
}

void test_transcription_loads_the_selected_model() {
    Fixture f;
    expectOk(f.select("tiny"));
    expectOk(f.call("start_recording"));
    expectOk(f.call("stop_capture"));
    int calls_before = inference_calls;
    // The model was never loaded, and transcription loads it on the way through.
    expectOk(f.call("transcribe_recording"));
    assert(inference_calls == calls_before + 1);
    assert(has(f.call("status"), "\"model\":\"tiny\""));

    // With nothing selected there is nothing to load, so it still fails.
    expectOk(f.select(""));
    expectOk(f.call("start_recording"));
    expectOk(f.call("stop_capture"));
    calls_before = inference_calls;
    assert(has(f.call("transcribe_recording"), "model_not_loaded"));
    assert(inference_calls == calls_before);
    // The audio is still there to retry with.
    assert(has(f.call("status"), "\"pending_recording\":true"));
    expectOk(f.call("discard_recording"));
}

void test_warm_mode_loads_the_selection() {
    Fixture f;
    expectOk(f.select("tiny"));
    expectOk(f.warm(true));

    // Warm mode promises to hold a model, so turning it on loads the selection.
    std::string status = f.call("status");
    assert(has(status, "\"model\":\"tiny\""));
    assert(has(status, "\"selected_model\":\"tiny\""));
    assert(has(status, "\"model_state\":\"idle\""));

    // And it comes back on its own after a restart, with no client involved.
    f.enableWarmModeOnDisk();
    saxon::Daemon restarted;
    assert(restarted.initialize(f.config_path));
    status = restarted.handleCommand("{\"command\":\"status\"}");
    assert(has(status, "\"model\":\"tiny\""));
    assert(has(status, "\"model_state\":\"idle\""));
    restarted.stop();
}

void test_warm_mode_does_not_load_without_a_selection() {
    Fixture f;
    f.enableWarmModeOnDisk();
    saxon::Daemon restarted;
    assert(restarted.initialize(f.config_path));
    // Nothing has ever been chosen, so there is nothing to load.
    std::string status = restarted.handleCommand("{\"command\":\"status\"}");
    assert(has(status, "\"selected_model\":\"\""));
    assert(has(status, "\"model\":\"\""));
    assert(has(status, "\"model_state\":\"unloaded\""));
    restarted.stop();
}

void test_inference_protects_pending_audio() {
    Fixture f;
    expectOk(f.load());
    expectOk(f.call("start_recording"));
    expectOk(f.call("stop_capture"));
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        block_inference = true;
        inference_entered = false;
    }
    auto inference = std::async(std::launch::async, [&] { return f.call("transcribe_recording"); });
    {
        std::unique_lock<std::mutex> lock(engine_mutex);
        assert(engine_changed.wait_for(lock, 2s, [] { return inference_entered; }));
    }
    assert(has(f.call("status"), "\"state\":\"transcribing\""));
    assert(has(f.call("discard_recording"), "transcription_in_progress"));
    assert(has(f.call("unload_model"), "model_busy"));
    assert(has(f.call("start_recording"), "recording_pending"));
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        block_inference = false;
    }
    engine_changed.notify_all();
    expectOk(inference.get());
}

int main(int argc, char* argv[]) {
    if (argc > 1) {
        // Fake FFmpeg: stream known PCM until AudioCapture terminates/reaps us.
        const int16_t samples[160] = {100, -100};
        while (write(STDOUT_FILENO, samples, sizeof samples) == sizeof samples) usleep(10000);
        return 0;
    }
    executable = std::filesystem::canonical(argv[0]).string();
    test_capture_without_model_and_retry();
    test_capture_during_model_loading();
    test_failed_transcription_keeps_audio();
    test_model_unload_does_not_stop_capture();
    test_inference_protects_pending_audio();
    test_selection_is_independent_of_loading();
    test_transcription_loads_the_selected_model();
    test_warm_mode_loads_the_selection();
    test_warm_mode_does_not_load_without_a_selection();
    std::cout << "Recording/model independence tests passed\n";
}
