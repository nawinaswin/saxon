#pragma once

#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#endif

namespace saxon {

// Owns all system keyboard control from the same process that types text.
// The active session tap suppresses only the physical microphone key (176).
class MicrophoneKeyMonitor {
public:
    struct Snapshot {
        bool permission_granted = false;
        bool enabled = true;
        bool active = false;
        bool starting = false;
        bool testing = false;
        bool test_passed = false;
        std::string listener_error;
        uint64_t keyboard_events = 0;
        uint64_t microphone_key_events = 0;
        int64_t last_key_code = -1;
        const char* last_event_type = "none";
    };
    using PhaseHandler = std::function<void(bool down, uint64_t timestamp_ns)>;

    explicit MicrophoneKeyMonitor(PhaseHandler handler);
    ~MicrophoneKeyMonitor();

    MicrophoneKeyMonitor(const MicrophoneKeyMonitor&) = delete;
    MicrophoneKeyMonitor& operator=(const MicrophoneKeyMonitor&) = delete;

    void refresh();
    // The daemon's main loop owns the Core Graphics tap and its run loop.
    // IPC workers only request state changes through refresh()/setEnabled().
    void runMainLoopIteration(std::chrono::milliseconds timeout);
    void setEnabled(bool enabled);
    void beginTest();
    void stopTest();
    Snapshot snapshot() const;

private:
#ifdef __APPLE__
    static CGEventRef callback(CGEventTapProxy proxy, CGEventType type,
                               CGEventRef event, void* user_info);
    void refreshOnMainThread();
    void startTapOnMainThread();
    void stopTapOnMainThread();
#endif
    void enqueuePhase(bool down, uint64_t timestamp_ns);
    void runPhaseWorker();

    PhaseHandler handler_;
    mutable std::mutex mutex_;
    std::condition_variable phase_ready_;
    std::deque<std::pair<bool, uint64_t>> phases_;
    std::thread phase_thread_;
    bool shutting_down_ = false;
    bool enabled_ = true;
    bool refresh_requested_ = false;
    bool tap_active_ = false;
    bool tap_starting_ = false;
    bool suppress_current_press_ = false;
    bool testing_ = false;
    bool test_key_down_ = false;
    bool test_passed_ = false;
    std::string listener_error_;
    bool key_is_down_ = false;
    uint64_t last_key_up_ns_ = 0;
    uint64_t keyboard_events_ = 0;
    uint64_t microphone_key_events_ = 0;
    int64_t last_key_code_ = -1;
    const char* last_event_type_ = "none";
#ifdef __APPLE__
    CFMachPortRef tap_ = nullptr;
    CFRunLoopSourceRef tap_source_ = nullptr;
#endif
};

} // namespace saxon
