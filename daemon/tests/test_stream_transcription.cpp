#include "session/dictation_session.h"
// No microphone or system keystrokes: capture delivery in memory, but optionally
// use a real Whisper model and PCM speech fixture through the production driver.
#include "backends/whisper/whisper_backend.h"
#include "config/config.h"
#include "output/text_injector.h"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <unistd.h>

static std::string delivered;
namespace saxon {
bool TextInjector::isAvailable(std::string*) { return true; }
TextInjector::PermissionStatus TextInjector::permissionStatus() { return {}; }
void TextInjector::requestPermission() {}
bool TextInjector::typeText(const std::string& text, std::string*) { delivered += text; return true; }
}

using saxon::newlyCommittedText;
void testReconciliation() {
    assert(newlyCommittedText("", " hello world") == "hello world");
    assert(newlyCommittedText("hello world", " hello world ").empty());
    assert(newlyCommittedText("hello world", " hello world again") == " again");
    assert(newlyCommittedText("hello world again", "hello world").empty());
    assert(newlyCommittedText("the quick brown", "the slow brown fox") == " fox");
    assert(newlyCommittedText("the quick brown", "the quick red fox") == " fox");
    assert(newlyCommittedText("hello world", "Hello, world again.") == " again.");
    assert(newlyCommittedText("one two three four", "three four five six", true) == " five six");
    assert(newlyCommittedText("one two three four", "three four", true).empty());
    assert(newlyCommittedText("hello", "hello hello") == " hello");
    assert(newlyCommittedText("café naïve", "café naïve déjà vu") == " déjà vu");
    assert(newlyCommittedText("你好", "你好世界") == "世界");
    assert(newlyCommittedText("", "  ").empty());
    assert(newlyCommittedText("hello", "").empty());
    assert(newlyCommittedText("hello world", "unrelated sentence", true).empty());
    std::string previous, typed;
    for (const std::string hypothesis : {" hello", "hello world", "hello world", "hello world again"}) {
        const auto delta = newlyCommittedText(previous, hypothesis);
        if (!delta.empty()) { typed += delta; previous = hypothesis.front() == ' ' ? hypothesis.substr(1) : hypothesis; }
    }
    assert(typed == "hello world again");
}

void testOutputModeParsing() {
    char pattern[] = "/tmp/saxon-stream-test-XXXXXX";
    char* created = mkdtemp(pattern);
    assert(created);
    std::filesystem::path directory(created);
    std::filesystem::path path = directory / "config.json";

    auto loadWith = [&](const std::string& document) {
        std::ofstream file(path);
        file << document;
        file.close();
        return saxon::Config::load(path.string());
    };

    // Absent means the original behaviour, which has to stay the default.
    auto config = loadWith("{\"daemon\":{\"debug\":false}}");
    assert(config.transcription.output_mode == "clipboard");
    assert(config.transcription.stream_chunk_ms == 1000);
    assert(config.transcription.stream_commit_ms == 0);

    config = loadWith(
        "{\"transcription\":{\"output_mode\":\"stream\",\"stream_chunk_ms\":2000,"
        "\"stream_commit_ms\":250}}");
    assert(config.transcription.output_mode == "stream");
    assert(config.transcription.stream_chunk_ms == 2000);
    assert(config.transcription.stream_commit_ms == 250);

    // A misspelled mode falls back to local dictation rather than starting a
    // daemon that cannot deliver anything.
    config = loadWith("{\"transcription\":{\"output_mode\":\"streaming\"}}");
    assert(config.transcription.output_mode == "clipboard");

    // Values that would make a stream unusable are ignored.
    config = loadWith(
        "{\"transcription\":{\"stream_chunk_ms\":10,\"stream_commit_ms\":99999}}");
    assert(config.transcription.stream_chunk_ms == 1000);
    assert(config.transcription.stream_commit_ms == 0);

    // The same key in another section must not leak in.
    config = loadWith("{\"cloud\":{\"output_mode\":\"stream\"}}");
    assert(config.transcription.output_mode == "clipboard");

    // The mode round-trips through a write, and writing it again replaces the
    // value rather than leaving two keys for the reader to trip over.
    assert(saxon::Config::updateStringSetting(path.string(), "transcription",
                                               "output_mode", "stream"));
    config = saxon::Config::load(path.string());
    assert(config.transcription.output_mode == "stream");

    assert(saxon::Config::updateStringSetting(path.string(), "transcription",
                                               "output_mode", "clipboard"));
    config = saxon::Config::load(path.string());
    assert(config.transcription.output_mode == "clipboard");

    std::filesystem::remove_all(directory);
    std::cout << "testOutputModeParsing passed\n";
}


void testRealSpeech(const char* model, const char* path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    assert(input && input.tellg() > 0);
    std::vector<int16_t> audio(static_cast<size_t>(input.tellg()) / 2);
    input.seekg(0); input.read(reinterpret_cast<char*>(audio.data()), audio.size() * 2);
    assert(audio.size() > 16000);
    saxon::WhisperEngine engine;
    assert(engine.loadModel(model));
    assert(!engine.startStreaming(48000));
    saxon::AudioCapture capture(saxon::AudioCaptureConfig{});
    saxon::WhisperBackend stream(engine, capture);
    saxon::DictationSession session(capture);
    saxon::TranscriptionOptions options;
    std::string error;
    assert(session.startStreaming(stream, options, &error));
    stream.stopPumping(); // Manual clock, decoder must remain alive until final.
    assert(engine.isStreaming());
    size_t first = 0;
    const auto start = std::chrono::steady_clock::now();
    for (size_t count = 16000; count < audio.size(); count += 16000) {
        const auto result = stream.pump(std::vector<int16_t>(audio.begin(), audio.begin() + count), false);
        assert(result.error.empty());
        if (!result.delta.empty() && !first) first = count;
        std::cout << "audio_ms=" << count / 16 << " delta=[" << result.delta << "]" << std::endl;
    }
    assert(first > 0 && first <= 3 * 16000); // Single-segment live output, before release.
    auto result = stream.pump(audio, true);
    assert(result.error.empty() && !result.total.empty());
    assert(stream.pump(audio, true).delta.empty()); // Finalization must not duplicate.
    session.finishStreaming(audio);
    assert(session.lastError().empty());
    assert(result.total == delivered && session.typedText() == delivered);
    std::cout << "final_delta=[" << result.delta << "]\nDELIVERED: " << delivered << std::endl;
    std::cout << "First output at " << first / 16 << " ms of audio; test elapsed "
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
    session.cancelStreaming();
    assert(!engine.isStreaming());
    assert(session.startStreaming(stream, options, &error));
    stream.stopPumping();
    assert(session.typedText().empty());
    session.cancelStreaming();
}

int main(int argc, char* argv[]) {
    if (argc == 5 && std::string(argv[1]) == "--model" && std::string(argv[3]) == "--audio") {
        testRealSpeech(argv[2], argv[4]);
    } else if (argc == 3 && std::string(argv[1]) == "--model") {
        saxon::WhisperEngine engine;
        assert(engine.loadModel(argv[2]));
        assert(engine.startStreaming(16000));
        assert(!engine.startStreaming(16000));
        engine.stopStreaming(); engine.stopStreaming();
        assert(engine.startStreaming(0));
        assert(engine.unloadModel());
        assert(!engine.isStreaming());
        assert(!engine.startStreaming(16000));
    } else {
        assert(argc == 1);
        testReconciliation();
        testOutputModeParsing();
    }
    std::cout << "Streaming tests passed\n";
}
