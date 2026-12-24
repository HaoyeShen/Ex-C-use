import AppKit
import Foundation
import SwiftUI
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

@Suite(.serialized) struct AzureTests {
    @Test func shortFlightsAreQuickerAndProgressMonotone() {
        let durations = [0.0, 15, 50, 120, 300, 600, 1200, 2400, 5000].map { Theme.Buddy.flightDuration($0) * Theme.Buddy.speed.factor }
        #expect(durations == durations.sorted())
        #expect(durations[2] < 0.19 && durations[3] < 0.29)
        #expect(durations[8] <= 0.721)
    }

    @Test func automatedFlightsAreBriefAndFrameIndependent() {
        let p = CGPoint(x:15,y:200)
        for distance in [20.0,50,100,600,1200,2200] {
            let end = CGPoint(x:p.x+distance,y:p.y)
            let action = Flight.action(from:p,to:end,at:123)
            let normal = Flight.plan(from:p,to:end,at:123)
            #expect(action.duration < normal.duration)
            #expect(action.duration * Theme.Buddy.speed.factor < 0.32)
            for fps in [30,60,90,120] {
                var last = p
                for i in 0...Int(ceil(action.duration*Double(fps))) {
                    let point = action.pose(at:123+Double(i)/Double(fps)).point
                    #expect(point.x >= last.x && point.x <= end.x)
                    last = point
                }
                #expect(last == end)
            }
        }
    }

    @Test func pinyinUsesTheMainPunctuationKeyForShortcuts() {
        var keys = [".":KeyStroke(code:65),"q":KeyStroke(code:0),"。":KeyStroke(code:47)]
        KeyboardLayout.mergeASCII([".":KeyStroke(code:47),"q":KeyStroke(code:12),"/":KeyStroke(code:44)],into:&keys)
        #expect(keys["."]?.code == 47 && keys["q"]?.code == 0)
        #expect(keys["。"]?.code == 47 && keys["/"]?.code == 44)
    }

    @Test func noLagOvershootOrCrossDisplayChase() {
        for hz in [15,30,60,120,144] {
            var v = CGPoint.zero, p = CGPoint.zero
            let target = CGPoint(x:125,y:-35)
            let n = Int(0.24*Double(hz))
            for _ in 0..<n {
                let next = PointerMotion.follow(from:p,velocity:&v,to:target,dt:1/Double(hz),speed:1,reduce:false)
                #expect(next.x >= p.x && next.x <= target.x && next.y <= p.y && next.y >= target.y)
                p = next
            }
            #expect(hypot(p.x-target.x,p.y-target.y) < 3)
            let other = CGPoint(x:-1600,y:0)
            #expect(PointerMotion.follow(from:p,velocity:&v,to:other,dt:0.01,speed:1,reduce:false) == other)
            #expect(v == .zero)
            #expect(PointerMotion.follow(from:p,velocity:&v,to:target,dt:0.01,speed:1,reduce:true) == target)
        }
    }

    @Test func controlsStayInsideBothDisplays() {
        for frame in [CGRect(x:-1512,y:-110,width:1512,height:982),CGRect(x:0,y:0,width:1280,height:720)] {
            for x in [frame.minX, frame.midX, frame.maxX-1] {
                for y in [frame.minY, frame.midY, frame.maxY-1] {
                    let pointer = CGPoint(x:x,y:y)
                    let home = PointerMotion.home(pointer,display:frame)
                    #expect(frame.contains(CGRect(x:home.x-3,y:home.y-3,width:34,height:34)))
                    for size in [CGSize(width:85,height:28),CGSize(width:510,height:34)] {
                        let pt = PointerMotion.pill(center:pointer,size:size,in:frame)
                        let r = CGRect(x:pt.x-size.width/2,y:pt.y-size.height/2,width:size.width,height:size.height)
                        #expect(frame.contains(r) && !r.contains(pointer))
                    }
                }
            }
        }
    }

    @MainActor @Test func concurrentBurstsRetireAndEscapeClearsThem() {
        let m = BuddyModel(), p = CGPoint(x:123,y:45)
        m.pulse(at:p,time:10,count:2)
        #expect(m.sparks.count == 2)
        #expect(m.sparks.filter { $0.visible(at:10.02) }.count == 1)
        #expect(m.sparks.filter { $0.visible(at:10.12) }.count == 2)
        for i in 0..<500 { m.pulse(at:p,time:10.5+Double(i)*0.0001) }
        #expect(m.sparks.count == BuddyModel.sparkLimit)
        #expect(Set(m.sparks.map(\.id)).count == BuddyModel.sparkLimit)
        m.advance(pointer:p,now:11.5)
        #expect(m.sparks.isEmpty && m.ripple == nil)
        #expect(!m.manualSparks && !m.followPointer && m.showTrail)
        m.manualSparks = true
        m.manualClick(at:p)
        #expect(m.sparks.count == 1)
        m.clearInk()
        #expect(m.sparks.isEmpty)
        m.manualSparks = false
        m.manualClick(at:p)
        #expect(m.sparks.isEmpty)
        m.manualSparks = true
        m.sparkLevel = .off
        m.manualClick(at:p)
        #expect(m.sparks.isEmpty)
    }

