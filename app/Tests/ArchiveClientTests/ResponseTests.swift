import AppKit
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

@Suite(.serialized) struct ResponseTests {
    @MainActor @Test func pointerStaysUntilItsTaskEndsAndConsoleClosesOnlyOnce() {
        let overlay = OverlayController()
        let model = overlay.model
        let session = ClientSession(config: SessionConfig(), overlay: overlay)
        var starts = 0
        session.events.executionStarted = { starts += 1 }
        func task(_ id: String, _ state: String) {
            let data: JSONValue = ["task_id": .string(id), "state": .string(state), "title": "测试"]
            session.handle(Envelope(type: EventType.taskUpdated, ts: 0, data: data))
        }
        let t = BuddyModel.now
        let position = CGPoint(x: 340, y: 120)
        model.followPointer = true
        task("1", "active")
        model.postedMotion(position, at: t)
        task("1", "active")
        model.advance(pointer: .zero, now: t + 120)
        #expect(starts == 1 && session.isExecuting && model.displayOpacity == 1)
        #expect(model.pose.tip == position && model.pose.trail.points.isEmpty)
        model.preview(to: CGPoint(x: 12, y: 24))
        model.cancelPreview(pointer: .zero)
        #expect(model.pose.tip == position)
        model.say("完成")
        task("1", "done")
        #expect(!session.isExecuting && model.displayOpacity == 0 && model.bubble?.text == "完成")
        task("2", "active")
        task("1", "stopped")
        #expect(starts == 2 && model.displayOpacity == 1)
        task("2", "failed")
        #expect(model.displayOpacity == 0)
        task("3", "active")
        model.fly(to: position, rippleOnLanding: false)
        session.userStop()
        task("3", "active")
        #expect(!session.isExecuting && model.displayOpacity == 0 && model.flight == nil)
        #expect(starts == 3)
    }

