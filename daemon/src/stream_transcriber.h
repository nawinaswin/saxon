#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_capture.h"
#include "config.h"
#include "whisper_engine.h"

namespace saxon {

// Append only the new suffix of a revised hypothesis. With a sliding window,
// the old prefix may have fallen outside the window. Earlier typed words are
// never deleted/retyped when Whisper revises them.
std::string newlyCommittedText(const std::string& previous, const std::string& hypothesis,
                               bool sliding_window = false);

struct StreamPass {
    std::string delta;
    std::string total;
    bool injected = false;
    std::string error;
};

class StreamTranscriber {
public:
    StreamTranscriber(WhisperEngine& engine, AudioCapture& capture);
    ~StreamTranscriber();
    bool start(const WhisperConfig& whisper, const OutputModeConfig& output,
               int sample_rate, std::string* error);

    // F5 release requests the worker to stop, stops capture, then joins it.
    // Joining preserves the decoder for the final pass over the saved audio.
    void requestStop();
    void stopPumping();
    // Release the decoder only after the final pass, or when cancelling.
    void stop();
    StreamPass pump(bool final_pass);
    StreamPass pump(const std::vector<int16_t>& samples, bool final_pass);

    bool isStreaming() const { return streaming_.load(); }
    std::string typedText() const;
    size_t passes() const { return passes_.load(); }
    std::string lastError() const;

private:
    void run();
    WhisperEngine& engine_;
    AudioCapture& capture_;
    std::thread thread_;
    std::atomic<bool> streaming_{false};
    std::atomic<bool> stopping_{false};
    mutable std::mutex mutex_;
    std::string typed_;
    std::string hypothesis_;
    int64_t window_start_ms_ = 0;
    std::string last_error_;
    size_t next_sample_offset_ = 0;
    int chunk_samples_ = 16000;
    int sample_rate_ = 16000;
    std::atomic<size_t> passes_{0};
};

}
