import AppKit
import SwiftUI

/// The overlay and the standalone fitting room share these native vector views.
/// Measurements are screen points. The art never consumes a mouse event.
public enum PointerSkin: String, CaseIterable, Sendable {
    case azure
}

public enum SparkLevel: String, CaseIterable, Sendable {
    case full, subtle, off
}

private enum A {
    static func rgb(_ value: UInt32) -> Color { Color(nsColor: NSColor(hex: value)) }
    static let navy = rgb(0x10365E)
    static let deep = rgb(0x0757AD)
    static let blue = rgb(0x008DFF)
    static let bright = rgb(0x00C9FF)
    static let cyan = rgb(0x50EEFF)
    static let ice = rgb(0xCCFCFF)
    static let white = Color.white

    static func line(_ points: [CGPoint], close: Bool = false) -> Path {
        var path = Path()
        if let first = points.first {
            path.move(to: first)
            for p in points.dropFirst() { path.addLine(to: p) }
            if close { path.closeSubpath() }
        }
        return path
    }

    static func disc(_ r: Double) -> Path {
        Path(ellipseIn: CGRect(x: -r, y: -r, width: 2*r, height: 2*r))
    }

    static func star(_ r: Double, aspect: Double = 1.15) -> Path {
        var p = Path()
        p.move(to: .init(x: 0, y: -r * aspect))
        for point in [CGPoint(x: r, y: 0), .init(x: 0, y: r * aspect), .init(x: -r, y: 0), .init(x: 0, y: -r * aspect)] {
            let start = p.currentPoint ?? .zero
            p.addQuadCurve(to: point, control: .init(x: (start.x+point.x)*0.12, y: (start.y+point.y)*0.12))
        }
        return p
    }

    static func aura(_ c: inout GraphicsContext, radius: Double, color: Color, opacity: Double) {
        let g = Gradient(stops: [
            .init(color: color.opacity(opacity), location: 0),
            .init(color: color.opacity(opacity * 0.55), location: 0.42),
            .init(color: color.opacity(0), location: 1)
        ])
        c.fill(disc(radius), with: .radialGradient(g, center: .zero, startRadius: 0, endRadius: radius))
    }

    static func pen(_ w: Double) -> StrokeStyle {
        StrokeStyle(lineWidth: w, lineCap: .round, lineJoin: .round)
    }
}

public enum AzureArtwork {
    /// The same silhouette drives the cursor, icon and labels. In the 100-unit
    /// miniature, slightly heavier arcs and a larger dot survive 1× displays.
    public static var pointerPath: CGPath { wing.cgPath }
    public static let wing: Path = {
        var p = Path()
        p.move(to: .init(x: 3.00, y: 8.14))
        p.addCurve(to: .init(x: 8.14, y: 3.00), control1: .init(x: 2.42, y: 3.80), control2: .init(x: 3.80, y: 2.42))
        p.addCurve(to: .init(x: 23.84, y: 12.42), control1: .init(x: 14.66, y: 3.52), control2: .init(x: 21.05, y: 6.42))
        p.addCurve(to: .init(x: 19.39, y: 17.20), control1: .init(x: 25.44, y: 15.95), control2: .init(x: 22.83, y: 18.95))
        p.addLine(to: .init(x: 16.51, y: 15.76))
        p.addCurve(to: .init(x: 15.76, y: 16.51), control1: .init(x: 15.77, y: 15.39), control2: .init(x: 15.39, y: 15.77))
        p.addLine(to: .init(x: 17.20, y: 19.39))
        p.addCurve(to: .init(x: 12.42, y: 23.84), control1: .init(x: 18.95, y: 22.83), control2: .init(x: 15.95, y: 25.44))
        p.addCurve(to: .init(x: 3.00, y: 8.14), control1: .init(x: 6.42, y: 21.05), control2: .init(x: 3.52, y: 14.66))
        p.closeSubpath()
        return p
    }()

    public static func wingPath(x: CGFloat, y: CGFloat, width: CGFloat) -> CGPath {
        let scale = width / 21.5
        var transform = CGAffineTransform(translationX: x - 2.9 * scale, y: y - 2.9 * scale)
            .scaledBy(x: scale, y: scale)
        return pointerPath.copy(using: &transform) ?? pointerPath
    }

