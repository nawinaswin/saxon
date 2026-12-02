#pragma once

#include "audio/capture_backend.h"
#include "audio/audio_capture_diagnostics.h"

#include <chrono>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saxon {

// How the delivered sample rate compared with the rate the samples were labelled
// as. Only meaningful once capture has stopped.
struct AudioRateReport {
    // Rate the samples actually arrived at, measured against the wall clock.
    double measured_rate = 0;
    int nominal_rate = 0;
    // measured_rate / nominal_rate. Below 1 means the backend delivered less
    // audio than the elapsed time should contain, which plays back too fast.
    double ratio = 1.0;
    bool corrected = false;
    // Set when the deviation exceeded the guard's tolerance.
    bool out_of_tolerance = false;
};

// Collects samples from a capture backend and owns the recording buffer.
//
// A capture backend can disagree with the rate it labels its samples with. FFmpeg
// on macOS is known to deliver roughly 83% of the audio its own clock accounts
// for, which makes every recording play back about 20% too fast and leaves
// Whisper with speech it cannot read. When the rate guard is enabled, the ratio
// is measured against the wall clock and the samples are resampled so a
// recording always lasts as long as it was spoken.
class AudioCapture {
public:
    explicit AudioCapture(const AudioCaptureConfig& config);
    ~AudioCapture();

    bool startCapture(uint64_t key_down_timestamp_ns = 0);
    void stopCapture();
    // Keep the native input stream open while idle and retain a short fixed
    // preroll so the first samples around a key press are not lost.
    bool setKeepWarm(bool enabled, std::string* error = nullptr);
    bool keepWarmEnabled() const;
    bool keepWarmActive() const;
    void shutdown();
    bool isCapturing() const;

    // Point the next capture at a different microphone, named by its stable
    // CoreAudio device id. Takes effect on the next startCapture, so a change
    // never interrupts audio in progress.
    void setInputDevice(const std::string& device_id);
    std::string getInputDevice() const;

    std::vector<int16_t> getCapturedAudio() const;
    // Copy only samples after `offset`. Streaming consumers use this to avoid
    // repeatedly copying the entire recording while holding the capture lock.
    std::vector<int16_t> copyCapturedAudioFrom(size_t offset) const;
    void clearCapturedAudio();
    std::string getLastError() const;

    // Block until the recording buffer holds at least `minimum` samples, capture
    // stops, or `timeout` elapses. Returns how many samples are buffered when it
    // wakes.
    //
    // Streaming reads the live buffer rather than a copy taken at the end, and
    // waiting on the buffer's own condition variable means each pass starts the
    // moment audio lands rather than after a fixed sleep that is either too eager
    // or too late.
    size_t waitForSampleCount(size_t minimum, std::chrono::milliseconds timeout);

    // How much audio is buffered right now, without copying it.
    size_t capturedSampleCount() const;

    // The backend actually in use: "coreaudio", "ffmpeg", or "none".
    std::string backendName() const;
    AudioRateReport rateReport() const;
    AudioCaptureDiagnostics diagnostics() const;

private:
    // Deviation beyond this fraction of the nominal rate is treated as a fault
    // and corrected. Small deviations are left alone so ordinary jitter in the
    // device clock is not resampled away.
    static constexpr double kRateTolerance = 0.02;

    void onSamples(const int16_t* samples, size_t count, uint64_t first_sample_time_ns);
    void retainPreRollLocked(const int16_t* samples, size_t count, uint64_t first_sample_time_ns);
    void appendPreRollLocked(uint64_t key_down_timestamp_ns, AudioCaptureTimeline::Time requested_at);
    void popOldestPreRollSegmentLocked();
    void applyRateGuard();
    bool startBackend();
    void warmMonitorLoop();
    void restartWarmBackendIfNeeded();

    AudioCaptureConfig config_;
    std::unique_ptr<CaptureBackend> backend_;
    std::string backend_name_ = "none";

    mutable std::mutex mutex_;
    // Serialize start/stop without holding the sample mutex across backend I/O.
    std::mutex lifecycle_mutex_;
    std::condition_variable capture_changed_;
    std::vector<int16_t> audio_buffer_;
    struct PreRollSegment {
        uint64_t first_sample_time_ns = 0;
        size_t buffer_start = 0;
        size_t count = 0;
    };
    static constexpr size_t kPreRollSegmentCapacity = 4096;
    std::vector<int16_t> pre_roll_buffer_;
    std::array<PreRollSegment, kPreRollSegmentCapacity> pre_roll_segments_{};
    size_t pre_roll_write_index_ = 0;
    size_t pre_roll_sample_count_ = 0;
    size_t pre_roll_segment_head_ = 0;
    size_t pre_roll_segment_count_ = 0;
    uint64_t recording_start_timestamp_ns_ = 0;
    bool capturing_ = false;
    bool keep_warm_ = false;
    bool shutting_down_ = false;
    std::string last_error_;
    std::string active_device_uid_;
    std::chrono::steady_clock::time_point warm_started_at_{};
    std::thread warm_monitor_;
    std::condition_variable warm_monitor_changed_;

    // Wall-clock bookkeeping for the rate guard.
    std::chrono::steady_clock::time_point started_at_{};
    bool have_started_at_ = false;
    AudioRateReport report_{};
    AudioCaptureTimeline timeline_;
    std::string diagnostics_input_device_;
};

}
