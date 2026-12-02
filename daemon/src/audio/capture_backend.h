#pragma once

#include <cstdint>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace saxon {

struct AudioCaptureConfig {
    int sample_rate = 16000;
    int channels = 1;
    std::string format = "s16";
    std::string ffmpeg_path = "ffmpeg";
    // avfoundation input spec ("":name) used by the FFmpeg backend.
    std::string input_device;
    // CoreAudio device UID used by the Core Audio backend. Empty follows the
    // system default, matching the FFmpeg backend's empty-spec behaviour.
    std::string input_device_uid;
    // "coreaudio" (default) or "ffmpeg".
    std::string backend = "coreaudio";
    // Whether to measure the delivered sample rate against the wall clock and
    // correct it. Off by default; see AudioCapture for what it costs.
    bool rate_guard = false;
};

// Receives mono 16-bit samples at the configured sample rate. Called from the
// backend's capture thread, so implementations must not block for long.
using CaptureSampleSink = std::function<void(const int16_t*, size_t, uint64_t)>;

class CaptureBackend {
public:
    virtual ~CaptureBackend() = default;

    // Begins capture. Returns false with `lastError()` set on failure.
    virtual bool start(const AudioCaptureConfig& config, const CaptureSampleSink& sink) = 0;
    // Allow an already-open backend to stop doing sample conversion while it
    // remains warm and idle. Backends that cannot separate device ownership
    // from processing may ignore this hint.
    virtual void setSampleProcessingEnabled(bool enabled) { (void)enabled; }
    // Time of the most recent hardware callback, even if sample conversion is
    // disabled while the stream remains warm. Other backends may not expose it.
    virtual std::chrono::steady_clock::time_point lastInputCallbackAt() const { return {}; }
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual std::string lastError() const = 0;
};

// Core Audio AudioUnit capture. The default backend on Apple platforms.
std::unique_ptr<CaptureBackend> makeCoreAudioCapture();

// FFmpeg/avfoundation capture, kept as a fallback for systems where the audio
// unit cannot be opened.
std::unique_ptr<CaptureBackend> makeFFmpegCapture();

}
