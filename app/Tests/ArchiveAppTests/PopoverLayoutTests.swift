import AppKit
import SwiftUI
import Testing
@testable import ArchiveApp
@testable import ArchiveClient
@testable import ArchiveCore

@MainActor
@Test func consoleGlassRespectsAccessibility() {
    #expect(!ConsoleGlass.usesOpaqueSurface(reduceTransparency: false, contrast: .standard))
    #expect(ConsoleGlass.usesOpaqueSurface(reduceTransparency: true, contrast: .standard))
    #expect(ConsoleGlass.usesOpaqueSurface(reduceTransparency: false, contrast: .increased))
    #expect(ConsoleGlass.usesOpaqueSurface(reduceTransparency: true, contrast: .increased))
}

@MainActor
@Test func consoleBadgeTracksActivityWithoutChangingPermissions() {
    let sample = ConsoleSample()
    let model = sample.model
    let box = PopoverView(state: model, sample: sample)
    let consent = model.driveConsent
    let mode = model.modeChoice
    for language in [ECUInterfaceLanguage.zhHans, .english] {
        ECUL10n.withLanguage(language) {
            model.status = .connected
            for activity in BuddyState.allCases {
                model.label = activity
                #expect(box.statusText.title == activity.consoleTitle)
                let text = box.statusText.badgeTitle as NSString
                let font = NSFont.systemFont(ofSize: 12, weight: .medium)
                let minWidth = text.size(withAttributes: [.font: font]).width * 0.85
                // Text allotment at minimum scale after logo, dot, chevron and toolbar.
                #expect(minWidth <= (ECUL10n.isEnglish ? 76 : 70))
                switch activity {
                case .idle, .done: #expect(box.statusText.tone == .ready)
                case .waiting, .paused: #expect(box.statusText.tone == .attention)
                case .error: #expect(box.statusText.tone == .problem)
                case .working, .listening, .thinking: #expect(box.statusText.tone == .active)
                }
            }
            model.label = .waiting
            #expect(box.statusText.badgeTitle == ECUL10n.choose("等待确认", "Waiting"))
            model.label = .paused
            model.listening = true
            #expect(box.statusText.title == ECUL10n.text("聆听中"))
            model.listening = false
            model.answer = "fixture"
            model.answerIsProblem = true
            #expect(box.statusText.tone == .problem)
            #expect(box.statusText.title == ECUL10n.text("需要处理"))
            #expect(box.statusText.badgeTitle == ECUL10n.choose("需要处理", "Attention"))
            model.answer = nil
            model.answerIsProblem = false
            model.status = .unreachable("fixture")
            #expect(box.statusText.tone == .problem)
            model.status = .off
            #expect(box.statusText.tone == .neutral)
        }
    }
    #expect(model.driveConsent == consent && model.modeChoice == mode)
}

@MainActor
@Test func consoleGlassToolbarHasIndependentControlsAndPreservesEditor() async throws {
    _ = NSApplication.shared
    let sample = ConsoleSample()
    let model = sample.model
    var history = 0
    var settings = 0
    model.draft = "仅用于编辑器测试"
    let panel = PopoverView(state: model, openSettings: { settings += 1 },
                            openHistory: { history += 1 }, sample: sample).makePanel()
    panel.alphaValue = 0
    panel.orderBack(nil)
    defer { panel.close() }
    let host = try #require(panel.contentView)
    func editor(in view: NSView) -> TaskTextView? {
        if let text = view as? TaskTextView { return text }
        for child in view.subviews {
            if let text = editor(in: child) { return text }
        }
        return nil
    }
    func settle() async throws {
        for _ in 0..<6 {
            host.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(18))
        }
    }
    func click(_ x: CGFloat, _ top: CGFloat) throws {
        for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
            let event = try #require(NSEvent.mouseEvent(with: type,
                location: CGPoint(x: x, y: panel.frame.height - top), modifierFlags: [],
                timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: panel.windowNumber,
                context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
            panel.sendEvent(event)
        }
    }
    try await settle()
    let original = try #require(editor(in: host))
    let selected = NSRange(location: 2, length: 2)
    original.setSelectedRange(selected)
    for light in [true, false] {
        panel.appearance = NSAppearance(named: light ? .aqua : .darkAqua)
        model.label = light ? .paused : .waiting
        try await settle()
        #expect(panel.frame.size == CGSize(width: 360, height: 116))
        #expect(editor(in: host) === original)
        #expect(original.string == model.draft && original.selectedRange() == selected)
        let count = history
        try click(264, 29)
        #expect(history == count + 1 && settings == count)
        try click(298, 29)
        #expect(history == count + 1 && settings == count + 1)
        try click(36, 80)
        #expect(model.listening)
        try click(36, 80)
        #expect(!model.listening && panel.isVisible)
    }
    #expect(model.draft == "仅用于编辑器测试")
}

