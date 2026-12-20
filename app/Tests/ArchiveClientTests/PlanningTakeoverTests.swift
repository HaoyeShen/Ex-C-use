import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

@Suite struct PlanningTakeoverTests {
    @MainActor private func negotiated(_ mode: InputMode = .background, automatic: Bool = true,
                                      consent: Bool = true, tap: Bool = true, ack: Bool = true) -> ClientSession {
        var cfg = SessionConfig()
        cfg.mode = mode
        cfg.driveConsent = consent
        cfg.automaticInput = automatic
        cfg.captureEnabled = false
        cfg.inputTap = false
        let s = ClientSession(config: cfg)
        s.takeoverAvailable = { tap }
        s.opened() // No connection, capture or real tap in this fixture.
        let created: JSONValue = ack ? ["session": "test", "automatic_input": true] : ["session": "legacy"]
        s.handle(Envelope(type: EventType.sessionCreated, ts: 0, data: created))
        return s
    }

    private func wire(_ mode: String?) -> WireCommand {
        WireCommand(cmdID: "test", line: "press cmd+space", frameSeq: nil, mode: mode)
    }

    @MainActor @Test func automaticRequiresMutualSupportExplicitConsentAndTakeover() {
        for s in [negotiated(automatic: false), negotiated(consent: false), negotiated(tap: false),
                  negotiated(ack: false), negotiated(.guide), negotiated(.dryRun)] {
            #expect(!s.automaticInputEnabled)
            #expect(s.backend(for: wire("drive")) == nil)
            #expect(s.backend(for: wire("dry-run")) === s.simulation)
            #expect(s.backend(for: wire("auto")) == nil)
            s.close()
        }
        let manual = negotiated(.drive)
        #expect(!manual.automaticInputEnabled && manual.backend(for: wire("background")) == nil)
        #expect(manual.backend(for: wire("drive")) === manual.executor)
        manual.close()
    }

    @MainActor @Test func negotiatedRouteChangesDoNotRestartTaskAndResetAtTheEnd() throws {
        let s = negotiated()
        defer { s.close() }
        #expect(s.automaticInputEnabled)
        #expect(s.activeTarget(for: "drive").hasPrefix("前台 · "))
        #expect(s.activeTarget().hasPrefix("后台 · "))
        let typing = "type \"此处不应显示原文\""
        let plan = try #require(s.visiblePlan(ControlPlan(action: typing, intent: typing)))
        #expect(plan.action == "输入文字" && plan.intent == nil)
        let hello = SessionCreate(displays: [], mode: s.config.mode, inputBackend: s.executor.inputBackend,
                                  capabilities: s.capabilities)
        #expect(hello.mode == "background" && hello.modes == ["dry-run", "background", "drive"])
        #expect(hello.capabilities?.contains("input.auto") == true)
        var routes: [InputMode] = []
        var starts = 0
        s.events.inputMode = { routes.append($0) }
        s.events.executionStarted = { starts += 1 }
        func task(_ state: String) {
            s.handle(Envelope(type: EventType.taskUpdated, ts: 0,
                              data: ["task_id": "1", "state": .string(state), "title": "切换测试"]))
        }
        task("active")
        #expect(!s.acceptsTakeover)
        #expect(s.backend(for: wire(nil)) == nil && s.backend(for: wire("auto")) == nil)
        #expect(s.backend(for: wire("guide")) == nil)
        #expect(s.backend(for: wire("drive"))?.mode == .drive)
        #expect(s.acceptsTakeover && s.isExecuting)
        #expect(s.backend(for: wire("drive")) === s.executor)
        #expect(s.backend(for: wire("dry-run")) === s.simulation)
        #expect(s.executor.mode == .drive)
        task("active")
        #expect(s.backend(for: wire("background"))?.mode == .background)
        s.heldFrames(.noBounds, since: 1)
        #expect(s.backend(for: wire("drive")) == nil && s.backend(for: wire("background")) == nil)
        s.heldFrames(nil, since: 0)
        #expect(s.backend(for: wire("drive")) === s.executor)
        task("done")
        #expect(starts == 1 && !s.isExecuting && !s.acceptsTakeover)
        #expect(routes == [.drive, .background, .drive, .background])
        #expect(s.executor.postedCount == 0 && s.executor.mode == .background)
        s.takeoverAvailable = { false }
        #expect(s.automaticInputLimitation?.contains("接管") == true)
        #expect(s.backend(for: wire("drive")) == nil && s.backend(for: wire("background")) === s.executor)
    }

