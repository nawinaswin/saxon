#include "whisper_engine.h"
#include <cstring>
#include <chrono>
#include <memory>

namespace saxon {

#ifdef HAS_WHISPER
#include "whisper.h"

class WhisperEngine::Impl {
public:
    whisper_context* ctx = nullptr;
    whisper_full_params params;

    Impl() {
        memset(&params, 0, sizeof(params));
    }

    ~Impl() {
        if (ctx) {
            whisper_free(ctx);
            ctx = nullptr;
        }
    }
};

WhisperEngine::WhisperEngine() : impl_(new Impl()) {}

WhisperEngine::~WhisperEngine() {
    // The streaming state belongs to the context, so it has to go first.
    stopStreaming();
    cleanupContext();
    delete impl_;
}

bool WhisperEngine::initializeContext() {
    if (!impl_->ctx) {
        impl_->ctx = whisper_init_from_file_with_params(
            model_path_.c_str(), whisper_context_default_params());
        if (!impl_->ctx) {
            return false;
        }
    }
    return true;
}

void WhisperEngine::cleanupContext() {
    if (impl_->ctx) {
        whisper_free(impl_->ctx);
        impl_->ctx = nullptr;
    }
}

bool WhisperEngine::loadModel(const std::string& path, int threads) {
    if (loaded_) {
        unloadModel();
    }

    model_path_ = path;
    threads_ = threads;

    if (!initializeContext()) {
        return false;
    }

    impl_->params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    impl_->params.n_threads = threads_;
    impl_->params.n_max_text_ctx = max_tokens_ > 0 ? max_tokens_ : 0;
    impl_->params.temperature = temperature_;
    impl_->params.strategy = WHISPER_SAMPLING_GREEDY;

    if (!language_.empty() && language_ != "auto") {
        impl_->params.language = language_.c_str();
    } else {
        impl_->params.detect_language = true;
        impl_->params.language = nullptr;
    }

    loaded_ = true;
    return true;
}

bool WhisperEngine::unloadModel() {
    // A streaming state belongs to this context and cannot outlive it.
    stopStreaming();
    cleanupContext();
    loaded_ = false;
    return true;
}

bool WhisperEngine::isLoaded() const {
    return loaded_ && impl_->ctx != nullptr;
}

TranscriptionResult WhisperEngine::transcribe(const int16_t* samples, size_t sample_count,
                                               int sample_rate, const std::string& language,
                                               float temperature, int max_tokens) {
    TranscriptionResult result;

    if (!isLoaded()) {
        result.error_message = "Model not loaded";
        return result;
    }

    if (!samples || sample_count == 0) {
        result.error_message = "No audio data provided";
        return result;
    }

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.n_threads = threads_;
    if (!language.empty() && language != "auto") {
        params.language = language.c_str();
    } else {
        params.detect_language = true;
        params.language = nullptr;
    }
    params.temperature = temperature;
    params.strategy = WHISPER_SAMPLING_GREEDY;
    params.max_tokens = max_tokens;

    std::vector<float> float_samples(sample_count);
    for (size_t i = 0; i < sample_count; ++i) {
        float_samples[i] = static_cast<float>(samples[i]) / 32768.0f;
    }

    auto start = std::chrono::steady_clock::now();
    int ret = whisper_full(impl_->ctx, params, float_samples.data(), static_cast<int>(sample_count));
    auto end = std::chrono::steady_clock::now();

    if (ret != 0) {
        result.error_message = "Whisper transcription failed";
        return result;
    }

    std::string full_text;
    int n_segments = whisper_full_n_segments(impl_->ctx);
    for (int i = 0; i < n_segments; ++i) {
        const char* text = whisper_full_get_segment_text(impl_->ctx, i);
        if (text) {
            full_text += text;
        }
    }

    result.text = full_text;
    result.duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    result.language = language;
    result.success = true;

    return result;
}

std::string WhisperEngine::getModelInfo() const {
    if (!isLoaded()) {
        return "No model loaded";
    }

    int64_t total_size = 0;
    int n_vocab = 0;
    if (impl_->ctx) {
        n_vocab = whisper_model_n_vocab(impl_->ctx);
    }

    char buffer[256];
    snprintf(buffer, sizeof(buffer), "Model: %s, Size: %lld bytes, Vocab: %d",
             model_path_.c_str(), (long long)total_size, n_vocab);
    return std::string(buffer);
}

std::string WhisperEngine::getModelPath() const {
    return model_path_;
}

// Streaming: whisper.cpp's own incremental path.
//
// A dedicated whisper_state holds the log-mel buffer and the decoder KV cache
// across passes, so each call only needs the audio captured since the previous
// one and the context is reused rather than rebuilt. whisper_full_with_state
// clears and rebuilds its segment list on every call, decoding the whole
// accumulated window each time; earlier segments come out identical and only the
// tail revises, which is what lets the caller commit a prefix and leave the rest
// alone.
struct WhisperEngine::StreamState {
    struct whisper_state* state = nullptr;
    int sample_rate = 16000;
    std::string language = "en";
    float temperature = 0.0f;
    int max_tokens = 0;
};

namespace {

// Invoked from inside the decode. The segment list can still be mid-update at
// that point, so this only records that something finished; the segments
// themselves are read from the state after whisper_full_with_state returns.
extern "C" void on_stream_segment(struct whisper_context*, struct whisper_state*,
                                  int, void* user_data) {
    if (user_data) *static_cast<bool*>(user_data) = true;
}

std::vector<float> toFloatSamples(const int16_t* samples, size_t count) {
    std::vector<float> result;
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        result.push_back(static_cast<float>(samples[i]) / 32768.0f);
    }
    return result;
}

}

