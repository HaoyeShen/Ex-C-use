import AppKit
import SwiftUI
import ArchiveClient

enum Metrics {
    static let canvas = CGSize(width:552,height:552)
    static let window = CGSize(width:892,height:552)
}

/// This is an independent rehearsal. No global monitors or input posting.
struct Demo {
    static let home = CGPoint(x:264,y:241)
    static let cycle = 4.8
    static let route: [(Double,CGPoint,Int)] = [
        (0,home,5),
        (1.34,CGPoint(x:389,y:177),1),
        (2.18,CGPoint(x:156,y:281),3),
        (3.40,home,1)
    ]
    struct Frame {
        var time: Double
        var at: CGPoint
        var angle: Double = 0
        var stretch: Double = 1
        var sparks: [ClickSpark] = []
        var moving = false
        var streak=MotionTrail.Stroke()
    }

    var start = BuddyModel.now
    var point: CGPoint? = nil
    var path: Flight?
    var taps: [ClickSpark] = []
    var serial = 40
    var hand = MotionTrail()

    static func moving(_ path:Flight?, toward end:CGPoint, at now:Double, reduced:Bool) -> Frame {
        guard let path, !reduced else {return Frame(time:now,at:end)}
        let p = path.pose(at:now)
        return Frame(time:now,at:p.point,angle:p.tilt,stretch:p.scale,
                     moving:!path.finished(at:now),streak:MotionTrail.flight(path,at:now,scale:2))
    }

    static func replay(_ seconds:Double, reduced:Bool) -> Frame {
        if reduced {return Frame(time:0,at:home)}
        let t = max(0,seconds).truncatingRemainder(dividingBy:cycle)
        var from = home
        var frame=Frame(time:t,at:home)
        for (i,stop) in route.enumerated() {
            guard t >= stop.0 else { break }
            let flight = i == 0 ? nil : Flight.action(from:from,to:stop.1,at:stop.0)
            frame = moving(flight,toward:stop.1,at:t,reduced:false)
            for j in 0..<stop.2 {
                let trigger = stop.0 + (flight?.duration ?? 0) + 0.075 + 0.15*Double(j)
                let spark = ClickSpark(id:1+i*7+j,point:stop.1,time:trigger)
                if spark.visible(at:t) { frame.sparks.append(spark) }
            }
            from = stop.1
        }
        return frame
    }

    func frame(_ now:Double, reduced:Bool) -> Frame {
        guard let point else { return Self.replay(now-start, reduced:reduced) }
        var f = Self.moving(path,toward:point,at:now,reduced:reduced)
        if path == nil && !reduced {f.streak=hand.stroke(at:now,scale:2)}
        f.sparks = taps.filter { $0.visible(at:now) }
        return f
    }

    mutating func press(_ p:CGPoint,now:Double,reduced:Bool) {
        let old = frame(now,reduced:reduced)
        hand.reset()
        hand.record(p,at:now)
        if point == nil {
            taps = old.sparks.map { ClickSpark(id:$0.id,point:$0.point,time:now+($0.time-old.time)) }
        }
        if point == nil || hypot(point!.x-p.x,point!.y-p.y)>0.75 {
            path = hypot(old.at.x-p.x,old.at.y-p.y) > 0.75 && !reduced ? .action(from:old.at,to:p,at:now) : nil
        }
        point = p
        serial &+= 1
        taps = Array(taps.filter { $0.visible(at:now) }.suffix(5))
        taps.append(ClickSpark(id:serial,point:p,time:now))
    }

    mutating func slide(_ p:CGPoint,now:Double, reduced:Bool) {
        path=nil
        point=p
        if !reduced {hand.record(p,at:now)}
    }

    mutating func stop(_ now:Double, reduced:Bool) {
        hand.reset()
        point = frame(now,reduced:reduced).at
        path = nil
        taps = []
    }
}

