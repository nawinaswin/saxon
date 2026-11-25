import SwiftUI
import AppKit
import ApplicationServices

@MainActor
final class CursorOverlayManager: ObservableObject {
    static let shared = CursorOverlayManager()
    static let overlaySize: CGFloat = 32

    @Published private(set) var isOverlayVisible = false
    @Published private(set) var overlayMode: OverlayMode = .none

    enum OverlayMode {
        case none
        case recording
        case transcribing
    }

    // Keep the caret/text-field implementation available for future use. The
    // current UI follows the pointer and does not need Accessibility access.
    private enum Placement { case pointer, textInsertion }
    private let placement: Placement = .pointer
    private var isEnabled = true

    private struct TextTarget {
        let element: AXUIElement
        let pid: pid_t
        // Relative to the field so moving its window does not leave the
        // fallback attached to an old screen coordinate.
        var clickOffset: CGPoint?
    }

    private let overlayWindow = CursorOverlayWindow()
    private var lastTextTarget: TextTarget?
    private var lastApplicationClick: (point: CGPoint, pid: pid_t)?
    private var sessionAnchor: CGRect?
    nonisolated(unsafe) private var mouseMonitor: Any?
    nonisolated(unsafe) private var pointerGlobalMonitor: Any?
    nonisolated(unsafe) private var pointerLocalMonitor: Any?
    nonisolated(unsafe) private var keyMonitor: Any?
    nonisolated(unsafe) private var activationObserver: NSObjectProtocol?
    nonisolated(unsafe) private var pendingAnchorUpdate: Task<Void, Never>?
    private var pendingTextClick: (point: CGPoint, pid: pid_t)?
    private var accessibilityEnabledPIDs: Set<pid_t> = []

    private init() {
        let hostingView = NSHostingView(rootView: CursorOverlayContentView(manager: self))
        hostingView.frame = NSRect(x: 0, y: 0, width: Self.overlaySize, height: Self.overlaySize)
        overlayWindow.contentView = hostingView
    }

    func startMonitoring() {
        guard placement == .textInsertion else { return }
        startTrackingTextTarget()
        refreshAccessibility()
    }

    nonisolated func stopMonitoring() {
        nonisolated(unsafe) let mouseMonitor = mouseMonitor
        nonisolated(unsafe) let keyMonitor = keyMonitor
        nonisolated(unsafe) let activationObserver = activationObserver
        nonisolated(unsafe) let pendingAnchorUpdate = pendingAnchorUpdate
        nonisolated(unsafe) let pointerGlobalMonitor = pointerGlobalMonitor
        nonisolated(unsafe) let pointerLocalMonitor = pointerLocalMonitor
        
        if let monitor = mouseMonitor {
            NSEvent.removeMonitor(monitor)
        }
        if let monitor = keyMonitor {
            NSEvent.removeMonitor(monitor)
        }
        if let observer = activationObserver {
            NSWorkspace.shared.notificationCenter.removeObserver(observer)
        }
        pendingAnchorUpdate?.cancel()
        if let monitor = pointerGlobalMonitor { NSEvent.removeMonitor(monitor) }
        if let monitor = pointerLocalMonitor { NSEvent.removeMonitor(monitor) }
        self.pointerGlobalMonitor = nil
        self.pointerLocalMonitor = nil
    }

    func setEnabled(_ enabled: Bool) {
        isEnabled = enabled
        if !enabled { hideOverlay() }
    }

    func showRecordingOverlay() {
        showOverlay(.recording)
    }

    func showTranscribingOverlay() {
        showOverlay(.transcribing)
    }

    func hideOverlay() {
        // A mode can be active while its target position is unavailable.
        guard overlayMode != .none || isOverlayVisible || pointerGlobalMonitor != nil else { return }
        overlayMode = .none
        isOverlayVisible = false
        sessionAnchor = nil
        stopFollowingPointer()
        overlayWindow.orderOut(nil)
    }

    private func showOverlay(_ mode: OverlayMode) {
        guard isEnabled else { return }
        guard !isOverlayVisible || overlayMode != mode else { return }
        overlayMode = mode
        refreshAccessibility()
        refreshOverlayPosition()
        if placement == .pointer { startFollowingPointer() }
    }

    private func startFollowingPointer() {
        guard pointerGlobalMonitor == nil && pointerLocalMonitor == nil else { return }
        // Event driven movement avoids the visible lag of sampling at 30 Hz.
        // Use both monitors so pointer movement is followed in other apps and
        // while Saxon's own menu bar controls are active.
        let movementEvents: NSEvent.EventTypeMask = [
            .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged
        ]
        pointerGlobalMonitor = NSEvent.addGlobalMonitorForEvents(matching: movementEvents) { [weak self] _ in
            MainActor.assumeIsolated { self?.refreshOverlayPosition() }
        }
        pointerLocalMonitor = NSEvent.addLocalMonitorForEvents(matching: movementEvents) { [weak self] event in
            MainActor.assumeIsolated { self?.refreshOverlayPosition() }
            return event
        }
    }

