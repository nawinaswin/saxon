import ApplicationServices
import CoreGraphics
import Foundation
import IOKit.hidsystem

// Match Saxon's CGEvent key-code filter. This is not Karabiner's HID usage.
private let microphoneKeyCGEventCode: Int64 = 176

#if KEYBOARD_EVENT_PROCESS
private let eventMask =
    (CGEventMask(1) << CGEventType.keyDown.rawValue) |
    (CGEventMask(1) << CGEventType.keyUp.rawValue) |
    (CGEventMask(1) << CGEventType.flagsChanged.rawValue)
#else
private let eventMask =
    (CGEventMask(1) << CGEventType.keyDown.rawValue) |
    (CGEventMask(1) << CGEventType.keyUp.rawValue)
#endif
private let permissionCheckInterval: TimeInterval = 0.5

private let outputLock = NSLock()

private func emit(_ line: String) {
    outputLock.lock()
    print("[KeyboardTapProbe] \(line)")
    fflush(stdout)
    outputLock.unlock()
}

private struct PermissionSnapshot {
    let ioHIDPostEvent: IOHIDAccessType
    let listenEvent: Bool
    let coreGraphicsPostEvent: Bool
    let accessibilityTrusted: Bool

    var coreGraphicsSummary: String {
        "ListenEvent=\(listenEvent ? "granted" : "not_granted") PostEvent=\(coreGraphicsPostEvent ? "granted" : "not_granted") Accessibility=\(accessibilityTrusted ? "trusted" : "not_trusted")"
    }

    var summary: String {
        "IOHIDPostEvent=\(accessStateName(ioHIDPostEvent)) \(coreGraphicsSummary)"
    }
}

/// Owns the event tap on the main thread. TCC checks run on one detached
/// worker at a time because IOHIDCheckAccess can block while macOS changes
/// authorization. A separate watchdog can invalidate the tap without waiting
/// for that worker or for the main run loop.
private final class TapGuard {
    private let checkTimeout: TimeInterval = 2.0
    private let checkInterval = permissionCheckInterval
    private let tapRetryInterval: TimeInterval = 2.0

    private let stateLock = NSLock()
    private var stopped = false
    private var pendingCheckID: UInt64?
    private var workerInFlight = false
    private var resultAwaitingMain = false
    private var tap: CFMachPort?
    private var tapGeneration: UInt64 = 0
    private var tapDisabledByWatchdog = false
    private var lastWorkerResult = "pending"
    private var lastWorkerCheckID: UInt64 = 0
    private var lastMainCheckID: UInt64 = 0
    private var timedOutCheckID: UInt64?
    private var lastWorkerPreflight = "pending"

    // These fields are read and written only on the main thread.
    private var source: CFRunLoopSource?
    private var pollTimer: DispatchSourceTimer?
    private var heartbeatTimer: DispatchSourceTimer?
    private var nextCheckID: UInt64 = 0
    private var lastAccessState: String?
    private var lastPermissionDetails = "not checked yet"
    private var tapFailureLogged = false
    private var nextTapAttempt = DispatchTime(uptimeNanoseconds: 0)
    private var shutdownCleanupComplete = false

    func start() {
        dispatchPrecondition(condition: .onQueue(.main))
        requestAuthorizationCheck()

        let timer = DispatchSource.makeTimerSource(queue: .main)
        timer.schedule(deadline: .now() + checkInterval, repeating: checkInterval)
        timer.setEventHandler { [weak self] in self?.requestAuthorizationCheck() }
        pollTimer = timer
        timer.resume()

        let heartbeat = DispatchSource.makeTimerSource(queue: .global(qos: .utility))
        heartbeat.schedule(deadline: .now() + 2, repeating: 2)
        heartbeat.setEventHandler { [weak self] in self?.emitHeartbeat() }
        heartbeatTimer = heartbeat
        heartbeat.resume()
    }

    /// May be called from a signal handler or the independent watchdog queue.
    /// It invalidates the port immediately, then schedules main-thread cleanup
    /// for run-loop ownership. It never waits for an authorization worker.
    func shutdown() {
        let activeTap: CFMachPort? = withStateLock {
            stopped = true
            pendingCheckID = nil
            return tap
        }

        if let activeTap {
            CGEvent.tapEnable(tap: activeTap, enable: false)
            CFMachPortInvalidate(activeTap)
        }

        if Thread.isMainThread {
            finishShutdown()
        } else {
            DispatchQueue.main.async { [weak self] in self?.finishShutdown() }
        }
    }