    public static func trails(compact: Bool) -> [CGPath] {
        let trail = CGMutablePath()
        if compact {
            trail.move(to: .init(x: 7.6, y: 48))
            trail.addCurve(to: .init(x: 44, y: 91), control1: .init(x: 8.2, y: 65), control2: .init(x: 23, y: 83))
            trail.addCurve(to: .init(x: 7.6, y: 48), control1: .init(x: 23.5, y: 94.5), control2: .init(x: 2.3, y: 73))
        } else {
            trail.move(to: .init(x: 22, y: 43.7))
            trail.addCurve(to: .init(x: 44.1, y: 73.5), control1: .init(x: 22.7, y: 56.6), control2: .init(x: 30.9, y: 67.3))
            trail.addCurve(to: .init(x: 22, y: 43.7), control1: .init(x: 31.7, y: 76), control2: .init(x: 18.6, y: 62.3))
        }
        trail.closeSubpath()
        var swap = CGAffineTransform(a: 0, b: 1, c: 1, d: 0, tx: 0, ty: 0)
        return [trail, trail.copy(using: &swap) ?? trail]
    }

    public static let smallMark: CGPath = {
        let path = CGMutablePath()
        for trail in trails(compact: true) { path.addPath(trail) }
        path.addPath(wingPath(x: 19, y: 19, width: 64))
        return path
    }()
    public static let smallDrop = CGPath(ellipseIn: CGRect(x: 68.34, y: 68.34, width: 18.82, height: 18.82), transform: nil)

}

/// All deformation happens around the hotspot, on the existing display clock.
/// Sampling an old frame never schedules input, timers, or a deferred landing.
struct CometPose: Equatable {
    let width: Double
    let height: Double
    let dropX: Double
    let dropY: Double
    let glow: Double

    static func sample(time: Double, pressAge: Double?, dragging: Bool, travel: Double,
                       breath: Double, reduced: Bool) -> Self {
        let still = Self(width: 1, height: 1, dropX: 21.78, dropY: 21.78, glow: 0)
        guard !reduced, time.isFinite else { return still }
        var squeeze = 0.0
        if let age = pressAge, age.isFinite, age >= 0, age < 0.28 {
            if age < 0.056 {
                squeeze = sin(age / 0.056 * .pi / 2)
            } else {
                let t = (age - 0.056) / 0.224
                squeeze = (1 - t) * (1 - t) * cos(t * 2.25 * .pi)
            }
        }
        let lift = min(1, max(0, travel.isFinite ? travel : 0))
        let hold = dragging ? 1.0 : 0.0
        let breath = min(1, max(0, breath.isFinite ? breath : 0))
        // Bound overshoot at maximum travel, including the high contrast stroke.
        let drop = min(23.15, 21.78 - 2.56 * squeeze - 1.4 * hold + 0.63 * lift)
        return .init(width: 1 - 0.094 * squeeze - 0.048 * hold + 0.033 * lift,
                     height: 1 - 0.124 * squeeze - 0.065 * hold + 0.018 * lift,
                     dropX: drop, dropY: drop,
                     glow: 0.5 * breath + 0.5 * lift)
    }
}

/// 双瓣彗星。保持原比例，以饱满的两瓣围住水滴，尾部的水滴承担状态提示，不额外悬挂徽章。
struct AzurePointer: View {
    let state: BuddyState
    let micLevel: Double
    var time = 0.0
    var breath = 0.0
    var pressAge: Double? = nil
    var dragging = false
    var travel = 0.0

    // Small status emblems use the original artboard. Only the pointer at
    // an action location (and its preview) opts into the larger drawing.
    var pointSize: CGFloat = Theme.Buddy.artboard

    static let wing = AzureArtwork.wing
    private static let enamel = Gradient(colors: [A.rgb(0xD4FFFF), A.rgb(0x5AE6FE), A.rgb(0x2977F2)])
    private static let edge = A.rgb(0x112E53)
    private static let drop = A.disc(3.40)
    private static let statusDrop = A.disc(4.03)

