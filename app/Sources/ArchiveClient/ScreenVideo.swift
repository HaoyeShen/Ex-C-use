import ArchiveCore
import CoreImage
import CoreVideo
import Foundation
import VideoToolbox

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
    private var yuvPool: CVPixelBufferPool?
    private var vtSession: VTPixelTransferSession?
    private var vtBand: Int = -1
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
        var yuvPool: CVPixelBufferPool?
        let yuvAttributes: [CFString: Any] = [
            kCVPixelBufferWidthKey: width,
            kCVPixelBufferHeightKey: height,
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary,
        ]
        if CVPixelBufferPoolCreate(nil, nil, yuvAttributes as CFDictionary, &yuvPool) == kCVReturnSuccess {
            self.yuvPool = yuvPool
        }
    }

    deinit {
        if let vtSession { VTPixelTransferSessionInvalidate(vtSession) }
    }

    private func ensureTransfer(band: Int) -> VTPixelTransferSession? {
        if let vtSession, vtBand == band { return vtSession }
        if let vtSession { VTPixelTransferSessionInvalidate(vtSession); self.vtSession = nil }
        var created: VTPixelTransferSession?
        guard VTPixelTransferSessionCreate(allocator: nil, pixelTransferSessionOut: &created) == noErr,
              let session = created else { return nil }
        VTSessionSetProperty(session, key: kVTPixelTransferPropertyKey_ScalingMode, value: kVTScalingMode_Letterbox)
        VTSessionSetProperty(session, key: kVTPixelTransferPropertyKey_RealTime, value: kCFBooleanTrue)
        let clean: [CFString: Any] = [
            kCVImageBufferCleanApertureWidthKey: width,
            kCVImageBufferCleanApertureHeightKey: height - band,
            kCVImageBufferCleanApertureHorizontalOffsetKey: 0,
            kCVImageBufferCleanApertureVerticalOffsetKey: -(band / 2),
        ]
        guard VTSessionSetProperty(session, key: kVTPixelTransferPropertyKey_DestinationCleanAperture,
                                   value: clean as CFDictionary) == noErr else {
            VTPixelTransferSessionInvalidate(session)
            return nil
        }
        vtSession = session
        vtBand = band
        return session
    }

    /// Hardware `VTPixelTransferSession` fast path into biplanar `420f` for the
    /// common single-window capture case, avoiding `BGRA -> NV12` conversion in
    /// WebRTC H.264. Applies fail-closed outward-rounded `4:2:0` redaction for
    /// `fields` and blacks out everything outside the bound app's `windowRect`.
    /// Returns nil for multi-window or unsupported cases so callers fall back cleanly.
    func renderPixelBuffer(_ source: CVPixelBuffer, mapping: Mapping, sequence: UInt64, capturedAt: Double,
                           fields: [CGRect], windowRects: [[Int]], markSequence: Bool,
                           jpegSequence: UInt32? = nil) -> ScreenVideoFrame? {
        guard windowRects.count == 1, windowRects[0].count == 4,
              windowRects[0][2] > 0, windowRects[0][3] > 0, sequence <= UInt32.max,
              let yuvPool,
              let session = ensureTransfer(band: markSequence ? Self.sequenceBandHeight : 0) else { return nil }
        let band = markSequence ? Self.sequenceBandHeight : 0
        let srcW = Double(CVPixelBufferGetWidth(source))
        let srcH = Double(CVPixelBufferGetHeight(source))
        let area = mapping.display
        guard srcW > 0, srcH > 0, area.widthPt > 0, area.heightPt > 0 else { return nil }
        var output: CVPixelBuffer?
        guard CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(nil, yuvPool, limit, &output) == kCVReturnSuccess,
              let output else { return nil }
        guard VTPixelTransferSessionTransferImage(session, from: source, to: output) == noErr else { return nil }

        let vpW = Double(width)
        let vpH = Double(height - band)
        let scale = min(vpW / srcW, vpH / srcH)
        let padX = floor((vpW - srcW * scale) / 2)
        let padY = floor((vpH - srcH * scale) / 2)
        let contentW = vpW - 2 * padX
        let contentH = vpH - 2 * padY
        let sx = contentW / srcW
        let sy = contentH / srcH
        let ptSX = srcW / area.widthPt
        let ptSY = srcH / area.heightPt

        guard CVPixelBufferLockBaseAddress(output, []) == kCVReturnSuccess else { return nil }
        defer { CVPixelBufferUnlockBaseAddress(output, []) }
        guard let yBase = CVPixelBufferGetBaseAddressOfPlane(output, 0)?.assumingMemoryBound(to: UInt8.self),
              let uvBase = CVPixelBufferGetBaseAddressOfPlane(output, 1)?.assumingMemoryBound(to: UInt8.self) else {
            return nil
        }
        let yStride = CVPixelBufferGetBytesPerRowOfPlane(output, 0)
        let uvStride = CVPixelBufferGetBytesPerRowOfPlane(output, 1)

        // Single allowed window: round inward to even chroma boundaries so no foreign pixel bleeds.
        let win = windowRects[0]
        let keepX0 = min(width, max(0, Int(ceil((padX + Double(win[0]) * sx) / 2.0)) * 2))
        let keepX1 = max(keepX0, min(width, Int(floor((padX + Double(win[0] + win[2]) * sx) / 2.0)) * 2))
        let keepY0 = min(height - band, max(0, Int(ceil((padY + Double(win[1]) * sy) / 2.0)) * 2))
        let keepY1 = max(keepY0, min(height - band, Int(floor((padY + Double(win[1] + win[3]) * sy) / 2.0)) * 2))

        // Black out everything outside the kept window rect (including letterbox & sequence band).
        Self.fillNV12Black(yBase: yBase, yStride: yStride, uvBase: uvBase, uvStride: uvStride,
                           x0: 0, y0: 0, x1: width, y1: keepY0)
        Self.fillNV12Black(yBase: yBase, yStride: yStride, uvBase: uvBase, uvStride: uvStride,
                           x0: 0, y0: keepY1, x1: width, y1: height)
        if keepX0 > 0 {
            Self.fillNV12Black(yBase: yBase, yStride: yStride, uvBase: uvBase, uvStride: uvStride,
                               x0: 0, y0: keepY0, x1: keepX0, y1: keepY1)
        }
        if keepX1 < width {
            Self.fillNV12Black(yBase: yBase, yStride: yStride, uvBase: uvBase, uvStride: uvStride,
                               x0: keepX1, y0: keepY0, x1: width, y1: keepY1)
        }

        // Redact password fields matching Capture.redacted (2 px margin + outward even chroma rounding).
        for f in fields where [f.origin.x, f.origin.y, f.size.width, f.size.height].allSatisfy(\.isFinite) &&
                              f.size.width > 0 && f.size.height > 0 {
            let localX0 = (Double(f.minX) - area.x) * ptSX - 2.0
            let localY0 = (Double(f.minY) - area.y) * ptSY - 2.0
            let localX1 = (Double(f.maxX) - area.x) * ptSX + 2.0
            let localY1 = (Double(f.maxY) - area.y) * ptSY + 2.0
            let fx0 = min(width, max(0, Int(floor((padX + localX0 * sx) / 2.0)) * 2))
            let fy0 = min(height - band, max(0, Int(floor((padY + localY0 * sy) / 2.0)) * 2))
            let fx1 = max(fx0, min(width, Int(ceil((padX + localX1 * sx) / 2.0)) * 2))
            let fy1 = max(fy0, min(height - band, Int(ceil((padY + localY1 * sy) / 2.0)) * 2))
            if fx1 > fx0 && fy1 > fy0 {
                Self.fillNV12Black(yBase: yBase, yStride: yStride, uvBase: uvBase, uvStride: uvStride,
                                   x0: fx0, y0: fy0, x1: fx1, y1: fy1)
            }
        }

        if markSequence {
            let seq = UInt32(sequence)
            for cell in 0..<34 {
                let white = cell == 0 || (cell > 1 && seq & (UInt32(1) << (cell - 2)) != 0)
                guard white else { continue }
                let x = 24 + cell * 24
                for y in (height - 14)..<(height - 2) {
                    memset(yBase.advanced(by: y * yStride + x), 255, 16)
                }
            }
        }
        return ScreenVideoFrame(pixels: output, sequence: sequence, jpegSequence: jpegSequence, capturedAt: capturedAt,
                                content: CGRect(x: padX, y: padY, width: contentW, height: contentH), mapping: mapping)
    }

    private static func fillNV12Black(yBase: UnsafeMutablePointer<UInt8>, yStride: Int,
                                      uvBase: UnsafeMutablePointer<UInt8>, uvStride: Int,
                                      x0: Int, y0: Int, x1: Int, y1: Int) {
        guard x1 > x0, y1 > y0 else { return }
        let w = x1 - x0
        for y in y0..<y1 {
            memset(yBase.advanced(by: y * yStride + x0), 0, w)
        }
        let ux0 = (x0 / 2) * 2
        let uw = max(0, ((x1 + 1) / 2) * 2 - ux0)
        guard uw > 0 else { return }
        for uy in (y0 / 2)..<((y1 + 1) / 2) {
            memset(uvBase.advanced(by: uy * uvStride + ux0), 128, uw)
        }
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