/// Public #854, #1007: the real SwiftUI command box, laid out off screen with
/// the height limit of a 1920x1080 display (CommandBox.maxHeight). It has its
/// width before AppKit places it, grows to fit, then scrolls a long task
/// while the input stays in place, and shrinks back when it ends.
/// After the test in public PR #854.
@MainActor
@Test func commandBoxGrowsToFitThenScrollsWithinTheScreenAndShrinks() async throws {
    _ = NSApplication.shared
    let suite = "local.ex-c-use.popover-layout-tests"
    let store = try #require(UserDefaults(suiteName: suite))
    store.removePersistentDomain(forName: suite)
    defer { store.removePersistentDomain(forName: suite) }
    let state = AppState(store: store)
    state.keyIsSaved = { _ in true }
    state.chatgptSignIn = .missing
    state.status = .connected
    state.tasks = []
    let limit: CGFloat = 937  // CommandBox.maxHeight on a 1920x1080 display with the Dock
    let compact = PopoverView(state: state, maximumHeight: limit).makeController()
    let compactSize = compact.preferredContentSize
    #expect(compactSize.width == 360 && compactSize.height <= 120)
    let host = PopoverView(state: state, maximumHeight: limit, showDetails: true).makeController()
    // AppKit places the popover from this size, before the first window layout.
    #expect(host.preferredContentSize.width == 360)
    #expect(host.view.frame.width == 360)
    let window = NSWindow(contentViewController: host)
    defer { window.orderOut(nil) }

    func scrollView(in view: NSView) -> NSScrollView? {
        // The multiline composer has an independent text viewport.
        if let scroll = view as? NSScrollView, !(scroll.documentView is TaskTextView) { return scroll }
        for child in view.subviews {
            if let scroll = scrollView(in: child) { return scroll }
        }
        return nil
    }

    // SwiftUI reports the measured activity height on a later layout pass.
    func settle(overflow: Bool) async throws -> CGSize {
        for _ in 0..<200 {
            host.view.layoutSubtreeIfNeeded()
            let size = host.sizeThatFits(in: CGSize(width: 360, height: limit))
            if let scroll = scrollView(in: host.view), let doc = scroll.documentView,
               scroll.contentSize.height > 0, doc.frame.height >= scroll.contentSize.height,
               (doc.frame.height > scroll.contentSize.height) == overflow,
               (size.height == limit) == overflow {
                return size
            }
            try await Task.sleep(for: .milliseconds(10))
        }
        Issue.record("the command box did not settle with overflow = \(overflow)")
        return host.sizeThatFits(in: CGSize(width: 360, height: limit))
    }

    let idle = try await settle(overflow: false)
    #expect(idle.width == 360 && idle.height < limit)
    var task = TaskRecord(id: "1", title: "Test", state: "active", started: Date(), mode: "background")
    task.steps = (1...60).map { Step(id: String($0), line: "test", text: "Step \($0)", status: .done) }
    state.tasks = [task]
    let tall = try await settle(overflow: true)
    #expect(compact.sizeThatFits(in: CGSize(width: 360, height: limit)) == compactSize)
    #expect(tall.height == limit, "never taller than the screen allows")
    let scroll = try #require(scrollView(in: host.view))
    let document = try #require(scroll.documentView)
    document.scrollToVisible(CGRect(x: 0, y: document.frame.maxY - 1, width: 1, height: 1))
    #expect(scroll.documentVisibleRect.maxY >= document.frame.maxY - 1, "the last step is reachable")
    state.tasks = []
    #expect(try await settle(overflow: false) == idle)
}


