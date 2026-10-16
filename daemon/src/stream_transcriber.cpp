#include "stream_transcriber.h"
#include "text_injector.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace saxon {
namespace {
struct Word {
    std::string key;
    size_t end;
};

std::string trim(std::string text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    text.erase(0, start);
    text.erase(text.find_last_not_of(" \t\r\n") + 1);
    return text;
}

std::vector<Word> words(const std::string& text) {
    std::vector<Word> result;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        const size_t start = i;
        while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i == start) break;
        std::string key;
        for (size_t j = start; j < i; ++j) {
            const auto c = static_cast<unsigned char>(text[j]);
            if (!std::ispunct(c)) key += static_cast<char>(std::tolower(c));
        }
        result.push_back({key, i});
    }
    return result;
}
}

std::string newlyCommittedText(const std::string& previous, const std::string& hypothesis,
                               bool sliding_window) {
    const std::string current = trim(hypothesis);
    if (current.empty()) return {};
    if (previous.empty()) return current;
    if (current.compare(0, previous.size(), previous) == 0) return current.substr(previous.size());
    if (!sliding_window && previous.compare(0, current.size(), current) == 0) return {};

    const auto old_words = words(previous);
    const auto new_words = words(current);
    // Align the previous hypothesis with a prefix of the new one. Substitutions
    // are revisions of text already delivered, not permission to type it twice.
    // A sliding window may drop old leading words at no cost. Positive match
    // scores retain a substantial overlap instead of preferring an empty match.
    std::vector<int> row(new_words.size() + 1), next(row.size());
    for (size_t j = 0; j < row.size(); ++j) row[j] = -2 * static_cast<int>(j);
    for (size_t i = 1; i <= old_words.size(); ++i) {
        next[0] = sliding_window ? 0 : -2 * static_cast<int>(i);
        for (size_t j = 1; j < row.size(); ++j) {
            const bool match = old_words[i - 1].key == new_words[j - 1].key;
            next[j] = std::max({row[j - 1] + (match ? 3 : -2), row[j] - 2, next[j - 1] - 2});
        }
        row.swap(next);
    }
    size_t boundary = 0;
    for (size_t j = 1; j < row.size(); ++j) {
        if (row[j] >= row[boundary]) boundary = j;
    }
    if (!boundary || (sliding_window && row[boundary] <= 0)) return {};
    return current.substr(new_words[boundary - 1].end);
}

StreamTranscriber::StreamTranscriber(WhisperEngine& engine, AudioCapture& capture)
    : engine_(engine), capture_(capture) {}
StreamTranscriber::~StreamTranscriber() { stop(); }

bool StreamTranscriber::start(const WhisperConfig& whisper, const OutputModeConfig& output,
                              int sample_rate, std::string* error) {
    if (streaming_.load()) {
        if (error) *error = "A stream is already running";
        return false;
    }
    std::string reason;
    if (!TextInjector::isAvailable(&reason)) {
        if (error) *error = reason;
        return false;
    }
    if (output.output_mode != "stream") {
        if (error) *error = "Streaming is not selected as the output mode";
        return false;
    }
    const int rate = sample_rate > 0 ? sample_rate : 16000;
    if (!engine_.startStreaming(rate, whisper.language, whisper.temperature, whisper.max_tokens)) {
        if (error) *error = "Whisper streaming needs a loaded model and 16000 Hz audio";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::lock_guard<std::mutex> status_lock(status_mutex_);
        hypothesis_.clear();
        window_start_ms_ = 0;
        last_error_.clear();
        next_sample_offset_ = 0;
        sample_rate_ = rate;
        chunk_samples_ = rate * std::clamp(output.stream_chunk_ms, 200, 5000) / 1000;
    }
    passes_.store(0);
    if (!typing_.start(error)) {
        engine_.stopStreaming();
        return false;
    }
    stopping_.store(false);
    streaming_.store(true);
    try { thread_ = std::thread(&StreamTranscriber::run, this); }
    catch (...) { stop(); throw; }
    return true;
}

void StreamTranscriber::requestStop() { stopping_.store(true); }
void StreamTranscriber::stopPumping() {
    requestStop();
    if (thread_.joinable()) thread_.join();
}
void StreamTranscriber::stop() {
    requestStop();
    typing_.cancel();
    stopPumping();
    engine_.stopStreaming();
    streaming_.store(false);
}

StreamPass StreamTranscriber::pump(bool final_pass) {
    return pump(capture_.getCapturedAudio(), final_pass);
}

StreamPass StreamTranscriber::pump(const std::vector<int16_t>& samples, bool final_pass) {
    std::lock_guard<std::mutex> lock(mutex_);
    StreamPass result;
    result.total = typedText();
    result.error = lastError();
    if (!result.error.empty() || !engine_.isStreaming() || samples.empty()) {
        if (final_pass) typing_.finish();
        result.total = typedText();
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
                    if (!typing_.enqueue(delta, &error))
                        throw std::runtime_error(error.empty() ? "The typing shortcut could not be sent" : error);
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
    // F5 release drains the final letters before reporting delivery/history as
    // complete. The microphone and decoder worker have already stopped.
    if (final_pass) typing_.finish();
    result.total = typedText();
    result.error = lastError();
    if (!result.error.empty()) requestStop();
    return result;
}

void StreamTranscriber::run() {
    while (!stopping_.load()) {
        size_t target;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            target = next_sample_offset_ + static_cast<size_t>(chunk_samples_);
        }
        capture_.waitForSampleCount(target, std::chrono::milliseconds(100));
        if (stopping_.load()) break;
        if (!typing_.lastError().empty()) { requestStop(); break; }
        const size_t available = capture_.capturedSampleCount();
        if (available < target && capture_.isCapturing()) continue;
        if (!available) break;
        pump(false);
        if (!capture_.isCapturing()) break;
    }
}

std::string StreamTranscriber::typedText() const {
    return typing_.typedText();
}
std::string StreamTranscriber::lastError() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return last_error_.empty() ? typing_.lastError() : last_error_;
}
}