    private func finishShutdown() {
        dispatchPrecondition(condition: .onQueue(.main))
        guard !shutdownCleanupComplete else { return }
        shutdownCleanupComplete = true

        pollTimer?.setEventHandler {}
        pollTimer?.cancel()
        pollTimer = nil
        heartbeatTimer?.setEventHandler {}
        heartbeatTimer?.cancel()
        heartbeatTimer = nil
        tearDownTap(reason: "process shutdown")
    }

    private func requestAuthorizationCheck() {
        dispatchPrecondition(condition: .onQueue(.main))
        nextCheckID &+= 1
        let checkID = nextCheckID
        let wasScheduled = withStateLock { () -> Bool in
            guard !stopped, pendingCheckID == nil, !workerInFlight, !resultAwaitingMain else { return false }
            pendingCheckID = checkID
            workerInFlight = true
            return true
        }
        guard wasScheduled else { return }
        if checkID == 1 { emit("First permission check started") }

        // This deadline uses a global queue, independent of the tap's run loop
        // and of the worker that may be blocked in tccd.
        DispatchQueue.global(qos: .userInitiated).asyncAfter(deadline: .now() + checkTimeout) { [weak self] in
            self?.authorizationCheckTimedOut(id: checkID)
        }

        Thread.detachNewThread { [weak self] in
            guard let self else { return }
            let listenEvent = CGPreflightListenEventAccess()
            let coreGraphicsPostEvent = CGPreflightPostEventAccess()
            let accessibilityTrusted = AXIsProcessTrusted()
            let preflight = "ListenEvent=\(listenEvent ? "granted" : "not_granted") PostEvent=\(coreGraphicsPostEvent ? "granted" : "not_granted") Accessibility=\(accessibilityTrusted ? "trusted" : "not_trusted")"
            let preflightChanged = self.withStateLock {
                let changed = self.lastWorkerPreflight != preflight
                self.lastWorkerPreflight = preflight
                return changed
            }
            if preflightChanged || checkID == 1 {
                emit("PREFLIGHT check #\(checkID) \(preflight)")
            }

            let access = IOHIDCheckAccess(kIOHIDRequestTypePostEvent)
            let snapshot = PermissionSnapshot(
                ioHIDPostEvent: access,
                listenEvent: listenEvent,
                coreGraphicsPostEvent: coreGraphicsPostEvent,
                accessibilityTrusted: accessibilityTrusted
            )
            let state = snapshot.summary
            let changed = self.withStateLock {
                let changed = self.lastWorkerResult != state
                self.lastWorkerResult = state
                self.lastWorkerCheckID = checkID
                self.workerInFlight = false
                self.resultAwaitingMain = true
                return changed
            }
            if changed || checkID == 1 {
                emit("PERMISSION check #\(checkID) \(state)")
            }
            // A timeout result remains stale; its main-queue handler clears the
            // marker only after safely rejecting that result.
            DispatchQueue.main.async { [weak self] in
                self?.authorizationCheckFinished(id: checkID, snapshot: snapshot)
            }
        }
    }

    private func authorizationCheckTimedOut(id: UInt64) {
        let snapshot: (tap: CFMachPort?, generation: UInt64)? = withStateLock {
            guard !stopped, pendingCheckID == id else { return nil }
            pendingCheckID = nil
            timedOutCheckID = id
            tapDisabledByWatchdog = tap != nil
            return (tap, tapGeneration)
        }
        guard let snapshot else { return }

        // Invalidate outside the state lock. This is the emergency path: even
        // if the main run loop is stalled, macOS stops delivering through tap.
        if let activeTap = snapshot.tap {
            CGEvent.tapEnable(tap: activeTap, enable: false)
            CFMachPortInvalidate(activeTap)
        }
        emit("PERMISSION check timed out after \(checkTimeout)s; tap disabled. Waiting for this check to return before retrying")

        DispatchQueue.main.async { [weak self] in
            self?.tearDownTap(reason: "authorization check timed out", expectedGeneration: snapshot.generation)
        }
    }

