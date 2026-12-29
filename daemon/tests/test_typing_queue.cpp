#include "output/typing_queue.h"
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <vector>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void test_pacing_and_order_across_chunks() {
    std::vector<std::string> sent;
    std::vector<Clock::time_point> times;
    saxon::TypingQueue queue([&](const std::string& text, std::string*) {
        sent.push_back(text);
        times.push_back(Clock::now());
        return true;
    });
    assert(queue.start());
    assert(queue.enqueue("Hi"));
    assert(queue.enqueue(" there!"));
    queue.finish();
    assert(queue.typedText() == "Hi there!");
    assert(queue.lastError().empty());
    assert(sent == std::vector<std::string>({"H", "i", " ", "t", "h", "e", "r", "e", "!"}));
    const std::vector<std::chrono::milliseconds> minimum_delays = {
        5ms, 10ms, 25ms, 20ms, 25ms, 25ms, 25ms, 25ms
    };
    for (size_t i = 1; i < times.size(); ++i) {
        assert(times[i] - times[i - 1] >= minimum_delays[i - 1]);
    }
    assert(!queue.enqueue("late"));
}

void test_producers_and_status_do_not_wait_for_delivery() {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, release = false;
    saxon::TypingQueue queue([&](const std::string&, std::string*) {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(lock, [&] { return release; });
        return true;
    });
    assert(queue.start());
    assert(queue.enqueue("a"));
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(changed.wait_for(lock, 2s, [&] { return entered; }));
    }
    auto producer = std::async(std::launch::async, [&] {
        assert(queue.enqueue("bc"));
        assert(queue.typedText().empty());
        assert(queue.lastError().empty());
    });
    assert(producer.wait_for(500ms) == std::future_status::ready);
    producer.get();
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    changed.notify_all();
    queue.finish();
    assert(queue.typedText() == "abc");
}

void test_unicode_characters_stay_intact() {
    std::vector<std::string> sent;
    saxon::TypingQueue queue([&](const std::string& text, std::string*) {
        sent.push_back(text);
        return true;
    });
    assert(queue.start());
    const std::string text = "é你😀e\u0301👩‍💻";
    assert(queue.enqueue(text));
    queue.finish();
    assert(queue.typedText() == text);
#ifdef __APPLE__
    assert(sent == std::vector<std::string>({"é", "你", "😀", "e\u0301", "👩‍💻"}));
#endif
}

void test_failure_keeps_only_delivered_prefix_and_restart_is_clean() {
    bool fail = true;
    saxon::TypingQueue queue([&](const std::string& text, std::string* error) {
        if (fail && text == "b") { *error = "permission revoked"; return false; }
        return true;
    });
    assert(queue.start());
    assert(queue.enqueue("abc"));
    queue.finish();
    assert(queue.typedText() == "a" && queue.lastError() == "permission revoked");
    std::string error;
    assert(!queue.enqueue("retry", &error) && error == "permission revoked");
    fail = false;
    assert(queue.start());
    assert(queue.typedText().empty() && queue.lastError().empty());
    assert(queue.enqueue("OK"));
    queue.finish();
    assert(queue.typedText() == "OK");
}

void test_cancellation_discards_backlog_and_wakes_idle_worker() {
    std::promise<void> first;
    bool seen = false;
    saxon::TypingQueue queue([&](const std::string&, std::string*) {
        if (!seen) { seen = true; first.set_value(); }
        return true;
    });
    assert(queue.start());
    assert(queue.enqueue(std::string(100, 'x')));
    first.get_future().wait();
    const auto start = Clock::now();
    queue.cancel();
    assert(Clock::now() - start < 500ms);
    assert(!queue.typedText().empty() && queue.typedText().size() < 100);
    assert(queue.start());
    queue.cancel();
    assert(queue.typedText().empty());
}

int main() {
    test_pacing_and_order_across_chunks();
    test_producers_and_status_do_not_wait_for_delivery();
    test_unicode_characters_stay_intact();
    test_failure_keeps_only_delivered_prefix_and_restart_is_clean();
    test_cancellation_discards_backlog_and_wakes_idle_worker();
    std::cout << "Paced typing, Unicode, failure, drain and cancellation tests passed\n";
}