    var body: some View {
        let high = Theme.Accessibility.increaseContrast
        let reduce = Theme.Motion.reduce
        let solid = Theme.Accessibility.reduceTransparency || high
        let pose = CometPose.sample(time: time, pressAge: pressAge, dragging: dragging,
                                    travel: travel, breath: breath, reduced: reduce)
        Canvas { ctx, _ in
            let tip = Theme.Buddy.tip
            let scale = pointSize / Theme.Buddy.artboard
            ctx.translateBy(x: 4 + tip.x, y: 4 + tip.y)
            ctx.scaleBy(x: scale, y: scale)
            ctx.translateBy(x: -tip.x, y: -tip.y)
            var wing = ctx
            wing.translateBy(x: tip.x, y: tip.y)
            wing.scaleBy(x: pose.width, y: pose.height)
            wing.translateBy(x: -tip.x, y: -tip.y)
            var inside = wing
            let outline = wing
            if !solid { wing.addFilter(.shadow(color: .black.opacity(0.24), radius: 1.45, x: 0, y: 0.9)) }
            wing.fill(Self.wing, with: high ? .color(A.rgb(0x8EEAFF)) :
                .linearGradient(Self.enamel, startPoint: .init(x: 16, y: 6), endPoint: .init(x: 9, y: 21)))
            inside.clip(to: Self.wing)
            inside.stroke(Self.wing, with: .color(.white.opacity(solid ? 1 : 0.81 + pose.glow * 0.16)),
                          style: A.pen(high ? 3.3 : 2.12))
            outline.stroke(Self.wing, with: .color(high ? .black : Self.edge), style: A.pen(high ? 1.8 : 0.84))
            ctx.translateBy(x: pose.dropX, y: pose.dropY)
            paintStatus(&ctx, pose: pose, high: high, reduce: reduce, solid: solid)
        }
        .frame(width: pointSize + 8, height: pointSize + 8)
        .frame(width: pointSize, height: pointSize)
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    private func paintStatus(_ ctx: inout GraphicsContext, pose: CometPose,
                             high: Bool, reduce: Bool, solid: Bool) {
        let ink = high ? Color.black : Self.edge
        let symbol = state == .waiting || state == .paused || state == .done || state == .error
        let drop = symbol ? Self.statusDrop : Self.drop
        let fill: Color
        switch state {
        case .idle: fill = A.rgb(0xD7E5F5)
        case .working: fill = dragging ? A.rgb(0x2AEECC) : A.rgb(0x91ECFF)
        case .thinking: fill = A.rgb(0x9281FF)
        case .listening: fill = A.rgb(0x39ECCA)
        case .waiting: fill = A.rgb(0xFFBF41)
        case .paused: fill = A.rgb(0xD4DCEA)
        case .done: fill = A.rgb(0x52EBA3)
        case .error: fill = A.rgb(0xFF7685)
        }
        if !reduce && state == .listening {
            let scale = 0.9 + 0.32 * min(1, max(0, micLevel.isFinite ? micLevel : 0))
            ctx.scaleBy(x: scale, y: scale)
        }
        ctx.fill(drop, with: .color(high ? .white : fill))
        if !solid {
            var inner = ctx
            inner.clip(to: drop)
            inner.stroke(drop, with: .color(.white.opacity(0.68)), style: A.pen(1.95))
        }
        ctx.stroke(drop, with: .color(ink), style: A.pen(high ? 1.55 : 1.05))
        let pen = A.pen(high ? 1.48 : 1.16)
        switch state {
        case .thinking:
            var arc = Path()
            arc.addArc(center: .zero, radius: 1.72, startAngle: .degrees(-135), endAngle: .degrees(70), clockwise: false)
            if !reduce && time.isFinite { ctx.rotate(by: .radians(time.truncatingRemainder(dividingBy: 1.1) * 2 * .pi / 1.1)) }
            ctx.stroke(arc, with: .color(high ? ink : .white), style: pen)
        case .paused:
            for x in [-1.05, 1.05] {
                ctx.stroke(A.line([.init(x: x, y: -1.65), .init(x: x, y: 1.65)]), with: .color(ink), style: pen)
            }
        case .done:
            ctx.stroke(A.line([.init(x: -2.02, y: 0), .init(x: -0.62, y: 1.39), .init(x: 1.99, y: -1.44)]),
                       with: .color(ink), style: pen)
        case .error:
            for x in [-1.45, 1.45] {
                ctx.stroke(A.line([.init(x: x, y: -1.45), .init(x: -x, y: 1.45)]), with: .color(ink), style: pen)
            }
        case .waiting:
            ctx.stroke(A.line([.init(x: 0, y: -1.95), .init(x: 0, y: 0.27)]), with: .color(ink), style: pen)
            ctx.translateBy(x: 0, y: 1.96)
            ctx.fill(A.disc(0.68), with: .color(ink))
        case .listening:
            for x in [-1.34, 0.0, 1.34] {
                let y = x == 0 ? 1.62 : 0.65
                ctx.stroke(A.line([.init(x: x, y: -y), .init(x: x, y: y)]), with: .color(ink), style: A.pen(0.79))
            }
        case .working:
            ctx.translateBy(x: -0.55, y: -0.56)
            ctx.fill(A.disc(0.85 + 0.32 * pose.glow), with: .color(high ? ink : .white))
        case .idle: break
        }
    }
}


/// Geometry is seeded once per click. Rendering uses elapsed time, never frame count.
/// A second press can overlap the outgoing ring without restarting its animation.
public struct ClickSpark: Identifiable, Equatable, Sendable {
    public static let duration = 0.46
    public static let extent = 116.0
    public let id: Int
    public let point: CGPoint
    public let time: Double
    public let simulation: Bool