struct AnimatedArt:View {
    var frame: Demo.Frame
    var state: BuddyState = .working
    var level: SparkLevel = .full
    var scale = 2.0
    var tail=true
    var body: some View {
        let t = frame.time
        let anchor = UnitPoint(x:3.0/28.0,y:3.0/28.0)
        ZStack(alignment:.topLeading) {
            Color.clear
            if tail && !frame.streak.points.isEmpty {
                AzureTrail(points:frame.streak.points,opacity:frame.streak.opacity,scale:scale)
            }
            ForEach(frame.sparks) { spark in
                ClickSparkView(spark:spark,time:t,level:level)
                    .scaleEffect(scale)
                    .position(spark.point)
            }
            BuddyView(state:state,micLevel:0.4+0.35*sin(t*7),time:t,
                      breath:(1-cos(t*1.76))*0.5,burst:state == .done ? t.truncatingRemainder(dividingBy:1.6):nil)
                .scaleEffect(scale*frame.stretch,anchor:anchor)
                .rotationEffect(.degrees(frame.angle),anchor:anchor)
                .position(x:frame.at.x+11,y:frame.at.y+11)
        }
        .frame(width:Metrics.canvas.width,height:Metrics.canvas.height)
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

/// Receive each real button-down, including the second and third of a burst.
/// Dragging is confined to this local preview. Hover is never observed.
struct TargetArea:NSViewRepresentable {
    let action:(CGPoint)->Void
    let slide:(CGPoint)->Void
    final class Surface:NSView {
        var action:((CGPoint)->Void)?
        var slide:((CGPoint)->Void)?
        override func mouseDragged(with event:NSEvent) {
            let p=convert(event.locationInWindow,from:nil)
            if bounds.contains(p) {slide?(p)}
        }
        override var isFlipped:Bool {true}
        override func acceptsFirstMouse(for event:NSEvent?) -> Bool {true}
        override var mouseDownCanMoveWindow:Bool {false}
        override func mouseDown(with event:NSEvent) {
            let p=convert(event.locationInWindow,from:nil)
            if bounds.contains(p) { action?(p) }
        }
    }
    func makeNSView(context:Context)->Surface {
        let s=Surface()
        s.action=action
        s.slide=slide
        return s
    }
    func updateNSView(_ v:Surface,context:Context) { v.action=action; v.slide=slide }
}

/// The app icon uses the identical flat silhouette as the pointer. A
/// separate C-shaped orbit is reserved for the app and console branding.
struct ArchiveEmblem:View {
    var small=false
    var body:some View {
        Canvas { ctx,size in
            ctx.scaleBy(x:size.width/512,y:size.height/512)
            ctx.translateBy(x:256,y:256)
            func ring(_ r:Double,_ start:Double,_ end:Double)->Path {
                var p=Path()
                p.addArc(center:.zero,radius:r,startAngle:.degrees(start),
                         endAngle:.degrees(end),clockwise:false)
                return p
            }
            let wave=ring(140,37,317)
            if !small {
                var glow=ctx
                glow.addFilter(.blur(radius:14))
                glow.stroke(wave,with:.color(aqua.opacity(0.65)),lineWidth:26)
                ctx.stroke(ring(169,102,202),with:.color(aqua.opacity(0.75)),style:.init(lineWidth:4,lineCap:.round))
                ctx.stroke(ring(170,220,272),with:.color(Color.white.opacity(0.46)),lineWidth:3)
            }
            ctx.stroke(wave,with:.linearGradient(.init(colors:[.white,paint(0xA9FFFF),paint(0x27DFFF)]),
                                                 startPoint:.init(x:0,y:-128),endPoint:.init(x:-55,y:151)),
                       style:.init(lineWidth:small ? 47:28,lineCap:.round))
            if !small {
                ctx.fill(LightMark().path(in:.init(x:95,y:-163,width:51,height:63)),with:.color(.white))
                ctx.fill(LightMark().path(in:.init(x:149,y:-113,width:21,height:26)),with:.color(aqua))
            }
            let offset = small ? -47.0 : -52.0
            var tip=ctx
            tip.translateBy(x:offset,y:-69)
            tip.scaleBy(x:8.55,y:8.55)
            tip.translateBy(x:-3,y:-3)
            let cursor = Path(AzureArtwork.pointerPath)
            tip.stroke(cursor,with:.color(paint(0x0C3266)),style:.init(lineWidth:small ? 1.6:2.2,lineJoin:.round))
            tip.fill(cursor,with:.color(small ? .white : paint(0xA3E2FF)))
        }.accessibilityHidden(true)
    }
}

struct AppMark: View {
    var body: some View {
        let shape=RoundedRectangle(cornerRadius:98,style:.continuous)
        ZStack {
            shape.fill(LinearGradient(colors:[paint(0x197FDB),paint(0x0954AE),paint(0x0A2963)],
                                      startPoint:.topLeading,endPoint:.bottomTrailing))
                .overlay(shape.stroke(.white.opacity(0.3),lineWidth:2.6))
                .frame(width:412,height:412)
                .shadow(color:.black.opacity(0.25),radius:8,y:9)
            ArchiveEmblem()
        }.frame(width:512,height:512)
    }
}
