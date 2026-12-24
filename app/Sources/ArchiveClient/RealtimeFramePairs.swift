#if canImport(ECUWebRTC)
import CoreFoundation
import CoreGraphics
import CoreVideo
import Foundation

/// Held under the publisher session lock. A failed, extra or missing command
/// can never give the receiver an earlier cut-off.
struct RealtimeExecutionBoundary {
    private let expected: Int
    private var count = 0
    private var last = -Double.infinity
    private var valid = true
    init(expected: Int = 0) { self.expected = expected }

    // A PID mouse-up is queued before AppKit commits the resulting layer
    // tree. Keep acknowledgements immediate but exclude transient pressed
    // frames for this click only, including in a multi-action result.
    private var presentationAfter = -Double.infinity

    mutating func finished(at stamp: Double, buttonPresentation: Bool = false, axPressAt: Double? = nil) {
        valid = valid && stamp.isFinite && stamp >= 0 && stamp >= last
        count += 1
        last = stamp
        if valid, buttonPresentation {
            presentationAfter = stamp + 1.0 / 60
        } else if valid, let press = axPressAt, press.isFinite, press >= 0, press <= stamp {
            // A fast AX action may return while the app is still repainting.
            // Charge its *actual* duration against the presentation window.
            // Slow synchronous AX calls, motion, keys and gestures wait zero.
            presentationAfter = max(presentationAfter, press + 0.014)
        }
    }

    func boundary(ok: Bool, resultAt now: Double) -> Double {
        guard ok, expected > 0, count == expected, valid, last <= now else { return now }
        return max(last, presentationAfter)
    }
}

/// Confined to the agent's condition lock. Video and metadata can arrive in
/// either order. Retain only the newest complete pair and a short reorder window.
struct RealtimeFramePairs {
    typealias Observation = RealtimeVideoAgent.MatchedObservation
    private struct Description {
        let bounds: CGRect
        let capturedAt: Double
    }
    private struct Image {
        let buffer: CVPixelBuffer
        let decodedAtNs: UInt64
    }

    private var descriptions: [UInt32: Description] = [:]
    private var images: [UInt32: Image] = [:]
    private var paired: Observation?
    private var pairedAt: Double = -.infinity

    // JSON booleans also bridge to NSNumber. They are not valid clock readings.
    static func time(_ value: Any?) -> Double? {
        guard let number = value as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID(),
              number.doubleValue.isFinite, number.doubleValue >= 0 else { return nil }
        return number.doubleValue
    }

    mutating func receiveMetadata(_ seq: UInt32, content: CGRect, capturedAt: Double) -> Bool {
        guard seq > (paired?.frame ?? 0), descriptions[seq] == nil, capturedAt.isFinite,
              capturedAt >= 0, capturedAt >= pairedAt else { return false }
        descriptions[seq] = Description(bounds: content, capturedAt: capturedAt)
        if descriptions.count > 64, let oldest = descriptions.keys.min() { descriptions[oldest] = nil }
        return match(seq)
    }

    mutating func receivePixels(_ seq: UInt32, pixels: CVPixelBuffer, decodedAtNs: UInt64) -> Bool {
        guard seq > (paired?.frame ?? 0), images[seq] == nil else { return false }
        images[seq] = Image(buffer: pixels, decodedAtNs: decodedAtNs)
        if images.count > 2, let oldest = images.keys.min() { images[oldest] = nil }
        return match(seq)
    }

    private mutating func match(_ seq: UInt32) -> Bool {
        guard let info = descriptions[seq], let image = images[seq] else { return false }
        descriptions[seq] = nil
        images[seq] = nil
        let rect = info.bounds
        guard info.capturedAt >= pairedAt, rect.width > 0, rect.height > 0,
              rect.minX >= 0, rect.minY >= 0,
              rect.maxX <= CGFloat(CVPixelBufferGetWidth(image.buffer)),
              rect.maxY <= CGFloat(CVPixelBufferGetHeight(image.buffer)) else { return false }
        paired = Observation(frame: seq, content: rect, pixels: image.buffer, decodedAtNs: image.decodedAtNs)
        pairedAt = info.capturedAt
        // A dropped video frame must never hold onto its metadata indefinitely.
        if !descriptions.isEmpty { descriptions = descriptions.filter { $0.key > seq } }
        if !images.isEmpty { images = images.filter { $0.key > seq } }
        return true
    }

    func latest(after frame: UInt32, capturedAfter boundary: Double?) -> Observation? {
        guard let paired, paired.frame > frame else { return nil }
        if let boundary, !(pairedAt > boundary) { return nil }
        return paired
    }
}
#endif
