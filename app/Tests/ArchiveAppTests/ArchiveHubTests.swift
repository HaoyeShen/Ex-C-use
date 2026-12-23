import AppKit
import ArchiveClient
import ArchiveCore
import SwiftUI
import Testing
@testable import ArchiveApp
@MainActor
func onboardingState() -> AppState {
    KeychainStore.service = "local.ex-c-use.onboarding-tests"  // never the real keys
    let suite = "local.ex-c-use.onboarding-tests"
    let store = UserDefaults(suiteName: suite)!  // never the real settings
    store.removePersistentDomain(forName: suite)
    let s = AppState(store: store)
    s.keyIsSaved = { _ in false }
    s.chatgptSignIn = .chatgpt  // no `codex` process in tests
    s.agentAccounts = [.codex: .signedIn, .claude: .missing, .antigravity: .missing]  // no CLI runs in tests
    s.speechModel = ""
    s.provider = "OpenAI"
    s.model = "gpt-6-luna"
    s.captureMode = .screen
    s.voiceOn = true
    s.consent = Disclosure.Consent(accepted: Set(s.recipients(includeLive: false)))
    return s
}

@Suite(.serialized) struct ArchiveHubTests {
    @MainActor @Test func hubRoutesReturnToThePreviousPageWithoutSkippingConsent() {
        let nav = ArchiveNavigation("settings")
        #expect(nav.screen == .list)
        nav.showTask("unrelated")
        nav.back()
        #expect(nav.screen == .list)
        for entry in ["access", "onboarding", "disclosure"] {
            nav.open(entry)
            #expect(nav.section == .access)
            nav.show(.model)
            nav.show(.connections)
            nav.show(.connections)
            #expect(nav.backTitle == "任务模型")
            nav.back()
            #expect(nav.section == .model)
            nav.back()
            #expect(nav.section == .access)
            nav.back()
            #expect(nav.screen == .list)
        }
        nav.open("history")
        nav.showTask("first")
        #expect(nav.screen == .task("first") && nav.backTitle == "任务记录")
        nav.back()
        #expect(nav.section == .history)
        nav.open("model")
        nav.back()
        #expect(nav.screen == .list)
    }

    @MainActor @Test func narrowHubOpensEachRowAndReturnsInOneWindow() async throws {
        _ = NSApplication.shared
        let swap = SwapModel()
        let state = swap.sample.model
        let clients = [
            ("codex", "Codex", "标准版", "loaded"), ("codex-key", "Codex API Key", "", "configured"),
            ("claude-code", "Claude Code", "桌面版", "partial"), ("claude", "Claude Desktop", "", "unknown"),
            ("dsh", "DeepSeek Harness", "", "conflict"), ("togedoc", "Togedoc Harness", "", "unsupported")
        ]
        let rows = clients.map { id, title, variant, status in
            HarnessEntry(id: id, title: title, icon: "", planner: id == "codex-key" ? "Codex API Key" : "",
                         variant: variant, state: status, hasSkill: status == "loaded")
        }
        let window = AppWindows.make("settings", state: state, swap: swap, links: HarnessInventory(snapshot:rows))
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.close() }
        let view = try #require(window.contentView as? NSHostingView<ArchiveHub>)
        let nav = view.rootView.navigation
        let size = ArchiveHub.size
        #expect(size == CGSize(width: 360, height: 476))

        func settle(_ name: String? = nil) async throws {
            for _ in 0..<10 {
                view.layoutSubtreeIfNeeded()
                try await Task.sleep(for:.milliseconds(24))
            }
            #expect(view.frame.size == size)
            #expect(window.frame.size == size)
            if let name, let path = ProcessInfo.processInfo.environment["EX_C_USE_TEST_RENDER_DIR"] {
                var full: NSView = view
                while let parent = full.superview { full = parent }
                let rep = try #require(full.bitmapImageRepForCachingDisplay(in:full.bounds))
                full.cacheDisplay(in:full.bounds, to:rep)
                let png = try #require(rep.representation(using:.png, properties:[:]))
                try png.write(to:URL(fileURLWithPath:path).appendingPathComponent("hub-" + name + ".png"))
            }
        }