    private func stopFollowingPointer() {
        if let monitor = pointerGlobalMonitor { NSEvent.removeMonitor(monitor) }
        if let monitor = pointerLocalMonitor { NSEvent.removeMonitor(monitor) }
        pointerGlobalMonitor = nil
        pointerLocalMonitor = nil
    }

    private func refreshOverlayPosition() {
        guard overlayMode != .none else { return }
        if placement == .pointer {
            let point = NSEvent.mouseLocation
            let screen = NSScreen.screens.first { NSMouseInRect(point, $0.frame, false) }
                ?? NSScreen.main ?? NSScreen.screens.first
            if let frame = screen?.frame {
                let origin = Self.pointerPosition(at: point, in: frame)
                if overlayWindow.frame.origin != origin { overlayWindow.setFrameOrigin(origin) }
                if !isOverlayVisible || !overlayWindow.isVisible {
                    isOverlayVisible = true
                    overlayWindow.orderFrontRegardless()
                }
            }
            return
        }
        guard let anchor = insertionAnchor() ?? lastClickAnchor() ?? sessionAnchor else {
            // No text position or click has been seen yet. Once there is a
            // click, it remains usable even without Accessibility permission.
            isOverlayVisible = false
            overlayWindow.orderOut(nil)
            return
        }
        sessionAnchor = anchor
        overlayWindow.setFrameOrigin(overlayPosition(beside: anchor))
        isOverlayVisible = true
        overlayWindow.orderFrontRegardless()
    }

    // An optional cursor animation must never raise a permission dialog at
    // launch. Recheck silently so granting access takes effect without a restart.
    func refreshAccessibility() {
        guard placement == .textInsertion else { return }
        if AXIsProcessTrusted() {
            installKeyMonitorIfNeeded()
        } else if let monitor = keyMonitor {
            NSEvent.removeMonitor(monitor)
            keyMonitor = nil
        }
    }

    private func startTrackingTextTarget() {
        // This singleton owns the monitors for the lifetime of the app. Mouse
        // movement is deliberately absent: only a click can supply a fallback.
        // Keep mouse monitoring separate from the permission-gated keyboard
        // monitor so click-based placement also works without Accessibility.
        mouseMonitor = NSEvent.addGlobalMonitorForEvents(matching: .leftMouseUp) { [weak self] event in
            guard let self else { return }
            let click: CGPoint
            if let location = event.cgEvent?.location {
                // Use the event's captured position, even if the pointer has
                // moved again before this callback is delivered.
                let primaryTop = NSScreen.screens.first?.frame.maxY ?? 0
                click = CGPoint(x: location.x, y: primaryTop - location.y)
            } else if let window = event.window {
                click = window.convertPoint(toScreen: event.locationInWindow)
            } else {
                click = event.locationInWindow
            }
            self.rememberApplicationClick(click)
            self.scheduleTargetUpdate(clickedAt: click)
        }
        activationObserver = NSWorkspace.shared.notificationCenter.addObserver(
            forName: NSWorkspace.didActivateApplicationNotification, object: nil, queue: .main
        ) { [weak self] _ in
            Task { @MainActor [weak self] in
                // Some Electron apps create their accessibility tree lazily.
                _ = self?.targetApplication()
                self?.scheduleTargetUpdate(clickedAt: nil)
            }
        }
        _ = targetApplication()
        scheduleTargetUpdate(clickedAt: nil)
    }

    private func installKeyMonitorIfNeeded() {
        guard keyMonitor == nil else { return }
        keyMonitor = NSEvent.addGlobalMonitorForEvents(matching: .keyUp) { [weak self] _ in
            self?.scheduleTargetUpdate(clickedAt: nil)
        }
    }

    private func rememberApplicationClick(_ point: CGPoint) {
        guard let pid = NSWorkspace.shared.frontmostApplication?.processIdentifier,
              pid != ProcessInfo.processInfo.processIdentifier,
              NSScreen.screens.contains(where: { $0.visibleFrame.contains(point) }) else { return }
        // Save before asking AX anything. A missing/unsupported text field
        // must not throw away the user's only useful placement information.
        // visibleFrame excludes menu-bar and Dock clicks.
        lastApplicationClick = (point, pid)
    }

