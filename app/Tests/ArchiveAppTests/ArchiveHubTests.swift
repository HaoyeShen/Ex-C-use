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
    @MainActor @Test func defaultKeysRequireAnExplicitActionAndPreserveOtherSettings() {
        let state = onboardingState()
        var original = state.companion
        original.memoryEnabled = false
        original.microphoneUID = "synthetic-mic"
        original.open = nil
        original.stop = Shortcut(keyCode: 40, modifiers: [.cmd, .option])
        original.talk = Shortcut(keyCode: 7, modifiers: [.cmd, .option])
        state.companion = original
        var registrations = 0
        state.shortcutsChanged = { registrations += 1 }
        let regular = AppState.DefaultShortcuts(symbolicHotKeys: nil, keyboardSources: 1)
        let conflict = AppState.DefaultShortcuts(symbolicHotKeys: nil, keyboardSources: 2)
        #expect(regular.talk == AppState.DefaultShortcuts.preferredTalk)
        #expect(conflict.talk == SystemShortcuts.fallbackTalk)
        #expect(state.companion == original && registrations == 0)
        state.restoreShortcuts(conflict)
        #expect(state.companion.open == conflict.open && state.companion.talk == conflict.talk)
        #expect(state.companion.stop == nil && !state.companion.memoryEnabled)
        #expect(state.companion.microphoneUID == "synthetic-mic" && registrations == 1)
        #expect(CompanionSettings.load(from: state.defaults) == state.companion)
        state.restoreShortcuts(conflict)
        #expect(registrations == 1)
    }

    @MainActor @Test func forwardBackAndDirectOpenHaveDistinctMotion() {
        let nav = ArchiveNavigation("settings")
        func motion(_ reduce: Bool = false) -> SettingsPageMotion {
            SettingsPageMotion(direction: nav.direction, reduced: reduce)
        }
        #expect(motion().offset == 0)
        nav.show(.history)
        #expect(motion().offset > 0 && motion().duration <= 0.22)
        nav.showTask("fixture")
        #expect(motion().offset > 0)
        #expect(motion(true).offset == 0 && motion(true).scale == 1)
        nav.back()
        #expect(nav.section == .history && motion().offset < 0)
        #expect(motion(true).offset == 0 && motion(true).duration <= 0.1)
        nav.back()
        #expect(nav.screen == .list && motion().offset < 0)
        nav.open("model")
        #expect(motion().offset == 0 && nav.section == .model)
    }

    @MainActor @Test func glassSurroundPreservesNativeSecureEditors() async throws {
        _ = NSApplication.shared
        let sample = ConsoleSample()
        let state = sample.model
        try #require(state.defaults is PreviewPreferences)
        state.provider = "OpenAI"
        state.model = "gpt-6-luna"
        let window = AppWindows.make("model", state: state, links: HarnessInventory(snapshot: []))
        window.alphaValue = 0
        window.ignoresMouseEvents = true
        window.isReleasedWhenClosed = false
        window.orderBack(nil)
        defer { window.close() }
        let host = try #require(window.contentView)
        func fields(_ view: NSView) -> [NSTextField] {
            ((view as? NSTextField).map { [$0] } ?? []) + view.subviews.flatMap(fields)
        }
        for appearance in [NSAppearance.Name.aqua, .darkAqua] {
            window.appearance = NSAppearance(named: appearance)
            host.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(100))
            let editors = fields(host).filter(\.isEditable)
            #expect(editors.contains { $0 is NSSecureTextField })
            #expect(editors.filter { !($0 is NSSecureTextField) }.allSatisfy { $0.stringValue == state.model })
            #expect(editors.contains { $0.stringValue == state.model })
        }
    }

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

    @MainActor @Test(arguments: [false, true])
    func dashboardOpensEachCardAndReturnsInOneWindow(darkHome: Bool) async throws {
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
        window.appearance = NSAppearance(named: darkHome ? .darkAqua : .aqua)
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.close() }
        let view = try #require(window.contentView as? NSHostingView<ArchiveHub>)
        let nav = view.rootView.navigation
        let size = ArchiveHub.size
        #expect(size == CGSize(width: 640, height: 398))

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

        // Sample only the outer gutter. Title text, scroll positions, switching
        // sections and hover states must not change the fixed wallpaper.
        func backdropSamples() throws -> [CGFloat] {
            let rep = try #require(view.bitmapImageRepForCachingDisplay(in: view.bounds))
            view.cacheDisplay(in: view.bounds, to: rep)
            let gutter = [(3, 58), (637, 86), (3, 174), (637, 263), (3, 310), (637, 365)]
            return try gutter.flatMap { x, y -> [CGFloat] in
                let c = try #require(rep.colorAt(x: x * rep.pixelsWide / Int(size.width), y: y * rep.pixelsHigh / Int(size.height))?
                    .usingColorSpace(.sRGB))
                #expect(c.alphaComponent > 0.99)
                return [c.redComponent, c.greenComponent, c.blueComponent]
            }
        }

        // Switch the same native window in place. The title and six card
        // faces should track the appearance without rebuilding navigation.
        for dark in [!darkHome, darkHome] {
            window.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
            try await settle(dark ? "list-dark" : "list")
            #expect(nav.screen == .list)
            let bitmap = try #require(view.bitmapImageRepForCachingDisplay(in: view.bounds))
            view.cacheDisplay(in: view.bounds, to: bitmap)
            func luminance(_ x: Int, _ y: Int) throws -> CGFloat {
                let px = x * bitmap.pixelsWide / Int(size.width)
                let py = y * bitmap.pixelsHigh / Int(size.height)
                let c = try #require(bitmap.colorAt(x: px, y: py)?.usingColorSpace(.sRGB))
                return 0.2126 * c.redComponent + 0.7152 * c.greenComponent + 0.0722 * c.blueComponent
            }
            func isInk(_ x: Int, _ y: Int) throws -> Bool {
                let value = try luminance(x, y)
                return dark ? value > 0.67 : value < 0.53
            }
            let logo = try (244...395).filter { x in
                try (12...40).contains { y in try isInk(x, y) }
            }
            let left = try #require(logo.first)
            let right = try #require(logo.last)
            #expect(right - left >= 91)
            #expect(abs(CGFloat(left + right) / 2 - size.width / 2) <= 3)
            // All six cards have visible headings, aligned to their own leading edge.
            for (x, y) in [(30, 80), (288, 75), (288, 189), (479, 189), (30, 320), (388, 320)] {
                let label = try (x-4...x+73).filter { px in
                    try (-9...9).contains { dy in try isInk(px, y + dy) }
                }
                let start = try #require(label.first)
                let end = try #require(label.last)
                #expect(abs(start - x) <= 3)
                #expect((62...70).contains(end - start + 1))
            }
            for (inside, outside, center) in [(21, 8, 125), (278, 267, 101), (278, 267, 224),
                                             (469, 458, 224), (21, 8, 335), (378, 367, 335)] {
                let face = try luminance(inside, center)
                let gap = try luminance(outside, center)
                #expect(face > gap)
            }
        }

        let homeColors = try backdropSamples()
        #expect((homeColors.max() ?? 0) - (homeColors.min() ?? 0) > 0.20)
        func checkBackdrop() throws {
            let samples = try backdropSamples()
            let difference = zip(samples, homeColors).map { abs($0 - $1) }.max() ?? 1
            #expect(difference < 0.025)
        }

        // The outer gutters and internal seams must never route clicks, even
        // though specular highlights and hover shadows can reach into them.
        for (x, y) in [(8,122), (634,184), (267,124), (267,235), (458,205),
                       (336,161), (537,161), (160,275), (431,275), (367,340)] {
            try click(CGFloat(x), CGFloat(y))
            try #require(nav.screen == .list)
        }
        let routes: [(ArchivePage, CGFloat, CGFloat)] = [
            (.connections, 610, 133), (.controls, 566, 335), (.model, 535, 220),
            (.access, 301, 247), (.history, 274, 313), (.access, 89, 139)
        ]
        for (index, route) in routes.enumerated() {
            let (item, x, y) = route
            try click(x, y)
            try await settle(String(index))
            try #require(nav.section == item)
            try checkBackdrop()
            if item == .access || item == .controls {
                let scroll = try #require(descendants(view).compactMap { $0 as? NSScrollView }.first)
                let document = try #require(scroll.documentView)
                #expect(document.frame.width <= scroll.contentSize.width + 1)
                if item == .access {
                    #expect(document.frame.height <= scroll.contentSize.height + 1)
                } else {
                    let initial = state.showBuddy
                    try click(417, 140) // anywhere inside the pointer card
                    try await settle()
                    #expect(state.showBuddy != initial)
                    try click(335, 193) // same tile, including its indicator
                    try await settle()
                    #expect(state.showBuddy == initial)
                    let safety = state.confirmRisky
                    try click(563, 282) // the card itself cannot disable safety
                    try await settle()
                    #expect(state.confirmRisky == safety)
                    #expect(!descendants(view).contains { $0 is NSStepper })
                    #expect(document.frame.height <= scroll.contentSize.height + 1)
                    try click(378, 52)
                    try await settle("advanced")
                    #expect(descendants(view).contains { $0 is NSStepper })
                    let shortcutView = try #require(descendants(view).compactMap { $0 as? NSScrollView }.first)
                    let shortcutDoc = try #require(shortcutView.documentView)
                    shortcutDoc.scrollToVisible(CGRect(x: 0, y: shortcutDoc.frame.maxY - 1, width: 1, height: 1))
                    try await settle("shortcuts")
                    #expect(shortcutView.documentVisibleRect.maxY >= shortcutDoc.frame.maxY - 1)
                    try click(255, 52)
                    try await settle()
                    #expect(!descendants(view).contains { $0 is NSStepper })
                    try checkBackdrop()
                }
            }
            if item == .history {
                try click(143, 110)
                try await settle("task")
                try checkBackdrop()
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
        // Reverse navigation before a single transition can finish. A removed
        // history page must not retain a search field or absorb the next click.
        nav.show(.history)
        try await Task.sleep(for: .milliseconds(32))
        nav.showTask("sample")
        try await Task.sleep(for: .milliseconds(32))
        nav.back()
        try await Task.sleep(for: .milliseconds(32))
        nav.back()
        try await settle()
        #expect(nav.screen == .list)
        #expect(!descendants(view).contains { ($0 as? NSTextField)?.isEditable == true })
        try click(350, 130)
        try await settle()
        #expect(nav.section == .connections)
        AppWindows.navigate(to: "history", in: window)
        try await settle()
        #expect(nav.section == .history)
        let key = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [.command],
            timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber, context: nil,
            characters: "[", charactersIgnoringModifiers: "[", isARepeat: false, keyCode: 33))
        #expect(window.performKeyEquivalent(with:key))
        try await settle()
        #expect(nav.screen == .list && window.isVisible)
        try checkBackdrop()
    }

    @MainActor @Test func dashboardKeepsBothModelKeyFieldsAndTheSaveButtonsInView() async throws {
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
        #expect(ArchiveProfile.title == "Wingpin")
    }

    @MainActor @Test func dashboardStopDoesNotNavigateOrRearmOnDoubleClick() async throws {
        _ = NSApplication.shared
        let sample = ConsoleSample()
        sample.stop()
        let m = sample.model
        m.captureMode = .app
        m.privateApp = "Fixture"
        var config = SessionConfig()
        config.mode = .dryRun
        config.captureEnabled = false
        config.inputTap = false
        let session = ClientSession(config: config)
        m.session = session
        defer { m.session = nil; session.close() }
        let window = AppWindows.make("settings", state: m, links: HarnessInventory(snapshot: []))
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.close() }
        let view = try #require(window.contentView as? NSHostingView<ArchiveHub>)
        func tap(_ count: Int) throws {
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                let event = try #require(NSEvent.mouseEvent(with: type, location: CGPoint(x: 126, y: 162),
                    modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber,
                    context: nil, eventNumber: 1, clickCount: count, pressure: 1))
                window.sendEvent(event)
            }
        }
        view.layoutSubtreeIfNeeded()
        try await Task.sleep(for: .milliseconds(175))
        #expect(DashboardAction.current(m) == .pause)
        try tap(1)
        try await Task.sleep(for: .milliseconds(45))
        #expect(m.inputPaused && DashboardAction.current(m) == .resume)
        try tap(2)
        try await Task.sleep(for: .seconds(NSEvent.doubleClickInterval + 0.12))
        #expect(m.inputPaused && view.rootView.isDashboard)
        try tap(1)
        try await Task.sleep(for: .milliseconds(80))
        #expect(!m.inputPaused && view.rootView.isDashboard)
        #expect(!session.busy && !session.inputUnfinished)
        m.label = .paused
        #expect(DashboardAction.current(m) == .settings)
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
        #expect(view.frame.size == ArchiveHub.setupSize)
    }
}
