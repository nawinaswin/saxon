#include "audio_capture.h"

#include "audio_device.h"
#include "audio_resampler.h"
#include "coreaudio_capture.h"
#include "ffmpeg_capture.h"

#include <cmath>
#include <utility>

namespace saxon {

namespace {

// Prefetching the samples sink keeps the append off the capture thread's hot
// path, so a slow consumer does not stall the device callback.
constexpr size_t kSamplesReserveBytes = 1 << 20;

}

AudioCapture::AudioCapture(const AudioCaptureConfig& config) : config_(config) {
    // "coreaudio" is the default, but a platform without it, or a device the
    // audio unit refuses, falls back to FFmpeg rather than failing to record.
    if (config_.backend != "ffmpeg") {
        backend_ = makeCoreAudioCapture();
        if (backend_) backend_name_ = "coreaudio";
    }
    if (!backend_) {
        backend_ = makeFFmpegCapture();
        if (backend_) backend_name_ = "ffmpeg";
    }
}

AudioCapture::~AudioCapture() {
    stopCapture();
}

bool AudioCapture::startCapture() {
    const auto requested_at = AudioCaptureTimeline::Clock::now();
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    // Reap a backend that failed on its own before starting a new session. A
    // duplicate start on a live backend must preserve its samples and timings.
    if (backend_ && backend_->isRunning()) return true;
    if (backend_) backend_->stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        timeline_.begin(requested_at);
        diagnostics_input_device_ = config_.input_device_uid;
        capturing_ = false;
        have_started_at_ = false;
    }
    if (!backend_) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "No audio capture backend is available on this system";
        timeline_.finish(AudioCaptureTimeline::Clock::now(), true);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        audio_buffer_.clear();
        audio_buffer_.reserve(kSamplesReserveBytes / sizeof(int16_t));
        last_error_.clear();
        report_ = AudioRateReport{};
        report_.nominal_rate = config_.sample_rate;
    }

    CaptureSampleSink sink = [this](const int16_t* samples, size_t count) {
        onSamples(samples, count);
    };
    const bool started = backend_->start(config_, sink);
    const auto backend_started_at = AudioCaptureTimeline::Clock::now();
    if (!started) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = backend_->lastError();
        timeline_.finish(AudioCaptureTimeline::Clock::now(), true);
        return false;
    }

    {
        std::unique_lock<std::mutex> lock(mutex_);
        capturing_ = true;
        started_at_ = backend_started_at;
        timeline_.backendStarted(started_at_);
        have_started_at_ = true;
        // Report immediate device/permission errors without waiting indefinitely
        // for first audio: macOS can keep the backend alive while the permission
        // prompt is open.
        capture_changed_.wait_for(lock, std::chrono::milliseconds(200), [this] {
            return !capturing_ || !audio_buffer_.empty();
        });
        // A backend that has already stopped failed; it reports the device or
        // permission error that stopped it.
        if (!backend_->isRunning()) {
            capturing_ = false;
            last_error_ = backend_->lastError();
            timeline_.finish(AudioCaptureTimeline::Clock::now(), true);
            return false;
        }
    }
    return true;
}

void AudioCapture::stopCapture() {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (!backend_) return;
    const bool failed = !backend_->isRunning() && !backend_->lastError().empty();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Backend shutdown can drain final buffers. Keep counting them without
        // reporting an intentionally stopped device as an unexpected failure.
        timeline_.beginStop(failed);
    }
    backend_->stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        timeline_.finish(AudioCaptureTimeline::Clock::now(), failed);
    }
    applyRateGuard();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capturing_ = false;
        have_started_at_ = false;
    }
    capture_changed_.notify_all();
}

bool AudioCapture::isCapturing() const {
    // The backend owns the truth here: it can stop on its own when the device
    // disappears or permission is revoked mid-recording.
    if (backend_) return backend_->isRunning();
    std::lock_guard<std::mutex> lock(mutex_);
    return capturing_;
}

