#pragma once

#include <atomic>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#include <sys/sysctl.h>
#endif

namespace saxon {

// Observes pressure without allocating model memory or running predictions.
// The callback only stores a flag; unloading happens on the daemon's loop.
class MemoryPressureMonitor {
public:
    MemoryPressureMonitor() {
#ifdef __APPLE__
        int level = 1;
        size_t size = sizeof(level);
        if (sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &size, nullptr, 0) == 0)
            high_.store(level > 1);
        queue_ = dispatch_queue_create("com.saxon.memory-pressure", DISPATCH_QUEUE_SERIAL);
        source_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
            DISPATCH_MEMORYPRESSURE_NORMAL | DISPATCH_MEMORYPRESSURE_WARN |
                DISPATCH_MEMORYPRESSURE_CRITICAL, queue_);
        if (source_) {
            cancelled_ = dispatch_semaphore_create(0);
            dispatch_set_context(source_, this);
            dispatch_source_set_event_handler_f(source_, [](void* context) {
                auto& monitor = *static_cast<MemoryPressureMonitor*>(context);
                const auto flags = dispatch_source_get_data(monitor.source_);
                monitor.high_.store(flags & (DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL));
            });
            dispatch_source_set_cancel_handler_f(source_, [](void* context) {
                dispatch_semaphore_signal(static_cast<MemoryPressureMonitor*>(context)->cancelled_);
            });
            dispatch_resume(source_);
        }
#endif
    }
    ~MemoryPressureMonitor() {
#ifdef __APPLE__
        if (source_) {
            dispatch_source_cancel(source_);
            dispatch_semaphore_wait(cancelled_, DISPATCH_TIME_FOREVER);
            dispatch_release(source_);
            dispatch_release(cancelled_);
        }
        dispatch_release(queue_);
#endif
    }
    MemoryPressureMonitor(const MemoryPressureMonitor&) = delete;
    MemoryPressureMonitor& operator=(const MemoryPressureMonitor&) = delete;
    bool isHigh() const { return high_.load(); }

private:
    std::atomic<bool> high_{false};
#ifdef __APPLE__
    dispatch_queue_t queue_ = nullptr;
    dispatch_source_t source_ = nullptr;
    dispatch_semaphore_t cancelled_ = nullptr;
#endif
};

}
