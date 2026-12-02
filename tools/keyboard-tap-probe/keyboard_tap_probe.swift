import ApplicationServices
import CoreGraphics
import Foundation

private let eventMask =
    (CGEventMask(1) << CGEventType.keyDown.rawValue) |
    (CGEventMask(1) << CGEventType.keyUp.rawValue)
private let outputURL = URL(fileURLWithPath: "/private/tmp/saxon-keyboard-tap-probe.log")
private let outputLock = NSLock()

private func emit(_ line: String) {
    let data = Data((line + "\n").utf8)
    outputLock.lock()
    if FileManager.default.fileExists(atPath: outputURL.path),
       let handle = try? FileHandle(forWritingTo: outputURL) {
        try? handle.seekToEnd()
        try? handle.write(contentsOf: data)
        try? handle.close()
    } else {
        try? data.write(to: outputURL, options: .atomic)
    }
    outputLock.unlock()
    FileHandle.standardOutput.write(data)
}

private let callback: CGEventTapCallBack = { _, type, event, _ in
    guard type == .keyDown || type == .keyUp else {
        return Unmanaged.passUnretained(event)
    }

    let keyCode = event.getIntegerValueField(.keyboardEventKeycode)
    let fnHeld = event.flags.contains(.maskSecondaryFn)
    let typeName = type == .keyDown ? "down" : "up"
    let suppress = keyCode == 176
    emit("TAP type=\(typeName) keyCode=\(keyCode) fn=\(fnHeld) flags=0x\(String(event.flags.rawValue, radix: 16)) suppressed=\(suppress) timestamp_ns=\(event.timestamp)")
    if suppress { return nil }
    return Unmanaged.passUnretained(event)
}

try? Data().write(to: outputURL, options: .atomic)
emit("Keyboard tap probe (suppresses keyCode 176; other events pass through; key text is not read)")
emit("Executable: \(CommandLine.arguments[0])")
emit("Bundle ID: \(Bundle.main.bundleIdentifier ?? "none")")
emit("PostEvent preflight before request: \(CGPreflightPostEventAccess())")
emit("Accessibility trust: \(AXIsProcessTrusted())")
let requestResult = CGRequestPostEventAccess()
emit("CGRequestPostEventAccess returned: \(requestResult)")
emit("PostEvent preflight after request: \(CGPreflightPostEventAccess())")

guard let tap = CGEvent.tapCreate(
    tap: .cgSessionEventTap,
    place: .headInsertEventTap,
    options: .defaultTap,
    eventsOfInterest: eventMask,
    callback: callback,
    userInfo: nil
) else {
    emit("RESULT tap_create=failed post_event=\(CGPreflightPostEventAccess()) accessibility=\(AXIsProcessTrusted())")
    exit(EXIT_FAILURE)
}

guard let source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0) else {
    emit("RESULT tap_create=ok run_loop_source=failed")
    CFMachPortInvalidate(tap)
    exit(EXIT_FAILURE)
}

CFRunLoopAddSource(CFRunLoopGetCurrent(), source, .commonModes)
CGEvent.tapEnable(tap: tap, enable: true)
guard CGEvent.tapIsEnabled(tap: tap) else {
    emit("RESULT tap_create=ok tap_enabled=false")
    CFMachPortInvalidate(tap)
    exit(EXIT_FAILURE)
}

emit("RESULT tap_create=ok tap_enabled=true")
emit("Press the microphone key, then Fn+Microphone. Press Control-C to stop.")
CFRunLoopRun()
