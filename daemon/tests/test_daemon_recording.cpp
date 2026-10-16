#include "daemon.h"
#include "whisper_engine.h"
#include "text_injector.h"
#include "stream_transcriber.h"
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
#include <sstream>
#include <thread>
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
// Streaming knobs, so a test can decide whether a stream starts and what text it
// hands over.
bool allow_streaming = false;
std::atomic<bool> streaming{false};
bool fail_typing = false;
bool fail_stream_decode = false;
bool block_stream_decode = false;
bool stream_entered = false;
std::string typed_text;
std::string live_hypothesis = " hello";
std::string final_hypothesis = " hello world.";
std::atomic<int> final_passes{0};
std::vector<size_t> stream_sample_counts;
int stream_passes = 0;
std::string stream_language;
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
bool TextInjector::isAvailable(std::string*) { return true; }
TextInjector::PermissionStatus TextInjector::permissionStatus() { return {}; }
void TextInjector::requestPermission() {}
bool TextInjector::typeText(const std::string& text, std::string* error) {
    std::lock_guard<std::mutex> lock(engine_mutex);
    if (fail_typing) { if (error) *error = "test injection denied"; return false; }
    typed_text += text;
    engine_changed.notify_all();
    return true;
}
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
bool WhisperEngine::unloadModel() { assert(!streaming); loaded_ = false; return true; }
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

// Simulate cumulative live/final hypotheses while running the actual capture,
// stream worker, stop commands, history and model lifecycle.
bool WhisperEngine::startStreaming(int sample_rate, const std::string& language,
                                   float temperature, int max_tokens) {
    std::unique_lock<std::mutex> lock(engine_mutex);
    if (!allow_streaming) return false;
    stream_language = language;
    streaming = true;
    return true;
}
bool WhisperEngine::isStreaming() const { return streaming; }
void WhisperEngine::stopStreaming() {
    std::unique_lock<std::mutex> lock(engine_mutex);
    streaming = false;
    stream_passes = 0;
}
std::vector<StreamSegment> WhisperEngine::pumpStreaming(const int16_t*, size_t count,
                                                        bool final_pass) {
    std::unique_lock<std::mutex> lock(engine_mutex);
    assert(streaming && loaded_ && count > 0);
    ++stream_passes;
    stream_sample_counts.push_back(count);
    inferred_samples = count;
    stream_entered = true;
    engine_changed.notify_all();
    engine_changed.wait(lock, [] { return !block_stream_decode; });
    if (fail_stream_decode) throw std::runtime_error("test streaming decode failed");
    if (final_pass) ++final_passes;
    return {{final_pass ? final_hypothesis : live_hypothesis, 0, static_cast<int64_t>(count / 16), 0}};
}
size_t WhisperEngine::tailPaddingSamples(int sample_rate) {
    return static_cast<size_t>(sample_rate > 0 ? sample_rate : 16000) / 4;
}
}