    private func authorizationCheckFinished(id: UInt64, snapshot: PermissionSnapshot) {
        dispatchPrecondition(condition: .onQueue(.main))
        let isCurrentCheck = withStateLock { () -> Bool in
            workerInFlight = false
            resultAwaitingMain = false
            lastMainCheckID = id
            if timedOutCheckID == id { timedOutCheckID = nil }
            guard !stopped, pendingCheckID == id else { return false }
            pendingCheckID = nil
            return true
        }
        guard isCurrentCheck else {
            emit("Ignored a permission result from check \(id) because it arrived after timeout or shutdown")
            return
        }

        let state = snapshot.summary
        let changed = state != lastAccessState
        lastAccessState = state
        lastPermissionDetails = state

        if snapshot.ioHIDPostEvent == kIOHIDAccessTypeGranted {
            if !hasActiveTap() {
                createTap()
            }
        } else {
            nextTapAttempt = DispatchTime(uptimeNanoseconds: 0)
            tapFailureLogged = false
            tearDownTap(reason: "IOHID PostEvent access is not granted")
            if changed {
#if KEYBOARD_EVENT_PROCESS
                emit("STATE waiting_for_permission; enable the standalone Saxon Keyboard Event Process in Device Control and Data Access, then return here. Other access checks are reported separately")
#else
                emit("STATE waiting_for_permission; enable Saxon Keyboard Tap Probe in System Settings, then return here. Other access checks are reported separately")
#endif
            }
        }
    }

    private func createTap() {
        dispatchPrecondition(condition: .onQueue(.main))
        guard !isStopped(), !hasActiveTap(), DispatchTime.now() >= nextTapAttempt else { return }
        nextTapAttempt = .now() + tapRetryInterval

        guard let newTap = CGEvent.tapCreate(
            tap: .cgSessionEventTap,
            place: .headInsertEventTap,
            options: .defaultTap,
            eventsOfInterest: eventMask,
            callback: callback,
            userInfo: nil
        ) else {
            if !tapFailureLogged {
#if KEYBOARD_EVENT_PROCESS
                emit("TAP blocked: CGEventTapCreate returned nil; \(lastPermissionDetails); retrying")
#else
                emit("TAP blocked: CGEventTapCreate returned nil; \(lastPermissionDetails); retrying")
#endif
                tapFailureLogged = true
            }
            return
        }

        guard let newSource = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, newTap, 0) else {
            CFMachPortInvalidate(newTap)
            if !tapFailureLogged {
                emit("RESULT tap_create=ok run_loop_source=failed")
                tapFailureLogged = true
            }
            return
        }

        let generation: UInt64? = withStateLock {
            guard !stopped, tap == nil else { return nil }
            tapGeneration &+= 1
            tap = newTap
            tapDisabledByWatchdog = false
            return tapGeneration
        }
        guard generation != nil else {
            CFMachPortInvalidate(newTap)
            return
        }

        source = newSource
        CFRunLoopAddSource(CFRunLoopGetMain(), newSource, .commonModes)
        CGEvent.tapEnable(tap: newTap, enable: true)
        guard CGEvent.tapIsEnabled(tap: newTap) else {
            tearDownTap(reason: "macOS did not enable the tap")
            return
        }

        tapFailureLogged = false
#if KEYBOARD_EVENT_PROCESS
        emit("STATE ready; active pass-through tap is receiving keyboard events; Control-C stops the process")
#else
        emit("STATE ready; tap=active. Press the microphone key to verify; Control-C stops the probe")
#endif
    }

    private func tearDownTap(reason: String, expectedGeneration: UInt64? = nil) {
        dispatchPrecondition(condition: .onQueue(.main))
        let oldTap: CFMachPort? = withStateLock {
            guard let currentTap = tap else { return nil }
            if let expectedGeneration, expectedGeneration != tapGeneration { return nil }
            tap = nil
            tapGeneration &+= 1
            tapDisabledByWatchdog = false
            return currentTap
        }
        guard let oldTap else { return }

        let oldSource = source
        source = nil
        if let oldSource {
            CFRunLoopRemoveSource(CFRunLoopGetMain(), oldSource, .commonModes)
        }
        CGEvent.tapEnable(tap: oldTap, enable: false)
        CFMachPortInvalidate(oldTap)
        emit("STATE tap=inactive reason=\(reason)")
    }

    private func isStopped() -> Bool {
        withStateLock { stopped }
    }

    private func hasActiveTap() -> Bool {
        withStateLock { tap != nil }
    }

    private func emitHeartbeat() {
        let status: (stopped: Bool, permission: String, workerCheck: UInt64, mainCheck: UInt64, workerInFlight: Bool, resultAwaitingMain: Bool, pending: Bool, timedOut: UInt64?, tap: String) = withStateLock {
            let tapState = tapDisabledByWatchdog ? "disabled_by_watchdog" : (tap == nil ? "inactive" : "active")
            return (
                stopped,
                lastWorkerResult,
                lastWorkerCheckID,
                lastMainCheckID,
                workerInFlight,
                resultAwaitingMain,
                pendingCheckID != nil,
                timedOutCheckID,
                tapState
            )
        }
        guard !status.stopped else { return }

        let workerState: String
        if let timedOut = status.timedOut {
            if status.workerInFlight {
                workerState = "timed_out_#\(timedOut)_still_running"
            } else if status.resultAwaitingMain {
                workerState = "timed_out_#\(timedOut)_result_waiting_for_main"
            } else {
                workerState = "timed_out_#\(timedOut)"
            }
        } else if status.resultAwaitingMain {
            workerState = "result_waiting_for_main"
        } else if status.workerInFlight {
            workerState = status.pending ? "running" : "waiting_for_worker"
        } else {
            workerState = "idle"
        }
        emit("STATUS alive permission=\(status.permission) worker=\(workerState) last_check=#\(status.workerCheck) main_processed=#\(status.mainCheck) tap=\(status.tap)")
    }

    private func withStateLock<T>(_ body: () -> T) -> T {
        stateLock.lock()
        defer { stateLock.unlock() }
        return body()
    }
}

