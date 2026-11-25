import SwiftUI
import AppKit
import ImageIO

struct AnimatedGIFView: NSViewRepresentable {
    let gifName: String
    let bundle: Bundle
    @Binding var isAnimating: Bool
    var tintColor: NSColor? = nil

    func makeNSView(context: Context) -> GIFImageView {
        let view = GIFImageView(frame: .zero)
        view.loadGIF(named: gifName, from: bundle, tintColor: tintColor)
        view.isAnimating = isAnimating
        return view
    }

    func updateNSView(_ nsView: GIFImageView, context: Context) {
        nsView.loadGIF(named: gifName, from: bundle, tintColor: tintColor)
        nsView.isAnimating = isAnimating
    }

    static func dismantleNSView(_ nsView: GIFImageView, coordinator: ()) {
        nsView.isAnimating = false
    }
}

class GIFImageView: NSView {
    private var frames: [CGImage] = []
    private var frameDurations: [TimeInterval] = []
    private var currentFrameIndex = 0
    private var animationTimer: Timer?
    private var loadedGIFName: String?
    private var loadedBundleURL: URL?
    private var loadedTintColor: NSColor?
    var isAnimating: Bool = false {
        didSet {
            guard isAnimating != oldValue else { return }
            if isAnimating {
                startAnimation()
            } else {
                stopAnimation()
            }
        }
    }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        configureLayer()
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        configureLayer()
    }

    override var wantsUpdateLayer: Bool { true }

    private func configureLayer() {
        wantsLayer = true
        layer?.contentsGravity = .resizeAspect
        layer?.backgroundColor = CGColor.clear
        layer?.isOpaque = false
    }

    func loadGIF(named name: String, from bundle: Bundle, tintColor: NSColor? = nil) {
        let sameTint: Bool
        if let tintColor, let loadedTintColor {
            sameTint = tintColor.isEqual(loadedTintColor)
        } else {
            sameTint = tintColor == nil && loadedTintColor == nil
        }
        guard name != loadedGIFName || bundle.bundleURL != loadedBundleURL || !sameTint else { return }
        loadedGIFName = name
        loadedBundleURL = bundle.bundleURL
        loadedTintColor = tintColor

        stopAnimation()
        currentFrameIndex = 0
        frames.removeAll()
        frameDurations.removeAll()
        layer?.contents = nil

        guard let url = bundle.url(forResource: name, withExtension: "gif"),
              let source = CGImageSourceCreateWithURL(url as CFURL, nil) else {
            NSLog("Unable to load GIF resource %@ from %@", name, bundle.bundlePath)
            return
        }

        let count = CGImageSourceGetCount(source)

        for i in 0..<count {
            if let cgImage = CGImageSourceCreateImageAtIndex(source, i, nil) {
                // Keep source alpha intact; the white recording artwork sits
                // on a transparent background and must remain visible.
                frames.append(tintColor.flatMap { tinted(cgImage, with: $0) } ?? cgImage)

                let properties = CGImageSourceCopyPropertiesAtIndex(source, i, nil) as? [String: Any]
                let gifProperties = properties?[kCGImagePropertyGIFDictionary as String] as? [String: Any]
                let delay = gifProperties?[kCGImagePropertyGIFUnclampedDelayTime as String] as? TimeInterval
                    ?? gifProperties?[kCGImagePropertyGIFDelayTime as String] as? TimeInterval
                    ?? 0.1
                frameDurations.append(max(delay, 0.01))
            }
        }

        guard let firstFrame = frames.first else {
            NSLog("GIF resource %@ has no decodable frames", url.path)
            return
        }

        layer?.contents = firstFrame
        startAnimation()
    }

    private func tinted(_ image: CGImage, with color: NSColor) -> CGImage? {
        let rect = CGRect(x: 0, y: 0, width: image.width, height: image.height)
        guard let context = CGContext(
            data: nil,
            width: image.width,
            height: image.height,
            bitsPerComponent: 8,
            bytesPerRow: image.width * 4,
            space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        ) else { return nil }
        context.draw(image, in: rect)
        context.setBlendMode(.sourceIn)
        context.setFillColor(color.cgColor)
        context.fill(rect)
        return context.makeImage()
    }

    private func startAnimation() {
        guard isAnimating, window != nil, animationTimer == nil, frames.count > 1 else { return }
        animateNextFrame()
    }

    private func animateNextFrame() {
        guard isAnimating, window != nil, frames.count > 1 else { return }

        let duration = frameDurations[currentFrameIndex]
        let timer = Timer(timeInterval: duration, repeats: false) { [weak self] _ in
            guard let self = self else { return }
            self.animationTimer = nil
            guard self.isAnimating, self.window != nil, self.frames.count > 1 else { return }
            self.currentFrameIndex = (self.currentFrameIndex + 1) % self.frames.count
            self.layer?.contents = self.frames[self.currentFrameIndex]
            self.animateNextFrame()
        }
        animationTimer = timer
        RunLoop.main.add(timer, forMode: .common)
    }

    private func stopAnimation() {
        animationTimer?.invalidate()
        animationTimer = nil
    }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        if window == nil {
            stopAnimation()
        } else {
            startAnimation()
        }
    }

    deinit {
        stopAnimation()
    }
}

struct AnimatedGIFView_Previews: PreviewProvider {
    static var previews: some View {
        AnimatedGIFView(gifName: "record5", bundle: .main, isAnimating: .constant(true))
            .frame(width: CursorOverlayManager.overlaySize, height: CursorOverlayManager.overlaySize)
    }
}
