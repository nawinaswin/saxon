// Streaming has one part that can be wrong in a way no compile or link check
// would catch: deciding which words are settled. Typing a word whisper is still
// revising puts it in the user's document already, and there is no way to take it
// back. That decision is a pure function of what has been typed and what has just
// been transcribed, so it is checked directly here rather than inferred from a
// recording.

#include "stream_transcriber.h"
#include "config.h"
#include "text_injector.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include <stdlib.h>
#include <unistd.h>

using saxon::newlyCommittedText;

namespace {

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

// Walk the pairs a streaming session would actually see, starting from nothing
// typed, and return the concatenation of everything that would be typed.
std::string typeEverything(const std::vector<std::string>& hypotheses) {
    std::string typed;
    std::string result;
    for (const std::string& hypothesis : hypotheses) {
        std::string delta = newlyCommittedText(typed, hypothesis);
        typed += delta;
        result += delta;
    }
    return result;
}

void testFirstPassTypesEverything() {
    // Nothing has been typed, so a settled hypothesis goes out in full. Whisper
    // prefixes each segment with a space; that leading space is not wanted.
    assert(newlyCommittedText("", " hello world") == "hello world");
    assert(newlyCommittedText("", " hello world how are") == "hello world how are");
}

void testNothingNewProducesNothing() {
    std::string typed = "hello world";
    // The same hypothesis again, which is what most passes look like. Nothing is
    // typed, because the words are already in the document.
    assert(newlyCommittedText(typed, " hello world").empty());

    // A shorter hypothesis is never a retraction: a word already typed stays
    // typed, so nothing is emitted and nothing is repeated.
    assert(newlyCommittedText("hello world how are you", " hello world").empty());

    // A trailing space is genuinely new text, and typing it is what separates the
    // next word from this one. It must not drag the words along with it.
    assert(newlyCommittedText(typed, " hello world ") == " ");
}

void testOnlyTheExtensionIsTyped() {
    std::string typed = "hello world";
    // The model has extended the same sentence. Only the new words go out, with
    // the space that belongs in front of them and nothing before it.
    assert(newlyCommittedText(typed, " hello world how are you") == " how are you");
    assert(newlyCommittedText(typed, " hello world how are you doing") == " how are you doing");
}

void testTailRevisionIsNotTyped() {
    // This is the case the whole commit policy exists for. The model revises its
    // own last word on a later pass; because only settled segments are handed to
    // this function, the revision never arrives. The safeguard is that even if a
    // revised tail were handed over, the already-typed words are not retyped.
    std::string typed = "the quick brown";
    assert(newlyCommittedText(typed, " the quick brown fox") == " fox");
    assert(newlyCommittedText(typed, " the quick brown fox jumps") == " fox jumps");

    // Had the revision reached characters already typed, the shared prefix is what
    // stops them being typed a second time, and only what follows goes out.
    assert(newlyCommittedText("the quick", " the quick brown") == " brown");
    assert(newlyCommittedText("the quick", " the quick brown fox") == " brown fox");
}

void testBoundarySpacesDoNotDouble() {
    // Whisper prefixes every segment with a space, so the join between what was
    // typed and what comes next often has one on both sides. Left alone the user
    // gets a double space at every segment boundary.
    assert(newlyCommittedText("hello", " hello world") == " world");
    assert(newlyCommittedText("hello ", " hello world") == "world");
    assert(newlyCommittedText("hello\n", " hello world") == "world");
    // A leading space on the very first pass would leave the document starting
    // with one.
    assert(newlyCommittedText("", " hello") == "hello");
}

void testDivergenceMovesForward() {
    // Whisper changed a word that was already typed. It cannot be un-typed, so
    // the cursor moves to where the two still agree and the rest follows. What
    // must not happen is the agreed prefix being typed a second time, which is
    // what makes the difference between recoverable noise and a garbled document.
    std::string typed = "the quick brown";
    std::string delta = newlyCommittedText(typed, " the slow brown fox");
    assert(contains(delta, "the quick") == false);
    assert(contains(delta, "brown fox"));

    // A divergence further along leaves the longer agreed run alone.
    delta = newlyCommittedText(typed, " the quick red fox");
    assert(contains(delta, "the quick") == false);
    assert(contains(delta, "red fox"));
}

void testUnrelatedHypothesis() {
    // A hypothesis with nothing in common with what was typed is treated as a
    // fresh one and typed whole. This should not happen with a real model, but
    // typing the text beats silently dropping it.
    assert(newlyCommittedText("hello", " completely different") == "completely different");
}

void testEmptyInputs() {
    assert(newlyCommittedText("", "").empty());
    // A hypothesis of nothing but whitespace carries no words and must not turn
    // into a stray space in the document.
    assert(newlyCommittedText("", " ").empty());
    assert(newlyCommittedText("", "  \t ").empty());
    assert(newlyCommittedText("already typed", "").empty());
}

void testRepeatedPassesDoNotRetype() {
    // The realistic sequence: every pass repeats everything already known and adds
    // a bit. The concatenation of what gets typed has to read as the final
    // transcription exactly once, with no repeated words.
    std::vector<std::string> passes = {
        " hello",
        " hello world",
        " hello world",
        " hello world how",
        " hello world how are",
        " hello world how are",
        " hello world how are you",
    };
    std::string typed = typeEverything(passes);
    assert(typed == "hello world how are you");

    // A model that keeps extending without ever repeating itself produces the
    // same result whether it is seen pass by pass or all at once.
    std::vector<std::string> incremental = {
        " one", " one two", " one two three", " one two three four",
    };
    assert(typeEverything(incremental) == "one two three four");
    assert(newlyCommittedText("", " one two three four") == "one two three four");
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
    assert(config.transcription.stream_commit_ms == 800);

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
    assert(config.transcription.stream_commit_ms == 800);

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

void testInjectionPermissionIsReported() {
    // Accessibility is the only thing standing between streaming and silence, so
    // the answer has to name the reason when it is unavailable. Whether this
    // particular test binary holds the permission is not something the suite can
    // assume, so only the shape of the answer is checked.
    std::string reason;
    bool available = saxon::TextInjector::isAvailable(&reason);
    if (available) {
        assert(reason.empty());
    } else {
        assert(!reason.empty());
        // The message has to say what is wrong and where to fix it, or the user
        // is left guessing.
        assert(contains(reason, "Accessibility"));
    }
    std::cout << "testInjectionPermissionIsReported passed\n";
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 3 && std::string(argv[1]) == "--model") {
        // Exercise real decoder allocation/ownership without microphone access
        // or event injection. This caught the null dereference after release().
        saxon::WhisperEngine engine;
        assert(engine.loadModel(argv[2]));
        assert(engine.startStreaming(16000));
        assert(engine.isStreaming());
        assert(!engine.startStreaming(16000));
        engine.stopStreaming();
        engine.stopStreaming();
        assert(!engine.isStreaming());
        assert(engine.startStreaming(0));
        assert(engine.isStreaming());
        assert(engine.unloadModel());
        assert(!engine.isStreaming());
        assert(!engine.startStreaming(16000));
        std::cout << "Real Whisper streaming startup/restart/unload regression passed\n";
        return 0;
    }
    assert(argc == 1);
    testFirstPassTypesEverything();
    testNothingNewProducesNothing();
    testOnlyTheExtensionIsTyped();
    testTailRevisionIsNotTyped();
    testBoundarySpacesDoNotDouble();
    testDivergenceMovesForward();
    testUnrelatedHypothesis();
    testEmptyInputs();
    testRepeatedPassesDoNotRetype();
    testOutputModeParsing();
    testInjectionPermissionIsReported();
    std::cout << "All streaming transcription tests passed\n";
    return 0;
}
