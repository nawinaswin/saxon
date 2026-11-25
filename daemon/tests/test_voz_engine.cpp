#include "ipc/json_fields.h"
#include "session/dictation_session.h"
#include "audio/audio_capture.h"
#include "backends/voz/voz_engine.h"
#include "output/text_injector.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace saxon {
// Streaming tests must never post real keyboard events or change TCC state.
bool TextInjector::isAvailable(std::string*) { return true; }
TextInjector::PermissionStatus TextInjector::permissionStatus() { return {true, "granted"}; }
bool TextInjector::typeText(const std::string&, std::string*) { return true; }
void TextInjector::requestPermission() { assert(false); }
}

// This executable also acts as a helper, allowing the real pipe and lifecycle
// code to be tested without loading a model, downloading, or injecting text.
int main(int argc, char** argv) {
    if (argc == 1) {
        std::string line;
        size_t live_bytes = 0;
        while (std::getline(std::cin, line)) {
            const auto op = saxon::getJsonValue(line, "op");
            const auto id = saxon::getJsonValue(line, "id");
            if (op == "load") {
                std::cout << "{\"id\":" << id << ",\"op\":\"load\",\"ok\":true}\n" << std::flush;
            } else if (op == "download") {
                if (std::filesystem::path(argv[0]).filename() == "crashing-helper") return 1;
                std::cout << "{\"op\":\"progress\",\"fraction\":0.5}\n";
                std::cout << "{\"id\":" << id << ",\"op\":\"download\",\"ok\":true}\n" << std::flush;
            } else if (op == "transcribe") {
                const auto bytes = std::stoul(saxon::getJsonValue(line, "bytes"));
                std::string pcm(bytes, '\0');
                std::cin.read(pcm.data(), pcm.size());
                assert(static_cast<size_t>(std::cin.gcount()) == bytes && bytes == 32000);
                // Swift's JSONSerialization does not promise key order. Words
                // may precede the full text; a substring search returns "Pipe".
                std::cout << R"({"words":[{"text":"Pipe","duration":99}],"id":)" << id
                          << R"(,"op":"transcribe","ok":true,"text":"Pipe \"test\" passed caf\u00e9 \uD83D\uDE00","duration":1.0})"
                          << '\n' << std::flush;
            } else if (op == "live_start") {
                live_bytes = 0;
                std::cout << "{\"id\":" << id << ",\"op\":\"live_start\",\"ok\":true}\n" << std::flush;
            } else if (op == "live_append") {
                const auto bytes = std::stoul(saxon::getJsonValue(line, "bytes"));
                std::string pcm(bytes, '\0');
                std::cin.read(pcm.data(), pcm.size());
                live_bytes += std::cin.gcount();
            } else if (op == "live_finish") {
                assert(live_bytes == 8000); // Final quarter-second of audio.
                // Multiple updates arrive before paced delivery can finish.
                // Repeated committed text must not queue duplicate letters.
                std::cout << "{\"op\":\"live_update\",\"committed_text\":\"Tail\"}\n";
                std::cout << "{\"op\":\"live_update\",\"committed_text\":\"Tail\"}\n";
                std::cout << "{\"op\":\"live_update\",\"committed_text\":\"Tail included\"}\n";
                std::cout << "{\"id\":" << id << ",\"op\":\"live_finish\",\"ok\":true}\n" << std::flush;
            }
        }
        return 0;
    }

    saxon::AudioCapture capture(saxon::AudioCaptureConfig{});
    saxon::VozEngine engine(capture);
    // Optional local smoke test with a cached model and mono signed 16-bit PCM.
    // This never starts the microphone or posts keyboard events.
    if (argc == 5 && std::string(argv[1]) == "--real-helper") {
        engine.setHelperPath(std::filesystem::absolute(argv[2]).string());
        assert(engine.availability().helper_present);
        assert(engine.availability().model_downloaded);
        std::ifstream input(argv[3], std::ios::binary | std::ios::ate);
        assert(input);
        const auto bytes = input.tellg();
        assert(bytes > 0 && bytes % sizeof(int16_t) == 0);
        std::vector<int16_t> samples(static_cast<size_t>(bytes) / sizeof(int16_t));
        input.seekg(0);
        input.read(reinterpret_cast<char*>(samples.data()), bytes);
        assert(input);
        const auto result = engine.transcribe(samples, std::stoi(argv[4]));
        if (!result.success) std::cerr << result.error_message << '\n';
        assert(result.success);
        const auto spaces = std::count(result.text.begin(), result.text.end(), ' ');
        assert(spaces >= 8); // The speech fixture must return more than its first word.
        engine.shutdown();
        std::cout << "Real Voz helper returned " << spaces + 1 << " words through C++ integration\n";
        return 0;
    }
    engine.setHelperPath(std::filesystem::absolute(argv[0]).string());
    assert(engine.availability().helper_present);
    double progress = 0;
    std::string error;
    assert(engine.downloadModel(&error, [&](double fraction) { progress = fraction; }));
    assert(progress == 0.5);
    assert(!engine.isModelLoaded()); // Downloading is not loading.
    assert(engine.loadModel(&error));
    assert(engine.isModelLoaded());
    engine.checkInactivityTimeout(std::chrono::seconds(0));
    assert(!engine.isModelLoaded());
    assert(engine.loadModel(&error));
    engine.resetInactivityTimer();
    engine.checkInactivityTimeout(std::chrono::seconds(300));
    assert(engine.isModelLoaded());
    engine.unloadModel();
    assert(!engine.isModelLoaded());
    for (int i = 0; i < 2; ++i) {
        const auto result = engine.transcribe(std::vector<int16_t>(16000, 0), 16000);
        assert(result.success && result.text == "Pipe \"test\" passed café 😀");
        assert(result.duration_ms == 1000);
    }
    saxon::DictationSession session(capture);
    assert(session.startStreaming(engine, saxon::TranscriptionOptions{}, &error));
    engine.checkInactivityTimeout(std::chrono::seconds(0));
    assert(engine.isModelLoaded()); // Streaming protects the helper.
    engine.stopStreaming();
    session.finishStreaming(std::vector<int16_t>(4000, 0));
    assert(!session.isStreaming() && session.typedText() == "Tail included");
    assert(engine.lastError().empty());
    // Cancel an unfinished helper session and immediately start another. Old
    // readers must be retired before the replacement receives a delivery sink.
    assert(session.startStreaming(engine, saxon::TranscriptionOptions{}, &error));
    session.cancelStreaming();
    assert(!engine.isStreaming());
    assert(session.startStreaming(engine, saxon::TranscriptionOptions{}, &error));
    engine.stopStreaming();
    session.finishStreaming(std::vector<int16_t>(4000, 0));
    assert(session.typedText() == "Tail included" && session.lastError().empty());
    engine.shutdown();

    char pattern[] = "/tmp/saxon-voz-test-XXXXXX";
    const char* directory = mkdtemp(pattern);
    assert(directory);
    const auto helper = std::filesystem::path(directory) / "crashing-helper";
    std::filesystem::create_symlink(std::filesystem::absolute(argv[0]), helper);
    saxon::VozEngine crashing(capture);
    crashing.setHelperPath(helper.string());
    const auto start = std::chrono::steady_clock::now();
    assert(!crashing.downloadModel(&error));
    assert(!error.empty());
    assert(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    crashing.shutdown();
    std::filesystem::remove_all(directory);
    std::cout << "Voz pipe and helper-exit tests passed\n";
}
