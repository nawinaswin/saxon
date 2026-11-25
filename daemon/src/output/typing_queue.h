#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace saxon {

// One delivery worker per dictation session. Producers enqueue recognized text
// without waiting for keystroke pacing. Lifecycle calls are serialized by the
// owning stream; enqueue/status may run concurrently with them.
class TypingQueue {
public:
    using Inject = std::function<bool(const std::string&, std::string*)>;
    explicit TypingQueue(Inject inject = {});
    ~TypingQueue();
    bool start(std::string* error = nullptr);
    bool enqueue(const std::string& text, std::string* error = nullptr);
    void finish(); // Drain at the normal pace, then join.
    void cancel(); // Drop pending text and interrupt the pacing wait.
    std::string typedText() const;
    bool hasTypedText() const;
    std::string lastError() const;

private:
    void run();
    Inject inject_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::string> pending_;
    std::string typed_;
    std::string error_;
    bool accepting_ = false;
    bool cancelled_ = false;
    unsigned int character_delay_ms_ = 5;
    std::thread worker_;
};

}