struct Fixture {
    std::string directory;
    std::string config_path;
    saxon::Daemon daemon;
    Fixture(bool type_mode = false) {
        allow_streaming = type_mode;
        fail_typing = fail_stream_decode = block_stream_decode = stream_entered = false;
        typed_text.clear();
        final_passes = 0;
        char pattern[] = "/tmp/saxon-recording-test-XXXXXX";
        char* created = mkdtemp(pattern);
        assert(created);
        directory = created;
        const auto capture_executable = type_mode ? directory + "/delayed-pcm" : executable;
        if (type_mode) std::filesystem::create_symlink(executable, capture_executable);
        config_path = directory + "/config.json";
        std::ofstream config(config_path);
        // The fake FFmpeg stands in for a microphone, so capture is pinned to the
        // fallback backend rather than whatever this machine's audio unit opens.
        config << "{\"audio\":{\"backend\":\"ffmpeg\",\"ffmpeg_path\":\""
               << capture_executable
               << "\"},\"database_path\":\"" << directory
               << "/history.db\",\"model_dir\":\"" << directory << "\",\"transcription\":{\"output_mode\":\""
               << (type_mode ? "stream" : "clipboard") << "\",\"stream_chunk_ms\":200}}";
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

std::string waitForAudio(Fixture& fixture) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (true) {
        auto status = fixture.call("status");
        if (has(status, "\"health\":\"streaming\"")) return status;
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(10ms);
    }
}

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

void test_capture_diagnostics_survive_stop_and_discard() {
    Fixture f;
    auto status = f.call("status");
    assert(has(status, "\"capture_diagnostics\":{"));
    assert(has(status, "\"health\":\"idle\""));
    assert(has(status, "\"first_audio_ms\":null"));
    auto started = f.call("start_recording");
    expectOk(started);
    assert(has(started, "\"capture_diagnostics\":{"));
    started = waitForAudio(f);
    assert(has(started, "\"health\":\"streaming\""));
    assert(has(started, "\"backend\":\"ffmpeg\""));
    assert(!has(started, "\"first_audio_ms\":null"));
    const auto session = saxon::getJsonInt(started, "session_id", 0);
    assert(session == 1);
    const auto first_audio = saxon::getJsonValue(started, "first_audio_ms");
    auto stopped = f.call("stop_capture");
    expectOk(stopped);
    assert(has(stopped, "\"health\":\"stopped\""));
    assert(has(stopped, "\"backend_running\":false"));
    assert(has(stopped, "\"finished\":true"));
    assert(saxon::getJsonInt(stopped, "received_samples", 0) > 0);
    const auto elapsed = saxon::getJsonValue(stopped, "elapsed_ms");
    expectOk(f.call("discard_recording"));
    status = f.call("status");
    assert(saxon::getJsonValue(status, "first_audio_ms") == first_audio);
    assert(saxon::getJsonValue(status, "elapsed_ms") == elapsed);
    assert(saxon::getJsonInt(status, "session_id", 0) == session);
    expectOk(f.call("start_recording"));
    assert(saxon::getJsonInt(f.call("status"), "session_id", 0) == session + 1);
    expectOk(f.call("stop_capture"));
}

void test_capture_logs_only_transitions() {
    Fixture f;
    std::ostringstream logs;
    auto* previous = std::clog.rdbuf(logs.rdbuf());
    f.daemon.logCaptureDiagnostics();
    assert(logs.str().empty()); // No capture has ever been requested.
    expectOk(f.call("start_recording"));
    waitForAudio(f);
    f.daemon.logCaptureDiagnostics();
    const auto started_log = logs.str();
    assert(has(started_log, "[audio_capture]"));
    assert(has(started_log, "\"first_audio_ms\":"));
    f.daemon.logCaptureDiagnostics();
    f.daemon.logCaptureDiagnostics();
    assert(logs.str() == started_log);
    expectOk(f.call("stop_capture"));
    const auto stopped_log = logs.str();
    assert(stopped_log.size() > started_log.size());
    assert(has(stopped_log, "\"health\":\"stopped\""));
    assert(has(stopped_log, "\"finished\":true"));
    f.daemon.logCaptureDiagnostics();
    expectOk(f.call("discard_recording"));
    f.daemon.logCaptureDiagnostics();
    assert(logs.str() == stopped_log);
    std::clog.rdbuf(previous);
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

void test_stream_types_live_and_flushes_on_f5_release() {
    Fixture f(true);
    expectOk(f.select("tiny"));
    expectOk(f.call("start_recording"));
    {
        std::unique_lock<std::mutex> lock(engine_mutex);
        assert(engine_changed.wait_for(lock, 3s, [] { return typed_text == "hello"; }));
    }
    assert(has(f.call("status"), "\"recording\":true"));
    assert(has(f.select(""), "model_busy"));
    assert(has(f.call("unload_model"), "model_busy"));
    const auto stopped = f.call("stop_recording"); // F5-up's exact command.
    expectOk(stopped);
    assert(has(stopped, "\"delivery\":\"typed\""));
    assert(typed_text == "hello world.");
    assert(final_passes == 1 && !streaming);
    assert(has(f.call("status"), "\"pending_recording\":false"));
    assert(has(f.call("status"), "\"streaming\":false"));
}

void test_short_f5_press_decodes_before_teardown() {
    Fixture f(true);
    expectOk(f.load());
    expectOk(f.call("start_recording"));
    waitForAudio(f);
    expectOk(f.call("stop_recording"));
    assert(final_passes == 1 && typed_text == "hello world.");
}

void test_stream_failure_preserves_audio_and_reports_error() {
    for (const bool decoder_failure : {false, true}) {
        Fixture f(true);
        fail_typing = !decoder_failure;
        fail_stream_decode = decoder_failure;
        expectOk(f.load());
        expectOk(f.call("start_recording"));
        waitForAudio(f);
        const auto result = f.call("stop_recording");
        assert(has(result, "\"ok\":false"));
        assert(has(result, "streaming_failed"));
        assert(!has(result, "\"delivery\":\"typed\""));
        assert(has(result, "\"pending_recording\":true"));
        assert(typed_text.empty() && !streaming);
        expectOk(f.call("discard_recording"));
        fail_typing = fail_stream_decode = false;
        expectOk(f.call("start_recording"));
        waitForAudio(f);
        expectOk(f.call("stop_recording"));
        assert(typed_text == "hello world.");
    }
}

void test_status_and_capture_stop_do_not_wait_for_decoder() {
    Fixture f(true);
    expectOk(f.load());
    block_stream_decode = true;
    expectOk(f.call("start_recording"));
    {
        std::unique_lock<std::mutex> lock(engine_mutex);
        assert(engine_changed.wait_for(lock, 3s, [] { return stream_entered; }));
    }
    auto status = std::async(std::launch::async, [&] { return f.call("status"); });
    assert(status.wait_for(300ms) == std::future_status::ready);
    expectOk(status.get());
    auto stop = std::async(std::launch::async, [&] { return f.call("stop_recording"); });
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!has(f.call("status"), "\"backend_running\":false")) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(10ms);
    }
    assert(stop.wait_for(10ms) != std::future_status::ready);
    assert(has(f.call("unload_model"), "model_busy"));
    assert(has(f.call("transcribe_recording"), "model_busy"));
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        block_stream_decode = false;
    }
    engine_changed.notify_all();
    expectOk(stop.get());
    assert(typed_text == "hello world.");
}

