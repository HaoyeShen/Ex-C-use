import ECUNative
import CoreGraphics
import Foundation

/// The Drop's flight from S to T: a quadratic Bezier that always arcs over
/// (up the screen) to the target of an action. Coordinates are
/// Quartz global points (Y down). Pure math, unit tested.
public struct Flight: Equatable, Sendable {
    public var start: CGPoint
    public var control: CGPoint
    public var end: CGPoint
    public var duration: Double
    public var startTime: Double

    public static func plan(from s: CGPoint, to t: CGPoint, at time: Double) -> Flight {
        let d = max(0.001, hypot(t.x - s.x, t.y - s.y))
        return Flight(start: s, control: ecu_arc_control(s, t), end: t,
                      duration: Theme.Buddy.flightDuration(d), startTime: time)
    }

    /// Only task targets use the short curve. A guide or an ink trace keeps
    /// its readable pace. Execution never waits for the animation.
    public static func action(from start:CGPoint,to end:CGPoint,at time:Double) -> Flight {
        var path = plan(from:start,to:end,at:time)
        let d = hypot(start.x-end.x,start.y-end.y)
        path.duration = ecu_action_duration(d, Theme.Buddy.speed.factor)
        return path
    }

    public static func easeInOutCubic(_ u: Double) -> Double {
        ecu_ease(u)
    }

    /// Linear progress 0...1 at `time`.
    public func progress(at time: Double) -> Double { min(max((time - startTime) / duration, 0), 1) }
    public func finished(at time: Double) -> Bool { time >= startTime + duration }

    public func point(_ e: Double) -> CGPoint {
        ecu_bezier(start, control, end, e)
    }

    public func tangent(_ e: Double) -> CGPoint {
        ecu_tangent(start, control, end, e)
    }

    /// Position, tilt (degrees) and scale of the Drop at `time`.
    public func pose(at time: Double) -> (point: CGPoint, tilt: Double, scale: Double) {
        let value = ecu_flight_pose(start, control, end, progress(at: time), Theme.Buddy.maxTilt)
        return (value.point, value.tilt, value.scale)
    }

    /// Trail samples behind the Drop: (point, diameter, opacity), newest first.
    public func trail(at time: Double) -> [(CGPoint, CGFloat, Double)] {
        guard !finished(at: time) else { return [] }
        var out: [(CGPoint, CGFloat, Double)] = []
        let n = Theme.Buddy.trailSamples
        for i in 1...n {
            let t = time - Double(i) * Theme.Buddy.trailStep
            guard t > startTime else { break }
            let k = Double(i - 1) / Double(n - 1)
            out.append((point(Self.easeInOutCubic(progress(at: t))), CGFloat(7 - 6 * k), 0.45 * (1 - k)))
        }
        return out
    }
}
