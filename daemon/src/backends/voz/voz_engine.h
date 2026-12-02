#pragma once

#include "backends/transcription_backend.h"

#include "audio/audio_capture.h"



#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saxon {

// Hosts the Voz speech recognizer in the vozd Swift helper and
// supervises it over pipes. Voz is a Swift actor API backed by
// Core ML on the Neural Engine, so it cannot be linked into this
// C++ daemon; the helper owns the model session and the daemon
// drives it with JSON Lines, the same arrangement the FFmpeg
// capture backend uses.
class VozEngine : public TranscriptionBackend, public StreamingBackend {
public:
    TranscriptionResult transcribe(const std::vector<int16_t>& samples,
                                   const TranscriptionOptions& options) override {
        return transcribe(samples, options.sample_rate);
    }
    explicit VozEngine(AudioCapture& capture);
    ~VozEngine();

    VozEngine(const VozEngine&) = delete;
    VozEngine& operator=(const VozEngine&) = delete;

    // The helper binary this engine supervises. Set before the
    // first use; the daemon passes the one beside its own binary.
    void setHelperPath(const std::string& path);

    // What the daemon can tell without starting anything: the
    // helper binary on disk, and the model in the shared cache.
    struct Availability {
        bool helper_present = false;
        bool model_downloaded = false;
    };
    Availability availability() const;

    // Load only: no audio, inference, or download. Lifecycle operations are
    // serialized by the daemon, including its idle maintenance pass.
    bool loadModel(std::string* error);
    bool isModelLoaded() const { return helper_alive_.load() && model_loaded_.load(); }
    bool isLoading() const { return loading_.load(); }
    void unloadModel();
    void resetInactivityTimer();
    void checkInactivityTimeout(std::chrono::seconds timeout);

    // One-shot transcription of a whole recording. The helper is
    // started on demand and kept warm between calls.
    TranscriptionResult transcribe(const std::vector<int16_t>& samples,
                                   int sample_rate);

    // Fetch the model ahead of time, so the first dictation does
    // not pay for it. `progress` receives 0..1.
    bool downloadModel(std::string* error,
                       std::function<void(double)> progress = nullptr);
    // Remove only the Voz model subtree from its configured SDK cache.
    bool deleteModel(std::string* error);

    // Live transcription. Audio is appended as it is captured and
    // settled words are sent to the session as they stop changing;
    // finish commits the tail over the whole
    // recording.
    bool startStreaming(const TranscriptionOptions& options, TextSink sink,
                        std::string* error) override;
    void requestStop() override { stopping_.store(true); }
    void stopPumping() override { stopStreaming(); }
    void cancelStreaming() override;
    bool isStreaming() const { return streaming_.load(); }
    // Stops appending audio; the session itself is ended by
    // finishStreaming, which runs the final pass.
    void stopStreaming();
    void finishStreaming(const std::vector<int16_t>& recording) override;
    std::string lastError() const override;

    // Retire the helper (daemon shutdown, engine switch).
    void shutdown();

private:
    using Clock = std::chrono::steady_clock;
    using ProgressCallback = std::function<void(double)>;

    // One response from the helper, as far as the daemon reads it.
    struct Response {
        bool ok = false;
        std::string op;
        std::string error;
        std::string text;
        double duration = 0;
        double processing_time = 0;
    };

    // Requires mutex_ held.
    bool ensureHelperLocked();
    bool spawnHelperLocked();
    void killHelperLocked();

    void readOutput(int stdout_fd, int stderr_fd, pid_t pid,
                    uint64_t generation);
    void handleLine(const std::string& line);
    void handleLiveUpdate(const std::string& committed);

    bool sendRequest(const std::string& line, Response* response,
                     std::chrono::milliseconds timeout);
    bool waitResponse(Response* response, std::chrono::milliseconds timeout);
    bool writeLine(const std::string& line);
    bool writeRaw(const int16_t* samples, size_t count);

    void pumpLoop();
    void appendAudio(const std::vector<int16_t>& audio);

    AudioCapture& capture_;

    // Serializes lifecycle changes and everything that touches the
    // helper's file descriptors. Mutable because the const
    // accessors read state it guards.
    mutable std::mutex mutex_;
    // Only guards helper_path_, which is assigned once before
    // the engine is used and read by status polls.
    mutable std::mutex path_mutex_;
    std::string helper_path_;
    pid_t helper_pid_ = -1;
    int stdin_fd_ = -1;
    bool helper_started_ = false;
    // Bumped on every spawn, so a reader draining a retired
    // helper cannot mark its replacement as dead.
    uint64_t generation_ = 0;
    std::atomic<bool> helper_alive_{false};
    std::atomic<bool> model_loaded_{false};
    std::atomic<bool> loading_{false};
    std::atomic<bool> streaming_{false};
    std::atomic<bool> stopping_{false};

    // Streaming state.
    int sample_rate_ = 16000;
    size_t chunk_samples_ = 16000;
    size_t next_sample_offset_ = 0;
    // Lifecycle-thread only: an unfinished helper session must be retired on
    // cancellation so its asynchronous updates cannot enter the next session.
    bool live_session_open_ = false;
    // Serialize reader callbacks with cancellation; no callback survives cancel.
    std::mutex sink_mutex_;
    TextSink sink_;
    std::string recognized_text_;
    std::string last_error_;

    std::atomic<int> next_id_{1};

    // Response delivery between the reader thread and the caller.
    std::mutex response_mutex_;
    std::condition_variable response_cv_;
    bool response_ready_ = false;
    Response response_;

    // Download progress, forwarded from the reader thread.
    std::mutex progress_mutex_;
    ProgressCallback progress_callback_;

    // Serializes writes to the helper's stdin.
    std::mutex write_mutex_;

    // The daemon checks both backends together, under its operation locks.
    Clock::time_point last_activity_ = Clock::now();

    std::thread pump_thread_;
    // One per helper spawn; each owns its pipe ends and joins at
    // shutdown.
    std::vector<std::thread> reader_threads_;
};

} // namespace saxon
