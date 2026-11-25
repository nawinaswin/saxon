#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace saxon {

struct TranscriptionResult {
    std::string text;
    float duration_ms = 0.0f;
    std::string language;
    bool success = false;
    std::string error_message;
};

struct TranscriptionOptions {
    int sample_rate = 16000;
    std::string language = "en";
    float temperature = 0.0f;
    int max_tokens = 0;
    int chunk_ms = 1000;
};

// A backend recognizes audio; it never owns permissions, keystrokes or history.
class TranscriptionBackend {
public:
    virtual ~TranscriptionBackend() = default;
    virtual TranscriptionResult transcribe(const std::vector<int16_t>& samples,
                                           const TranscriptionOptions& options) = 0;
};

// Separate capability: HTTP providers currently support whole recordings only.
class StreamingBackend {
public:
    // Append-only recognition deltas. The sink must accept quickly and may
    // report a delivery failure. It is valid until cancelStreaming returns.
    using TextSink = std::function<bool(const std::string&, std::string*)>;
    virtual ~StreamingBackend() = default;
    virtual bool startStreaming(const TranscriptionOptions& options, TextSink sink,
                                std::string* error) = 0;
    virtual void requestStop() = 0; // Nonblocking; capture closes before joining.
    virtual void stopPumping() = 0; // Join, retaining the final-pass state.
    virtual void finishStreaming(const std::vector<int16_t>& recording) = 0;
    // Quiesce all callbacks, release session state; safe after partial startup.
    virtual void cancelStreaming() = 0;
    virtual std::string lastError() const = 0;
    virtual size_t passes() const { return 0; }
};

}
