#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_capture.h"
#include "backends/transcription_backend.h"
#include "backends/whisper/whisper_engine.h"
#include "backends/recognition_delta.h"

namespace saxon {

struct StreamPass {
    // Recognition accepted by the sink this pass; total is recognized text.
    std::string delta;
    std::string total;
    bool queued = false;
    std::string error;
};

class WhisperBackend : public TranscriptionBackend, public StreamingBackend {
public:
    TranscriptionResult transcribe(const std::vector<int16_t>& samples,
                                   const TranscriptionOptions& options) override {
        return engine_.transcribe(samples.data(), samples.size(), options.sample_rate,
                                 options.language, options.temperature, options.max_tokens);
    }
    WhisperBackend(WhisperEngine& engine, AudioCapture& capture);
    ~WhisperBackend();
    bool startStreaming(const TranscriptionOptions& options, TextSink sink,
                        std::string* error) override;

    // F5 release requests the worker to stop, stops capture, then joins it.
    // Joining preserves the decoder for the final pass over the saved audio.
    void requestStop() override;
    void stopPumping() override;
    // Release the decoder only after the final pass, or when cancelling.
    void stop();
    void cancelStreaming() override { stop(); }
    void finishStreaming(const std::vector<int16_t>& recording) override { pump(recording, true); }
    // Decode only; delivery is owned by DictationSession.
    StreamPass pump(bool final_pass);
    StreamPass pump(const std::vector<int16_t>& samples, bool final_pass);

    bool isStreaming() const { return streaming_.load(); }
    std::string recognizedText() const;
    size_t passes() const override { return passes_.load(); }
    std::string lastError() const override;

private:
    void run();
    WhisperEngine& engine_;
    AudioCapture& capture_;
    std::thread thread_;
    std::atomic<bool> streaming_{false};
    std::atomic<bool> stopping_{false};
    mutable std::mutex mutex_;
    mutable std::mutex status_mutex_;
    TextSink sink_;
    std::string recognized_;
    std::string hypothesis_;
    int64_t window_start_ms_ = 0;
    std::string last_error_;
    size_t next_sample_offset_ = 0;
    int chunk_samples_ = 16000;
    int sample_rate_ = 16000;
    std::atomic<size_t> passes_{0};
};

}
