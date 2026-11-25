#include "session/dictation_session.h"
#include "output/text_injector.h"

namespace saxon {

DictationSession::DictationSession(AudioCapture& capture)
    : recording_(capture), typing_([this](const std::string& text, std::string* error) {
        const bool sent = TextInjector::typeText(text, error);
        if (!sent) {
            // Stop recognition promptly after an asynchronous delivery failure,
            // even if the backend has no further words to publish.
            std::lock_guard<std::mutex> lock(mutex_);
            if (backend_) backend_->requestStop();
        }
        return sent;
    }) {}

DictationSession::~DictationSession() { cancelStreaming(); }

bool DictationSession::startStreaming(StreamingBackend& backend,
                                     const TranscriptionOptions& options, std::string* error) {
    if (isStreaming()) {
        if (error) *error = "A stream is already running";
        return false;
    }
    if (!TextInjector::isAvailable(error) || !typing_.start(error)) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error_.clear();
        passes_ = 0;
        backend_ = &backend;
    }
    streaming_.store(true);
    try {
        if (backend.startStreaming(options, [this](const std::string& text, std::string* failure) {
                return typing_.enqueue(text, failure);
            }, error)) return true;
    } catch (const std::exception& failure) {
        if (error) *error = failure.what();
    } catch (...) {
        if (error) *error = "Could not start the transcription stream";
    }
    cancelStreaming();
    return false;
}

RecordingOperation DictationSession::stop() {
    // The microphone closes immediately on F5 release, even if recognition is
    // slow. Joining retains backend state for the final saved-audio pass.
    if (isStreaming()) backend_->requestStop();
    auto result = recording_.stop();
    if (isStreaming()) {
        backend_->stopPumping();
        if (!result.ok) cancelStreaming();
    }
    return result;
}

void DictationSession::finishStreaming(const std::vector<int16_t>& recording) {
    if (!isStreaming()) return;
    try {
        backend_->finishStreaming(recording);
    } catch (const std::exception& failure) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = failure.what();
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = "The transcription stream did not finish";
    }
    // Quiesce callbacks before draining. No late helper update can enqueue text
    // into the next recording or touch a destroyed delivery worker.
    backend_->cancelStreaming();
    typing_.finish();
    releaseBackend();
}

void DictationSession::cancelStreaming() {
    // Cancellation interrupts pacing before a possibly slow recognition join.
    typing_.cancel();
    StreamingBackend* backend;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        backend = backend_;
    }
    if (backend) {
        backend->cancelStreaming();
    }
    releaseBackend();
}

void DictationSession::releaseBackend() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (backend_) {
        if (error_.empty()) error_ = backend_->lastError();
        passes_ = backend_->passes();
        backend_ = nullptr;
    }
    streaming_.store(false);
}

std::string DictationSession::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!error_.empty()) return error_;
    if (backend_) {
        auto error = backend_->lastError();
        if (!error.empty()) return error;
    }
    return typing_.lastError();
}

size_t DictationSession::passes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_ ? backend_->passes() : passes_;
}

}
