import SwiftUI
import ImageIO

struct AnimatedGIFView: NSViewRepresentable {
    let gifName: String
    let bundle: Bundle
    @Binding var isAnimating: Bool

    func makeNSView(context: Context) -> GIFImageView {
        let view = GIFImageView(frame: .zero)
        view.loadGIF(named: gifName, from: bundle)
        view.isAnimating = isAnimating
        return view
    }

    func updateNSView(_ nsView: GIFImageView, context: Context) {
        nsView.loadGIF(named: gifName, from: bundle)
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

    func loadGIF(named name: String, from bundle: Bundle) {
        guard name != loadedGIFName || bundle.bundleURL != loadedBundleURL else { return }
        loadedGIFName = name
        loadedBundleURL = bundle.bundleURL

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
                frames.append(removingWhiteMatte(from: cgImage) ?? cgImage)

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

    private func removingWhiteMatte(from image: CGImage) -> CGImage? {
        // The supplied animations have white baked into every frame. Remove
        // that matte once at decode time, including the white mixed into edge
        // pixels, so scaling does not leave a pale fringe on dark backgrounds.
        let bytesPerRow = image.width * 4
        guard let colorSpace = CGColorSpace(name: CGColorSpace.sRGB),
              let bitmap = CGContext(
                data: nil, width: image.width, height: image.height,
                bitsPerComponent: 8, bytesPerRow: bytesPerRow, space: colorSpace,
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue |
                    CGBitmapInfo.byteOrder32Big.rawValue
              ), let data = bitmap.data else { return nil }

        bitmap.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
        let pixels = data.assumingMemoryBound(to: UInt8.self)
        for offset in stride(from: 0, to: bytesPerRow * image.height, by: 4) {
            let alpha = pixels[offset + 3]
            let white = min(alpha, min(pixels[offset], min(pixels[offset + 1], pixels[offset + 2])))
            // RGBA is premultiplied: subtract the white contribution from
            // both RGB and alpha. White becomes clear, black stays black,
            // and antialiased edges retain smooth partial coverage.
            pixels[offset] -= white
            pixels[offset + 1] -= white
            pixels[offset + 2] -= white
            pixels[offset + 3] -= white
        }
        return bitmap.makeImage()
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
        AnimatedGIFView(gifName: "record2", bundle: .main, isAnimating: .constant(true))
            .frame(width: CursorOverlayManager.overlaySize, height: CursorOverlayManager.overlaySize)
    }
}
