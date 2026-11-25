#include "audio/audio_capture.h"

#include "audio/audio_device.h"
#include "audio/audio_resampler.h"
#include "audio/coreaudio_capture.h"
#include "audio/ffmpeg_capture.h"
#include "audio/microphone_permission.h"

#include <cmath>
#include <thread>
#include <utility>

namespace saxon {

namespace {

// Prefetching the samples sink keeps the append off the capture thread's hot
// path, so a slow consumer does not stall the device callback.
constexpr size_t kSamplesReserveBytes = 1 << 20;

std::string defaultInputDeviceUID() {
    for (const auto& device : listAudioInputDevices()) {
        if (device.is_default) return device.id;
    }
    return {};
}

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
    warm_monitor_ = std::thread([this] { warmMonitorLoop(); });
}

AudioCapture::~AudioCapture() {
    shutdown();
}

bool AudioCapture::startCapture() {
    const auto requested_at = AudioCaptureTimeline::Clock::now();
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    const bool backend_was_running = backend_ && backend_->isRunning();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A duplicate start on a live recording preserves its samples and timing.
        if (capturing_ && backend_was_running) return true;
        timeline_.begin(requested_at);
        diagnostics_input_device_ = config_.input_device_uid;
        capturing_ = true;
        audio_buffer_.clear();
        audio_buffer_.reserve(kSamplesReserveBytes / sizeof(int16_t));
        last_error_.clear();
        report_ = AudioRateReport{};
        report_.nominal_rate = config_.sample_rate;
        started_at_ = requested_at;
        have_started_at_ = true;
    }

    // A warm CoreAudio stream stays attached to the device while idle, but
    // should only convert samples once a recording has actually begun.
    if (backend_) backend_->setSampleProcessingEnabled(true);

    // A warm backend is already reading the device. Reusing it avoids the
    // hardware wake-up delay; its earlier idle samples were discarded.
    if (!backend_was_running && !startBackend()) {
        if (backend_) backend_->setSampleProcessingEnabled(false);
        std::lock_guard<std::mutex> lock(mutex_);
        capturing_ = false;
        timeline_.finish(AudioCaptureTimeline::Clock::now(), true);
        return false;
    }

    const auto backend_started_at = backend_was_running
        ? requested_at : AudioCaptureTimeline::Clock::now();

    {
        std::unique_lock<std::mutex> lock(mutex_);
        started_at_ = backend_started_at;
        // For a pre-warmed stream, timing begins at the dictation request.
        timeline_.backendStarted(backend_started_at);
        // Report immediate device/permission errors without waiting indefinitely
        // for first audio: macOS can keep the backend alive while the permission
        // prompt is open.
        if (!backend_was_running) capture_changed_.wait_for(lock, std::chrono::milliseconds(200), [this] {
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
    const bool was_capturing = [&] {
        std::lock_guard<std::mutex> lock(mutex_);
        return capturing_;
    }();
    if (!was_capturing) return;
    const bool failed = !backend_->isRunning() && !backend_->lastError().empty();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Backend shutdown can drain final buffers. Keep counting them without
        // reporting an intentionally stopped device as an unexpected failure.
        timeline_.beginStop(failed);
    }
    bool keep_warm = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        keep_warm = keep_warm_;
    }
    if (keep_warm) backend_->setSampleProcessingEnabled(false);
    if (!keep_warm) backend_->stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        timeline_.finish(AudioCaptureTimeline::Clock::now(), failed);
        // Stop accepting idle frames before rate correction/copying, while
        // leaving the backend itself alive when warm mode is enabled.
        capturing_ = false;
    }
    applyRateGuard();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        have_started_at_ = false;
    }
    capture_changed_.notify_all();
}

bool AudioCapture::setKeepWarm(bool enabled, std::string* error) {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    bool capturing = false;
    bool currently_warm = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capturing = capturing_;
        currently_warm = keep_warm_;
    }
    if (capturing) {
        if (error) *error = "Finish the active recording before changing Keep Mic Warm";
        return false;
    }
    if (enabled == currently_warm) return true;
    if (enabled) {
        if (backend_name_ != "coreaudio") {
            if (error) *error = "Keep Mic Warm requires the native CoreAudio microphone backend";
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            keep_warm_ = true;
        }
        if (backend_) backend_->setSampleProcessingEnabled(false);
        if (!backend_->isRunning() && !startBackend() && error) {
            // The preference remains enabled and the recovery monitor retries
            // when an input device returns or CoreAudio recovers.
            std::lock_guard<std::mutex> lock(mutex_);
            *error = last_error_;
        }
        warm_monitor_changed_.notify_all();
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        keep_warm_ = false;
    }
    if (backend_) backend_->stop();
    warm_monitor_changed_.notify_all();
    return true;
}