void test_shutdown_joins_stream_before_unloading() {
    Fixture f(true);
    expectOk(f.load());
    block_stream_decode = true;
    expectOk(f.call("start_recording"));
    {
        std::unique_lock<std::mutex> lock(engine_mutex);
        assert(engine_changed.wait_for(lock, 3s, [] { return stream_entered; }));
    }
    auto shutdown = std::async(std::launch::async, [&] { f.daemon.stop(); });
    assert(shutdown.wait_for(100ms) != std::future_status::ready);
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        block_stream_decode = false;
    }
    engine_changed.notify_all();
    shutdown.get(); // Fake unload asserts that the streaming decoder is gone.
    assert(!streaming);
}

void test_slow_decoder_drains_backlog_with_overlap() {
    allow_streaming = true;
    fail_typing = fail_stream_decode = block_stream_decode = false;
    stream_sample_counts.clear();
    typed_text.clear();
    final_passes = 0;
    saxon::WhisperEngine engine;
    assert(engine.loadModel("test"));
    saxon::AudioCapture capture(saxon::AudioCaptureConfig{});
    saxon::StreamTranscriber driver(engine, capture);
    saxon::WhisperConfig whisper;
    saxon::OutputModeConfig output;
    output.output_mode = "stream";
    std::string error;
    assert(driver.start(whisper, output, 16000, &error));
    driver.stopPumping();
    // Release after a decoder stall: all 23 seconds must be visited with at
    // least five seconds of overlap, not just the most recent ten seconds.
    const auto result = driver.pump(std::vector<int16_t>(23 * 16000, 100), true);
    assert(result.error.empty() && typed_text == "hello world.");
    assert(stream_sample_counts == std::vector<size_t>({5 * 16000, 10 * 16000,
        15 * 16000, 20 * 16000, 23 * 16000}));
    assert(final_passes == 1);
    driver.stop();
}

int main(int argc, char* argv[]) {
    if (argc > 1) {
        // Fake FFmpeg: stream known PCM until AudioCapture terminates/reaps us.
        if (std::string(argv[0]).find("delayed-pcm") != std::string::npos)
            usleep(500000); // Several worker polls before the first PCM arrives.
        const int16_t samples[160] = {100, -100};
        while (write(STDOUT_FILENO, samples, sizeof samples) == sizeof samples) usleep(10000);
        return 0;
    }
    executable = std::filesystem::canonical(argv[0]).string();
    test_stream_types_live_and_flushes_on_f5_release();
    test_short_f5_press_decodes_before_teardown();
    test_stream_failure_preserves_audio_and_reports_error();
    test_status_and_capture_stop_do_not_wait_for_decoder();
    test_shutdown_joins_stream_before_unloading();
    test_slow_decoder_drains_backlog_with_overlap();
    test_capture_without_model_and_retry();
    test_capture_diagnostics_survive_stop_and_discard();
    test_capture_logs_only_transitions();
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
