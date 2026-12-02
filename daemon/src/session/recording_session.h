#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace saxon {

class AudioCapture;

struct RecordingOperation {
    bool ok;
    std::string error;
    std::string message;
};

struct RecordingStatus {
    bool recording;
    bool pending;
    bool transcribing;
    size_t sample_count;
};

// Owns the capture lifecycle and a single pending recording. Model selection,
// inference, history, and clipboard delivery belong to separate components.
class RecordingSession {
public:
    explicit RecordingSession(AudioCapture& capture) : capture_(capture) {}

    RecordingOperation start(uint64_t key_down_timestamp_ns = 0);
    RecordingOperation stop();
    RecordingOperation discard();
    RecordingStatus status() const;

    // Keep the recording alive throughout inference. Failed inference leaves it
    // available for another attempt; capture/discard cannot overwrite it.
    std::shared_ptr<const std::vector<int16_t>> beginTranscription();
    void finishTranscription(bool success);

private:
    AudioCapture& capture_;
    mutable std::mutex mutex_;
    bool recording_ = false;
    bool transcribing_ = false;
    std::shared_ptr<const std::vector<int16_t>> pending_;
};

}
