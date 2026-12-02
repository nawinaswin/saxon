#include "audio/audio_capture.h"

#include "audio/audio_device.h"
#include "audio/audio_resampler.h"
#include "audio/coreaudio_capture.h"
#include "audio/ffmpeg_capture.h"
#include "audio/microphone_permission.h"

#include <cmath>
#include <algorithm>
#include <cstring>
#include <thread>
#include <utility>

namespace saxon {

namespace {

// Prefetching the samples sink keeps the append off the capture thread's hot
// path, so a slow consumer does not stall the device callback.
constexpr size_t kSamplesReserveBytes = 1 << 20;
constexpr int kPreRollSeconds = 2;

std::string defaultInputDeviceUID() {
    for (const auto& device : listAudioInputDevices()) {
        if (device.is_default) return device.id;
    }
    return {};
}

}

AudioCapture::AudioCapture(const AudioCaptureConfig& config) : config_(config) {
    pre_roll_buffer_.resize(static_cast<size_t>(std::max(config_.sample_rate, 1)) * kPreRollSeconds);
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

bool AudioCapture::startCapture(uint64_t key_down_timestamp_ns) {
    const auto requested_at = AudioCaptureTimeline::Clock::now();
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    const bool backend_was_running = backend_ && backend_->isRunning();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A duplicate start on a live recording preserves its samples and timing.
        if (capturing_ && backend_was_running) return true;
        timeline_.begin(requested_at, key_down_timestamp_ns);
        diagnostics_input_device_ = config_.input_device_uid;
        capturing_ = true;
        recording_start_timestamp_ns_ = key_down_timestamp_ns;
        audio_buffer_.clear();
        audio_buffer_.reserve(kSamplesReserveBytes / sizeof(int16_t));
        last_error_.clear();
        report_ = AudioRateReport{};
        report_.nominal_rate = config_.sample_rate;
        started_at_ = requested_at;
        have_started_at_ = true;
        appendPreRollLocked(key_down_timestamp_ns, requested_at);
    }

    // A warm CoreAudio stream already maintains a two-second preroll window;
    // otherwise start conversion when recording begins.
    if (backend_) backend_->setSampleProcessingEnabled(true);

    // A warm backend is already reading the device. Reusing it avoids the
    // hardware wake-up delay, and the preroll is trimmed to the key-down time.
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
    // Warm mode keeps collecting into a fixed two-second preroll ring. Only
    // that ring is retained while idle; samples before the next key press are
    // trimmed away when a recording begins.
    if (keep_warm) backend_->setSampleProcessingEnabled(true);
    if (!keep_warm) backend_->stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        timeline_.finish(AudioCaptureTimeline::Clock::now(), failed);
        // Stop accepting idle frames before rate correction/copying, while
        // leaving the backend itself alive when warm mode is enabled.
        capturing_ = false;
        recording_start_timestamp_ns_ = 0;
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
        if (backend_) backend_->setSampleProcessingEnabled(true);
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
    if (backend_) backend_->setSampleProcessingEnabled(false);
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
    CaptureSampleSink sink = [this](const int16_t* samples, size_t count, uint64_t first_sample_time_ns) {
        onSamples(samples, count, first_sample_time_ns);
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
    AudioCaptureTimeline::Clock::time_point started;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!keep_warm_ || capturing_ || shutting_down_) return;
        selected_uid = config_.input_device_uid;
        active_uid = active_device_uid_;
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
    const auto session_age = now - started;
    const auto last_callback = backend_ ? backend_->lastInputCallbackAt()
                                       : AudioCaptureTimeline::Clock::time_point{};
    const bool callback_stalled = last_callback == AudioCaptureTimeline::Clock::time_point{} ||
        now - last_callback > std::chrono::seconds(15);
    const bool stalled = running && session_age > std::chrono::seconds(15) && callback_stalled;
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

std::vector<int16_t> AudioCapture::copyCapturedAudioFrom(size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (offset >= audio_buffer_.size()) return {};
    return std::vector<int16_t>(audio_buffer_.begin() + static_cast<std::ptrdiff_t>(offset),
                                audio_buffer_.end());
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

void AudioCapture::onSamples(const int16_t* samples, size_t count, uint64_t first_sample_time_ns) {
    if (count == 0) return;
    const auto received_at = AudioCaptureTimeline::Clock::now();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!capturing_) {
            if (keep_warm_) retainPreRollLocked(samples, count, first_sample_time_ns);
            return;
        }
        size_t offset = 0;
        if (recording_start_timestamp_ns_ > 0 && first_sample_time_ns > 0 &&
            first_sample_time_ns < recording_start_timestamp_ns_) {
            const uint64_t delta_ns = recording_start_timestamp_ns_ - first_sample_time_ns;
            const uint64_t numerator = delta_ns * static_cast<uint64_t>(std::max(config_.sample_rate, 1));
            offset = static_cast<size_t>((numerator + 999'999'999ULL) / 1'000'000'000ULL);
            if (offset >= count) return;
            first_sample_time_ns += static_cast<uint64_t>(offset) * 1'000'000'000ULL /
                static_cast<uint64_t>(std::max(config_.sample_rate, 1));
            samples += offset;
            count -= offset;
        }
        // No logging, formatting, or extra worker thread on the audio callback.
        timeline_.received(count, received_at, first_sample_time_ns, config_.sample_rate);
        const size_t required = audio_buffer_.size() + count;
        if (required > audio_buffer_.capacity()) {
            const size_t capacity = audio_buffer_.capacity();
            const size_t max_capacity = audio_buffer_.max_size();
            const size_t geometric = capacity > max_capacity / 2
                ? required : std::max<size_t>(capacity * 2, 4096);
            audio_buffer_.reserve(std::max(required, geometric));
        }
        audio_buffer_.insert(audio_buffer_.end(), samples, samples + count);
    }
    capture_changed_.notify_all();
}

void AudioCapture::popOldestPreRollSegmentLocked() {
    if (pre_roll_segment_count_ == 0) return;
    const auto& oldest = pre_roll_segments_[pre_roll_segment_head_];
    pre_roll_sample_count_ -= std::min(pre_roll_sample_count_, oldest.count);
    pre_roll_segment_head_ = (pre_roll_segment_head_ + 1) % kPreRollSegmentCapacity;
    --pre_roll_segment_count_;
}

void AudioCapture::retainPreRollLocked(const int16_t* samples, size_t count,
                                       uint64_t first_sample_time_ns) {
    const size_t capacity = pre_roll_buffer_.size();
    const size_t rate = static_cast<size_t>(std::max(config_.sample_rate, 1));
    if (capacity == 0 || first_sample_time_ns == 0) return;
    if (count > capacity) {
        const size_t discard = count - capacity;
        samples += discard;
        count = capacity;
        first_sample_time_ns += static_cast<uint64_t>(discard) * 1'000'000'000ULL / rate;
    }

    size_t samples_to_discard = pre_roll_sample_count_ + count > capacity
        ? pre_roll_sample_count_ + count - capacity : 0;
    while (samples_to_discard > 0 && pre_roll_segment_count_ > 0) {
        auto& oldest = pre_roll_segments_[pre_roll_segment_head_];
        if (samples_to_discard >= oldest.count) {
            samples_to_discard -= oldest.count;
            popOldestPreRollSegmentLocked();
        } else {
            oldest.buffer_start = (oldest.buffer_start + samples_to_discard) % capacity;
            oldest.first_sample_time_ns += static_cast<uint64_t>(samples_to_discard) * 1'000'000'000ULL / rate;
            oldest.count -= samples_to_discard;
            pre_roll_sample_count_ -= samples_to_discard;
            samples_to_discard = 0;
        }
    }
    while (pre_roll_segment_count_ >= kPreRollSegmentCapacity) popOldestPreRollSegmentLocked();

    const size_t first_copy = std::min(count, capacity - pre_roll_write_index_);
    std::copy_n(samples, first_copy, pre_roll_buffer_.begin() + static_cast<std::ptrdiff_t>(pre_roll_write_index_));
    if (first_copy < count) {
        std::copy_n(samples + first_copy, count - first_copy, pre_roll_buffer_.begin());
    }
    const size_t tail = (pre_roll_segment_head_ + pre_roll_segment_count_) % kPreRollSegmentCapacity;
    pre_roll_segments_[tail] = {first_sample_time_ns, pre_roll_write_index_, count};
    ++pre_roll_segment_count_;
    pre_roll_sample_count_ += count;
    pre_roll_write_index_ = (pre_roll_write_index_ + count) % capacity;
}

void AudioCapture::appendPreRollLocked(uint64_t key_down_timestamp_ns,
                                       AudioCaptureTimeline::Time requested_at) {
    const size_t capacity = pre_roll_buffer_.size();
    const uint64_t rate = static_cast<uint64_t>(std::max(config_.sample_rate, 1));
    if (key_down_timestamp_ns == 0 || capacity == 0) return;

    for (size_t index = 0; index < pre_roll_segment_count_; ++index) {
        const auto& segment = pre_roll_segments_[(pre_roll_segment_head_ + index) % kPreRollSegmentCapacity];
        const uint64_t duration_ns = static_cast<uint64_t>(segment.count) * 1'000'000'000ULL / rate;
        const uint64_t segment_end_ns = segment.first_sample_time_ns + duration_ns;
        if (segment_end_ns <= key_down_timestamp_ns) continue;
        size_t offset = 0;
        if (segment.first_sample_time_ns < key_down_timestamp_ns) {
            const uint64_t delta_ns = key_down_timestamp_ns - segment.first_sample_time_ns;
            offset = static_cast<size_t>((delta_ns * rate + 999'999'999ULL) / 1'000'000'000ULL);
        }
        if (offset >= segment.count) continue;
        size_t remaining = segment.count - offset;
        size_t read_index = (segment.buffer_start + offset) % capacity;
        uint64_t packet_start_ns = segment.first_sample_time_ns +
            static_cast<uint64_t>(offset) * 1'000'000'000ULL / rate;
        while (remaining > 0) {
            const size_t chunk = std::min(remaining, capacity - read_index);
            audio_buffer_.insert(audio_buffer_.end(), pre_roll_buffer_.begin() + static_cast<std::ptrdiff_t>(read_index),
                                 pre_roll_buffer_.begin() + static_cast<std::ptrdiff_t>(read_index + chunk));
            timeline_.received(chunk, requested_at, packet_start_ns, config_.sample_rate);
            packet_start_ns += static_cast<uint64_t>(chunk) * 1'000'000'000ULL / rate;
            remaining -= chunk;
            read_index = 0;
        }
    }
    pre_roll_segment_head_ = 0;
    pre_roll_segment_count_ = 0;
    pre_roll_sample_count_ = 0;
    pre_roll_write_index_ = 0;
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
