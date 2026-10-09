#include "stream_transcriber.h"

#include "text_injector.h"

#include <algorithm>
#include <limits>

namespace saxon {

std::string newlyCommittedText(const std::string& typed, const std::string& hypothesis) {
    // Whisper prefixes every segment with a space, while `typed` starts with
    // whatever the user was already writing. Comparing the two directly would be
    // off by one from the very first character, so the hypothesis is aligned with
    // its leading whitespace removed.
    std::string stable = hypothesis;
    size_t start = stable.find_first_not_of(" \t");
    if (start == std::string::npos) return {};
    stable.erase(0, start);

    size_t shared = 0;
    size_t limit = std::min(typed.size(), stable.size());
    while (shared < limit && typed[shared] == stable[shared]) ++shared;
    if (stable.size() <= shared) return {};

    std::string delta = stable.substr(shared);
    // Both sides then usually carry a space at the join, because whisper spaced
    // its segment and the text already typed ends where that space belongs. Left
    // alone that is a double space in the user's document at every segment
    // boundary.
    if (!delta.empty() && delta.front() == ' ' && !typed.empty() &&
        (typed.back() == ' ' || typed.back() == '\n')) {
        delta.erase(0, 1);
    }
    return delta;
}

StreamTranscriber::StreamTranscriber(WhisperEngine& engine, AudioCapture& capture)
    : engine_(engine), capture_(capture) {}

StreamTranscriber::~StreamTranscriber() {
    stop();
}

bool StreamTranscriber::start(const WhisperConfig& whisper, const OutputModeConfig& output,
                              int sample_rate, std::string* error) {
    if (streaming_.load()) {
        if (error) *error = "A stream is already running";
        return false;
    }

    // Checked before anything starts, so the failure names the missing permission
    // instead of looking like whisper silently producing nothing.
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
    if (!engine_.startStreaming(rate, whisper.language, whisper.temperature,
                                whisper.max_tokens)) {
        if (error) {
            *error = engine_.isLoaded()
                ? "Streaming could not start on this model"
                : "Streaming needs a model that is loaded";
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        typed_.clear();
        last_error_.clear();
        next_sample_offset_ = 0;
        sample_rate_ = rate;
        chunk_samples_ = rate * output.stream_chunk_ms / 1000;
        if (chunk_samples_ < rate / 5) chunk_samples_ = rate / 5;
        commit_ms_ = std::max(0, output.stream_commit_ms);
    }
    passes_.store(0);
    stopping_.store(false);
    streaming_.store(true);

    thread_ = std::thread(&StreamTranscriber::run, this);
    return true;
}

void StreamTranscriber::stop() {
    stopping_.store(true);
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    streaming_.store(false);
    engine_.stopStreaming();
}

StreamPass StreamTranscriber::pump(bool final_pass) {
    return pump(capture_.getCapturedAudio(), final_pass);
}

StreamPass StreamTranscriber::pump(const std::vector<int16_t>& samples, bool final_pass) {
    StreamPass result;
    if (!engine_.isStreaming()) return result;

    std::lock_guard<std::mutex> lock(mutex_);

    std::vector<StreamSegment> segments =
        engine_.pumpStreaming(samples.data(), samples.size(), final_pass);
    next_sample_offset_ = samples.size();

    if (segments.empty()) {
        result.total = typed_;
        return result;
    }

    // A segment has to sit this far behind the newest audio before its words
    // count as settled. Whatever the model still has context to revise stays out
    // until a later pass. The final pass commits everything, because no later pass
    // is coming to change it.
    int64_t horizon_ms = final_pass
        ? std::numeric_limits<int64_t>::max()
        : static_cast<int64_t>(samples.size()) * 1000 / sample_rate_ - commit_ms_;

    std::string hypothesis;
    for (const StreamSegment& segment : segments) {
        if (segment.end_ms > horizon_ms) break;
        hypothesis += segment.text;
    }

    std::string delta = newlyCommittedText(typed_, hypothesis);
    if (delta.empty()) {
        result.total = typed_;
        return result;
    }

    std::string injection_error;
    bool injected = TextInjector::typeText(delta, &injection_error);
    if (!injected) {
        // The text still counts as typed: it was produced, and leaving it out
        // would make the next pass retype it, which is worse than one gap.
        last_error_ = injection_error;
        result.error = injection_error;
    }
    typed_ += delta;
    result.delta = delta;
    result.total = typed_;
    result.injected = injected;
    return result;
}

void StreamTranscriber::run() {
    while (!stopping_.load()) {
        size_t target = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            target = next_sample_offset_ + static_cast<size_t>(chunk_samples_);
        }

        // Woken either by enough audio arriving or by the timeout, so a device
        // that stops delivering cannot pin this thread open.
        capture_.waitForSampleCount(target, std::chrono::milliseconds(250));
        if (stopping_.load()) break;

        size_t available = capture_.capturedSampleCount();
        if (available == 0) break;
        // Still short of a full chunk but the device is alive, so wait for the
        // rest rather than decoding a fragment.
        if (available < target && capture_.isCapturing()) continue;

        pump(false);
        passes_.fetch_add(1);
    }
}

std::string StreamTranscriber::typedText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return typed_;
}

std::string StreamTranscriber::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

}