@MainActor
@Test func detailsButtonExpandsAndCollapsesTheFloatingPanel() async throws {
    _ = NSApplication.shared
    let demo = ConsoleSample()
    let window = PopoverView(state: demo.model, maximumHeight: 700, sample: demo).makePanel()
    let host = try #require(window.contentViewController as? NSHostingController<PopoverView>)
    #expect(!window.isOpaque && window.backgroundColor.alphaComponent == 0)
    window.alphaValue = 0
    window.orderBack(nil)
    window.appearance = NSAppearance(named: .darkAqua)
    defer { window.close() }

    func clickDetails(x: CGFloat = 239, topOffset: CGFloat = 29) throws {
        let point = CGPoint(x: x, y: window.frame.height - topOffset)
        // Deliver only to this invisible fixture, never the global event stream.
        for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
            let event = try #require(NSEvent.mouseEvent(with: type, location: point,
                modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
            window.sendEvent(event)
        }
    }

    func settle(automatic: Bool = false) async throws {
        for _ in 0..<12 {
            host.view.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(15))
        }
        for kind in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] {
            #expect(window.standardWindowButton(kind)?.isHidden != false)
        }
        let bitmap = try #require(host.view.bitmapImageRepForCachingDisplay(in: host.view.bounds))
        host.view.cacheDisplay(in: host.view.bounds, to: bitmap)
        // WindowServer composites Liquid Glass after SwiftUI caches its layer.
        // Inspect the actual AppKit material, then sample the reading surface
        // away from the transparent rounded corners.
        func findView<T: NSView>(_ type: T.Type, in parent: NSView) -> T? {
            if let node = parent as? T { return node }
            for child in parent.subviews {
                if let node = findView(type, in: child) { return node }
            }
            return nil
        }
        let solid = NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency ||
            NSWorkspace.shared.accessibilityDisplayShouldIncreaseContrast
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            let material = findView(NSGlassEffectView.self, in: host.view)
            if solid {
                #expect(material == nil)
            } else {
                let glass = try #require(material)
                #expect(glass.style == .regular && glass.cornerRadius == ConsoleGlass.radius)
                #expect(glass.bounds.size == host.view.bounds.size)
                #expect(glass.alphaValue == 1 && !glass.isHidden)
            }
        }
        #endif
        let edge = Int(6 * CGFloat(bitmap.pixelsWide) / host.view.frame.width)
        let mid = bitmap.pixelsHigh / 2
        let side = try #require(bitmap.colorAt(x: edge, y: mid))
        let corner = try #require(bitmap.colorAt(x: 0, y: 0))
        #expect(corner.alphaComponent < 0.05)
        if solid { #expect(side.alphaComponent > 0.99) }
        if host.view.frame.height == 116 {
            let input = try #require(bitmap.colorAt(x: bitmap.pixelsWide * 2 / 3,
                                                    y: bitmap.pixelsHigh * 2 / 3)).alphaComponent
            #expect(input >= 0.48)
            if solid { #expect(input > 0.99) }
        }
        if host.view.frame.height > 120 {
            let pad = Int(27 * CGFloat(bitmap.pixelsHigh) / host.view.frame.height)
            for y in [pad, mid, bitmap.pixelsHigh - pad] {
                let bg = try #require(bitmap.colorAt(x: edge, y: y))
                #expect(bg.alphaComponent >= 0.93)
            }
            let inset = try #require(bitmap.colorAt(x: bitmap.pixelsWide * 2 / 3,
                y: Int(79 * CGFloat(bitmap.pixelsHigh) / host.view.frame.height)))
            #expect(inset.alphaComponent > 0.99)
        }
        if let folder = ProcessInfo.processInfo.environment["EX_C_USE_TEST_RENDER_DIR"] {
            let suffix = window.appearance?.name == .aqua ? "-light" : ""
            let name = (automatic ? "automatic" : host.view.frame.height > 120 ? "expanded" : "glass") + suffix
            let png = try #require(bitmap.representation(using: .png, properties: [:]))
            let base = URL(fileURLWithPath: folder)
            try png.write(to: base.appendingPathComponent(name + ".png"))
            // Include AppKit's window chrome in an independent snapshot.
            var root = host.view
            while let parent = root.superview { root = parent }
            let whole = try #require(root.bitmapImageRepForCachingDisplay(in: root.bounds))
            root.cacheDisplay(in: root.bounds, to: whole)
            let frame = try #require(whole.representation(using: .png, properties: [:]))
            try frame.write(to: base.appendingPathComponent(name + "-window.png"))
        }
    }
    try await settle()
    let height = host.view.frame.height
    #expect(height == 116)
    #expect(window.frame.size == CGSize(width: 360, height: 116))
    let top = window.frame.maxY
    try clickDetails()
    try await settle()
    #expect(host.view.frame.height > height + 100 && host.view.frame.height <= 700)
    #expect(window.frame.maxY == top)
    let manualHeight = host.view.frame.height
    let oldConsent = demo.model.driveConsent
    try clickDetails(x: 116, topOffset: 133)
    try await settle(automatic: true)
    #expect(host.view.frame.height > manualHeight && host.view.frame.height <= 700)
    #expect(window.frame.maxY == top && window.frame.width == 360)
    #expect(demo.model.driveConsent == oldConsent && demo.model.modeChoice != .automatic)
    window.appearance = NSAppearance(named: .aqua)
    try await settle(automatic: true)
    try clickDetails(x: 180, topOffset: 133)
    try await settle()
    #expect(host.view.frame.height == manualHeight)
    try clickDetails()
    try await settle()
    #expect(host.view.frame.height == height)

    // Route the same task event as a real session without connecting or saving history.
    let client = ClientSession(config: SessionConfig())
    demo.model.session = client
    demo.model.wire(client)
    client.events.task = { _ in }
    demo.model.hideCommandBox = { [weak window] in window?.close() }
    func task(_ id: String, _ state: String) {
        let data: JSONValue = ["task_id": .string(id), "state": .string(state), "title": "演练"]
        client.handle(Envelope(type: EventType.taskUpdated, ts: 0, data: data))
    }
    #expect(window.isVisible)
    task("1", "active")
    #expect(!window.isVisible)
    window.orderBack(nil)
    task("1", "active")
    #expect(window.isVisible)
    task("1", "done")
    task("2", "active")
    #expect(!window.isVisible)
    task("2", "done")
}

