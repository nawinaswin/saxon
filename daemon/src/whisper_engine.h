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

    std::string model_path_;
    std::string language_ = "en";
    float temperature_ = 0.0f;
    int threads_ = 4;
    int max_tokens_ = 0;
    bool loaded_ = false;
};

}