        func click(_ x: CGFloat, _ y: CGFloat) throws {
            // Send only to this transparent fixture. No global pointer movement.
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                let event = try #require(NSEvent.mouseEvent(with:type, location:CGPoint(x:x, y:window.frame.height-y),
                    modifierFlags:[], timestamp:ProcessInfo.processInfo.systemUptime, windowNumber:window.windowNumber,
                    context:nil, eventNumber:1, clickCount:1, pressure:1))
                window.sendEvent(event)
            }
        }

        func descendants(_ parent: NSView) -> [NSView] {
            [parent] + parent.subviews.flatMap(descendants)
        }

        try await settle("list")
        #expect(nav.screen == .list)
        // The five 296 × 64 point buttons have 32-point side margins and
        // 10-point gaps. Hit testing must stop at the painted edges.
        let bitmap = try #require(view.bitmapImageRepForCachingDisplay(in:view.bounds))
        view.cacheDisplay(in:view.bounds, to:bitmap)
        func red(_ x: CGFloat, _ y: CGFloat) throws -> CGFloat {
            let px = Int(x * CGFloat(bitmap.pixelsWide) / size.width)
            let py = Int(y * CGFloat(bitmap.pixelsHigh) / size.height)
            return try #require(bitmap.colorAt(x:px, y:py)?.usingColorSpace(.sRGB)).redComponent
        }
        let logo = try (16...207).filter { x in
            try (36...84).contains { y in try red(CGFloat(x), CGFloat(y)) < 0.6 }
        }
        let logoWidth = try #require(logo.last) - #require(logo.first)
        #expect(logoWidth >= 148)
        for i in 0..<4 {
            let y = 167 + 74 * CGFloat(i)
            for x: CGFloat in [48, 180, 312] {
                #expect(try red(x, y) > 0.99)
                try click(x, y)
                try #require(nav.screen == .list)
            }
        }
        for (index, item) in ArchivePage.allCases.enumerated() {
            let center = 130 + 74 * CGFloat(index)
            for x: CGFloat in [30, 330] {
                #expect(try red(x, center) > 0.99)
                try click(x, center)
                try #require(nav.screen == .list)
            }
            for x: CGFloat in [34, 326] {
                #expect(try red(x, center) < 0.985)
            }
            #expect(try red(248, center) < 0.985)
            let label = try (90...270).filter { x in
                try (-10...10).contains { y in try red(CGFloat(x), center + CGFloat(y)) < 0.55 }
            }
            let left = try #require(label.first)
            let right = try #require(label.last)
            // The four Chinese characters should occupy roughly 72 points at 18 pt.
            #expect((66...74).contains(right - left + 1))
            #expect(abs(CGFloat(left + right) / 2 - size.width / 2) <= 2)
            // Both sides are plain button fill, including the former icon tile.
            let fill = try red(248, center)
            for region in [40...85, 275...320] {
                let hasDecoration = try region.contains { x in
                    try (-19...19).contains { y in
                        abs(try red(CGFloat(x), center + CGFloat(y)) - fill) > 0.02
                    }
                }
                #expect(!hasDecoration)
            }
            try click([34, 100, 180, 258, 326][index], center)
            try await settle(String(index))
            try #require(nav.section == item)
            if item == .access || item == .controls {
                let scroll = try #require(descendants(view).compactMap { $0 as? NSScrollView }.first)
                let document = try #require(scroll.documentView)
                #expect(document.frame.width <= scroll.contentSize.width + 1)
                if item == .access {
                    #expect(document.frame.height <= scroll.contentSize.height + 1)
                } else {
                    document.scrollToVisible(CGRect(x:0, y:document.frame.maxY - 1, width:1, height:1))
                    try await settle("shortcuts")
                    #expect(scroll.documentVisibleRect.maxY >= document.frame.maxY - 1)
                }
            }
            if item == .history {
                try click(143, 110)
                try await settle("task")
                #expect(nav.screen == .task("sample"))
                state.tasks[0].steps = (1...60).map {
                    Step(id:String($0), line:"", text:"核对第 \($0) 项", status:.done)
                }
                try await settle()
                let scroll = try #require(descendants(view).compactMap { $0 as? NSScrollView }.first)
                let doc = try #require(scroll.documentView)
                #expect(doc.frame.height > 1_000)
                doc.scrollToVisible(CGRect(x:0, y:doc.frame.maxY - 1, width:1, height:1))
                #expect(scroll.documentVisibleRect.maxY >= doc.frame.maxY - 1)
                try click(36, 53)
                try await settle()
                #expect(nav.section == .history)
                let field = try #require(descendants(view).compactMap { $0 as? NSTextField }.first { $0.isEditable })
                window.makeFirstResponder(field)
                let editor = try #require(field.currentEditor() as? NSTextView)
                editor.insertText("明天", replacementRange:NSRange(location:0, length:0))
                try await settle()
                try click(143, 110)
                try await settle()
                #expect(nav.screen == .task("last"))
                try click(36, 53)
                try await settle()
                let search = try #require(descendants(view).compactMap { $0 as? NSTextField }.first { $0.isEditable })
                #expect(search.stringValue == "明天")
            }
            try click(36, 53)
            try await settle()
            #expect(nav.screen == .list)
        }
        AppWindows.navigate(to: "history", in: window)
        try await settle()
        #expect(nav.section == .history)
        let key = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [.command],
            timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber, context: nil,
            characters: "[", charactersIgnoringModifiers: "[", isARepeat: false, keyCode: 33))
        #expect(window.performKeyEquivalent(with:key))
        try await settle()
        #expect(nav.screen == .list && window.isVisible)
    }

    @MainActor @Test func narrowHubKeepsBothModelKeyFieldsAndTheSaveButtonsInView() async throws {
        _ = NSApplication.shared
        let state = ConsoleSample().model
        state.provider = "OpenAI"
        state.model = "gpt-6-luna"
        let window = AppWindows.make("model", state:state, links:HarnessInventory(snapshot:[]))
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.close() }
        let view = try #require(window.contentView)
        for _ in 0..<10 {
            view.layoutSubtreeIfNeeded()
            try await Task.sleep(for:.milliseconds(24))
        }
        func allViews(_ v:NSView) -> [NSView] { [v] + v.subviews.flatMap(allViews) }
        let scroll = try #require(allViews(view).compactMap { $0 as? NSScrollView }.first)
        let document = try #require(scroll.documentView)
        #expect(document.frame.width <= scroll.contentSize.width + 1)
        let fields = allViews(view).compactMap { $0 as? NSSecureTextField }
        if let path = ProcessInfo.processInfo.environment["EX_C_USE_TEST_RENDER_DIR"] {
            let rep = try #require(view.bitmapImageRepForCachingDisplay(in:view.bounds))
            view.cacheDisplay(in:view.bounds, to:rep)
            let png = try #require(rep.representation(using:.png, properties:[:]))
            try png.write(to:URL(fileURLWithPath:path).appendingPathComponent("hub-keys.png"))
        }
        #expect(fields.count == 2)
        for field in fields {
            let rect = field.convert(field.bounds, to:view)
            #expect(rect.width >= 95 && rect.maxX < view.bounds.width - 64)
            #expect(field.stringValue.isEmpty)
        }
        AppWindows.navigate(to:"settings", in:window)
        try await Task.sleep(for:.milliseconds(340))
        #expect(view.frame.size == ArchiveHub.size)
        if let path = ProcessInfo.processInfo.environment["EX_C_USE_TEST_RENDER_DIR"] {
            let rep = try #require(view.bitmapImageRepForCachingDisplay(in:view.bounds))
            view.cacheDisplay(in:view.bounds, to:rep)
            let png = try #require(rep.representation(using:.png, properties:[:]))
            try png.write(to:URL(fileURLWithPath:path).appendingPathComponent("hub-menu.png"))
        }
    }

    @MainActor @Test func automaticModeRequiresOptInAndNeverOverwritesTheUserChoicePerStep() {
        let store = PreviewPreferences()
        let state = AppState(store: store, rehearsal: true)
        #expect(state.modeChoice == .fixed(.background))
        state.chooseMode(.automatic)
        #expect(!state.automaticInput && state.modeChoice == .fixed(.background))
        state.driveConsent = true
        state.chooseMode(.automatic)
        #expect(ControlChoice.load(from: store) == .automatic)
        #expect(state.effectiveMode == .dryRun && !state.automaticInput)
        state.provider = "MCP"
        #expect(state.automaticInput && state.effectiveMode == .background)
        state.forcedMode = .dryRun
        #expect(!state.automaticInput)
        state.forcedMode = nil
        var cfg = SessionConfig()
        cfg.captureEnabled = false
        let client = ClientSession(config: cfg)
        state.session = client
        state.wire(client)
        client.events.inputMode(.drive)
        #expect(state.currentRoute == .drive && state.session === client)
        state.tasks = []
        let update = Envelope(type: EventType.taskUpdated, ts: 0,
                              data: ["task_id": "1", "state": "active", "title": "测试"])
        if let task = try? update.payload(TaskUpdated.self) {
            TaskBook.update(task, session: state.brainSession, mode: "auto", in: &state.tasks)
        }
        state.commandDone(WireCommand(cmdID: "test", line: "type \"测试原文\"", frameSeq: nil, mode: "drive"),
                          ExecOutcome(ok: true, via: "test"))
        #expect(state.tasks.first?.steps.first?.text == "前台 · 输入文字")
        #expect(state.tasks.first?.steps.first?.line == "")
        #expect(store.string(forKey: "mode") == "auto")
        client.events.inputMode(.background)
        #expect(state.currentRoute == .background && state.modeChoice == .automatic)
        state.driveConsent = false
        #expect(state.session == nil && !state.automaticInput)
        #expect(ControlChoice.load(from: store) == .fixed(.background))
        store.set("auto", forKey: "mode")
        #expect(ControlChoice.load(from: store) == .fixed(.background))
        for mode in InputMode.allCases {
            store.set(mode.rawValue, forKey: "mode")
            #expect(ControlChoice.load(from: store) == .fixed(mode))
        }
    }

    @MainActor @Test func gameModeRemembersChoiceAndHonorsPriorSettings() {
        let store = PreviewPreferences()
        #expect(AppState.savedGameMode(in: store))
        store.set(false, forKey: "archive.quickResponse")
        let state = AppState(store: store, rehearsal: true)
        #expect(!state.gameMode)
        var config = SessionConfig()
        config.capture.gameMode = false
        config.captureEnabled = false
        config.inputTap = false
        let session = ClientSession(config: config)
        state.session = session
        state.gameMode = true
        #expect(state.session === session && session.gameMode)
        #expect(AppState(store: store, rehearsal: true).gameMode)
        state.gameMode = false
        store.set(true, forKey: "archive.quickResponse")
        #expect(!AppState(store: store, rehearsal: true).gameMode && !session.gameMode)
        #expect(ConsoleSample().model.gameMode)
    }

    @MainActor @Test func sampleUsesIsolatedSettingsAndNoKeys() {
        let left=ConsoleSample()
        let right=ConsoleSample()
        left.model.edgeGlow=false
        left.model.cursorTrail=false
        #expect(!left.model.edgeGlow && !left.model.cursorTrail)
        #expect(right.model.edgeGlow && right.model.cursorTrail)
        #expect(!left.model.keyIsSaved("OPENAI_API_KEY"))
        #expect(left.model.brainKeys(["OPENAI_API_KEY"]).isEmpty)
        #expect(left.model.savedKeyAccounts().isEmpty)
        left.stop()
        #expect(left.model.tasks.allSatisfy { $0.state != "active" })
        #expect(right.model.tasks.contains { $0.state == "active" })
        #expect(ArchiveProfile.title == "Ex C-use")
    }

    @MainActor @Test func allowNewControlRequiresConnectedSession() {
        let sample = ConsoleSample()
        let m = sample.model
        var c = SessionConfig()
        c.mode = .dryRun
        c.captureEnabled = false
        c.inputTap = false
        let s=ClientSession(config:c)
        m.session=s
        s.userStop()
        #expect(m.inputPaused && s.stopped)
        m.status = .unreachable("test")
        m.allowNewControl()
        #expect(s.stopped)
        m.status = .connected
        m.allowNewControl()
        #expect(!m.inputPaused && !s.stopped && !s.busy && m.label == .idle)
    }

    @Test func distinguishesToolRegistrationAndModelAvailability() {
        func row(_ id:String, _ state:String, _ planner:String="") -> HarnessEntry {
            .init(id:id,title:id,icon:"",planner:planner,variant:"",state:state,hasSkill:state=="loaded")
        }
        let ready=row("codex-key","loaded","Codex API Key")
        let needsReload=row("codex","configured")
        let partial=row("claude-code","partial")
        let unsupported=row("togedoc","unsupported")
        #expect(ready.running && ready.installed && ready.supportsModel && ready.hasSkill)
        #expect(!needsReload.running && needsReload.installed && needsReload.toolLabel=="待重载")
        #expect(partial.canRegister && !partial.installed && partial.toolLabel=="补全技能")
        #expect(!unsupported.canRegister && !unsupported.supportsModel && unsupported.toolLabel=="未开放接口")
        #expect(!row("codex","conflict").canRegister)
    }

    @MainActor @Test func onboardingWalkthroughRendersWithinHubBounds() throws {
        _ = NSApplication.shared
        let state = onboardingState()
        let window = AppWindows.make("onboarding", state: state, links: HarnessInventory(snapshot: []))
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        defer { window.close() }
        let view = try #require(window.contentView)
        view.layoutSubtreeIfNeeded()
        #expect(view.frame.size == ArchiveHub.size)
    }
}
