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

// A decoded segment with absolute recording timestamps in milliseconds.
struct StreamSegment {
    std::string text;
    int64_t start_ms = 0;
    int64_t end_ms = 0;
    int64_t window_start_ms = 0;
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

    // Repeated inference over explicit overlapping PCM windows, as in the
    // upstream whisper-stream example. Decoder state alone does not retain PCM.
    // One stream can run at a time, with no concurrent transcribe/load/unload.
    static constexpr int kStreamWindowMs = 10000;
    bool startStreaming(int sample_rate, const std::string& language = "en",
                        float temperature = 0.0f, int max_tokens = 0);
    bool isStreaming() const;
    void stopStreaming();

    // Decode the latest window of the cumulative recording. Return every
    // segment, including the first/last; final_pass pads the ending with silence.
    // Throws on decoder failure so an error cannot masquerade as empty speech.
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

    // The streaming decoder is destroyed before its parent context.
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
