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
    public static var pointerPath:CGPath {AzurePointer.arrow.cgPath}
}

/// Ex C-use vector pointer. The hot spot stays fixed at (3, 3) across all
/// accessibility modes while matching the canopy blue & floating-surface theme.
struct AzurePointer: View {
    let state: BuddyState
    let micLevel: Double

    static let arrow: Path = {
        var path = Path()
        // Smoothly rounded apex anchored with click hotspot at (3, 3).
        path.move(to: .init(x: 3.00, y: 4.75))
        path.addCurve(to: .init(x: 4.65, y: 3.25),
                      control1: .init(x: 2.52, y: 3.05),
                      control2: .init(x: 3.00, y: 2.50))
        // Gently bowed right leading flank to plump rounded wingtip.
        path.addCurve(to: .init(x: 19.25, y: 12.15),
                      control1: .init(x: 9.75, y: 5.55),
                      control2: .init(x: 15.20, y: 8.80))
        path.addCurve(to: .init(x: 19.35, y: 15.45),
                      control1: .init(x: 21.25, y: 13.38),
                      control2: .init(x: 21.10, y: 15.28))
        // Tangent-continuous underside sweeping into inner right notch.
        path.addCurve(to: .init(x: 15.10, y: 15.80),
                      control1: .init(x: 18.00, y: 15.62),
                      control2: .init(x: 16.35, y: 15.52))
        path.addCurve(to: .init(x: 14.85, y: 17.55),
                      control1: .init(x: 14.18, y: 16.02),
                      control2: .init(x: 14.30, y: 16.45))
        // Sleek angled stem with semicircular pill endcap.
        path.addCurve(to: .init(x: 17.15, y: 22.90),
                      control1: .init(x: 15.65, y: 19.35),
                      control2: .init(x: 16.55, y: 21.45))
        path.addCurve(to: .init(x: 14.05, y: 24.30),
                      control1: .init(x: 17.70, y: 24.08),
                      control2: .init(x: 14.85, y: 25.40))
        path.addCurve(to: .init(x: 11.45, y: 18.55),
                      control1: .init(x: 13.20, y: 22.40),
                      control2: .init(x: 12.20, y: 20.30))
        // Continuous inner left notch flowing into rounded left wingtip.
        path.addCurve(to: .init(x: 6.18, y: 21.25),
                      control1: .init(x: 10.65, y: 16.95),
                      control2: .init(x: 8.40, y: 19.05))
        path.addCurve(to: .init(x: 3.92, y: 20.25),
                      control1: .init(x: 4.92, y: 22.52),
                      control2: .init(x: 3.80, y: 22.02))
        path.addCurve(to: .init(x: 3.00, y: 4.75),
                      control1: .init(x: 3.45, y: 15.05),
                      control2: .init(x: 3.08, y: 9.48))
        path.closeSubpath()
        return path
    }()

    /// Left-half specular facet from tip to inner spine for subtle 3D depth.
    private static let highlightFacet: Path = {
        var path = Path()
        path.move(to: .init(x: 3.25, y: 4.85))
        path.addCurve(to: .init(x: 4.55, y: 3.55),
                      control1: .init(x: 2.90, y: 3.55),
                      control2: .init(x: 3.40, y: 3.05))
        path.addCurve(to: .init(x: 11.15, y: 17.25),
                      control1: .init(x: 6.75, y: 7.80),
                      control2: .init(x: 9.35, y: 13.10))
        path.addCurve(to: .init(x: 6.18, y: 21.25),
                      control1: .init(x: 10.10, y: 17.65),
                      control2: .init(x: 8.20, y: 19.25))
        path.addCurve(to: .init(x: 4.08, y: 20.20),
                      control1: .init(x: 4.95, y: 22.38),
                      control2: .init(x: 3.98, y: 21.92))
        path.addCurve(to: .init(x: 3.25, y: 4.85),
                      control1: .init(x: 3.62, y: 15.05),
                      control2: .init(x: 3.28, y: 9.48))
        path.closeSubpath()
        return path
    }()