private func accessStateName(_ access: IOHIDAccessType) -> String {
    if access == kIOHIDAccessTypeGranted { return "granted" }
    if access == kIOHIDAccessTypeDenied { return "denied" }
    if access == kIOHIDAccessTypeUnknown { return "unknown" }
    return "unrecognized_\(access.rawValue)"
}

#if KEYBOARD_EVENT_PROCESS
private let eventOutputQueue = DispatchQueue(label: "com.saxon.keyboard-event-process.output", qos: .utility)
#endif

private let callback: CGEventTapCallBack = { _, type, event, _ in
#if KEYBOARD_EVENT_PROCESS
    guard type == .keyDown || type == .keyUp || type == .flagsChanged else {
        return Unmanaged.passUnretained(event)
    }

    let keyCode = event.getIntegerValueField(.keyboardEventKeycode)
    let typeName: String
    switch type {
    case .keyDown: typeName = "down"
    case .keyUp: typeName = "up"
    default: typeName = "flags_changed"
    }
    let flags = event.flags.rawValue
    let timestamp = event.timestamp
    eventOutputQueue.async {
        emit("EVENT type=\(typeName) keyCode=\(keyCode) flags=0x\(String(flags, radix: 16)) timestamp_ns=\(timestamp)")
    }
    return Unmanaged.passUnretained(event)
#else
    guard type == .keyDown || type == .keyUp else {
        return Unmanaged.passUnretained(event)
    }

    let keyCode = event.getIntegerValueField(.keyboardEventKeycode)
    let fnHeld = event.flags.contains(.maskSecondaryFn)
    let typeName = type == .keyDown ? "down" : "up"
    let suppress = keyCode == microphoneKeyCGEventCode
    emit("TAP type=\(typeName) keyCode=\(keyCode) fn=\(fnHeld) flags=0x\(String(event.flags.rawValue, radix: 16)) suppressed=\(suppress) timestamp_ns=\(event.timestamp)")
    if suppress { return nil }
    return Unmanaged.passUnretained(event)
#endif
}

private let tapGuard = TapGuard()

private func installTerminationHandler(for signalNumber: Int32) -> DispatchSourceSignal {
    // A separate queue lets the probe invalidate the event tap promptly even
    // if the main run loop is delayed. Shutdown never joins the TCC worker.
    signal(signalNumber, SIG_IGN)
    let source = DispatchSource.makeSignalSource(signal: signalNumber, queue: .global(qos: .userInitiated))
    source.setEventHandler {
        emit("SIGNAL received=\(signalNumber); shutting down")
        tapGuard.shutdown()
        CFRunLoopStop(CFRunLoopGetMain())
    }
    source.resume()
    return source
}

#if KEYBOARD_EVENT_PROCESS
emit("Standalone keyboard event process; active tap passes all keys through; key text is never read")
#else
emit("Keyboard tap probe (suppresses CGEvent keyCode 176; other events pass through; key text is not read)")
#endif
emit("Executable: \(CommandLine.arguments[0])")
emit("Bundle: \(Bundle.main.bundleURL.path)")
emit("Bundle ID: \(Bundle.main.bundleIdentifier ?? "none")")
emit("Checking IOHID PostEvent, Core Graphics ListenEvent/PostEvent, and Accessibility every \(permissionCheckInterval)s; this probe will not open a permission prompt")
emit("Waiting for permission; the tap will start automatically when access is enabled")

private let terminationSignals = [
    installTerminationHandler(for: SIGTERM),
    installTerminationHandler(for: SIGINT)
]

tapGuard.start()
withExtendedLifetime(tapGuard) {
    CFRunLoopRun()
}
tapGuard.shutdown()
withExtendedLifetime(terminationSignals) {}