@MainActor
@Test func consoleClosesWithoutStoppingOrClearingTheDraft() async throws {
    _ = NSApplication.shared
    let demo = ConsoleSample()
    let model = demo.model
    model.draft = "还没提交的草稿"
    model.tasks[0].steps = (1...48).map { Step(id: String($0), line: "", text: "第 \($0) 步", status: .done) }
    let panel = PopoverView(state: model, maximumHeight: 390, sample: demo, showDetails: true).makePanel()
    defer { panel.close() }
    panel.alphaValue = 0
    let host = try #require(panel.contentView)
    var closes = 0
    model.hideCommandBox = { [weak panel] in
        closes += 1
        panel?.close()
    }
    func scrollView(in view: NSView) -> NSScrollView? {
        // The multiline composer has an independent text viewport.
        if let scroll = view as? NSScrollView, !(scroll.documentView is TaskTextView) { return scroll }
        for child in view.subviews {
            if let scroll = scrollView(in: child) { return scroll }
        }
        return nil
    }
    for kind in ["关闭按钮", "⌘W", "Esc"] {
        panel.orderBack(nil)
        for _ in 0..<10 {
            host.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(15))
        }
        #expect(panel.isVisible && host.frame.height == 390)
        let scroll = try #require(scrollView(in: host))
        let doc = try #require(scroll.documentView)
        #expect(doc.frame.height > 1000)
        doc.scrollToVisible(CGRect(x: 0, y: doc.frame.maxY - 1, width: 1, height: 1))
        #expect(scroll.documentVisibleRect.maxY >= doc.frame.maxY - 1)
        let before = closes
        if kind == "关闭按钮" {
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                let event = try #require(NSEvent.mouseEvent(with: type,
                    location: CGPoint(x: 333, y: panel.frame.height - 29), modifierFlags: [],
                    timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: panel.windowNumber,
                    context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
                panel.sendEvent(event)
            }
        } else {
            let esc = kind == "Esc"
            let chars = esc ? "\u{1b}" : "w"
            let event = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero,
                modifierFlags: esc ? [] : [.command], timestamp: ProcessInfo.processInfo.systemUptime,
                windowNumber: panel.windowNumber, context: nil, characters: chars,
                charactersIgnoringModifiers: chars, isARepeat: false, keyCode: esc ? 53 : 13))
            if !panel.performKeyEquivalent(with: event) { panel.sendEvent(event) }
        }
        try await Task.sleep(for: .milliseconds(30))
        #expect(closes == before + 1 && !panel.isVisible, "\(kind) 应只关闭控制台一次")
        #expect(model.draft == "还没提交的草稿")
        #expect(model.current?.id == "sample" && model.current?.steps.count == 48)
    }
}