bool WhisperEngine::startStreaming(int sample_rate, const std::string& language,
                                   float temperature, int max_tokens) {
    if (!isLoaded() || !impl_->ctx) return false;
    if (stream_) return false;

    auto state = std::make_unique<StreamState>();
    state->state = whisper_init_state(impl_->ctx);
    if (!state->state) return false;

    state->sample_rate = sample_rate > 0 ? sample_rate : 16000;
    state->language = language;
    state->temperature = temperature;
    state->max_tokens = max_tokens;
    stream_ = state.release();
    stream_consumed_ = 0;
    stream_sample_rate_ = state->sample_rate;
    return true;
}

bool WhisperEngine::isStreaming() const {
    return stream_ != nullptr;
}

void WhisperEngine::stopStreaming() {
    if (!stream_) return;
    if (stream_->state) {
        whisper_free_state(stream_->state);
        stream_->state = nullptr;
    }
    delete stream_;
    stream_ = nullptr;
    stream_consumed_ = 0;
}

size_t WhisperEngine::tailPaddingSamples(int sample_rate) {
    // Whisper judges where a recording ends from the audio that follows it, so a
    // hard stop part-way through a word loses the last syllable. A short tail of
    // silence gives it something to decide with.
    int rate = sample_rate > 0 ? sample_rate : 16000;
    return static_cast<size_t>(rate / 4);
}

