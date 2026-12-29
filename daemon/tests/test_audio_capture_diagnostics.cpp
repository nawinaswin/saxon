#include "audio/audio_capture_diagnostics.h"

#include <cassert>
#include <chrono>
#include <iostream>

using namespace saxon;
using namespace std::chrono_literals;

int main() {
    AudioCaptureTimeline timeline;
    const AudioCaptureTimeline::Time start{};
    auto report = timeline.snapshot(start, false);
    assert(report.health == "idle" && report.session_id == 0);
    assert(!report.finished && !report.idle_before_start_ms);
    assert(!report.backend_start_ms && !report.first_audio_ms && !report.last_audio_age_ms);

    timeline.begin(start);
    assert(timeline.snapshot(start + 10ms, false).health == "starting");
    // A backend may deliver its first buffer before its start method returns.
    timeline.received(160, start + 25ms, 0, 16000);
    timeline.backendStarted(start + 40ms);
    report = timeline.snapshot(start + 50ms, true);
    assert(report.session_id == 1 && report.health == "streaming");
    assert(*report.backend_start_ms == 40 && *report.first_audio_ms == 25);
    assert(*report.last_audio_age_ms == 25 && report.received_samples == 160);

    // Empty callbacks must not keep an otherwise stalled stream healthy.
    timeline.received(0, start + 1500ms);
    assert(timeline.snapshot(start + 2024ms, true).health == "streaming");
    report = timeline.snapshot(start + 2025ms, true);
    assert(report.health == "stalled" && report.max_audio_gap_ms == 2000);
    timeline.received(80, start + 2200ms, 0, 16000);
    report = timeline.snapshot(start + 2250ms, true);
    assert(report.health == "streaming" && report.max_audio_gap_ms == 2165);
    assert(*report.first_audio_ms == 25 && report.received_samples == 240);

    timeline.beginStop(false);
    assert(timeline.snapshot(start + 2290ms, false).health == "stopping");
    timeline.finish(start + 2300ms, false);
    timeline.received(80, start + 2400ms);
    timeline.finish(start + 9s, false); // Repeated stop must not rewrite timings.
    report = timeline.snapshot(start + 1h, false);
    assert(report.health == "stopped" && report.elapsed_ms == 2300);
    assert(report.finished);
    assert(*report.last_audio_age_ms == 100 && report.max_audio_gap_ms == 2165);
    assert(report.received_samples == 240);

    // A pending permission prompt is waiting, not a failed or stalled stream.
    timeline.begin(start + 2h);
    timeline.backendStarted(start + 2h + 10ms);
    report = timeline.snapshot(start + 2h + 30s, true);
    assert(report.session_id == 2 && report.health == "waiting_for_audio");
    assert(!report.finished && *report.idle_before_start_ms == 7197700);
    assert(!report.first_audio_ms && !report.last_audio_age_ms);
    assert(report.received_samples == 0 && report.max_audio_gap_ms == 0);
    timeline.received(160, start + 2h + 31s);
    report = timeline.snapshot(start + 2h + 31s, true);
    assert(report.health == "streaming" && *report.first_audio_ms == 31000);
    assert(timeline.snapshot(start + 2h + 32s, false).health == "failed");
    timeline.finish(start + 2h + 33s, true);
    assert(timeline.snapshot(start + 3h, false).health == "failed");

    // Immediate start failure leaves milestones absent rather than reporting 0ms.
    timeline.begin(start + 4h);
    timeline.finish(start + 4h + 5ms, true);
    report = timeline.snapshot(start + 5h, false);
    assert(report.session_id == 3 && report.health == "failed" && report.elapsed_ms == 5);
    assert(!report.backend_start_ms && !report.first_audio_ms && report.received_samples == 0);

    // A request queued before the previous stop finished has zero idle time.
    timeline.begin(start + 4h + 1ms);
    assert(*timeline.snapshot(start + 4h + 10ms, false).idle_before_start_ms == 0);

    std::cout << "Audio capture timing and health tests passed\n";
}
