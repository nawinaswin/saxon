#include "session/dictation_session.h"
#include "audio/audio_capture.h"
#include "output/text_injector.h"

#include <cassert>
#include <chrono>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace {
bool permitted = true;
std::atomic<bool> fail_delivery{false};

class FakeBackend : public saxon::StreamingBackend {
public:
    bool startStreaming(const saxon::TranscriptionOptions&, TextSink sink, std::string*) override {
        sink_ = std::move(sink);
        requested_stop = false;
        if (fail_start) throw std::runtime_error("startup failed");
        ++starts;
        return true;
    }
    void requestStop() override { requested_stop = true; }
    void stopPumping() override { requestStop(); }
    void finishStreaming(const std::vector<int16_t>& audio) override {
        ++finals;
        final_samples = audio.size();
        if (fail_final) throw std::runtime_error("final decode failed");
        emit(" tail");
    }
    void cancelStreaming() override { sink_ = {}; }
    std::string lastError() const override { return {}; }
    size_t passes() const override { return finals; }
    bool emit(const std::string& text) {
        std::string error;
        return sink_ && sink_(text, &error);
    }
    std::atomic<bool> requested_stop{false};
    bool fail_start = false, fail_final = false;
    size_t starts = 0, finals = 0, final_samples = 0;
private:
    TextSink sink_;
};
}

namespace saxon {
bool TextInjector::isAvailable(std::string* error) {
    if (!permitted && error) *error = "permission denied";
    return permitted;
}
bool TextInjector::typeText(const std::string&, std::string* error) {
    if (fail_delivery && error) *error = "delivery failed";
    return !fail_delivery;
}
}

int main() {
    saxon::AudioCapture capture(saxon::AudioCaptureConfig{});
    FakeBackend first, second;
    saxon::DictationSession session(capture);
    std::string error;
    const saxon::TranscriptionOptions options;

    // Permission refusal and partial backend startup must leave no active sink.
    permitted = false;
    assert(!session.startStreaming(first, options, &error));
    assert(error == "permission denied" && first.starts == 0);
    permitted = true;
    first.fail_start = true;
    assert(!session.startStreaming(first, options, &error));
    assert(error == "startup failed" && !session.isStreaming());
    assert(!first.emit("stale"));
    first.fail_start = false;

    // Finalization drains paced delivery, then releases the backend exactly once.
    assert(session.startStreaming(first, options, &error));
    assert(first.emit("hello"));
    assert(!session.startStreaming(second, options, &error));
    session.finishStreaming(std::vector<int16_t>(123, 0));
    assert(session.typedText() == "hello tail" && session.lastError().empty());
    assert(!session.isStreaming() && !first.emit("late update"));
    session.finishStreaming({});
    assert(first.finals == 1 && first.final_samples == 123 && session.passes() == 1);

    // A final decoder exception still drains the accepted prefix for recovery.
    second.fail_final = true;
    assert(session.startStreaming(second, options, &error));
    assert(second.emit("saved"));
    session.finishStreaming({1});
    assert(session.lastError() == "final decode failed");
    assert(session.typedText() == "saved" && !second.emit("late update"));
    second.fail_final = false;

    // Async delivery failure stops recognition even without another hypothesis.
    fail_delivery = true;
    assert(session.startStreaming(second, options, &error));
    assert(second.emit("unavailable"));
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!second.requested_stop && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    assert(second.requested_stop);
    session.finishStreaming({1});
    assert(session.lastError() == "delivery failed" && session.typedText().empty());
    fail_delivery = false;

    // Cancellation drops a long queue; a different backend starts with no tail.
    assert(session.startStreaming(first, options, &error));
    assert(first.emit(std::string(1000, 'x')));
    const auto start = std::chrono::steady_clock::now();
    session.cancelStreaming();
    assert(std::chrono::steady_clock::now() - start < 500ms);
    assert(!first.emit("old session"));
    assert(session.startStreaming(second, options, &error));
    assert(second.emit("new"));
    session.finishStreaming({1});
    assert(session.typedText() == "new tail" && session.lastError().empty());
}
