import ArchiveCore
import CoreImage
import CoreVideo
import Foundation

/// A fully materialized, filtered frame. Coordinates are relative to the
/// top-left of the transmitted frame. Areas outside content are black.
struct ScreenVideoFrame {
    let pixels: CVPixelBuffer
    let sequence: UInt64
    let jpegSequence: UInt32?
    let capturedAt: Double
    let content: CGRect
    let mapping: Mapping

}

/// Capture can outrun the transport. Keep at most one waiting frame, and
/// never reuse a feed whose privacy, target, or user control has been revoked.
final class ScreenVideoFeed: @unchecked Sendable {
    enum End: String { case user, privacy, target, capture, transport }
    private let lock = NSLock()
    private let queue = DispatchQueue(label: "ex_c_use.video", qos: .userInitiated)
    private var accepting = true
    private var scheduled = false
    private var pending: ScreenVideoFrame?
    private var newestSequence: UInt64 = 0
    private var newestCapture: Double = -.infinity
    let marksSequence: Bool
    private let onFrame: (ScreenVideoFrame) -> Void
    private let onEnd: (End) -> Void

    init(marksSequence: Bool, onFrame: @escaping (ScreenVideoFrame) -> Void, onEnd: @escaping (End) -> Void) {
        self.marksSequence = marksSequence
        self.onFrame = onFrame
        self.onEnd = onEnd
    }

    var active: Bool { lock.withLock { accepting } }

    func submit(_ frame: ScreenVideoFrame) {
        let schedule = lock.withLock {
            // An older render may finish after a newer frame. Never replace
            // either the pending frame or the last delivered mapping with it.
            guard accepting, frame.sequence > newestSequence, frame.capturedAt.isFinite,
                  frame.capturedAt >= 0, frame.capturedAt >= newestCapture else { return false }
            newestSequence = frame.sequence
            newestCapture = frame.capturedAt
            pending = frame
            guard !scheduled else { return false }
            scheduled = true
            return true
        }
        if schedule { queue.async { [self] in drain() } }
    }

    private func drain() {
        while let frame = lock.withLock({ () -> ScreenVideoFrame? in
            guard accepting, let frame = pending else { scheduled = false; return nil }
            pending = nil
            return frame
        }) {
            onFrame(frame)
        }
    }

    func end(_ reason: End) {
        let changed = lock.withLock {
            guard accepting else { return false }
            accepting = false
            pending = nil
            return true
        }
        if changed { onEnd(reason) }
    }
}

/// Owned by the capture queue. The pool is bounded, and its output cannot
/// alias a ScreenCaptureKit buffer. Baseline Level 3.1 fits this canvas.
final class ScreenVideoRenderer {
    static let width = 1024
    static let height = 664
    static let sequenceBandHeight = 16

    let width: Int
    let height: Int
    private let pool: CVPixelBufferPool
    private let limit = [kCVPixelBufferPoolAllocationThresholdKey: 8] as CFDictionary
    private let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
    private let canvas: CGRect

    init?(width: Int = ScreenVideoRenderer.width, height: Int = ScreenVideoRenderer.height) {
        guard width >= 1024, height >= 664, width % 2 == 0, height % 2 == 0 else { return nil }
        self.width = width
        self.height = height
        self.canvas = CGRect(x: 0, y: 0, width: width, height: height)
        var pool: CVPixelBufferPool?
        let attributes: [CFString: Any] = [
            kCVPixelBufferWidthKey: width,
            kCVPixelBufferHeightKey: height,
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary,
        ]
        guard CVPixelBufferPoolCreate(nil, nil, attributes as CFDictionary, &pool) == kCVReturnSuccess,
              let pool else { return nil }
        self.pool = pool
    }

    /// `image` is already clipped to the app window union and redacted.
    func render(_ image: CIImage, mapping: Mapping, sequence: UInt64, capturedAt: Double,
                context: CIContext, markSequence: Bool, jpegSequence: UInt32? = nil) -> ScreenVideoFrame? {
        var output: CVPixelBuffer?
        guard image.extent.width > 0, image.extent.height > 0, sequence <= UInt32.max,
              CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(nil, pool, limit, &output) == kCVReturnSuccess,
              let output else { return nil }
        let band = markSequence ? CGFloat(Self.sequenceBandHeight) : 0
        let viewport = CGRect(x: 0, y: band, width: canvas.width, height: canvas.height - band)
        let scale = min(viewport.width / image.extent.width, viewport.height / image.extent.height)
        // A symmetric, integral content rect keeps top-left coordinate
        // conversion independent of Core Image's bottom-left origin.
        let padX = floor((viewport.width - image.extent.width * scale) / 2)
        let padY = floor((viewport.height - image.extent.height * scale) / 2)
        let bounds = viewport.insetBy(dx: padX, dy: padY)
        let view = image.transformed(by: CGAffineTransform(translationX: -image.extent.minX, y: -image.extent.minY))
            .transformed(by: CGAffineTransform(scaleX: bounds.width / image.extent.width,
                                             y: bounds.height / image.extent.height))
            .transformed(by: CGAffineTransform(translationX: bounds.minX, y: bounds.minY))
            .cropped(to: bounds)
        let black = CIImage(color: .black).cropped(to: canvas)
        let canvasImage = view.composited(over: black)
        context.render(canvasImage, to: output, bounds: canvas, colorSpace: colorSpace)
        // Paint the sequence outside the window image. It travels through H.264,
        // so metadata for a frame the decoder dropped cannot identify new pixels.
        if markSequence && !Self.writeSequence(UInt32(sequence), to: output, height: height) { return nil }
        return ScreenVideoFrame(pixels: output, sequence: sequence, jpegSequence: jpegSequence, capturedAt: capturedAt,
                                content: CGRect(x: padX, y: padY, width: bounds.width, height: bounds.height), mapping: mapping)
    }

    private static func writeSequence(_ sequence: UInt32, to output: CVPixelBuffer, height: Int) -> Bool {
        guard CVPixelBufferLockBaseAddress(output, []) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(output, []) }
        guard let base = CVPixelBufferGetBaseAddress(output) else { return false }
        let stride = CVPixelBufferGetBytesPerRow(output)
        // The guard cells distinguish a marked frame from an unmarked frame.
        for cell in 0..<34 {
            let white = cell == 0 || (cell > 1 && sequence & (UInt32(1) << (cell - 2)) != 0)
            guard white else { continue }
            for y in (height - 14)..<(height - 2) {
                memset(base.advanced(by: y * stride + (24 + cell * 24) * 4), 255, 16 * 4)
            }
        }
        return true
    }

}
