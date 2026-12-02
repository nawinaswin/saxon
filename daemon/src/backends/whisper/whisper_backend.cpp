#include "backends/whisper/whisper_backend.h"
#include "backends/recognition_delta.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace saxon {
namespace {
std::string trim(std::string text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    text.erase(0, start);
    text.erase(text.find_last_not_of(" \t\r\n") + 1);
    return text;
}

}

WhisperBackend::WhisperBackend(WhisperEngine& engine, AudioCapture& capture)
    : engine_(engine), capture_(capture) {}
WhisperBackend::~WhisperBackend() { stop(); }

bool WhisperBackend::startStreaming(const TranscriptionOptions& options, TextSink sink,
                                       std::string* error) {
    if (streaming_.load()) {
        if (error) *error = "A stream is already running";
        return false;
    }
    const int rate = options.sample_rate > 0 ? options.sample_rate : 16000;
    if (!engine_.startStreaming(rate, options.language, options.temperature, options.max_tokens)) {
        if (error) *error = "Whisper streaming needs a loaded model and 16000 Hz audio";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::lock_guard<std::mutex> status_lock(status_mutex_);
        hypothesis_.clear();
        sink_ = std::move(sink);
        recognized_.clear();
        window_start_ms_ = 0;
        last_error_.clear();
        next_sample_offset_ = 0;
        sample_rate_ = rate;
        chunk_samples_ = rate * std::clamp(options.chunk_ms, 200, 5000) / 1000;
    }
    passes_.store(0);
    stopping_.store(false);
    streaming_.store(true);
    try { thread_ = std::thread(&WhisperBackend::run, this); }
    catch (...) { stop(); throw; }
    return true;
}

void WhisperBackend::requestStop() { stopping_.store(true); }
void WhisperBackend::stopPumping() {
    requestStop();
    if (thread_.joinable()) thread_.join();
}
void WhisperBackend::stop() {
    requestStop();
    stopPumping();
    engine_.stopStreaming();
    sink_ = {};
    streaming_.store(false);
}

StreamPass WhisperBackend::pump(bool final_pass) {
    return pump(capture_.getCapturedAudio(), final_pass);
}

StreamPass WhisperBackend::pump(const std::vector<int16_t>& samples, bool final_pass) {
    std::lock_guard<std::mutex> lock(mutex_);
    StreamPass result;
    result.total = recognizedText();
    result.error = lastError();
    if (!result.error.empty() || !engine_.isStreaming() || samples.empty()) {
        result.total = recognizedText();
        result.error = lastError();
        return result;
    }
    try {
        // Drain backlog in overlapping windows too, so a slow decoder or F5
        // release cannot silently skip audio older than the latest window.
        const size_t stride = static_cast<size_t>(sample_rate_) * WhisperEngine::kStreamWindowMs / 2000;
        size_t consumed = std::min(next_sample_offset_, samples.size());
        do {
            const size_t end = std::min(samples.size(), consumed + stride);
            const bool last = final_pass && end == samples.size();
            auto segments = engine_.pumpStreaming(samples.data(), end, last);
            ++passes_;
            next_sample_offset_ = end;
            consumed = end;
            std::string hypothesis;
            for (const auto& segment : segments) hypothesis += segment.text;
            hypothesis = trim(hypothesis);
            // Short windows often acquire provisional sentence punctuation.
            // Deliver words immediately; keep that punctuation when it becomes
            // internal to a longer hypothesis, or at the final pass.
            if (!last) {
                while (!hypothesis.empty() && std::string(".,!?;: ").find(hypothesis.back()) != std::string::npos)
                    hypothesis.pop_back();
            }
            if (!hypothesis.empty()) {
                const int64_t window_start = segments.front().window_start_ms;
                const auto delta = newlyCommittedText(hypothesis_, hypothesis, window_start > window_start_ms_);
                if (!delta.empty()) {
                    std::string error;
                    if (!sink_ || !sink_(delta, &error))
                        throw std::runtime_error(error.empty() ? "The recognition update was not accepted" : error);
                    {
                        std::lock_guard<std::mutex> status_lock(status_mutex_);
                        recognized_ += delta;
                    }
                    result.delta += delta;
                    result.queued = true;
                    hypothesis_ = hypothesis;
                    window_start_ms_ = window_start;
                }
            }
        } while (consumed < samples.size());
    } catch (const std::exception& error) {
        result.error = error.what();
        {
            std::lock_guard<std::mutex> status_lock(status_mutex_);
            last_error_ = result.error;
        }
        requestStop();
    }
    result.total = recognizedText();
    result.error = lastError();
    if (!result.error.empty()) requestStop();
    return result;
}

void WhisperBackend::run() {
    std::vector<int16_t> observed_audio;
    while (!stopping_.load()) {
        size_t target;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const size_t initial_chunk = static_cast<size_t>(sample_rate_) * 300 / 1000;
            const size_t chunk = next_sample_offset_ == 0
                ? std::min(static_cast<size_t>(chunk_samples_), std::max<size_t>(initial_chunk, 1))
                : static_cast<size_t>(chunk_samples_);
            target = next_sample_offset_ + chunk;
        }
        capture_.waitForSampleCount(target, std::chrono::milliseconds(100));
        if (stopping_.load()) break;
        const size_t available = capture_.capturedSampleCount();
        if (available < target && capture_.isCapturing()) continue;
        if (!available) break;
        auto new_audio = capture_.copyCapturedAudioFrom(observed_audio.size());
        observed_audio.insert(observed_audio.end(), new_audio.begin(), new_audio.end());
        if (!observed_audio.empty()) pump(observed_audio, false);
        if (!capture_.isCapturing()) break;
    }
}

std::string WhisperBackend::recognizedText() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return recognized_;
}
std::string WhisperBackend::lastError() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return last_error_;
}
}
