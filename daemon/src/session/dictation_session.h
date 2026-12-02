#pragma once

#include "backends/transcription_backend.h"
#include "output/typing_queue.h"
#include "session/recording_session.h"
#include <atomic>
#include <cstdint>

namespace saxon {

// One session owns capture, pending audio and delivery, regardless of backend.
// The daemon serializes lifecycle calls; status stays available during decode
// and typing. Backends and capture must outlive this object.
class DictationSession {
public:
    explicit DictationSession(AudioCapture& capture);
    ~DictationSession();

    RecordingOperation start(uint64_t key_down_timestamp_ns = 0) {
        return recording_.start(key_down_timestamp_ns);
    }
    RecordingOperation stop();
    RecordingOperation discard() { return recording_.discard(); }
    RecordingStatus status() const { return recording_.status(); }
    std::shared_ptr<const std::vector<int16_t>> beginTranscription() {
        return recording_.beginTranscription();
    }
    void finishTranscription(bool success) { recording_.finishTranscription(success); }

    bool startStreaming(StreamingBackend& backend, const TranscriptionOptions& options,
                        std::string* error);
    void finishStreaming(const std::vector<int16_t>& recording);
    void cancelStreaming();
    bool isStreaming() const { return streaming_.load(); }
    std::string typedText() const { return typing_.typedText(); }
    bool hasTypedText() const { return typing_.hasTypedText(); }
    std::string lastError() const;
    size_t passes() const;

private:
    void releaseBackend();
    RecordingSession recording_;
    TypingQueue typing_;
    // Protect only status snapshots/pointer changes, never inference or joins.
    mutable std::mutex mutex_;
    StreamingBackend* backend_ = nullptr;
    std::string error_;
    size_t passes_ = 0;
    std::atomic<bool> streaming_{false};
};

}