    var body: some View {
        let high = Theme.Accessibility.increaseContrast
        let reduce = Theme.Motion.reduce
        let solid = Theme.Accessibility.reduceTransparency || high
        Canvas { ctx, _ in
            ctx.translateBy(x: 4, y: 4)
            ctx.drawLayer { layer in
                if !solid {
                    layer.addFilter(.shadow(color: A.rgb(0x072B54).opacity(0.32), radius: 2.6, x: 0, y: 1.5))
                }
                if high {
                    layer.fill(Self.arrow, with: .color(A.rgb(0x8EE0FF)))
                } else {
                    let bodyGrad = Gradient(stops: [
                        .init(color: A.rgb(0x8CE7FF), location: 0.0),
                        .init(color: A.rgb(0x2EA8FF), location: 0.45),
                        .init(color: A.rgb(0x0069CA), location: 1.0),
                    ])
                    layer.fill(Self.arrow, with: .linearGradient(bodyGrad, startPoint: .init(x: 3, y: 3), endPoint: .init(x: 18, y: 25)))
                    let facetGrad = Gradient(stops: [
                        .init(color: .white.opacity(0.42), location: 0.0),
                        .init(color: .white.opacity(0.06), location: 1.0),
                    ])
                    layer.fill(Self.highlightFacet, with: .linearGradient(facetGrad, startPoint: .init(x: 3, y: 3), endPoint: .init(x: 10, y: 21)))
                }
            }
            if !high {
                ctx.drawLayer { inner in
                    inner.clip(to: Self.arrow)
                    inner.stroke(Self.arrow, with: .color(.white.opacity(0.62)), style: A.pen(1.55))
                }
            }
            ctx.stroke(Self.arrow, with: .color(high ? .black : A.rgb(0x09325E)), style: A.pen(high ? 2.25 : 1.2))
            // Only exceptions or active listening/paused/done states carry a badge.
            switch state {
            case .idle, .working, .thinking: break
            case .listening, .waiting, .paused, .error, .done:
                var mark = ctx
                mark.translateBy(x: 22.3, y: 21.9)
                let listening = state == .listening
                let radius = listening ? 2.65 + (reduce ? 0 : min(1, max(0, micLevel)) * 1.15) : 4.7
                let color: Color
                switch state {
                case .done: color = A.rgb(0x1FA971)
                case .error: color = A.rgb(0xE3365A)
                case .listening: color = A.rgb(0x017FD6)
                default: color = A.rgb(0xD48A00)
                }
                if !solid {
                    mark.addFilter(.shadow(color: .black.opacity(0.22), radius: 1.5, x: 0, y: 0.8))
                }
                mark.fill(A.disc(radius), with: .color(color))
                mark.stroke(A.disc(radius), with: .color(.white), lineWidth: 1.15)
                if state == .done {
                    mark.stroke(A.line([.init(x: -2.19, y: 0), .init(x: -0.72, y: 1.58), .init(x: 2.15, y: -1.39)]),
                                with: .color(.white), style: A.pen(1.3))
                } else if state == .error {
                    mark.stroke(A.line([.init(x: 0, y: -2.1), .init(x: 0, y: 0.45)]), with: .color(.white), style: A.pen(1.4))
                    mark.translateBy(x: 0, y: 2.1)
                    mark.fill(A.disc(0.71), with: .color(.white))
                } else if !listening {
                    for x in [-1.25, 1.25] {
                        mark.stroke(A.line([.init(x: x, y: -1.65), .init(x: x, y: 1.65)]), with: .color(.white), style: A.pen(1.3))
                    }
                }
            }
        }
        .frame(width: 36, height: 36)
        .frame(width: 28, height: 28)
        .allowsHitTesting(false)
        .accessibilityHidden(true)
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
