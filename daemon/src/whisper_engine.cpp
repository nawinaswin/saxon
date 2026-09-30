#include "whisper_engine.h"
#include <cstring>
#include <chrono>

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
