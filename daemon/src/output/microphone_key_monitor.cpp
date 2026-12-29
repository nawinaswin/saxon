#include "output/microphone_key_monitor.h"

#include <chrono>
#include <thread>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace saxon {

MicrophoneKeyMonitor::MicrophoneKeyMonitor(PhaseHandler handler)
    : handler_(std::move(handler)),
      phase_thread_(&MicrophoneKeyMonitor::runPhaseWorker, this) {}

MicrophoneKeyMonitor::~MicrophoneKeyMonitor() {
#ifdef __APPLE__
    stopTapOnMainThread();
#endif
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutting_down_ = true;
    }
    phase_ready_.notify_all();
    if (phase_thread_.joinable()) phase_thread_.join();
}

void MicrophoneKeyMonitor::refresh() {
    std::lock_guard<std::mutex> lock(mutex_);
    refresh_requested_ = true;
    if (enabled_ && !tap_active_) {
        tap_starting_ = true;
        listener_error_ = "Waiting for Saxon Engine to start the microphone-key tap.";
    }
}

void MicrophoneKeyMonitor::runMainLoopIteration(std::chrono::milliseconds timeout) {
#ifdef __APPLE__
    auto refresh_if_requested = [this] {
        bool requested = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requested = refresh_requested_;
            refresh_requested_ = false;
        }
        if (requested) refreshOnMainThread();
    };

    refresh_if_requested();
    CFRunLoopRunInMode(kCFRunLoopDefaultMode,
        std::chrono::duration<double>(timeout).count(), false);
    refresh_if_requested();
#else
    std::this_thread::sleep_for(timeout);
#endif
}

void MicrophoneKeyMonitor::setEnabled(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        enabled_ = enabled;
        if (!enabled) {
            testing_ = false;
            test_key_down_ = false;
            test_passed_ = false;
            tap_starting_ = false;
            listener_error_.clear();
        }
    }
    refresh();
}

void MicrophoneKeyMonitor::beginTest() {
    std::lock_guard<std::mutex> lock(mutex_);
    testing_ = enabled_ && tap_active_;
    test_key_down_ = false;
    test_passed_ = false;
}

void MicrophoneKeyMonitor::stopTest() {
    std::lock_guard<std::mutex> lock(mutex_);
    testing_ = false;
    test_key_down_ = false;
}

MicrophoneKeyMonitor::Snapshot MicrophoneKeyMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Snapshot result;
#ifdef __APPLE__
    result.permission_granted = CGPreflightPostEventAccess();
#endif
    result.enabled = enabled_;
    result.active = tap_active_;
    result.starting = tap_starting_;
    result.testing = testing_;
    result.test_passed = test_passed_;
    result.listener_error = listener_error_;
    result.keyboard_events = keyboard_events_;
    result.microphone_key_events = microphone_key_events_;
    result.last_key_code = last_key_code_;
    result.last_event_type = last_event_type_;
    return result;
}

void MicrophoneKeyMonitor::enqueuePhase(bool down, uint64_t timestamp_ns) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        phases_.emplace_back(down, timestamp_ns);
    }
    phase_ready_.notify_one();
}

void MicrophoneKeyMonitor::runPhaseWorker() {
    for (;;) {
        std::pair<bool, uint64_t> phase;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            phase_ready_.wait(lock, [this] { return shutting_down_ || !phases_.empty(); });
            if (shutting_down_ && phases_.empty()) return;
            phase = phases_.front();
            phases_.pop_front();
        }
        if (handler_) handler_(phase.first, phase.second);
    }
}

#ifdef __APPLE__
void MicrophoneKeyMonitor::refreshOnMainThread() {
    // This preflight belongs to the Engine process, which owns the tap. The UI
    // reports this Engine result over IPC rather than checking its own grant.
    const bool permitted = CGPreflightPostEventAccess();
    bool should_start = false;
    bool should_stop = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        should_stop = !permitted || !enabled_;
        if (!permitted) {
            testing_ = false;
            test_key_down_ = false;
            test_passed_ = false;
            tap_starting_ = false;
            listener_error_ = "Device Control access is not available to Saxon Engine.";
        } else if (!enabled_) {
            tap_starting_ = false;
            listener_error_.clear();
        } else if (!tap_active_ && !tap_) {
            tap_starting_ = true;
            listener_error_ = "Starting the microphone-key tap…";
            should_start = true;
        }
    }
    if (should_stop) stopTapOnMainThread();
    if (should_start) startTapOnMainThread();
}

