#include "session/recording_session.h"
#include "audio/audio_capture.h"

namespace saxon {

RecordingOperation RecordingSession::start(uint64_t key_down_timestamp_ns) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (recording_) return {false, "recording_in_progress", "Already recording"};
    if (pending_) {
        return {false, "recording_pending", "Transcribe or discard the previous recording before starting another"};
    }
    if (!capture_.startCapture(key_down_timestamp_ns)) {
        return {false, "audio_capture_failed", capture_.getLastError()};
    }
    recording_ = true;
    return {true, {}, {}};
}

RecordingOperation RecordingSession::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!recording_) return {false, "not_recording", "No recording in progress"};
    capture_.stopCapture();
    recording_ = false;
    auto samples = capture_.getCapturedAudio();
    capture_.clearCapturedAudio();
    if (samples.empty()) {
        auto error = capture_.getLastError();
        return {false, "audio_capture_failed", error.empty() ? "No audio captured" : error};
    }
    pending_ = std::make_shared<const std::vector<int16_t>>(std::move(samples));
    return {true, {}, {}};
}

RecordingOperation RecordingSession::discard() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (recording_) return {false, "recording_in_progress", "Stop recording before discarding audio"};
    if (transcribing_) return {false, "transcription_in_progress", "Wait for transcription to finish before discarding audio"};
    pending_.reset();
    return {true, {}, {}};
}

RecordingStatus RecordingSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {recording_, bool(pending_), transcribing_, pending_ ? pending_->size() : 0};
}

std::shared_ptr<const std::vector<int16_t>> RecordingSession::beginTranscription() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (recording_ || transcribing_ || !pending_) return {};
    transcribing_ = true;
    return pending_;
}

void RecordingSession::finishTranscription(bool success) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (success) pending_.reset();
    transcribing_ = false;
}

}
