import ECUNative
import Foundation

/// A display in Quartz global points: origin at the main display's top-left,
/// Y down, secondary displays offset by their bounds origin (can be negative).
public struct DisplayGeometry: Equatable, Sendable, Codable {
    public var id: UInt32
    public var x: Double
    public var y: Double
    public var widthPt: Double
    public var heightPt: Double
    public var scale: Double

    public init(id: UInt32, x: Double, y: Double, widthPt: Double, heightPt: Double, scale: Double) {
        self.id = id
        self.x = x
        self.y = y
        self.widthPt = widthPt
        self.heightPt = heightPt
        self.scale = scale
    }

    public func contains(_ gx: Double, _ gy: Double) -> Bool {
        gx >= x && gx < x + widthPt && gy >= y && gy < y + heightPt
    }

    /// Convert a Quartz global point (top-left origin) to AppKit screen
    /// coordinates (bottom-left origin of the main display).
    public static func quartzToAppKit(_ gx: Double, _ gy: Double, mainHeight: Double) -> (Double, Double) {
        let p = ecu_quartz_to_appkit(CGPoint(x: gx, y: gy), mainHeight)
        return (p.x, p.y)
    }
}

/// Screenshot pixels <-> Quartz global points. Pure math.
/// Retina is handled by mapping to points, never backing pixels.
public struct Mapping: Equatable, Sendable {
    public var shotW: Int
    public var shotH: Int
    public var display: DisplayGeometry

    public init(shotW: Int, shotH: Int, display: DisplayGeometry) {
        self.shotW = max(1, shotW)
        self.shotH = max(1, shotH)
        self.display = display
    }

    /// Size of a frame whose long edge is capped at `maxEdge` pixels.
    public static func frameSize(widthPt: Double, heightPt: Double, scale: Double, maxEdge: Int = 1280) -> (Int, Int) {
        let size = ecu_frame_size(CGSize(width: widthPt, height: heightPt), scale, maxEdge)
        return (Int(size.width), Int(size.height))
    }

    private var frameSize: CGSize { CGSize(width: shotW, height: shotH) }
    private var bounds: CGRect {
        CGRect(x: display.x, y: display.y, width: display.widthPt, height: display.heightPt)
    }

    public func toGlobal(_ x: Double, _ y: Double) -> (x: Double, y: Double) {
        let p = ecu_to_global(bounds, frameSize, CGPoint(x: x, y: y))
        return (p.x, p.y)
    }

    /// Global point -> screenshot pixel, or nil if not on this display.
    public func toShot(_ gx: Double, _ gy: Double) -> (x: Int, y: Int)? {
        var pixel = CGPoint.zero
        guard ecu_to_shot(bounds, frameSize, CGPoint(x: gx, y: gy), &pixel) else { return nil }
        return (Int(pixel.x), Int(pixel.y))
    }

    public func scaleDelta(_ dx: Double, _ dy: Double) -> (Double, Double) {
        let d = ecu_scale_delta(bounds.size, frameSize, CGSize(width: dx, height: dy))
        return (d.width, d.height)
    }
}

/// User-selectable screen transmission quality preset balancing pixel clarity
/// (for dense UI / tiny text) against encoding and upload latency.
public enum CaptureQuality: String, CaseIterable, Codable, Sendable {
    case smooth = "smooth"
    case balanced = "balanced"
    case hd = "hd"
    case ultra = "ultra"

    public static let defaultQuality: Self = .balanced

    public var localizedTitle: String { ECUL10n.text(titleCN) }

    public var titleCN: String {
        switch self {
        case .smooth: return "流畅 960p"
        case .balanced: return "标准 720p"
        case .hd: return "高清 1080p"
        case .ultra: return "原画 4K"
        }
    }

    public var maxEdge: Int {
        switch self {
        case .smooth: return 960
        case .balanced: return 1280
        case .hd: return 1920
        case .ultra: return 3840
        }
    }

    public var jpegQuality: Double {
        switch self {
        case .smooth: return 0.58
        case .balanced: return 0.70
        case .hd: return 0.78
        case .ultra: return 0.85
        }
    }

    public var videoWidth: Int {
        switch self {
        case .smooth, .balanced: return 1024
        case .hd: return 1440
        case .ultra: return 1920
        }
    }

    public var videoHeight: Int {
        switch self {
        case .smooth, .balanced: return 664
        case .hd: return 936
        case .ultra: return 1248
        }
    }

    public var videoBitrate: Int {
        switch self {
        case .smooth: return 2_000_000
        case .balanced: return 2_719_000
        case .hd: return 4_500_000
        case .ultra: return 8_000_000
        }
    }
}
