import ECUNative
import CoreGraphics
import Foundation

/// Cheap change detection for screen frames: a dense 256 x 160 luma sample
/// grid per frame (one point every ~5 px of a 1280 px frame); a frame counts
/// as changed when any point moves by more than `threshold`. Returns the
/// changed region in frame pixels. Pure, unit tested.
///
/// The grid used to be 32 x 20 with four points per cell, which missed small
/// changes such as a few typed characters or a label update. ScreenCaptureKit
/// then stops delivering frames for the idle screen, so the brain planned and
/// verified on a frame from before the action until something else moved.
public struct FrameGate {
    public static let cols = Int(ECUGridColumns), rows = Int(ECUGridRows)
    public var threshold: Int
    public private(set) var last: [UInt8]?

    public init(threshold: Int = 6) { self.threshold = threshold }

    /// Sample a luma grid from 32-bit BGRA (or RGBA) pixels.
    public static func grid(bytes: UnsafeRawPointer, width: Int, height: Int, bytesPerRow: Int) -> [UInt8] {
        Array(unsafeUninitializedCapacity: cols * rows) { samples, initialized in
            if ecu_sample_grid(bytes, width, height, bytesPerRow, samples.baseAddress) {
                initialized = samples.count
            }
        }
    }

    /// Feed a grid; returns nil when unchanged, else the changed rect
    /// `[x, y, w, h]` in a `width` x `height` frame.
    public mutating func feed(_ grid: [UInt8], width: Int, height: Int) -> [Int]? {
        guard let prev = last, prev.count == grid.count else {
            last = grid
            return [0, 0, width, height]
        }
        var rect = CGRect.zero
        guard ecu_grid_change(prev, grid, grid.count, threshold, width, height, &rect) else { return nil }
        // Small changes accumulate against the last frame actually sent.
        last = grid
        return [Int(rect.origin.x), Int(rect.origin.y), Int(rect.width), Int(rect.height)]
    }

    public mutating func reset() { last = nil }
}
