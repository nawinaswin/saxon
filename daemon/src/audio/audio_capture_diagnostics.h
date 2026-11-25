#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace saxon {

struct AudioCaptureDiagnostics {
    uint64_t session_id = 0;
    std::string backend;
    std::string input_device_uid;
    std::string health = "idle";
    bool backend_running = false;
    bool finished = false;
    double elapsed_ms = 0;
    std::optional<double> idle_before_start_ms;
    std::optional<double> backend_start_ms;
    std::optional<double> first_audio_ms;
    std::optional<double> last_audio_age_ms;
    double max_audio_gap_ms = 0;
    size_t received_samples = 0;
};

// Updated under AudioCapture's mutex. Explicit monotonic times make the health
// rules testable without opening a microphone or waiting for real time to pass.
class AudioCaptureTimeline {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    void begin(Time now) {
        ++session_id_;
        // A start request can queue while the preceding capture is stopping.
        idle_before_start_ms_ = ended_ ? std::optional<double>(std::max(0.0, milliseconds(now, *ended_)))
                                      : std::nullopt;
        requested_ = now;
        backend_started_.reset();
        first_audio_.reset();
        last_audio_.reset();
        ended_.reset();
        failed_ = false;
        stopping_ = false;
        max_gap_ms_ = 0;
        received_samples_ = 0;
    }

    void backendStarted(Time now) { backend_started_ = now; }

    void received(size_t count, Time now) {
        if (!requested_ || ended_ || count == 0) return;
        if (!first_audio_) first_audio_ = now;
        if (last_audio_) max_gap_ms_ = std::max(max_gap_ms_, milliseconds(now, *last_audio_));
        last_audio_ = now;
        received_samples_ += count;
    }

    void finish(Time now, bool failed) {
        if (!requested_ || ended_) return;
        ended_ = now;
        failed_ = failed;
    }

    void beginStop(bool failed) {
        if (!requested_ || ended_) return;
        stopping_ = true;
        failed_ = failed;
    }

    AudioCaptureDiagnostics snapshot(Time now, bool backend_running) const {
        AudioCaptureDiagnostics result;
        result.session_id = session_id_;
        result.backend_running = backend_running;
        result.finished = ended_.has_value();
        result.idle_before_start_ms = idle_before_start_ms_;
        if (!requested_) return result;

        const auto end = ended_.value_or(now);
        result.elapsed_ms = milliseconds(end, *requested_);
        if (backend_started_) result.backend_start_ms = milliseconds(*backend_started_, *requested_);
        if (first_audio_) result.first_audio_ms = milliseconds(*first_audio_, *requested_);
        if (last_audio_) result.last_audio_age_ms = milliseconds(end, *last_audio_);
        result.max_audio_gap_ms = std::max(max_gap_ms_, result.last_audio_age_ms.value_or(0));
        result.received_samples = received_samples_;

        if (failed_ || (!ended_ && !stopping_ && backend_started_ && !backend_running)) result.health = "failed";
        else if (ended_) result.health = "stopped";
        else if (stopping_) result.health = "stopping";
        else if (!backend_started_) result.health = "starting";
        else if (!first_audio_) result.health = "waiting_for_audio";
        else if (*result.last_audio_age_ms >= 2000) result.health = "stalled";
        else result.health = "streaming";
        return result;
    }

private:
    static double milliseconds(Time end, Time begin) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    }

    uint64_t session_id_ = 0;
    std::optional<Time> requested_, backend_started_, first_audio_, last_audio_, ended_;
    std::optional<double> idle_before_start_ms_;
    bool failed_ = false;
    bool stopping_ = false;
    double max_gap_ms_ = 0;
    size_t received_samples_ = 0;
};

}
