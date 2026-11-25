import SwiftUI
import AppKit
import ImageIO

// Observe frames only in the label so animation does not rebuild the menu's
// recording controls. MenuBarExtra owns the sole status item and its clicks.
struct AnimatedMenuBarIconLabel: View {
    @ObservedObject private var icon = AnimatedMenuBarIcon.shared

    var body: some View {
        Image(nsImage: icon.image)
            .accessibilityLabel("Saxon Dictation Control")
    }
}

@MainActor
final class AnimatedMenuBarIcon: ObservableObject {
    static let shared = AnimatedMenuBarIcon()

    @Published private(set) var image: NSImage

    private struct Frame {
        let image: NSImage
        let duration: TimeInterval
    }

    private let recordingFrames: [Frame]
    private let transcribingFrames: [Frame]
    private let loadingFrames: [Frame]
    private let idleImage: NSImage
    private var currentFrameIndex = 0
    private var animationTimer: Timer?
    private var currentMode: Mode = .idle
    private var animationEnabled = true

    enum Mode {
        case idle
        case loading
        case recording
        case transcribing
    }

    private init() {
        idleImage = Self.loadStaticLoadingImage()
        image = idleImage
        recordingFrames = Self.loadGIF(named: "record5")
        transcribingFrames = Self.loadGIF(named: "transcribe5")
        loadingFrames = Self.loadGIF(named: "model_loading1")
    }

    func setMode(_ mode: Mode) {
        // Status is polled repeatedly during recording and transcription.
        // Only a mode change should restart playback at the first frame.
        guard mode != currentMode else { return }
        animationTimer?.invalidate()
        animationTimer = nil
        currentMode = mode
        currentFrameIndex = 0
        updateImage()
        scheduleNextFrame()
    }

    func setAnimationEnabled(_ enabled: Bool) {
        guard animationEnabled != enabled else { return }
        animationEnabled = enabled
        animationTimer?.invalidate()
        animationTimer = nil
        currentFrameIndex = 0
        updateImage()
        scheduleNextFrame()
    }

    private static func loadGIF(named name: String) -> [Frame] {
        guard let url = Bundle.main.url(forResource: name, withExtension: "gif"),
              let source = CGImageSourceCreateWithURL(url as CFURL, nil) else { return [] }

        return (0..<CGImageSourceGetCount(source)).compactMap { index in
            guard let cgImage = CGImageSourceCreateImageAtIndex(source, index, nil) else { return nil }
            let image = NSImage(cgImage: cgImage, size: NSSize(width: 18, height: 18))
            // Menu bar images need to follow the system's foreground color so
            // the dark artwork remains visible in both light and dark menus.
            image.isTemplate = true

            let properties = CGImageSourceCopyPropertiesAtIndex(source, index, nil) as? [String: Any]
            let gifProperties = properties?[kCGImagePropertyGIFDictionary as String] as? [String: Any]
            let delay = gifProperties?[kCGImagePropertyGIFUnclampedDelayTime as String] as? TimeInterval
                ?? gifProperties?[kCGImagePropertyGIFDelayTime as String] as? TimeInterval
                ?? 0.1
            // Keep each GIF's timing with its frames; the two animations can
            // have different lengths and frame delays.
            return Frame(image: image, duration: max(delay, 0.01))
        }
    }

    private var frames: [Frame] {
        if currentMode == .loading {
            // Show the model-specific loading mark even when menu bar
            // animation is disabled; in that case the first frame is static.
            return animationEnabled ? loadingFrames : Array(loadingFrames.prefix(1))
        }
        guard animationEnabled else { return [] }
        switch currentMode {
        case .loading: return loadingFrames
        case .recording: return recordingFrames
        case .transcribing: return transcribingFrames
        case .idle: return []
        }
    }

    private func scheduleNextFrame() {
        guard frames.count > 1 else { return }
        let timer = Timer(timeInterval: frames[currentFrameIndex].duration, repeats: false) { [weak self] timer in
            // This timer is installed exclusively on the main run loop.
            MainActor.assumeIsolated {
                guard let self, self.animationTimer === timer else { return }
                self.animationTimer = nil
                self.currentFrameIndex = (self.currentFrameIndex + 1) % self.frames.count
                self.updateImage()
                self.scheduleNextFrame()
            }
        }
        animationTimer = timer
        // Keep advancing while the menu is open as well as during normal use.
        RunLoop.main.add(timer, forMode: .common)
    }

    private func updateImage() {
        if !frames.isEmpty {
            image = frames[currentFrameIndex].image
        } else if currentMode == .idle {
            image = idleImage
        } else {
            image = Self.symbolImage(for: currentMode)
        }
    }

    private static func loadStaticLoadingImage() -> NSImage {
        guard let url = Bundle.main.url(forResource: "model_loading_static", withExtension: "png"),
              let image = NSImage(contentsOf: url) else {
            return NSImage(size: NSSize(width: 18, height: 18))
        }
        image.size = NSSize(width: 18, height: 18)
        image.isTemplate = true
        return image
    }

    private static func symbolImage(for mode: Mode) -> NSImage {
        let symbolName: String
        switch mode {
        case .loading: symbolName = "arrow.triangle.2.circlepath"
        case .idle: symbolName = "waveform"
        case .recording: symbolName = "record.circle.fill"
        case .transcribing: symbolName = "waveform"
        }
        let image = NSImage(systemSymbolName: symbolName, accessibilityDescription: "Saxon")?
            .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: 16, weight: .medium))
            ?? NSImage(size: NSSize(width: 18, height: 18))
        image.size = NSSize(width: 18, height: 18)
        image.isTemplate = true
        return image
    }
}
