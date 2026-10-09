#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_capture.h"
#include "config.h"
#include "whisper_engine.h"

namespace saxon {

// The text to type for this pass, given what has already been typed.
//
// Whisper re-decodes its whole window on every pass, so an earlier segment comes
// back as the same words and only the tail can still change. Everything up to the
// first divergence from `typed` is therefore already in the document, and only
// what follows it is new. Nothing is ever retracted: a word cannot be un-typed
// once it is in the user's document, so a divergence in already-typed text moves
// the cursor forward and types the rest rather than trying to rewrite what is
// there. In practice settled segments do not diverge, because they are never
// handed in until whisper has stopped revising them.
std::string newlyCommittedText(const std::string& typed, const std::string& hypothesis);

// What one streaming pass produced.
struct StreamPass {
    // Only the part that had not been typed before.
    std::string delta;
    // Everything typed so far, `typed` before this pass plus `delta`.
    std::string total;
    bool injected = false;
    std::string error;
};

// Drives whisper.cpp incrementally while a recording is running and types each
// newly settled piece of text into the focused application.
//
// The pass policy is the whole point: segments are only typed once they are far
// enough behind the newest audio that whisper is not still revising them, so a
// word is never typed and then contradicted a second later. The final pass commits
// the tail as well, because nothing more is coming to change it.
class StreamTranscriber {
public:
    StreamTranscriber(WhisperEngine& engine, AudioCapture& capture);
    ~StreamTranscriber();

    // Begin a stream. `output` is resolved by the caller, which owns the model and
    // the recording session. Returns false and fills `error` when the stream
    // cannot start — a model that will not load, or text injection the daemon is
    // not permitted to do.
    bool start(const WhisperConfig& whisper, const OutputModeConfig& output,
               int sample_rate, std::string* error);

    // Stop pumping and wait for the thread to finish. Safe to call when not
    // streaming.
    void stop();

    // Run one pass over everything captured so far and type whatever has newly
    // settled. `final_pass` also commits the trailing hypothesis. Safe to call
    // when not streaming, in which case it returns an empty result.
    StreamPass pump(bool final_pass);

    // The final pass over the finished recording. The samples are passed in
    // rather than read from the capture buffer, because by the time capture has
    // stopped that buffer has already been handed over to the recording session.
    // Anything already consumed is skipped, so the whole recording can be passed.
    StreamPass pump(const std::vector<int16_t>& samples, bool final_pass);

    bool isStreaming() const { return streaming_.load(); }
    // Everything typed so far, which is also the transcription for the history.
    std::string typedText() const;
    size_t passes() const { return passes_.load(); }
    // The last injection failure, if any, reported through status.
    std::string lastError() const;

private:
    void run();

    WhisperEngine& engine_;
    AudioCapture& capture_;

    std::thread thread_;
    std::atomic<bool> streaming_{false};
    // Set to ask the thread to leave after its current pass.
    std::atomic<bool> stopping_{false};

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    // What has been typed into the document so far. Alignment for the next pass is
    // measured against this, never against the raw hypothesis.
    std::string typed_;
    std::string last_error_;
    // High-water mark of the audio handed to whisper so far. Used only to decide
    // how much more to wait for; the engine keeps its own consumed offset.
    size_t next_sample_offset_ = 0;
    int chunk_samples_ = 16000;
    int commit_ms_ = 800;
    int sample_rate_ = 16000;
    std::atomic<size_t> passes_{0};
};

}