    public init(id: Int, point: CGPoint, time: Double, simulation: Bool = false) {
        self.id = id
        self.point = point
        self.time = time
        self.simulation = simulation
    }

    public func visible(at t: Double) -> Bool { t >= time && t < time + Self.duration }
}

public struct ClickSparkView: View {
    public let spark: ClickSpark
    public let time: Double
    public let level: SparkLevel

    public init(spark: ClickSpark, time: Double, level: SparkLevel = .full) {
        self.spark = spark
        self.time = time
        self.level = level
    }

    public var body: some View {
        let age = time - spark.time
        let reduce = Theme.Motion.reduce
        let solid = Theme.Accessibility.reduceTransparency || Theme.Accessibility.increaseContrast
        let simple = level == .subtle || spark.simulation
        let phase = (Double(spark.id % 29) * 137.508).truncatingRemainder(dividingBy: 360)
        Canvas { ctx, size in
            guard level != .off, spark.visible(at: time) else { return }
            ctx.translateBy(x: size.width / 2, y: size.height / 2)
            if reduce {
                if age < 0.21 {
                    ctx.opacity = min(1, (0.21-age)/0.11)
                    ctx.stroke(A.disc(12), with:.color(A.deep),lineWidth:2.6)
                    ctx.stroke(A.disc(12), with:.color(A.cyan),lineWidth:1.4)
                }
                return
            }
            if simple { ctx.scaleBy(x:0.73,y:0.73) }
            Self.bloom(&ctx, age: age, phase: phase, simple: simple, solid: solid, simulated: spark.simulation)
        }
        .frame(width: ClickSpark.extent*2, height: ClickSpark.extent*2)
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    // A sharp head and tail, hand-built from circular arcs rather than a
    // dashed line. Two overlapping clicks yield different overlapping crescents.
    static func crescent(radius r:Double, width w:Double, start a:Double, length:Double) -> Path {
        let count = max(10,Int(length/5.0))
        var outer:[CGPoint] = [], inner:[CGPoint] = []
        for i in 0...count {
            let t=Double(i)/Double(count)
            let angle=(a+length*t)*Double.pi/180
            let half=w*0.5*pow(max(0,sin(t*Double.pi)),0.53)
            outer.append(.init(x:cos(angle)*(r+half),y:sin(angle)*(r+half)))
            inner.append(.init(x:cos(angle)*(r-half),y:sin(angle)*(r-half)))
        }
        return A.line(outer+inner.reversed(),close:true)
    }

    static func clamp(_ x:Double) -> Double { min(1,max(0,x)) }
    static func soften(_ x:Double) -> Double {
        let t=clamp(x)
        return t*t*(3-2*t)
    }

    private static func bloom(_ c:inout GraphicsContext,age:Double,phase:Double,
                              simple:Bool,solid:Bool,simulated:Bool) {
        if simple {
            let t=clamp(age/0.32), r=10 + 34*(1-pow(1-t,3))
            c.opacity=1-soften((t-0.25)/0.75)
            let dash:[CGFloat]=simulated ? [5,4] : []
            c.stroke(A.disc(r),with:.color(A.blue),style:.init(lineWidth:2.9,dash:dash))
            c.stroke(A.disc(r),with:.color(.white),style:.init(lineWidth:1.55,dash:dash))
            if !simulated {
                let arc=crescent(radius:r+6,width:2.7,start:phase-180*t,length:158)
                c.fill(arc,with:.color(A.cyan))
            }
            return
        }
        let blue=A.rgb(0x69A1FF)
        let rim=A.rgb(0x86EEFF)
        let t=age
        let turn=phase - t*343
        let k=1-pow(1-clamp((t+0.008)/0.29),3)
        let disk=10+36*k
        let fade=1-soften((t-0.11)/0.09)
        let light=1-soften((t-0.022)/0.037)
        let leave=1-soften((t-0.19)/0.265)
        let film = 1-soften((t-0.155)/0.167)
        if !solid {
            A.aura(&c,radius:109,color:A.rgb(0x3876EF),opacity:0.25*leave)
            A.aura(&c,radius:disk+36,color:A.rgb(0x80A5FF),opacity:0.53*film)
        }
        if fade>0.001 {
            c.fill(A.disc(disk),with:.color(blue.opacity((solid ? 1 : 0.96)*fade)))
            if !solid {
                c.stroke(A.disc(disk-0.8),with:.color(A.rgb(0x5693FF).opacity(0.7*fade)),lineWidth:1.6)
            }
        }
        if light>0.001 {
            let r = 13 + 15*soften(t/0.052)
            if !solid { A.aura(&c,radius:r*2.2,color:.white,opacity:0.76*light) }
            c.fill(A.disc(r),with:.color(.white.opacity(light)))
        }
        // Thin, almost closed white wave that tears into a C as it fades.
        let radius=9+41*(1-pow(1-clamp((t+0.005)/0.306),2.75))
        var edges = Path()
        if film > 0.001 {
            let gap=7+346*pow(clamp((t-0.138)/0.19),1.68)
            let width=2.35+1.35*film
            edges = crescent(radius:radius,width:width,start:turn+gap*0.5,length:360-gap)
            if gap<38 { // a very thin trailing rim closes the young ring
                c.stroke(A.disc(radius),with:.color(A.ice.opacity(0.61*film)),lineWidth:0.94)
            }
            c.stroke(edges,with:.color(A.blue.opacity(0.7*film)),lineWidth:0.68)
            c.fill(edges,with:.color(.white.opacity(film)))
            if !solid {
                var halo=c
                halo.addFilter(.blur(radius:2.4))
                halo.stroke(edges,with:.color(A.ice.opacity(0.73*film)),lineWidth:2.0)
            }
        }

        // Each press seeds a small constellation. The triangles stay upright
        // while their centres spread away from, then coast around, the impact.
        for i in 0..<6 {
            let n=Double(i)
            let j=0.5+0.5*cos(phase*0.04+n*2.41)
            let progress=clamp((t-j*0.017)/(0.301+0.144*j))
            guard progress > 0 && progress < 1 else { continue }
            let pop=soften(progress/0.24)
            let alpha=1-soften((progress-0.39)/0.6)
            let a=(phase + n*66.7 + 25*sin(n*3.765+phase) - progress*14)*Double.pi/180
            let travel=1-pow(1-clamp(progress*1.2),3.1)
            let distance=15+(38+12*j)*travel
            let size=(5.8+5.7*j)*(0.08+pop*0.92)*(1-0.70*soften((progress-0.47)/0.53))
            var tri=c
            tri.translateBy(x:cos(a)*distance,y:sin(a)*distance)
            let sign = (i%2==0 ? 1.0 : -1.0)
            let shape=A.line([.init(x:0,y:-sign*size*1.06),.init(x:-size,y:sign*size*0.66),
                              .init(x:size,y:sign*size*0.66)],close:true)
            let tone=[A.white,A.rgb(0xBFFFFF),rim,A.rgb(0x6DCDFF)][min(3,Int(progress*3.65))]
            tri.opacity=alpha
            tri.stroke(shape,with:.color(A.blue.opacity(0.45)),style:A.pen(0.53))
            tri.fill(shape,with:.color(tone))
        }
        let outerK=clamp((t-0.034)/0.415)
        if outerK>0 && outerK<1 {
            let rr=27+31*(1-pow(1-outerK,3.5))
            let opacity=soften(outerK/0.23)*leave
            let spin=phase+86-outerK*180
            let length=156*(1-pow(outerK,2))+3
            var rays=c
            rays.opacity=opacity
            let sweep=crescent(radius:rr,width:3.35,start:spin,length:length)
            let tail=crescent(radius:rr-3.9,width:1.55,start:spin+23,length:length*0.74)
            if !solid {
                var glow=rays
                glow.addFilter(.blur(radius:5.5))
                glow.stroke(sweep,with:.color(A.bright.opacity(0.74)),lineWidth:5.4)
                glow.stroke(tail,with:.color(A.cyan.opacity(0.6)),lineWidth:3)
            }
            rays.stroke(sweep,with:.color(A.blue.opacity(0.75)),lineWidth:0.65)
            rays.fill(sweep,with:.color(rim))
            rays.fill(tail,with:.color(A.ice))
            rays.fill(crescent(radius:rr+1.9,width:0.91,start:spin+16,length:length*0.42),
                      with:.color(A.white.opacity(0.9)))
        }
    }
}

/// One continuous streak. All glow passes are clipped to a small box around
/// the ribbon, with no full-screen blur and no per-particle SwiftUI views.
public struct AzureTrail: View {
    public let points: [CGPoint]
    public let opacity: Double
    public let scale: Double
    public init(points: [CGPoint],opacity:Double=1,scale:Double=1) {
        self.points=points
        self.opacity=opacity
        self.scale=scale
    }