    @MainActor @Test func automaticForegroundHonorsTakeoverBetweenActionsAndRejectsLateCommands() {
        let s = negotiated()
        defer { s.close() }
        s.handle(Envelope(type: EventType.taskUpdated, ts: 0,
                          data: ["task_id": "1", "state": "active", "title": "测试"]))
        #expect(s.backend(for: wire("drive")) != nil && s.acceptsTakeover)
        let before = s.connection.sentEvents
        s.userInput(.interrupt)
        #expect(s.connection.sentEvents == before + 1)
        #expect(!s.isExecuting && s.executor.mode == .background)
        #expect(s.backend(for: wire("drive")) == nil && s.backend(for: wire("background")) == nil)
        s.userStop()
        #expect(s.backend(for: wire("dry-run")) == nil)
    }

    @MainActor @Test func automaticOnlyReportsConfirmedUnpostedSystemShortcutsAsRefused() throws {
        let s = negotiated()
        defer { s.close() }
        let cmd = wire("background")
        let poster = RecordingPoster()
        let out = Executor(mode: .background, poster: poster).execute(.press(keys: ["cmd", "space"]), mapping: nil)
        #expect(!out.ok && out.error == Executor.appOnlyChordRefused && poster.log.isEmpty)
        let refusal = s.commandResult(cmd, out)
        guard case .object(let metadata) = refusal.observed else { Issue.record("缺少输入结果"); return }
        #expect(metadata["route_refused"] == .bool(true))
        #expect(metadata["held"] == .array([]))
        let other = s.commandResult(cmd, ExecOutcome(ok: false, error: "timeout", via: "none"))
        guard case .object(let unknown) = other.observed else { Issue.record("缺少输入结果"); return }
        #expect(unknown["route_refused"] == nil)
    }

    @MainActor @Test func stopPendingPlanningBeforeTheFirstCommand() {
        var cfg = SessionConfig()
        cfg.mode = .drive
        cfg.driveConsent = true
        cfg.captureEnabled = false
        let session = ClientSession(config: cfg)
        session.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": "Thinking"]))
        #expect(session.inFlight == nil && session.queue.isEmpty)
        session.userInput(.interrupt)
        #expect(session.connection.sentEvents == 1)
        session.userInput(.interrupt)
        #expect(session.connection.sentEvents == 1)
        session.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": "Paused"]))
        session.handle(Envelope(type: EventType.labelUpdated, ts: 1, data: ["label": "Thinking"]))
        session.userInput(.interrupt)
        #expect(session.connection.sentEvents == 2)
    }

    @MainActor @Test func takeoverUsesTheExistingInputThresholdAndStopsLateCommands() {
        var config = SessionConfig()
        config.mode = .dryRun
        let s = ClientSession(config: config)
        let tap = UserInputTap(clock: s.clock)
        tap.agentBusy = { s.acceptsTakeover }
        tap.onDecision = { d, _ in s.userInput(d) }
        s.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": "Thinking"]))
        #expect(s.acceptsTakeover)
        #expect(tap.handle(ObservedInput(kind: .keyDown, userData: ExCUse.eventTag, time: 0)) == .ignore)
        for i in 0..<8 {
            tap.handle(ObservedInput(kind: .mouseMove, time: 0.01 * Double(i), x: 12 * Double(i), y: 0))
        }
        #expect(!s.acceptsTakeover && s.connection.sentEvents == 1)
        s.handle(Envelope(type: EventType.labelUpdated, ts: 1, data: ["label": "Working"]))
        s.handle(Envelope(type: EventType.commands, ts: 1,
                          data: ["cmds": [["cmd_id": "late", "line": "click 10 10", "mode": "dry-run"]]]))
        #expect(!s.acceptsTakeover && !s.busy && s.queue.isEmpty && s.connection.sentEvents == 1)
        s.handle(Envelope(type: EventType.labelUpdated, ts: 2, data: ["label": "Paused"]))
        #expect(!s.acceptsTakeover)
        s.handle(Envelope(type: EventType.labelUpdated, ts: 3, data: ["label": "Working"]))
        #expect(s.acceptsTakeover)
    }

    @MainActor @Test func typingDuringGuideBackgroundOrConfirmationDoesNotCancelTheTask() {
        for mode in InputMode.allCases {
            var config = SessionConfig()
            config.mode = mode
            let s = ClientSession(config: config)
            #expect(!s.acceptsTakeover)
            s.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": "Thinking"]))
            #expect(s.acceptsTakeover == (mode == .dryRun || mode == .drive))
            s.handle(Envelope(type: EventType.labelUpdated, ts: 1, data: ["label": "Waiting for you"]))
            #expect(!s.acceptsTakeover)
            s.handle(Envelope(type: EventType.labelUpdated, ts: 2, data: ["label": "Listening"]))
            #expect(!s.acceptsTakeover)
        }
    }
}