bool AudioCapture::keepWarmEnabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return keep_warm_;
}

bool AudioCapture::keepWarmActive() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return keep_warm_ && backend_ && backend_->isRunning();
}

void AudioCapture::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutting_down_ = true;
        keep_warm_ = false;
    }
    warm_monitor_changed_.notify_all();
    if (warm_monitor_.joinable()) warm_monitor_.join();

    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (backend_) backend_->stop();
    std::lock_guard<std::mutex> lock(mutex_);
    capturing_ = false;
}

bool AudioCapture::startBackend() {
    if (!backend_) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "No audio capture backend is available on this system";
        return false;
    }
    CaptureSampleSink sink = [this](const int16_t* samples, size_t count) {
        onSamples(samples, count);
    };
    const bool started = backend_->start(config_, sink);
    const auto now = AudioCaptureTimeline::Clock::now();
    const std::string active_uid = config_.input_device_uid.empty()
        ? defaultInputDeviceUID() : config_.input_device_uid;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started) {
        last_error_ = backend_->lastError();
        active_device_uid_.clear();
        return false;
    }
    last_error_.clear();
    active_device_uid_ = active_uid;
    warm_started_at_ = now;
    last_sample_at_ = now;
    return true;
}

void AudioCapture::warmMonitorLoop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            warm_monitor_changed_.wait(lock, [this] { return shutting_down_ || keep_warm_; });
            if (shutting_down_) return;
            if (warm_monitor_changed_.wait_for(lock, std::chrono::seconds(2), [this] {
                    return shutting_down_ || !keep_warm_;
                })) {
                if (shutting_down_) return;
                continue;
            }
        }
        restartWarmBackendIfNeeded();
    }
}

void AudioCapture::restartWarmBackendIfNeeded() {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    std::string selected_uid;
    std::string active_uid;
    AudioCaptureTimeline::Clock::time_point last_sample;
    AudioCaptureTimeline::Clock::time_point started;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!keep_warm_ || capturing_ || shutting_down_) return;
        selected_uid = config_.input_device_uid;
        active_uid = active_device_uid_;
        last_sample = last_sample_at_;
        started = warm_started_at_;
    }
    const std::string expected_uid = selected_uid.empty()
        ? defaultInputDeviceUID() : selected_uid;
    const auto now = AudioCaptureTimeline::Clock::now();
    const bool running = backend_ && backend_->isRunning();
    if (microphoneAuthorization() != MicrophoneAuthorization::authorized) {
        if (running) backend_->stop();
        return;
    }
    const bool changed_device = !expected_uid.empty() && expected_uid != active_uid;
    const auto last_audio = now - last_sample;
    const auto session_age = now - started;
    const bool stalled = running && session_age > std::chrono::seconds(15) &&
        last_audio > std::chrono::seconds(15);
    if (running && !changed_device && !stalled) return;

    if (backend_) backend_->stop();
    if (!startBackend()) {
        // Keep the desired setting on. This monitor retries in two seconds and
        // recovers automatically when an unplugged device comes back.
        return;
    }
}

bool AudioCapture::isCapturing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    // Keep-warm owns an open backend while idle; report only an actual dictation
    // capture to streaming consumers.
    return capturing_ && backend_ && backend_->isRunning();
}

void AudioCapture::setInputDevice(const std::string& device_id) {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    bool restart_warm = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_.input_device_uid = device_id;
        // FFmpeg's avfoundation input takes a device name, not an id, so the
        // name is resolved here rather than being stored as the id.
        config_.input_device = avfoundationInputSpec(device_id);
        restart_warm = keep_warm_ && !capturing_;
    }
    if (restart_warm && backend_) {
        backend_->stop();
        startBackend();
    }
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
        last_sample_at_ = received_at;
        // Keep Mic Warm consumes audio only to keep the hardware path active.
        // Nothing captured while idle enters the recording buffer or timeline.
        if (!capturing_) return;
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
