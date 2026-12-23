import CoreGraphics
import Foundation

/// A small history of the displayed WPin tip, never of the system pointer.
public struct MotionTrail: Sendable {
    public struct Stroke: Sendable, Equatable {
        public var points: [CGPoint]
        public var opacity: Double
        public init(points:[CGPoint]=[], opacity:Double=0) {
            self.points=points
            self.opacity=opacity
        }
    }
    struct Sample: Sendable {
        let point: CGPoint
        let time: Double
    }
    static let duration = 0.275
    static let lifetime = 0.327
    static let limit = 48
    private(set) var samples: [Sample] = []
    public init() {}
    public mutating func reset() { samples.removeAll(keepingCapacity:true) }
    public mutating func record(_ point:CGPoint, at now:Double) {
        guard now.isFinite, point.x.isFinite, point.y.isFinite else { reset(); return }
        if let last=samples.last {
            if now < last.time || now-last.time > Self.lifetime { reset() }
            else if hypot(point.x-last.point.x,point.y-last.point.y) < 0.28 { return }
            else if samples.count>1, now-last.time < 0.002 { samples.removeLast() }
        }
        samples.append(.init(point:point,time:now))
        if samples.count>Self.limit { samples.removeFirst(samples.count-Self.limit) }
        while samples.count>2 && now-samples[1].time>Self.duration { samples.removeFirst() }
    }

    /// Clip by both time and path length. Do not erase the entire line on
    /// pointer-up. The oldest end catches the tip before the blue core fades.
    public func stroke(at now:Double, scale:Double=1) -> Stroke {
        guard let head=samples.last, samples.count>1, now.isFinite else {return Stroke()}
        let age=max(0,now-head.time)
        guard age < Self.lifetime else { return Stroke() }
        let tailTime = now-Self.duration
        let fade = min(1,max(0,(Self.lifetime-age)/0.082))
        let shrink = 1-min(1,max(0,(age-0.145)/0.135))
        var room = 122*scale * shrink*(2-shrink)
        var result = [head.point]
        var newer=head
        for other in samples.dropLast().reversed() {
            guard newer.time>tailTime,room>0.01 else {break}
            let dx = other.point.x-newer.point.x, dy = other.point.y-newer.point.y
            let distance=hypot(dx,dy)
            let duration=max(0.0001,newer.time-other.time)
            let u=min(1,room/max(0.0001,distance),(newer.time-tailTime)/duration)
            result.append(CGPoint(x:newer.point.x+dx*u,y:newer.point.y+dy*u))
            if u<1 { break }
            room -= distance
            newer=other
        }
        return Stroke(points:result,opacity:fade*fade*(3-2*fade))
    }
    public static func flight(_ flight:Flight, at t:Double, scale:Double=1) -> Stroke {
        guard t>flight.startTime, t<flight.startTime+flight.duration+lifetime else { return Stroke() }
        var trail=MotionTrail()
        let end=min(t,flight.startTime+flight.duration)
        var now=max(flight.startTime,end-duration)
        while now<end {
            trail.record(flight.pose(at:now).point,at:now)
            now+=1/120.0
        }
        trail.record(flight.pose(at:end).point,at:end)
        return trail.stroke(at:t,scale:scale)
    }
}