void AudioCapture::setInputDevice(const std::string& device_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.input_device_uid = device_id;
    // FFmpeg's avfoundation input takes a device name, not an id, so the name
    // is resolved here rather than being stored as the id.
    config_.input_device = avfoundationInputSpec(device_id);
}

std::string AudioCapture::getInputDevice() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_.input_device_uid;
}

std::vector<int16_t> AudioCapture::getCapturedAudio() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return audio_buffer_;
}

size_t AudioCapture::waitForSampleCount(size_t minimum, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    // A capture that has stopped will never reach the count, so stopping is a
    // reason to wake rather than something to wait out the timeout for.
    capture_changed_.wait_for(lock, timeout, [this, minimum] {
        return audio_buffer_.size() >= minimum || !capturing_;
    });
    return audio_buffer_.size();
}

size_t AudioCapture::capturedSampleCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return audio_buffer_.size();
}

void AudioCapture::clearCapturedAudio() {
    std::lock_guard<std::mutex> lock(mutex_);
    audio_buffer_.clear();
}

std::string AudioCapture::getLastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!last_error_.empty()) return last_error_;
    return backend_ ? backend_->lastError() : "";
}

std::string AudioCapture::backendName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_name_;
}

AudioRateReport AudioCapture::rateReport() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return report_;
}

AudioCaptureDiagnostics AudioCapture::diagnostics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto report = timeline_.snapshot(AudioCaptureTimeline::Clock::now(), backend_ && backend_->isRunning());
    report.backend = backend_name_;
    report.input_device_uid = diagnostics_input_device_;
    return report;
}

void AudioCapture::onSamples(const int16_t* samples, size_t count) {
    if (count == 0) return;
    const auto received_at = AudioCaptureTimeline::Clock::now();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // No logging, formatting, or extra worker thread on the audio callback.
        timeline_.received(count, received_at);
        if (audio_buffer_.size() + count > audio_buffer_.capacity()) {
            audio_buffer_.reserve(audio_buffer_.size() + count);
        }
        audio_buffer_.insert(audio_buffer_.end(), samples, samples + count);
    }
    capture_changed_.notify_all();
}

void AudioCapture::applyRateGuard() {
    std::vector<int16_t> corrected;
    int from_rate = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        report_.nominal_rate = config_.sample_rate;
        report_.corrected = false;
        report_.out_of_tolerance = false;
        if (!have_started_at_ || audio_buffer_.empty() || config_.sample_rate <= 0) return;

        // Measured whether or not the guard corrects, so a deviation is visible
        // in the log without having to enable anything.
        double elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started_at_).count();
        if (elapsed <= 0.0) return;
        report_.measured_rate = static_cast<double>(audio_buffer_.size()) / elapsed;
        report_.ratio = report_.measured_rate / config_.sample_rate;
        report_.out_of_tolerance = std::fabs(report_.ratio - 1.0) > kRateTolerance;
        if (!config_.rate_guard || !report_.out_of_tolerance) return;

        from_rate = static_cast<int>(std::lround(report_.measured_rate));
        corrected = audio_buffer_;
    }
    if (from_rate <= 0 || from_rate == config_.sample_rate) return;

    // Resample from the rate the samples truly arrived at back to the nominal
    // rate, which restores real-time duration and pitch without the caller
    // having to know the device was misbehaving.
    std::string make_error;
    auto resampler = makeAudioResampler(from_rate, config_.sample_rate, make_error);
    if (!resampler) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "Audio rate deviation could not be corrected: " + make_error;
        return;
    }
    std::vector<int16_t> resampled;
    std::string error;
    resampled.reserve(corrected.size() + 1024);
    if (!resampler->resample(corrected.data(), corrected.size(), resampled, error) || resampled.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "Audio rate deviation could not be corrected: " + error;
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    audio_buffer_ = std::move(resampled);
    report_.corrected = true;
}

}