std::vector<StreamSegment> WhisperEngine::pumpStreaming(const int16_t* samples,
                                                        size_t sample_count,
                                                        bool final_pass) {
    std::vector<StreamSegment> segments;
    if (!stream_ || !stream_->state || !impl_->ctx) return segments;
    if (!samples && !final_pass) return segments;

    // `samples` may be the live recording buffer, repeated call after call, so
    // only what has not been handed over yet is converted and sent. A shrinking
    // buffer (the capture was cleared, or a rate guard resampled it) resets the
    // offset rather than feeding a mismatched tail.
    size_t offset = stream_consumed_;
    if (sample_count < offset) offset = 0;
    const size_t new_count = sample_count - offset;

    // Below about a tenth of a second whisper has nothing to work with and warns
    // about the input being too short, so short passes are held back and merged
    // into the next one instead.
    const size_t minimum = static_cast<size_t>(stream_sample_rate_ / 10);
    if (new_count < minimum && !final_pass) return segments;
    if (new_count == 0 && !final_pass) return segments;

    std::vector<float> chunk = toFloatSamples(samples + offset, new_count);
    if (final_pass) {
        // Padding is only for the final pass, where it decides the ending; during
        // a recording it would be audio the microphone never delivered.
        chunk.resize(chunk.size() + tailPaddingSamples(stream_sample_rate_), 0.0f);
    }
    stream_consumed_ = sample_count;

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.n_threads = threads_;
    params.strategy = WHISPER_SAMPLING_GREEDY;
    params.temperature = stream_->temperature;
    params.max_tokens = stream_->max_tokens;
    params.n_max_text_ctx = stream_->max_tokens > 0 ? stream_->max_tokens : 0;
    // The audio is already being delivered somewhere; printing it would put a
    // transcript on the daemon's stdout as well as in the user's document.
    params.print_realtime = false;
    params.print_progress = false;
    params.print_timestamps = false;
    params.print_special = false;
    // Past text is fed back as the decoder's prompt. That is what keeps an
    // already-reported segment decoding to the same words on the next pass.
    params.no_context = false;
    params.single_segment = false;
    if (!stream_->language.empty() && stream_->language != "auto") {
        params.language = stream_->language.c_str();
    } else {
        params.detect_language = true;
        params.language = nullptr;
    }

    bool saw_new_segment = false;
    params.new_segment_callback = on_stream_segment;
    params.new_segment_callback_user_data = &saw_new_segment;

    int ret = whisper_full_with_state(impl_->ctx, stream_->state, params,
                                      chunk.data(), static_cast<int>(chunk.size()));
    if (ret != 0) return segments;

    int count = whisper_full_n_segments_from_state(stream_->state);
    if (count <= 0) return segments;

    // Which segments count as settled. During a recording everything except the
    // trailing hypothesis is: the model has only the audio up to now to revise it
    // with, so anything it has finished stays put. The final pass commits the
    // tail too, because no further pass is coming to change it.
    int settled = count;
    if (!final_pass) {
        settled = count - 1;
        // A pass that reported no new segment has nothing new to settle. Its tail
        // is the same hypothesis as before and is still under revision.
        if (!saw_new_segment) settled = 0;
    }

    for (int i = 0; i < settled; ++i) {
        const char* text = whisper_full_get_segment_text_from_state(stream_->state, i);
        if (!text) continue;
        StreamSegment segment;
        segment.text = text;
        segment.start_ms = whisper_full_get_segment_t0_from_state(stream_->state, i);
        segment.end_ms = whisper_full_get_segment_t1_from_state(stream_->state, i);
        segments.push_back(segment);
    }
    return segments;
}

#else
// Stub implementation when whisper.cpp is not available

WhisperEngine::WhisperEngine() = default;
WhisperEngine::~WhisperEngine() = default;

bool WhisperEngine::loadModel(const std::string& path, int threads) {
    model_path_ = path;
    loaded_ = true;
    return true;
}

bool WhisperEngine::unloadModel() {
    loaded_ = false;
    return true;
}

bool WhisperEngine::isLoaded() const {
    return loaded_;
}

// Streaming is unavailable without whisper.cpp. Saying so plainly keeps a build
// without it from appearing to stream while typing nothing.
bool WhisperEngine::startStreaming(int sample_rate, const std::string& language,
                                   float temperature, int max_tokens) {
    return false;
}

bool WhisperEngine::isStreaming() const {
    return false;
}

void WhisperEngine::stopStreaming() {}

std::vector<StreamSegment> WhisperEngine::pumpStreaming(const int16_t* samples,
                                                        size_t sample_count,
                                                        bool final_pass) {
    return {};
}

size_t WhisperEngine::tailPaddingSamples(int sample_rate) {
    return 0;
}

TranscriptionResult WhisperEngine::transcribe(const int16_t* samples, size_t sample_count,
                                               int sample_rate, const std::string& language,
                                               float temperature, int max_tokens) {
    TranscriptionResult result;
    result.text = "[whisper.cpp not available - stub transcription]";
    result.duration_ms = 100.0f;
    result.language = language.empty() ? "en" : language;
    result.success = true;
    return result;
}

std::string WhisperEngine::getModelInfo() const {
    return "Stub model: " + model_path_;
}

std::string WhisperEngine::getModelPath() const {
    return model_path_;
}

#endif

}
