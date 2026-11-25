#include "output/typing_queue.h"
#include "output/text_injector.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <vector>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace saxon {
namespace {
std::vector<std::string> characters(const std::string& text) {
    std::vector<std::string> result;
#ifdef __APPLE__
    CFStringRef string = CFStringCreateWithBytes(kCFAllocatorDefault,
        reinterpret_cast<const UInt8*>(text.data()), text.size(), kCFStringEncodingUTF8, false);
    if (string) {
        // Keep combining accents, emoji modifiers and joined emoji together.
        for (CFIndex i = 0; i < CFStringGetLength(string);) {
            const CFRange range = CFStringGetRangeOfComposedCharactersAtIndex(string, i);
            CFIndex bytes = 0;
            CFStringGetBytes(string, range, kCFStringEncodingUTF8, 0, false, nullptr, 0, &bytes);
            std::string character(static_cast<size_t>(bytes), '\0');
            CFStringGetBytes(string, range, kCFStringEncodingUTF8, 0, false,
                reinterpret_cast<UInt8*>(character.data()), bytes, nullptr);
            result.push_back(std::move(character));
            i = range.location + range.length;
        }
        CFRelease(string);
        return result;
    }
#endif
    // Portable fallback, also used for malformed UTF-8. Keep valid codepoints
    // together; TextInjector replaces malformed bytes with U+FFFD.
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        size_t count = lead < 0x80 ? 1 : (lead & 0xe0) == 0xc0 ? 2 :
            (lead & 0xf0) == 0xe0 ? 3 : (lead & 0xf8) == 0xf0 ? 4 : 1;
        if (i + count > text.size()) count = 1;
        for (size_t j = 1; j < count; ++j) {
            if ((static_cast<unsigned char>(text[i + j]) & 0xc0) != 0x80) { count = 1; break; }
        }
        result.push_back(text.substr(i, count));
        i += count;
    }
    return result;
}

std::chrono::milliseconds delayAfter(const std::string& character, unsigned int base_ms) {
    unsigned int delay = base_ms;
    // Preserve the existing word and sentence pauses as an offset on top of
    // the gradually increasing per-character typing pace.
    if (character == " " || character == "\t") delay += 10;
    else if (character == "." || character == "!" || character == "?" || character == "\n")
        delay += 45;
    else if (character == "," || character == ";" || character == ":") delay += 20;
    return std::chrono::milliseconds(delay);
}
}

TypingQueue::TypingQueue(Inject inject) : inject_(inject ? std::move(inject) : TextInjector::typeText) {}
TypingQueue::~TypingQueue() { cancel(); }

bool TypingQueue::start(std::string* error) {
    cancel();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        typed_.clear();
        error_.clear();
        cancelled_ = false;
        accepting_ = true;
        character_delay_ms_ = 5;
    }
    try { worker_ = std::thread(&TypingQueue::run, this); }
    catch (const std::system_error& failure) {
        std::lock_guard<std::mutex> lock(mutex_);
        accepting_ = false;
        error_ = "Could not start typing: " + std::string(failure.what());
        if (error) *error = error_;
        return false;
    }
    return true;
}

bool TypingQueue::enqueue(const std::string& text, std::string* error) {
    auto incoming = characters(text);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!accepting_ || !error_.empty()) {
        if (error) *error = error_.empty() ? "The typing session has ended" : error_;
        return false;
    }
    for (auto& character : incoming) pending_.push_back(std::move(character));
    changed_.notify_all();
    return true;
}

void TypingQueue::finish() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        accepting_ = false;
    }
    changed_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void TypingQueue::cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        accepting_ = false;
        cancelled_ = true;
        pending_.clear();
    }
    changed_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void TypingQueue::run() {
    using Clock = std::chrono::steady_clock;
    auto next = Clock::now();
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        changed_.wait(lock, [&] { return cancelled_ || !accepting_ || !pending_.empty(); });
        if (cancelled_ || pending_.empty()) return;
        // New chunks must not bypass the delay at a word/chunk boundary.
        if (changed_.wait_until(lock, next, [&] { return cancelled_; })) return;
        std::string character = std::move(pending_.front());
        pending_.pop_front();
        lock.unlock();
        std::string failure;
        bool sent = false;
        try { sent = inject_(character, &failure); }
        catch (const std::exception& error) { failure = error.what(); }
        lock.lock();
        if (!sent) {
            error_ = failure.empty() ? "A character could not be typed" : failure;
            accepting_ = false;
            pending_.clear();
            return;
        }
        typed_ += character;
        next = Clock::now() + delayAfter(character, character_delay_ms_);
        character_delay_ms_ = std::min(character_delay_ms_ + 5, 25u);
    }
}

std::string TypingQueue::typedText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return typed_;
}
bool TypingQueue::hasTypedText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !typed_.empty();
}
std::string TypingQueue::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}
}
