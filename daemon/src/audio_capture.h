#pragma once

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/types.h>
#endif

namespace saxon {

struct AudioCaptureConfig {
    int sample_rate = 16000;
    int channels = 1;
    std::string format = "s16";
    std::string ffmpeg_path = "ffmpeg";
    std::string input_device;
};

class AudioCapture {
public:
    explicit AudioCapture(const AudioCaptureConfig& config);
    ~AudioCapture();

    bool startCapture();
    void stopCapture();
    bool isCapturing() const;

    // Point the next capture at a different microphone. Takes effect on the
    // next startCapture, so a change never interrupts audio in progress.
    void setInputDevice(const std::string& input_device);
    std::string getInputDevice() const;

    std::vector<int16_t> getCapturedAudio() const;
    void clearCapturedAudio();
    std::string getLastError() const;

private:
    bool spawnFFmpeg();
    void killFFmpeg();
    void readAudioData();

    AudioCaptureConfig config_;
    // Serialize lifecycle calls separately so the reader can finish while stop waits.
    std::mutex lifecycle_mutex_;
    mutable std::mutex mutex_;
    std::condition_variable capture_changed_;
    std::vector<int16_t> audio_buffer_;
    bool capturing_ = false;
    bool stop_requested_ = false;
    std::string last_error_;

#ifndef _WIN32
    pid_t ffmpeg_pid_ = -1;
    int ffmpeg_stdout_ = -1;
    int ffmpeg_stderr_ = -1;
#endif
    std::unique_ptr<std::thread> read_thread_;
};

}