    @MainActor @Test func actionFeedbackOnlyAcknowledgesSuccessfulClicks() {
        let m = BuddyModel(), p = CGPoint(x:91,y:44)
        let out = ExecOutcome(ok:true,via:"ax-press",cursor:p)
        for cmd in [Command.move(x:91,y:44),.inspect(x:91,y:44,w:24,h:32),
                    .scroll(x:91,y:44,dx:0,dy:3),.typeElement(n:3,text:"hello"),.pointElement(n:2,label:"a")] {
            m.didExecute(cmd,result:out)
        }
        m.didExecute(.pressElement(n:3),result:ExecOutcome(ok:false,via:"none",cursor:p))
        #expect(m.sparks.isEmpty)
        m.didExecute(.double(x:91,y:44),result:out)
        #expect(m.sparks.count == 2 && !m.sparks[0].simulation)
        m.didExecute(.pressElement(n:3),result:ExecOutcome(ok:true,via:"dry-run",cursor:p))
        #expect(m.sparks.last?.simulation == true)
        m.visible = false
        m.didExecute(.pressElement(n:3),result:out)
        #expect(m.sparks.isEmpty)
        m.visible = true
        m.point(to:p,hold:1)
        m.advance(pointer:.zero,now:BuddyModel.now+2)
        #expect(m.sparks.isEmpty)
    }

    @MainActor @Test func physicalClicksDoNotEchoArchiveEventsOrAffectStop() {
        let tap = UserInputTap(clock:SessionClock())
        var points:[CGPoint] = []
        tap.onPointerDown = { points.append($0) }
        tap.handle(.init(kind:.mouseDown,userData:ExCUse.eventTag,time:2,x:30,y:40))
        tap.handle(.init(kind:.mouseUp,time:2.1,x:30,y:40))
        tap.handle(.init(kind:.mouseMove,time:2.2,x:30,y:40))
        tap.handle(.init(kind:.mouseDown,time:2.3,x:-35,y:100))
        #expect(points == [CGPoint(x:-35,y:100)])
        tap.handle(.init(kind:.keyDown,keyCode:53,time:3))
        tap.handle(.init(kind:.keyUp,keyCode:53,time:3.1))
        #expect(tap.handle(.init(kind:.keyDown,keyCode:53,time:3.2)) == .killAll)
    }

    @MainActor @Test func previewDoesNotRestartOnApprovalAndPillStaysPut() {
        let b = BuddyModel(), p = CGPoint(x:510,y:302)
        b.preview(to:p)
        let f = b.flight
        b.fly(to:p,rippleOnLanding:false)
        #expect(b.flight == f && !b.previewing)
        b.advance(pointer:p,now:BuddyModel.now+2)
        #expect(b.sparks.isEmpty)
        b.set(state:.listening)
        b.pillRect = CGRect(x:440,y:345,width:110,height:28)
        b.advance(pointer:CGPoint(x:488,y:359),now:BuddyModel.now+2.1)
        #expect(b.pose.tip == p)
    }

    @MainActor @Test func independentCursorSleepsUntilWorkAndNeverTracksMyPointer() {
        let model = BuddyModel()
        #expect(!model.followPointer && model.canRest)
        let t = BuddyModel.now
        let before = model.pose.tip
        model.advance(pointer:CGPoint(x:122,y:698),now:t)
        #expect(model.pose.tip == before && model.displayOpacity == 0)
        let end = CGPoint(x:555,y:123)
        model.fly(to:end,rippleOnLanding:false)
        #expect(!model.canRest)
        model.advance(pointer:CGPoint(x:340,y:55),now:t+1.8)
        #expect(model.pose.tip == end && model.displayOpacity == 1)
        model.advance(pointer:CGPoint(x:230,y:241),now:t+3)
        #expect(model.pose.tip == end && model.displayOpacity == 0 && model.canRest)
        model.requestConfirm(id:"q",summary:"Press search",countdown:4)
        #expect(!model.canRest && model.displayOpacity == 1)
    }

    @Test func panelHitTestingNeverFallsBackToAWrongWindow() {
        func row(_ id:Int,_ pid:Int,_ x:Double,_ layer:Int,_ alpha:Double) -> [String:Any] {
            [kCGWindowNumber as String:id,kCGWindowOwnerPID as String:pid,
             kCGWindowBounds as String:["X":CGFloat(x),"Y":CGFloat(200),"Width":CGFloat(240),"Height":CGFloat(114)],
             kCGWindowAlpha as String:alpha,kCGWindowLayer as String:layer]
        }
        let rows=[row(10,104,0,3,1),row(11,103,0,3,0),row(12,103,-50,3,1),row(13,103,0,0,1)]
        let p = CGPoint(x:95,y:225)
        #expect(Apps.owner(at:p,rows:rows,excluding:[]) == 104)
        #expect(Apps.owner(at:p,rows:rows,excluding:[104]) == 103)
        #expect(Apps.owner(at:p,rows:rows,excluding:[104,103]) == nil)
        let hit = ProcessMouse.hit(pid:103,point:p,rows:rows)
        #expect(hit?.number == 12)
        #expect(hit?.local(p) == CGPoint(x:145,y:25))
        #expect(ProcessMouse.hit(pid:103,point:CGPoint(x:202,y:225),rows:rows)?.number == 13)
        #expect(ProcessMouse.hit(pid:103,point:CGPoint(x:262,y:225),rows:rows) == nil)
        #expect(ProcessMouse.hit(pid:105,point:p,rows:rows) == nil)
    }