    private func draw(_ context: inout GraphicsContext, box:CGRect) {
        guard let tip=points.first, opacity>0 else {return}
        context.opacity=opacity
        context.translateBy(x:-box.minX,y:-box.minY)
        var c=context
        c.translateBy(x:tip.x,y:tip.y)
        A.aura(&c,radius:22*scale,color:A.blue,opacity:0.23)
        A.aura(&c,radius:10*scale,color:A.bright,opacity:0.45)
        let n=points.count
        if n>1 {
            var distance:[Double]=[0]
            for (a,b) in zip(points,points.dropFirst()) {
                distance.append((distance.last ?? 0)+hypot(b.x-a.x,b.y-a.y))
            }
            let length=max(0.1,distance.last ?? 0)
            var normals:[CGPoint]=[]
            for i in 0..<n {
                let a=points[max(0,i-1)], b=points[min(n-1,i+1)]
                let k=(1-distance[i]/length)*scale/max(0.01,hypot(b.x-a.x,b.y-a.y))
                normals.append(CGPoint(x:(a.y-b.y)*k,y:(b.x-a.x)*k))
            }
            func outline(_ radius:Double) -> Path {
                var path=Path()
                func segment(_ i:Int,sign:Double) -> CGPoint {
                    let p=points[i], v=normals[i]
                    return .init(x:p.x+v.x*radius*sign,y:p.y+v.y*radius*sign)
                }
                path.move(to:segment(0,sign:1))
                for direction in [1.0,-1.0] {
                    var previous = direction>0 ? 0:n-1
                    for step in 1..<n {
                        let next=direction>0 ? step:n-1-step
                        let a=segment(previous,sign:direction), b=segment(next,sign:direction)
                        path.addQuadCurve(to:CGPoint(x:(a.x+b.x)*0.5,y:(a.y+b.y)*0.5),control:a)
                        previous=next
                    }
                    path.addLine(to:segment(previous,sign:direction))
                }
                path.closeSubpath()
                return path
            }
            let passes:[(Double,Color,Double)] = [
                (13.0,A.blue,0.07),(10.0,A.blue,0.08),(7.0,A.blue,0.16),
                (5.0,A.bright,0.15),(3.5,A.bright,0.27),(2.35,A.blue,0.58),
                (1.6,A.bright,0.94),(1.05,A.cyan,1.0),(0.53,A.ice,0.85)
            ]
            for (r,shade,alpha) in passes { context.fill(outline(r),with:.color(shade.opacity(alpha))) }
        }
        c.fill(A.disc(2.8*scale),with:.color(A.bright.opacity(0.26)))
        c.fill(A.disc(1.7*scale),with:.color(A.cyan))
        c.fill(A.disc(0.9*scale),with:.color(A.ice))
    }
    public var body: some View {
        let bounds=points.reduce(CGRect.null){$0.union(.init(origin:$1,size:CGSize(width:0.1,height:0.1)))}
        if !bounds.isNull && opacity>0 {
            let box=bounds.insetBy(dx:-23*scale,dy:-23*scale).integral
            Canvas { c,_ in draw(&c,box:box) }
                .frame(width:box.width,height:box.height)
                .position(x:box.midX,y:box.midY)
                .allowsHitTesting(false).accessibilityHidden(true)
        }
    }
}