    @MainActor @Test func pointerSpansMCPWaitsAndReleasesOnCompletionOrDisconnect() {
        let overlay = OverlayController()
        let session = ClientSession(config: SessionConfig(), overlay: overlay)
        let model = overlay.model
        func label(_ active: Bool) {
            let data: JSONValue = ["label": "Listening", "control_active": .bool(active)]
            session.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: data))
        }
        let p = CGPoint(x: 123, y: 200)
        label(true)
        model.fly(to: p, rippleOnLanding: false)
        model.advance(pointer: .zero, now: BuddyModel.now + 1)
        label(true)
        model.advance(pointer: .zero, now: BuddyModel.now + 80)
        #expect(model.displayOpacity == 1 && model.pose.tip == p && model.canRest)
        label(false)
        #expect(model.displayOpacity == 0 && !session.isExecuting)
        label(true)
        session.close()
        #expect(model.displayOpacity == 0 && !session.isExecuting)
    }

    @Test func gameDragsHaveNoImplicitSleepAndKeepBothEndpoints() throws {
        let display = DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 480, heightPt: 240, scale: 1)
        let m = Mapping(shotW: 480, shotH: 240, display: display)
        func drag(game: Bool, hz: Int = 0) throws -> [OSEvent] {
            var held = HeldState()
            return try EventPlanner.plan(.drag(x1: 12, y1: 38, x2: 416, y2: 201),
                                         mapping: m, held: &held, responsive: game, dragHz: hz)
        }
        let instant = try drag(game: true)
        // Frame pixels map to the centres of their display cells.
        #expect(instant[0] == OSEvent(.mouseMove, x: 12.5, y: 38.5))
        #expect(instant[1] == OSEvent(.mouseDown, x: 12.5, y: 38.5))
        #expect(instant.last == OSEvent(.mouseUp, x: 416.5, y: 201.5))
        #expect(instant.dropLast().last == OSEvent(.mouseDrag, x: 416.5, y: 201.5))
        #expect(!instant.contains { $0.kind == .sleep })
        #expect(ProcessMouse.dragOrigin(instant) == CGPoint(x: 12.5, y: 38.5))
        #expect(ProcessMouse.dragOrigin([instant[0],instant[1],instant.last!]) == nil)
        var unrelated = instant
        unrelated[1].x = 18
        #expect(ProcessMouse.dragOrigin(unrelated) == nil)
        unrelated = instant
        unrelated.insert(OSEvent(.sleep, ms: 1), at: 1)
        #expect(ProcessMouse.dragOrigin(unrelated) == nil)
        let plain = try drag(game: false)
        #expect(plain.map(\.ms).reduce(0,+) == 146)
        #expect(try drag(game: false, hz: 60) == plain)
        #expect(Executor.sampledDeliveryAllowance(0.0008) == 0)
        #expect(Executor.sampledDeliveryAllowance(0.008) == 0.020)
        #expect(Executor.sampledDeliveryAllowance(0.1) == 0.020)
        for (hz, ms) in [(24,50),(60,25),(120,13),(240,9)] {
            let sampled = try drag(game: true, hz: hz)
            #expect(sampled.filter { $0.kind != .sleep } == instant)
            #expect(sampled.filter { $0.kind == .sleep }.map(\.ms) == [ms,ms])
            #expect(sampled[2].kind == .sleep && sampled[sampled.count-2].kind == .sleep)
        }
    }

    @MainActor @Test func switchingGameModeIsLiveAndNeverRearmsInput() {
        var config = SessionConfig()
        config.captureEnabled = false
        config.inputTap = false
        let s = ClientSession(config: config)
        let c = s.newCapturer()
        s.capturer = c
        s.userStop()
        for enabled in [false, true, false] {
            s.setGameMode(enabled)
            let ready = s.work.sync {
                s.executor.responsive == enabled && (s.executor.poster as? CGEventPoster)?.gameMode == enabled
            }
            let sampling = c.queue.sync { c.gameMode }
            #expect(ready && s.gameMode == enabled && sampling == enabled)
            #expect(s.newCapturer().gameMode == enabled)
            #expect(s.stopped && !s.busy && s.executor.held.isEmpty)
        }
        #expect(ScreenCapturer.cadence(after: 0.5, privateApp: false) == 60)
        #expect(ScreenCapturer.cadence(after: 1.1, privateApp: true) == 30)
        #expect(ScreenCapturer.cadence(after: 1.1, privateApp: false) == 0)
        #expect(ScreenCapturer.cadence(after: 8, privateApp: true) == 0)
    }

    @MainActor @Test func controlNoticesFollowControlOwnershipInsteadOfQueueGaps() {
        var config = SessionConfig()
        config.mode = .background
        config.inputTap = false
        config.captureEnabled = false
        let o = OverlayController()
        let s = ClientSession(config: config, overlay: o)
        let n = o.controlNotice
        let plan = ControlPlan(action: "拖动", intent: "移动滑块", client: "Codex")
        func label(_ text: String, _ active: Bool) {
            let data: JSONValue = ["label": .string(text), "control_active": .bool(active)]
            s.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: data))
        }
        label("Listening", true)
        #expect(n.display == nil)
        n.begin(on: 3, activity: plan, target: "试验", preparing: true)
        n.blocked()
        #expect(!n.hasInput && n.display == nil)
        n.begin(on: 3, activity: plan, target: "试验")
        n.toggle()
        label("Thinking", false)
        #expect(n.phase == "规划中" && n.display == 3)
        label("Listening", true)
        label("Listening", true)
        #expect(n.display == 3 && n.expanded && n.edge && !s.busy)
        #expect(n.plan == plan && n.destination == "试验" && n.phase == "等待下一步")
        o.controlEdgeEnabled = false
        n.follow(9)
        #expect(n.display == 9 && !n.edge && n.expanded)
        label("Listening", false)
        #expect(n.display == nil && !n.expanded && !n.hasInput)
        for reason in ["Paused","Idle"] {
            n.begin(on: 2, activity: plan, target: "试验")
            label(reason, false)
            #expect(n.display == nil && !n.hasInput)
        }
        n.begin(on: 3, activity: plan, target: "试验")
        s.userStop()
        label("Listening", true)
        #expect(n.display == nil && !n.hasInput && s.stopped)
        #expect(!ControlNotice.shouldShow(.press(keys: ["d"]), mode: .guide))
    }

    @Test func rebasesOnlyOnFirstRealDelivery() {
        var t=ControlTiming()
        let first=ControlCue(id:"a",offset:0)
        #expect(t.delay(for:first,now:2)==0)
        t.acknowledge(first,at:2.023)
        let second=ControlCue(id:"a",offset:16667)
        let delay=t.delay(for:second,now:2.024) ?? -1
        #expect(abs(delay-0.015667)<0.0001)
        t.acknowledge(second,at:2.046)
        let next=t.delay(for:ControlCue(id:"a",offset:33333),now:2.047) ?? 0
        #expect(next>0.010 && next<0.014)
        #expect(t.delay(for:first,now:2.1)==nil)
        #expect(t.delay(for:ControlCue(id:"a",offset:50000),now:2.5)==nil)
        #expect(t.delay(for:ControlCue(id:"b",offset:1),now:2.6)==nil)
        #expect(t.delay(for:ControlCue(id:"b",offset:0),now:2.6)==0)
        #expect(t.delay(for:ControlCue(id:"b",offset:5_000_001),now:3)==nil)
    }

    @Test func updatesBannerAndCoversOnlyControls() {
        let n=ControlNotice()
        let r=CGRect(x:1600,y:80,width:1560,height:970)
        #expect(n.controls(screen:r,top:22).isEmpty)
        let a=ControlPlan(action:"按下 W",intent:"沿路向前移动",client:"Codex",index:2,total:3,next:"松开 W")
        n.begin(on:2,activity:a,target:"测试窗口",preparing:true)
        #expect(n.controls(screen:r,top:22).count==1)
        #expect(n.phase=="准备中" && n.destination=="测试窗口")
        n.toggle()
        #expect(n.expanded)
        #expect(n.controls(screen:r,top:22).count==2)
        #expect(n.controls(screen:r,top:22).allSatisfy {r.contains($0) && !$0.contains(CGPoint(x:r.midX,y:r.midY))})
        n.begin(on:2,activity:a,target:"测试窗口")
        #expect(n.phase=="执行中" && n.plan.intent=="沿路向前移动")
        n.begin(on:2,activity:nil,target:"另一个窗口")
        #expect(n.plan.intent == nil && n.plan.next == nil && n.plan.action == "桌面操作")
        n.edge=false
        #expect(n.display==2)
        n.stop()
        #expect(!n.expanded && n.display==nil && n.plan.intent==nil)
        #expect(ControlBanner.title=="WPin 正在控制您的电脑")
        #expect(!ControlNotice.shouldShow(.press(keys:["w"]),mode:.dryRun))
        #expect(ControlNotice.shouldShow(.press(keys:["w"]),mode:.background))
    }

    @Test func stopInterruptsDragReleasesMouseWithoutNextMove() {
        let poster=RecordingPoster()
        let executor=Executor(mode:.drive,poster:poster)
        executor.cancelled={poster.log.count>=2}
        do {
            try executor.postAll([OSEvent(.mouseMove,x:12,y:50),OSEvent(.mouseDown,x:12,y:50),
                OSEvent(.mouseDrag,x:15,y:50),OSEvent(.mouseUp,x:18,y:50)],to:.system)
            Issue.record("cancelled drag was completed")
        } catch {}
        #expect(executor.held.isEmpty)
        #expect(poster.log.last?.0.kind == .mouseUp)
        #expect(poster.log.last?.0.x == 12)
        // Cancellation may move back to the press location before release.
        #expect(poster.log.allSatisfy { $0.0.x == 12 && $0.0.y == 50 })
        #expect(poster.log.filter { $0.0.kind == .mouseUp }.count == 1)
    }
}