    @Test func videoButtonRejectsAnotherWindowEvenWithTheSameGeometry() {
        let bounds = CGRect(x: -520, y: 14, width: 390, height: 160)
        let point = CGPoint(x: -400, y: 40)
        func row(_ id: Int, pid: Int = 41, layer: Int = 0, x: CGFloat = -520) -> [String:Any] {
            [kCGWindowNumber as String: id, kCGWindowOwnerPID as String: pid,
             kCGWindowBounds as String: ["X":x, "Y":bounds.minY, "Width":bounds.width, "Height":bounds.height],
             kCGWindowAlpha as String: 1, kCGWindowLayer as String: layer]
        }
        func window(_ rows: [[String:Any]]) -> CGWindowID? {
            ProcessMouse.uniqueButtonWindow(pid: 41, at: point, frame: bounds, rows: rows)?.number
        }
        #expect(window([row(7, pid: 65), row(8)]) == 8)
        #expect(window([row(7, x: -211), row(8)]) == 8)
        #expect(window([row(7), row(8)]) == nil)
        #expect(window([row(9, layer: 3), row(8)]) == nil)
        #expect(window([row(8, x: -519)]) == nil)
        #expect(window([row(7, pid: 65)]) == nil)
        #expect(window([row(7, layer: 2)]) == nil)
        #expect(window([]) == nil)
    }

    @Test func videoButtonOnlyAcceptsAnUnmodifiedInteriorClick() {
        let center = CGPoint(x: 124.5, y: 28)
        let bounds = CGRect(x: 90, y: 10, width: 200, height: 150)
        let button = CGRect(x: 100, y: 20, width: 80, height: 22)
        func eligible(_ plan: [OSEvent], _ rect: CGRect) -> Bool {
            Executor.videoButtonPlan(plan, point: center, button: rect, window: bounds)
        }
        let plan = [OSEvent(.mouseMove, x: 124.5, y: 28), OSEvent(.mouseDown, x: 124.5, y: 28),
                    OSEvent(.mouseUp, x: 124.5, y: 28)]
        #expect(eligible(plan, button))
        #expect(!eligible(plan, button.offsetBy(dx: 24, dy: 0)))
        #expect(!eligible(plan, button.offsetBy(dx: -11, dy: 0)))
        #expect(!eligible(plan, .zero))
        #expect(!eligible(plan + plan, button))
        for i in plan.indices {
            var altered = plan
            altered[i].flags = 1
            #expect(!eligible(altered, button))
            altered = plan
            altered[i].button = .right
            #expect(!eligible(altered, button))
            altered = plan
            altered[i].clickState = 2
            #expect(!eligible(altered, button))
            altered = plan
            altered[i].y = 31
            #expect(!eligible(altered, button))
        }
    }

    @Test func backgroundClickKeepsWindowNumberAndGlobalPoint() async throws {
        let hit=ProcessMouse.Hit(number:718,frame:CGRect(x:-1412,y:-310,width:760,height:640))
        let p=CGPoint(x:-1357,y:-180)
        let e=OSEvent(.mouseDown,x:p.x,y:p.y,button:.left,clickState:1)
        let mouse=try ProcessMouse.make(e,type:.leftMouseDown,point:p,hit:hit,number:1492)
        #expect(mouse.location == p)
        #expect(mouse.getIntegerValueField(.mouseEventWindowUnderMousePointerThatCanHandleThisEvent) == 718)
        #expect(mouse.getIntegerValueField(.mouseEventWindowUnderMousePointer) == 718)
        #expect(mouse.getIntegerValueField(.mouseEventNumber) == 1492)
        #expect(mouse.getIntegerValueField(.mouseEventClickState) == 1)
        #expect(mouse.type == .leftMouseDown)
    }

    @MainActor @Test func realViewsRenderAtOneAndTwoX() {
        for scale in [1.0,2.0] {
            for state in BuddyState.allCases {
                let art = ZStack {
                    ClickSparkView(spark:.init(id:1,point:.zero,time:0),time:0.148)
                    BuddyView(state:state,micLevel:0.75,time:2.7,burst:0.22)
                }
                let img = DrawShots.render(art,size:.init(width:180,height:180),scale:scale)
                #expect(img?.width == Int(180*scale))
            }
        }
    }
}