    private func targetProcessIdentifier() -> pid_t? {
        guard let frontmost = NSWorkspace.shared.frontmostApplication else { return nil }
        if frontmost.processIdentifier == ProcessInfo.processInfo.processIdentifier {
            return lastApplicationClick?.pid ?? lastTextTarget?.pid
        }
        return frontmost.processIdentifier
    }

    private func lastClickAnchor() -> CGRect? {
        guard let click = lastApplicationClick, click.pid == targetProcessIdentifier() else { return nil }
        return CGRect(origin: click.point, size: CGSize(width: 0, height: 1))
    }

    private func scheduleTargetUpdate(clickedAt point: CGPoint?) {
        if let point, let pid = NSWorkspace.shared.frontmostApplication?.processIdentifier {
            pendingTextClick = (point, pid)
        }
        pendingAnchorUpdate?.cancel()
        pendingAnchorUpdate = Task { [weak self] in
            // Global event callbacks can precede the target app updating its
            // focused field and selected range. Read them after that update.
            do { try await Task.sleep(nanoseconds: 100_000_000) }
            catch { return }
            guard let self else { return }
            // A key release immediately after a click must not discard it.
            // Also do not attach a delayed click to a different application.
            let click = self.pendingTextClick
            self.pendingTextClick = nil
            let point = click?.pid == NSWorkspace.shared.frontmostApplication?.processIdentifier
                ? click?.point : nil
            self.rememberFocusedTarget(clickedAt: point)
            self.refreshOverlayPosition()
        }
    }

    private func targetApplication() -> (element: AXUIElement, pid: pid_t)? {
        guard AXIsProcessTrusted(), let pid = targetProcessIdentifier() else { return nil }
        // Opening Saxon's controls should keep the target where the user left
        // the insertion point, rather than selecting the menu's controls.
        guard NSRunningApplication(processIdentifier: pid)?.isTerminated == false else { return nil }
        let application = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(application, 0.1)
        if accessibilityEnabledPIDs.insert(pid).inserted {
            // Electron documents this opt-in. Other apps can simply return
            // attributeUnsupported; their standard accessibility path remains.
            AXUIElementSetAttributeValue(application, "AXManualAccessibility" as CFString, kCFBooleanTrue)
        }
        return (application, pid)
    }

    private func focusedTextElement(in application: AXUIElement) -> AXUIElement? {
        guard let focused = attribute(kAXFocusedUIElementAttribute, of: application),
              CFGetTypeID(focused) == AXUIElementGetTypeID() else { return nil }
        var element = focused as! AXUIElement
        // Web editors sometimes focus a child of the editable text control.
        for _ in 0..<6 {
            AXUIElementSetMessagingTimeout(element, 0.1)
            let role = attribute(kAXRoleAttribute, of: element) as? String
            if role == kAXTextFieldRole || role == kAXTextAreaRole || role == kAXComboBoxRole {
                return element
            }
            var settable = DarwinBoolean(false)
            if attribute(kAXSelectedTextRangeAttribute, of: element) != nil,
               AXUIElementIsAttributeSettable(element, kAXValueAttribute as CFString, &settable) == .success,
               settable.boolValue {
                return element
            }
            guard let parent = attribute(kAXParentAttribute, of: element),
                  CFGetTypeID(parent) == AXUIElementGetTypeID() else { break }
            element = parent as! AXUIElement
        }
        return nil
    }

    private func rememberFocusedTarget(clickedAt point: CGPoint?) {
        guard let application = targetApplication(),
              let element = focusedTextElement(in: application.element) else { return }
        let sameTarget = lastTextTarget.map { $0.pid == application.pid && CFEqual($0.element, element) } ?? false
        var target = TextTarget(element: element, pid: application.pid,
                                clickOffset: sameTarget ? lastTextTarget?.clickOffset : nil)
        if let point, let bounds = textFieldBounds(element), bounds.contains(point) {
            // Only accept the captured click if the resulting focused element
            // is editable and the click was actually inside that text field.
            target.clickOffset = CGPoint(x: point.x - bounds.minX, y: point.y - bounds.minY)
        }
        lastTextTarget = target
    }

    private func insertionAnchor() -> CGRect? {
        guard let application = targetApplication() else { return nil }
        rememberFocusedTarget(clickedAt: nil)
        guard let target = lastTextTarget, target.pid == application.pid else { return nil }
        // Do not reuse a click from another window of the same application.
        if let focusedWindow = attribute(kAXFocusedWindowAttribute, of: application.element),
           let targetWindow = attribute(kAXWindowAttribute, of: target.element),
           !CFEqual(focusedWindow, targetWindow) { return nil }

        if let caret = caretBounds(target.element) { return caret }
        guard let offset = target.clickOffset, let field = textFieldBounds(target.element) else { return nil }
        let point = CGPoint(x: field.minX + offset.x, y: field.minY + offset.y)
        guard field.contains(point) else { return nil }
        return CGRect(origin: point, size: CGSize(width: 0, height: 1))
    }

