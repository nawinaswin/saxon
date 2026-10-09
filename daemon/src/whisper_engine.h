#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <optional>

namespace saxon {

struct TranscriptionResult {
    std::string text;
    float duration_ms = 0.0f;
    std::string language;
    bool success = false;
    std::string error_message;
};

// One segment whisper.cpp reported during a streaming pass, with the span of
// audio it came from. Only segments whisper considers finished are reported; the
// tail of the hypothesis is deliberately left out so the next pass can revise
// it before any of it is typed.
struct StreamSegment {
    std::string text;
    int64_t start_ms = 0;
    int64_t end_ms = 0;
};

class WhisperEngine {
public:
    WhisperEngine();
    ~WhisperEngine();

    bool loadModel(const std::string& path, int threads = 4);
    bool unloadModel();
    bool isLoaded() const;

    TranscriptionResult transcribe(const int16_t* samples, size_t sample_count,
                                   int sample_rate, const std::string& language = "en",
                                   float temperature = 0.0f, int max_tokens = 0);

    // Streaming, for typing text as it is recognised.
    //
    // This uses whisper.cpp's own incremental path: a separate whisper_state
    // keeps the log-mel buffer and the decoder KV cache between calls, so each
    // pass only needs the audio captured since the last one. Nothing is parsed
    // from printed output, and no second copy of the model is loaded.
    //
    // The state has to exist and the model has to be resident, so streaming is
    // only available between startStreaming() and stopStreaming(). Only one
    // stream may run at a time, and it cannot overlap a call to transcribe(),
    // because both drive the same context.
    bool startStreaming(int sample_rate, const std::string& language = "en",
                        float temperature = 0.0f, int max_tokens = 0);
    bool isStreaming() const;
    void stopStreaming();

    // Hand the audio captured since the previous call to whisper and collect the
    // segments that are now settled. `samples` may be the whole recording every
    // time: anything already consumed is skipped, so a caller can pass its live
    // buffer directly without tracking offsets. When `final_pass` is true the
    // trailing hypothesis is reported as well, because nothing more is coming to
    // revise it.
    std::vector<StreamSegment> pumpStreaming(const int16_t* samples, size_t sample_count,
                                             bool final_pass);

    // Silence appended before the final pass. Whisper decides how a recording
    // ends from the audio that follows it, so a hard stop mid-word otherwise
    // loses the last syllable.
    static size_t tailPaddingSamples(int sample_rate);

    std::string getModelInfo() const;
    std::string getModelPath() const;

    void setLanguage(const std::string& lang) { language_ = lang; }
    void setTemperature(float temp) { temperature_ = temp; }
    void setThreads(int threads) { threads_ = threads; }
    void setMaxTokens(int max_tokens) { max_tokens_ = max_tokens; }

private:
    bool initializeContext();
    void cleanupContext();

    class Impl;
    Impl* impl_ = nullptr;

    // The streaming decoder, owned by Impl so it is torn down with the context it
    // belongs to. Null when no stream is running.
    struct StreamState;
    StreamState* stream_ = nullptr;
    // Samples handed to whisper so far, so a live buffer can be passed repeatedly.
    size_t stream_consumed_ = 0;
    int stream_sample_rate_ = 16000;

    std::string model_path_;
    std::string language_ = "en";
    float temperature_ = 0.0f;
    int threads_ = 4;
    int max_tokens_ = 0;
    bool loaded_ = false;
};

}