void MicrophoneKeyMonitor::startTapOnMainThread() {
    const CGEventMask mask = (CGEventMask(1) << kCGEventKeyDown) |
                             (CGEventMask(1) << kCGEventKeyUp);
    CFMachPortRef new_tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
        kCGEventTapOptionDefault, mask, &MicrophoneKeyMonitor::callback, this);
    if (!new_tap) {
        std::lock_guard<std::mutex> lock(mutex_);
        tap_starting_ = false;
        listener_error_ = "CGEventTapCreate returned null for Saxon's active microphone-key tap. Device Control is reported as granted; this diagnostic does not establish that another permission is needed.";
        return;
    }

    CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, new_tap, 0);
    if (!source) {
        CFMachPortInvalidate(new_tap);
        CFRelease(new_tap);
        std::lock_guard<std::mutex> lock(mutex_);
        tap_starting_ = false;
        listener_error_ = "Saxon could not attach the microphone-key tap to its event loop.";
        return;
    }

    CFRunLoopRef run_loop = CFRunLoopGetCurrent();
    bool can_run;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        can_run = enabled_ && CGPreflightPostEventAccess();
        if (!can_run) {
            tap_starting_ = false;
            listener_error_ = enabled_
                ? "Device Control access is not available to Saxon Engine."
                : "";
        }
    }
    if (!can_run) {
        CFRelease(source);
        CFMachPortInvalidate(new_tap);
        CFRelease(new_tap);
        return;
    }
    CFRunLoopAddSource(run_loop, source, kCFRunLoopCommonModes);
    CGEventTapEnable(new_tap, true);
    if (!CGEventTapIsEnabled(new_tap)) {
        CFRunLoopRemoveSource(run_loop, source, kCFRunLoopCommonModes);
        CFRelease(source);
        CFMachPortInvalidate(new_tap);
        CFRelease(new_tap);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            tap_active_ = false;
            tap_starting_ = false;
            listener_error_ = "macOS did not activate the microphone-key tap.";
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        tap_ = new_tap;
        tap_source_ = source;
        tap_active_ = true;
        tap_starting_ = false;
        listener_error_.clear();
    }
}

void MicrophoneKeyMonitor::stopTapOnMainThread() {
    CFMachPortRef tap = nullptr;
    CFRunLoopSourceRef source = nullptr;
    bool release_key = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tap = tap_;
        source = tap_source_;
        tap_active_ = false;
        tap_starting_ = false;
        tap_ = nullptr;
        tap_source_ = nullptr;
        testing_ = false;
        test_key_down_ = false;
        release_key = key_is_down_ && !suppress_current_press_;
        key_is_down_ = false;
        suppress_current_press_ = false;
    }
    if (release_key) enqueuePhase(false, 0);
    if (source) {
        CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
        CFRelease(source);
    }
    if (tap) {
        CGEventTapEnable(tap, false);
        CFMachPortInvalidate(tap);
        CFRelease(tap);
    }
}

CGEventRef MicrophoneKeyMonitor::callback(CGEventTapProxy, CGEventType type,
                                          CGEventRef event, void* user_info) {
    auto* monitor = static_cast<MicrophoneKeyMonitor*>(user_info);
    if (!monitor) return event;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (monitor->tap_) CGEventTapEnable(monitor->tap_, true);
        return event;
    }
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return event;

    const int64_t key_code = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
    const bool down = type == kCGEventKeyDown;
    bool microphone_key = key_code == 176;
    bool send_phase = false;
    {
        std::lock_guard<std::mutex> lock(monitor->mutex_);
        monitor->keyboard_events_++;
        monitor->last_key_code_ = key_code;
        monitor->last_event_type_ = down ? "down" : "up";
        if (!microphone_key) return event;
        monitor->microphone_key_events_++;
        if (monitor->testing_) {
            if (down) monitor->test_key_down_ = true;
            else if (monitor->test_key_down_) {
                monitor->test_key_down_ = false;
                monitor->test_passed_ = true;
            }
        } else if (down && !monitor->key_is_down_) {
            const uint64_t timestamp = CGEventGetTimestamp(event);
            const bool duplicate = monitor->last_key_up_ns_ != 0 && timestamp >= monitor->last_key_up_ns_ &&
                timestamp - monitor->last_key_up_ns_ < 30'000'000;
            monitor->key_is_down_ = true;
            monitor->suppress_current_press_ = duplicate;
            send_phase = !duplicate;
        } else if (!down && monitor->key_is_down_) {
            monitor->key_is_down_ = false;
            const uint64_t timestamp = CGEventGetTimestamp(event);
            monitor->last_key_up_ns_ = timestamp;
            send_phase = !monitor->suppress_current_press_;
            monitor->suppress_current_press_ = false;
        }
    }
    if (send_phase) monitor->enqueuePhase(down, CGEventGetTimestamp(event));
    // The OS microphone-key event is consumed in both test and normal modes.
    return nullptr;
}
#endif

} // namespace saxon
