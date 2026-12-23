import AppKit
import Combine
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

/// No connection, capture or input tap. Even "drive" events go to the recorder.
@MainActor @Suite(.serialized) struct MotionRevocationTests {
    private func fixture(privateApp: Bool = false) -> (ClientSession, BuddyModel, RecordingPoster) {
        var config = SessionConfig()
        config.mode = .drive
        config.driveConsent = true
        config.captureEnabled = false
        config.inputTap = false
        if privateApp {
            config.captureMode = .app
            config.targetApp = "ECUFixture"
        }
        let recorder = RecordingPoster()
        let overlay = OverlayController()
        let session = ClientSession(config: config, overlay: overlay, recording: recorder)
        let display = DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 640, heightPt: 480, scale: 1)
        session.recordMapping(Mapping(shotW: 640, shotH: 480, display: display), seq: 1)
        session.executor.pointerLocation = { (23.5, 40.5) }
        return (session, overlay.model, recorder)
    }

    private func task(_ s: ClientSession, _ id: String, _ state: String) {
        s.handle(Envelope(type: EventType.taskUpdated, ts: 0,
                          data: ["task_id": .string(id), "state": .string(state), "title": "隔离测试"]))
    }

    private func deliver(_ s: ClientSession, _ cmds: [WireCommand], task id: String? = nil,
                         control: Bool = false) throws {
        var event = CommandsEvent(cmds: cmds, turn: id.map { "task:" + $0 }, frameSeq: 1)
        event.control_active = control
        s.handle(Envelope(type: EventType.commands, ts: 0, data: try JSONValue.from(event)))
    }

    private func drive(_ id: String, _ line: String) -> WireCommand {
        WireCommand(cmdID: id, line: line, frameSeq: 1, mode: "drive")
    }

    private func waitFor(_ condition: () -> Bool) async throws {
        for _ in 0..<200 where !condition() { try await Task.sleep(for: .milliseconds(5)) }
        #expect(condition())
    }

    @Test func terminalUpdateAloneCancelsPostedWorkAndItsQueue() async throws {
        for state in ["done", "stopped", "failed"] {
            let (s, model, recorder) = fixture()
            defer { s.close() }
            var receipts = 0
            s.events.commandDone = { _, _ in receipts += 1 }
            task(s, "7", "active")
            let ready = DispatchSemaphore(value: 0)
            s.work.async { _ = ready.wait(timeout: .now() + 2) }
            try deliver(s, [drive("a", "move 510 390"), drive("b", "click 40 40")], task: "7")
            #expect(s.busy)
            DispatchQueue.global().asyncAfter(deadline: .now() + .milliseconds(45)) { ready.signal() }
            task(s, "7", state)  // No subsequent Listening or Paused message.
            model.advance(pointer: .zero, now: BuddyModel.now + 2)
            try await Task.sleep(for: .milliseconds(15))
            #expect(!s.isExecuting && !s.busy && !s.inputUnfinished && s.queue.isEmpty)
            #expect(recorder.log.isEmpty && receipts == 0 && model.displayOpacity == 0)
            #expect(model.flight == nil && model.tracePath == nil && model.sparks.isEmpty)
        }
    }

    @Test func oldMotionAndTaskReplaysCannotWakeANewTask() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        let initial = model.pose.tip
        task(s, "1", "active")
        try deliver(s, [drive("a", "move 500 35")], task: "1")
        // The command was physically posted to the recorder. Its UI callback
        // cannot run until this main-actor turn yields.
        s.work.sync {}
        #expect(recorder.log.count == 1)
        task(s, "1", "done")
        task(s, "2", "active")
        task(s, "1", "active")
        try deliver(s, [drive("late", "move 12 23")], task: "1")
        task(s, "1", "stopped")
        try await Task.sleep(for: .milliseconds(20))
        #expect(s.isExecuting && model.pose.tip == initial && recorder.log.count == 1)
        try deliver(s, [drive("new", "move 32 75")], task: "2")
        try await waitFor { !s.busy }
        #expect(model.pose.tip == CGPoint(x: 32.5, y: 75.5) && recorder.log.count == 2)
        task(s, "2", "done")
        #expect(model.displayOpacity == 0)
    }

    @Test func futureCueIsRevokedWithoutAStopLabel() async throws {
        let (s, model, _) = fixture(privateApp: true)
        defer { s.close() }
        task(s, "timed", "active")
        var zero = WireCommand(cmdID: "zero", line: "move 14 20", mode: "dry-run")
        var delayed = WireCommand(cmdID: "future", line: "move 214 290", mode: "dry-run")
        zero.cue = ControlCue(id: "a", offset: 0)
        delayed.cue = ControlCue(id: "a", offset: 200_000)
        try deliver(s, [zero, delayed], task: "timed")
        try await waitFor { s.inFlight?.cmd_id == "future" }
        let tip = model.pose.tip
        task(s, "timed", "done")
        task(s, "new", "active")
        try await Task.sleep(for: .milliseconds(260))
        model.advance(pointer: .zero, now: BuddyModel.now + 1)
        let log = try #require((s.simulation.poster as? RecordingPoster)?.log)
        #expect(log.count == 1 && log.first?.0.x == 14.5)
        #expect(!s.busy && model.pose.tip == tip && model.flight == nil)
    }

    @Test func finishingPlannerPreservesAnExternalControlAction() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        task(s, "planner", "active")
        try deliver(s, [drive("outside", "wait 30"), drive("outside2", "move 90 120")], control: true)
        task(s, "planner", "done")
        #expect(s.isExecuting && s.busy && model.displayOpacity == 1)
        try await waitFor { !s.busy }
        #expect(recorder.log.count == 1 && model.pose.tip == CGPoint(x: 90.5, y: 120.5))
        s.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": "Listening", "control_active": false]))
        #expect(!s.isExecuting && model.displayOpacity == 0)
    }

    @Test func taskCancellationKeepsAnAlreadyQueuedMCPCommand() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        task(s, "planner", "active")
        try deliver(s, [drive("wait", "wait 200"), drive("late", "move 101 201")], task: "planner")
        try deliver(s, [drive("other", "move 50 50")], control: true)
        task(s, "planner", "failed")
        try await waitFor { !s.busy }
        try await Task.sleep(for: .milliseconds(230))
        #expect(s.isExecuting && recorder.log.count == 1 && model.pose.tip == CGPoint(x: 50.5, y: 50.5))
    }

    @Test func actualButtonStateClearsOnReleaseAndRevocation() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        task(s, "drag", "active")
        try deliver(s, [drive("down", "hold mouse")], task: "drag")
        try await waitFor { !s.busy }
        #expect(model.isDragging && recorder.log.last?.0.kind == .mouseDown)
        try deliver(s, [drive("up", "release mouse")], task: "drag")
        try await waitFor { !s.busy }
        #expect(!model.isDragging && recorder.log.last?.0.kind == .mouseUp)
        try deliver(s, [drive("down2", "hold mouse")], task: "drag")
        try await waitFor { !s.busy }
        #expect(model.isDragging)
        task(s, "drag", "stopped")
        #expect(!model.isDragging && s.executor.held.isEmpty && recorder.log.last?.0.kind == .mouseUp)
        #expect(recorder.log.filter { $0.0.kind == .mouseUp }.count == 2)
    }

    @Test func terminalPoseIgnoresLateSamplesAndDiscardsLandingEffects() {
        let model = BuddyModel()
        model.followPointer = true
        model.beginExecution()
        let time = BuddyModel.now
        model.postedMotion(CGPoint(x: 22, y: 18), at: time)
        var clicked = false
        model.fly(to: CGPoint(x: 602, y: 309), action: true) { clicked = true }
        let tip = model.pose.tip
        model.endExecution()
        model.postedMotion(.zero, at: time + 0.5)
        model.preview(to: .zero)
        model.fly(to: .zero, action: true)
        model.fly(to: .zero)
        model.point(to: .zero)
        #expect(model.trace([.zero, CGPoint(x: 88, y: 88)], duration: 0.2) == 0)
        model.setDragging(true)
        model.didExecute(.double(x: 1, y: 1), result: ExecOutcome(ok: true, via: "dry-run", cursor: .zero))
        model.advance(pointer: .zero, now: time + 2)
        #expect(!clicked && !model.isDragging && !model.previewing && model.displayOpacity == 0)
        #expect(model.pose.tip == tip && model.flight == nil && model.sparks.isEmpty)
        #expect(model.pose.trail.points.isEmpty && model.canRest)
    }

    @Test func closingMCPDoesNotCancelThePlannerAndViceVersa() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        task(s, "A", "active")
        try deliver(s, [drive("mcp-wait", "wait 300"), drive("mcp-cancelled", "move 101 100")], control: true)
        try deliver(s, [drive("scheduled", "move 300 400")], task: "A")
        s.handle(Envelope(type: EventType.labelUpdated, ts: 0,
                          data: ["label": "Listening", "control_active": false]))
        try await waitFor { !s.busy }
        #expect(s.isExecuting && recorder.log.count == 1 && model.pose.tip == CGPoint(x: 300.5, y: 400.5))
        task(s, "A", "done")
        #expect(!s.isExecuting && model.displayOpacity == 0)
    }

    @Test func revokedVideoOrOldTaskCannotStartAStandaloneFlight() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        task(s, "old", "active")
        task(s, "old", "done")
        var revoked = drive("video", "click 412 368")
        revoked.video_epoch = "expired"
        try deliver(s, [revoked])
        try deliver(s, [drive("expired", "move 20 130")], task: "old")
        model.advance(pointer: .zero, now: BuddyModel.now + 2)
        #expect(!s.busy && !s.isExecuting && recorder.log.isEmpty)
        #expect(model.displayOpacity == 0 && model.flight == nil)
        // An explicit new one-shot action still works without starting an MCP session.
        try deliver(s, [drive("fresh", "move 15 48")])
        try await waitFor { !s.busy }
        #expect(model.pose.tip == CGPoint(x: 15.5, y: 48.5) && recorder.log.count == 1)
    }

    @Test func terminalUpdateDeclinesAnUnresolvedPromptExactlyOnce() {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        var choices: [Bool] = []
        model.onConfirm = { _, choice in choices.append(choice) }
        task(s, "one", "active")
        model.preview(to: CGPoint(x: 220, y: 100))
        model.requestConfirm(id: "gate", summary: "隔离测试", countdown: 10)
        task(s, "one", "failed")
        model.advance(pointer: .zero, now: BuddyModel.now + 20)
        #expect(choices == [false] && model.confirm == nil && recorder.log.isEmpty && model.displayOpacity == 0)
    }

    @Test func stoppingInsideALandingDiscardsOtherCallbacksInThatFrame() {
        let model = BuddyModel()
        model.beginExecution()
        var count = 0
        model.fly(to: CGPoint(x: 100, y: 100)) {
            count += 1
            model.endExecution()
        }
        model.fly(to: CGPoint(x: 60, y: 80)) { count += 1 }
        model.advance(pointer: .zero, now: BuddyModel.now + 5)
        #expect(count == 1 && model.flight == nil && model.displayOpacity == 0 && model.sparks.isEmpty)
    }

    @Test func delayedMainQueueDisplaysOnlyTheLatestDragSampleWithoutLosingEvents() async throws {
        let (s, model, recorder) = fixture()
        defer { s.close() }
        s.executor.responsive = true
        task(s, "drag", "active")
        var tips: [CGPoint] = []
        var buttons: [Bool] = []
        let tipWatch = model.$pose.dropFirst().sink { tips.append($0.tip) }
        let buttonWatch = model.$isDragging.dropFirst().sink { buttons.append($0) }
        defer { tipWatch.cancel(); buttonWatch.cancel() }
        try deliver(s, [drive("drag", "drag 10 20 600 425")], task: "drag")
        // Delay UI delivery until the serial worker has submitted the entire drag.
        s.work.sync {}
        let events = recorder.log.map { $0.0 }
        var held = HeldState()
        let planned = try EventPlanner.plan(.drag(x1: 10, y1: 20, x2: 600, y2: 425),
                                            mapping: s.frames[1], held: &held, responsive: true)
        #expect(events == planned && events.filter { $0.kind == .mouseDrag }.count > 2)
        try await waitFor { !s.busy }
        #expect(tips == [CGPoint(x: 10.5, y: 20.5), CGPoint(x: 600.5, y: 425.5)])
        #expect(buttons == [true, false] && !model.isDragging && s.executor.held.isEmpty)
    }

    @Test func staleSessionCallbacksCannotAffectTheReplacementOverlay() async throws {
        let (old, model, _) = fixture()
        let overlay = try #require(old.overlay)
        old.close()
        let replacement = ClientSession(config: old.config, overlay: overlay, recording: RecordingPoster())
        defer { replacement.close() }
        task(replacement, "new", "active")
        model.postedMotion(CGPoint(x: 57, y: 92), at: BuddyModel.now)
        model.requestConfirm(id: "new-confirm", summary: "隔离测试", countdown: 10)
        old.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": "Paused"]))
        old.userInput(.killAll)
        old.userStop()
        old.close()
        #expect(model.confirm?.id == "new-confirm" && model.displayOpacity == 1)
        #expect(model.pose.tip == CGPoint(x: 57, y: 92))
        model.answerConfirm(false)
        task(replacement, "new", "done")
        #expect(model.displayOpacity == 0)
    }

    @Test func heldSnapshotsAreSafeWhileButtonsAndKeysChange() {
        let (session, _, poster) = fixture()
        defer { session.close() }
        let finished = DispatchSemaphore(value: 0)
        let input = [OSEvent(.keyDown, key: "shift"), OSEvent(.mouseDown, x: 10, y: 30),
                     OSEvent(.mouseUp, x: 10, y: 30), OSEvent(.keyUp, key: "shift")]
        let writer = DispatchWorkItem { [executor = session.executor] in
            defer { finished.signal() }
            for _ in 0..<1000 { try? executor.postAll(input, to: .system) }
        }
        session.work.async(execute: writer)
        let permitted = [[], ["shift"], ["shift", "mouse_left"]]
        var consistent = true
        for _ in 0..<4000 {
            let held = session.executor.held
            if !permitted.contains(held.names) { consistent = false }
        }
        #expect(finished.wait(timeout: .now() + 2) == .success)
        session.work.sync {}
        #expect(consistent && poster.log.count == 4000)
        #expect(session.executor.held.isEmpty && session.executor.pressedAt == nil)
    }

    @Test func terminationIsBoundedEvenIfTheWorkerCannotDrain() throws {
        let (session, _, poster) = fixture()
        let gate = DispatchSemaphore(value: 0)
        defer { gate.signal(); session.close() }
        try session.work.sync {
            try session.executor.postAll([OSEvent(.mouseDown, x: 22, y: 42)], to: .system)
        }
        session.work.async { _ = gate.wait(timeout: .now() + 2) }
        let start = BuddyModel.now
        session.releaseForTermination(timeout: .milliseconds(30))
        #expect(BuddyModel.now - start < 0.5)
        session.queue = [drive("late", "move 499 420")]
        session.pump()
        gate.signal()
        session.work.sync {}
        #expect(session.executor.held.isEmpty)
        #expect(poster.log.filter { $0.0.kind == .mouseUp }.count == 1)
        #expect(!poster.log.contains { $0.0.kind == .mouseMove })
    }

    @Test func cancellationReleasesAsyncLandingWaiters() async throws {
        let model = BuddyModel()
        model.beginExecution()
        var resumed = false
        let waiter = Task { @MainActor in
            await model.flyAndLand(to: CGPoint(x: 10, y: 30))
            resumed = true
        }
        defer { waiter.cancel() }
        try await waitFor { !model.canRest }
        model.endExecution()
        try await waitFor { resumed }
        #expect(model.displayOpacity == 0 && model.flight == nil && model.sparks.isEmpty)
    }
}
