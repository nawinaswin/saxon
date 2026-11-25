import SwiftUI
import AppKit

final class CursorOverlayWindow: NSPanel {
    init() {
        super.init(
            contentRect: NSRect(
                x: 0, y: 0,
                width: CursorOverlayManager.overlaySize,
                height: CursorOverlayManager.overlaySize
            ),
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )

        isReleasedWhenClosed = false
        hidesOnDeactivate = false
        level = .screenSaver + 1
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        backgroundColor = .clear
        isOpaque = false
        hasShadow = false
        ignoresMouseEvents = true
        titlebarAppearsTransparent = true
        titleVisibility = .hidden
    }

    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}