    private func caretBounds(_ element: AXUIElement) -> CGRect? {
        guard let selected = attribute(kAXSelectedTextRangeAttribute, of: element),
              CFGetTypeID(selected) == AXValueGetTypeID() else { return nil }
        var range = CFRange()
        guard AXValueGetValue(selected as! AXValue, .cfRange, &range), range.location >= 0 else { return nil }
        range.length = 0
        guard let caretRange = AXValueCreate(.cfRange, &range) else { return nil }
        var value: CFTypeRef?
        guard AXUIElementCopyParameterizedAttributeValue(
            element, kAXBoundsForRangeParameterizedAttribute as CFString, caretRange, &value
        ) == .success, let value, CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
        var rect = CGRect.zero
        guard AXValueGetValue(value as! AXValue, .cgRect, &rect), validBounds(rect) else { return nil }
        let caret = appKitRect(from: rect)
        // Some editors return an empty/default screen position when they do
        // not implement caret geometry. Prefer the verified click in that case.
        if let field = textFieldBounds(element),
           !field.insetBy(dx: -2, dy: -2).contains(CGPoint(x: caret.midX, y: caret.midY)) { return nil }
        return caret
    }

    private func textFieldBounds(_ element: AXUIElement) -> CGRect? {
        guard let position = attribute(kAXPositionAttribute, of: element),
              let size = attribute(kAXSizeAttribute, of: element),
              CFGetTypeID(position) == AXValueGetTypeID(),
              CFGetTypeID(size) == AXValueGetTypeID() else { return nil }
        var point = CGPoint.zero
        var dimensions = CGSize.zero
        guard AXValueGetValue(position as! AXValue, .cgPoint, &point),
              AXValueGetValue(size as! AXValue, .cgSize, &dimensions) else { return nil }
        let rect = CGRect(origin: point, size: dimensions)
        return validBounds(rect) ? appKitRect(from: rect) : nil
    }

    private func attribute(_ name: String, of element: AXUIElement) -> CFTypeRef? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, name as CFString, &value) == .success else { return nil }
        return value
    }

    private func validBounds(_ rect: CGRect) -> Bool {
        rect.origin.x.isFinite && rect.origin.y.isFinite &&
            rect.width.isFinite && rect.height.isFinite && rect.width >= 0 && rect.height > 0
    }

    private func appKitRect(from rect: CGRect) -> CGRect {
        let primaryTop = NSScreen.screens.first?.frame.maxY ?? 0
        return CGRect(x: rect.minX, y: primaryTop - rect.maxY, width: rect.width, height: rect.height)
    }

    private func overlayPosition(beside anchor: CGRect) -> CGPoint {
        let size = Self.overlaySize
        let offset: CGFloat = 8
        let anchorPoint = CGPoint(x: anchor.midX, y: anchor.midY)
        let screen = NSScreen.screens.first { NSMouseInRect(anchorPoint, $0.frame, false) }
            ?? NSScreen.main ?? NSScreen.screens.first
        guard let frame = screen?.visibleFrame else { return anchor.origin }

        var x = anchor.maxX + offset
        if x + size > frame.maxX { x = anchor.minX - size - offset }
        return CGPoint(
            x: min(max(x, frame.minX), frame.maxX - size),
            y: min(max(anchor.midY - size / 2, frame.minY), frame.maxY - size)
        )
    }

    static func pointerPosition(at point: CGPoint, in frame: CGRect) -> CGPoint {
        let size = overlaySize
        let gap: CGFloat = 18
        // Keep the pointer clear; use its left side only at the display edge.
        let x = point.x + gap + size <= frame.maxX
            ? point.x + gap : point.x - gap - size
        return CGPoint(
            x: min(max(x, frame.minX), frame.maxX - size),
            y: min(max(point.y - size / 2, frame.minY), frame.maxY - size)
        )
    }
}

@MainActor
private struct CursorOverlayContentView: View {
    @ObservedObject var manager: CursorOverlayManager

    var body: some View {
        Group {
            switch manager.overlayMode {
            case .recording:
                AnimatedGIFView(gifName: "record5", bundle: .main, isAnimating: .constant(true), tintColor: .white)
                    .shadow(color: .black.opacity(0.7), radius: 1)
            case .transcribing:
                AnimatedGIFView(gifName: "transcribe5", bundle: .main, isAnimating: .constant(true), tintColor: .white)
                    .shadow(color: .black.opacity(0.7), radius: 1)
            case .none:
                EmptyView()
            }
        }
        .frame(width: CursorOverlayManager.overlaySize, height: CursorOverlayManager.overlaySize)
    }
}
