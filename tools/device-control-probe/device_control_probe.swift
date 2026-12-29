import ApplicationServices
import CoreGraphics
import Foundation
import IOKit.hidsystem

private let checkTimeout: TimeInterval = 3.0
private let checkInterval: TimeInterval = 1.0
private let eventMask = CGEventMask(1) << CGEventType.keyDown.rawValue

private struct AccessSnapshot {
    let postEvent: IOHIDAccessType
    let listenEvent: IOHIDAccessType
}

private func emit(_ message: String) {
    print("[DeviceControlProbe] \(message)")
    fflush(stdout)
}

private final class AccessResult {
    private let lock = NSLock()
    private var value: AccessSnapshot?

    func set(_ value: AccessSnapshot) {
        lock.lock()
        self.value = value
        lock.unlock()
    }

    func get() -> AccessSnapshot? {
        lock.lock()
        defer { lock.unlock() }
        return value
    }
}

/// IOHIDCheckAccess can block in macOS authorization IPC, so checks run on a
/// detached worker and have a bounded wait. This probe never keeps an event tap
/// active: it briefly tries both tap modes, then invalidates each immediately.
private func checkAccess() -> AccessSnapshot? {
    let result = AccessResult()
    let finished = DispatchSemaphore(value: 0)
    Thread.detachNewThread {
        let postEvent = IOHIDCheckAccess(kIOHIDRequestTypePostEvent)
        let listenEvent = IOHIDCheckAccess(kIOHIDRequestTypeListenEvent)
        result.set(AccessSnapshot(postEvent: postEvent, listenEvent: listenEvent))
        finished.signal()
    }

    guard finished.wait(timeout: .now() + checkTimeout) == .success else {
        return nil
    }
    return result.get()
}

private func permissionName(_ access: IOHIDAccessType) -> String {
    if access == kIOHIDAccessTypeGranted { return "granted" }
    if access == kIOHIDAccessTypeDenied { return "denied" }
    if access == kIOHIDAccessTypeUnknown { return "unknown" }
    return "unrecognized_\(access.rawValue)"
}

private let probeCallback: CGEventTapCallBack = { _, _, event, _ in
    Unmanaged.passUnretained(event)
}

private func brieflyTestTapCreation(mode: String, options: CGEventTapOptions) {
    guard let tap = CGEvent.tapCreate(
        tap: .cgSessionEventTap,
        place: .headInsertEventTap,
        options: options,
        eventsOfInterest: eventMask,
        callback: probeCallback,
        userInfo: nil
    ) else {
        emit("EVENT_TAP mode=\(mode) create=failed")
        return
    }

    CGEvent.tapEnable(tap: tap, enable: false)
    CFMachPortInvalidate(tap)
    emit("EVENT_TAP mode=\(mode) create=succeeded immediately_invalidated=true")
}

#if PROBE_STANDALONE
private let buildKind = "standalone_executable"
#elseif PROBE_APP_BUNDLE
private let buildKind = "app_bundle_executable"
#else
private let buildKind = "unknown_build"
#endif

let executablePath = URL(fileURLWithPath: CommandLine.arguments[0])
    .standardizedFileURL
    .resolvingSymlinksInPath()
    .path

emit("Build kind: \(buildKind)")
emit("Executable path: \(executablePath)")
emit("Bundle path: \(Bundle.main.bundleURL.path)")
emit("Bundle ID: \(Bundle.main.bundleIdentifier ?? "none")")
emit("PID: \(ProcessInfo.processInfo.processIdentifier)")
emit("Checks IOHID PostEvent and ListenEvent access every \(checkInterval)s; briefly probes active and passive tap creation; no permission prompt; no active listener")

var checkNumber = 0
private var lastSnapshot: AccessSnapshot?
while true {
    checkNumber += 1
    guard let access = checkAccess() else {
        emit("CHECK #\(checkNumber) timed out after \(checkTimeout)s; exiting without an event tap")
        exit(EXIT_FAILURE)
    }

    let postPermission = permissionName(access.postEvent)
    let listenPermission = permissionName(access.listenEvent)
    let permissionsChanged = lastSnapshot.map {
        $0.postEvent != access.postEvent || $0.listenEvent != access.listenEvent
    } ?? true
    if checkNumber == 1 || permissionsChanged || checkNumber.isMultiple(of: 2) {
        emit("CHECK #\(checkNumber) PostEvent=\(postPermission) ListenEvent=\(listenPermission); cross-checks only: AX=\(AXIsProcessTrusted()) CoreGraphicsPost=\(CGPreflightPostEventAccess())")
    }
    if checkNumber == 1 || permissionsChanged {
        brieflyTestTapCreation(mode: "active_filter", options: .defaultTap)
        brieflyTestTapCreation(mode: "listen_only", options: .listenOnly)
    }
    lastSnapshot = access
    Thread.sleep(forTimeInterval: checkInterval)
}
