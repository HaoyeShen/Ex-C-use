import AppKit
import ArchiveCore
@testable import ArchiveClient
import ScreenCaptureKit
import SwiftUI
import Testing
@testable import ArchiveApp

/// Optional WindowServer test. Only this synthetic background and this test
/// process's own panel are eligible. No desktop rectangle or overlay capture.
@MainActor
private final class GlassPreviewWindow: NSWindow {
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }

    // The window server must never put a test popup over another app, take
    // keyboard focus or intercept real clicks. Only this window gets events.
    override func addChildWindow(_ child: NSWindow, ordered place: NSWindow.OrderingMode) {
        if child is WingpinFlyout {
            child.ignoresMouseEvents = true
            child.alphaValue = 0
            child.level = level
        }
        super.addChildWindow(child, ordered: place)
    }
}

private struct GlassWallpaper: View {
    let light: Bool
    var body: some View {
        GeometryReader { space in
            let w = space.size.width
            let h = space.size.height
            let darkColors = [Color(red: 0.035, green: 0.08, blue: 0.18),
                              Color(red: 0.085, green: 0.21, blue: 0.42),
                              Color(red: 0.08, green: 0.10, blue: 0.22)]
            let lightColors = [Color(red: 0.71, green: 0.88, blue: 1),
                               Color(red: 0.87, green: 0.86, blue: 1),
                               Color(red: 0.77, green: 0.94, blue: 0.97)]
            ZStack {
                LinearGradient(colors: light ? lightColors : darkColors, startPoint: .topLeading, endPoint: .bottomTrailing)
                ForEach(0..<5) { i in
                    let step = CGFloat(i) * 24
                    Path { p in
                        p.move(to: CGPoint(x: -10, y: h * 0.77 + step))
                        p.addCurve(to: CGPoint(x: w * 0.86 + step, y: -34),
                                   control1: CGPoint(x: 0.37 * w, y: h * 0.98 + step),
                                   control2: CGPoint(x: w * 0.42 + step, y: h * 0.29))
                    }
                    .stroke(LinearGradient(colors: [.cyan, .blue, .indigo], startPoint: .leading,
                                            endPoint: .trailing), lineWidth: 36)
                    .opacity(light ? 0.26 : 0.40)
                }
            }
        }
        .clipped()
    }
}

/// A synthetic desktop frame for the preview card. Generated in memory, not
/// copied from a person's screen. It passes through the production JPEG path.
@MainActor
private func previewFrame(light: Bool) throws -> Data {
    let space = CGColorSpaceCreateDeviceRGB()
    let ctx = try #require(CGContext(data: nil, width: 960, height: 540, bitsPerComponent: 8,
                                     bytesPerRow: 0, space: space,
                                     bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue))
    func color(_ hex: Int) -> CGColor {
        CGColor(srgbRed: CGFloat((hex >> 16) & 255) / 255,
                green: CGFloat((hex >> 8) & 255) / 255, blue: CGFloat(hex & 255) / 255, alpha: 1)
    }
    func panel(_ rect: CGRect, _ tint: Int, _ radius: CGFloat = 0) {
        ctx.setFillColor(color(tint))
        ctx.addPath(CGPath(roundedRect: rect, cornerWidth: radius, cornerHeight: radius, transform: nil))
        ctx.fillPath()
    }
    func sky(_ rect: CGRect, _ palette: [Int]) throws {
        ctx.saveGState()
        defer { ctx.restoreGState() }
        ctx.clip(to: rect)
        let gradient = try #require(CGGradient(colorsSpace: space, colors: palette.map(color) as CFArray, locations: nil))
        ctx.drawLinearGradient(gradient, start: CGPoint(x: 0, y: rect.minY),
                               end: CGPoint(x: 0, y: rect.maxY), options: [])
    }
    try sky(CGRect(x: 0, y: 0, width: 960, height: 540), [0x223582, 0x3879C5, 0x071940])
    let card = CGRect(x: 121, y: 90, width: 718, height: 376)
    ctx.saveGState()
    ctx.setShadow(offset: CGSize(width: 0, height: -12), blur: 44, color: color(0x152553))
    panel(card, light ? 0xF9FCFF : 0x253148, 22)
    ctx.restoreGState()
    for (i, tint) in [0xFF6B64, 0xFFBE36, 0x56C584].enumerated() {
        panel(CGRect(x: 144 + i * 25, y: 435, width: 15, height: 15), tint, 7.5)
    }
    for i in 0..<6 {
        let y = 385 - i * 43
        panel(CGRect(x: 143, y: y, width: 22, height: 17), 0x349CE4, 4)
        panel(CGRect(x: 175, y: y + 4, width: i == 3 ? 53 : 77, height: 10), light ? 0xC5D5E3 : 0x6681A2, 5)
    }
    let frame = CGRect(x: 278, y: 108, width: 543, height: 306)
    ctx.addPath(CGPath(roundedRect: frame, cornerWidth: 12, cornerHeight: 12, transform: nil))
    ctx.clip()
    try sky(frame, [0x7158AB, 0xFF816A, 0xF9BC86, 0x6874E9])
    ctx.setFillColor(color(0xFFECC0))
    ctx.fillEllipse(in: CGRect(x: 610, y: 254, width: 83, height: 83))
    for (i, tint) in [0x7263B1, 0x375BA8, 0x0B285C].enumerated() {
        let y = CGFloat(267 - 57 * i)
        ctx.move(to: CGPoint(x: 277, y: y))
        ctx.addCurve(to: CGPoint(x: 824, y: y + 45), control1: CGPoint(x: 489, y: y + 130 - CGFloat(i * 63)),
                     control2: CGPoint(x: 639, y: y - 167 + CGFloat(i * 70)))
        ctx.addLine(to: CGPoint(x: 825, y: 84))
        ctx.addLine(to: CGPoint(x: 277, y: 84))
        ctx.setFillColor(color(tint))
        ctx.fillPath()
    }
    let image = try #require(ctx.makeImage())
    return try #require(NSBitmapImageRep(cgImage: image).representation(using: .jpeg, properties: [.compressionFactor: 0.91]))
}

@MainActor
@Test(.enabled(if: ProcessInfo.processInfo.environment["ECU_GLASS_FIXTURES"] != nil))
func renderOwnGlassFixtures() async throws {
    let folder = try #require(ProcessInfo.processInfo.environment["ECU_GLASS_FIXTURES"])
    _ = NSApplication.shared
    NSApp.setActivationPolicy(.accessory)
    // Opt-in renderer runs in its own test process. No UserDefaults are changed.
    let originalLanguage = ECUL10n.language
    let english = ProcessInfo.processInfo.environment["ECU_GLASS_LANGUAGE"] == "en"
    if english { ECUL10n.set(.english) }
    defer { if english { ECUL10n.set(originalLanguage) } }
    let screen = try #require(NSScreen.main)
    let scale = screen.backingScaleFactor
    for light in [false, true] {
        let onlyHistory = ProcessInfo.processInfo.environment["ECU_ONLY_HISTORY"] == "1"
        let scenes = onlyHistory ? ["history"] : ["compact", "paused", "waiting", "expanded", "settings", "controls", "access", "model", "connections"]
        for scene in scenes {
            let menus = ProcessInfo.processInfo.environment["ECU_GLASS_MENUS"] == "1"
            if ProcessInfo.processInfo.environment["ECU_ONLY_DASHBOARD"] == "1", scene != "settings" { continue }
            let wantsThumbnail = ProcessInfo.processInfo.environment["ECU_GLASS_THUMBNAIL"] == "1" && scene == "settings"
            let sample = ConsoleSample()
            let details = scene == "expanded"
            if !details { sample.stop() }
            if scene == "paused" { sample.model.label = .paused }
            if scene == "waiting" { sample.model.label = .waiting }
            let console = PopoverView(state: sample.model, sample: sample, showDetails: details)
            let settings = ["settings", "controls", "access", "model", "connections", "history"].contains(scene)
            let clients = [("codex", "Codex", "loaded"), ("vscode", "VS Code", "configured"),
                           ("claude", "Claude Desktop", "available"), ("gemini", "Gemini CLI", "available")].map {
                HarnessEntry(id: $0.0, title: $0.1, icon: "", planner: "", variant: "", state: $0.2, hasSkill: $0.2 == "loaded")
            }
            if settings {
                sample.model.captureMode = wantsThumbnail ? .screen : .app
                sample.model.privateApp = "Finder"
                sample.model.provider = "OpenAI"
                sample.model.model = "gpt-6-luna"
                sample.model.liveProvider = "openai-realtime:gpt-realtime-2.1"
                sample.model.readPermissions = { .init(screenRecording: true, accessibility: true, microphone: .notAsked) }
                let today = Calendar.current.startOfDay(for: Date())
                sample.model.tasks = [6, 4, 5, 2, 3, 4, 2].enumerated().flatMap { day, count in
                    (0..<count).map { item in
                        TaskRecord(id: "synthetic-\(day)-\(item)", title: "Fixture", state: "done",
                                   started: Calendar.current.date(byAdding: .day, value: -day, to: today)!, mode: "background")
                    }
                }
            }
            if onlyHistory {
                try #require(sample.model.historyStore.file == nil)
                let titles = english ? ["Organize lecture notes", "Review next week’s schedule",
                                        "Sort project files", "Export the weekly report"]
                                     : ["整理今天的课堂笔记", "查看下周的课程安排", "整理项目文件", "导出本周报告"]
                let states = ["done", "active", "failed", "queued"]
                sample.model.tasks = titles.enumerated().map { i, title in
                    let start = Date(timeIntervalSince1970: 1_790_190_060 - Double(i * 420))
                    return TaskRecord(id: "example-\(i)", title: title, state: states[i], started: start,
                                      ended: i.isMultiple(of: 2) ? start.addingTimeInterval(18) : nil, mode: "background",
                                      steps: i == 3 ? [] : [Step(id: "example", line: "",
                                          text: english ? "Review document" : "检查文档", status: .done)])
                }
            }
            let size = settings ? ArchiveHub.size : console.makeController().preferredContentSize
            let target = CGRect(x: screen.frame.minX - size.width - 62, y: screen.frame.minY,
                                width: size.width + 64, height: ceil(size.height) + 64)
            try #require(NSScreen.screens.allSatisfy { $0.frame.intersection(target).width <= 2.01 })
            let win = GlassPreviewWindow(contentRect: target, styleMask: .borderless, backing: .buffered, defer: false, screen: screen)
            defer { win.orderOut(nil); win.close() }
            win.isReleasedWhenClosed = false
            win.hasShadow = false
            win.isOpaque = true
            win.ignoresMouseEvents = true
            win.isRestorable = false
            win.level = NSWindow.Level(rawValue: NSWindow.Level.normal.rawValue - 1)
            win.animationBehavior = .none
            win.appearance = NSAppearance(named: light ? .aqua : .darkAqua)
            win.colorSpace = .sRGB
            let view = ZStack {
                GlassWallpaper(light: light)
                Group {
                    if settings {
                        // Exercise the actual connection indicator without scanning installed clients.
                        ArchiveHub(state: sample.model, kind: scene, links: HarnessInventory(snapshot: clients))
                            .environment(\.controlActiveState, .key)
                            .clipShape(RoundedRectangle(cornerRadius: 18, style: .continuous))
                    } else {
                        console
                    }
                }
                .shadow(color: .black.opacity(light ? 0.13 : 0.30), radius: 12, y: 7)
            }.frame(width: target.width, height: target.height)
            let host = NSHostingView(rootView: view)
            host.sizingOptions = []
            let canvas = NSView(frame: CGRect(origin: .zero, size: target.size))
            canvas.wantsLayer = true
            host.frame = canvas.bounds
            host.autoresizingMask = [.width, .height]
            canvas.addSubview(host)
            win.contentView = canvas
            win.setFrame(target, display: false)
            win.orderBack(nil)
            win.display()
            func backgrounds(_ view: NSView) -> [LiquidBackdrop.Lights] {
                if let view = view as? LiquidBackdrop.Lights { return [view] }
                return view.subviews.flatMap(backgrounds)
            }
            let jpeg = wantsThumbnail ? try previewFrame(light: light) : nil
            let observer = UUID()
            let preview = sample.model.sharedFramePreview
            if let jpeg {
                // Since the fixture is off screen, explicitly model a viewer.
                preview.setVisible(true, id: observer)
                preview.receive(jpeg, age: 0) { true }
            }
            defer { preview.setVisible(false, id: observer) }
            try await Task.sleep(for: .milliseconds(460))
            if wantsThumbnail {
                try #require(preview.image != nil && sample.model.previewAllowed)
                let glow = try #require(backgrounds(host).first)
                try #require(glow.plane.sublayers?.count == 4)
                // This opt-in screenshot fixture intentionally lives off the
                // display. Ask only its backdrop to play for motion captures.
                if !glow.isShowing { glow.setPlaying(true) }
                try await Task.sleep(for: .milliseconds(100))
                try #require(glow.plane.speed == 1)
            }
            // On a space or display transition WindowServer can report
            // intermediate presentation bounds for several refreshes. Never
            // accept a different window, or an image at a transitional size.
            var ownWindow: SCWindow?
            for _ in 0..<15 {
                let shareable = try await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: false)
                ownWindow = shareable.windows.first {
                    $0.owningApplication?.processID == getpid() && $0.windowID == CGWindowID(win.windowNumber)
                }
                if ownWindow?.frame.size == target.size { break }
                try await Task.sleep(for: .milliseconds(50))
            }
            let window = try #require(ownWindow)
            try #require(win.isVisible && !win.isKeyWindow)
            try #require(window.frame.size == target.size, "\(scene)")
            let filter = SCContentFilter(desktopIndependentWindow: window)
            let config = SCStreamConfiguration()
            config.width = Int(target.width * scale)
            config.height = Int(target.height * scale)
            config.showsCursor = false
            config.ignoreShadowsSingleWindow = true
            let name = (light ? "light-" : "dark-") + scene
            func snapshot(_ file: String) async throws {
                let image = try await SCScreenshotManager.captureImage(contentFilter: filter, configuration: config)
                try #require(image.width == config.width && image.height == config.height)
                let png = try #require(NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:]))
                try png.write(to: URL(fileURLWithPath: folder).appendingPathComponent(file + ".png"))
            }
            try await snapshot(name)
            if onlyHistory {
                try await exerciseHistory(win, canvas: canvas, state: sample.model, name: name, snapshot: snapshot)
            }

            // Open the actual button with events delivered only to this
            // isolated window. Render its real hosting view in the synthetic
            // frame so no global display pixels enter the resulting file.
            func renderMenu(_ tag: String, trailing: Bool = false) async throws {
                func anchors(_ root: NSView) -> [WingpinAnchor.Anchor] {
                    if let anchor = root as? WingpinAnchor.Anchor, anchor.bounds.height <= 42,
                       (tag != "effects" || abs(anchor.bounds.width - 154) < 1),
                       !anchor.visibleRect.isEmpty { return [anchor] }
                    return root.subviews.flatMap(anchors)
                }
                let eligible = anchors(host).sorted {
                    $0.convert($0.bounds, to: nil).minX < $1.convert($1.bounds, to: nil).minX
                }
                let anchor = try #require(trailing ? eligible.last : eligible.first)
                let rect = anchor.convert(anchor.bounds, to: nil)
                let point = CGPoint(x: rect.midX, y: rect.midY)
                for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                    let event = try #require(NSEvent.mouseEvent(with: type, location: point, modifierFlags: [],
                        timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: win.windowNumber,
                        context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
                    win.sendEvent(event)
                }
                try await Task.sleep(for: .milliseconds(230))
                let panel = try #require(anchor.panel)
                defer { panel.dismiss() }
                try #require(panel === WingpinFlyout.active && panel.parent === win && panel.isVisible)
                try #require(panel.ignoresMouseEvents && !panel.isKeyWindow && panel.alphaValue == 0)
                let view = try #require(panel.contentView)
                panel.contentView = nil
                let bounds = CGRect(origin: .zero, size: target.size)
                let frame = WingpinFlyout.placement(for: panel.frame.size, anchor: rect,
                                                    visible: bounds, scrollable: true)
                view.isHidden = false
                view.alphaValue = 1
                view.frame = canvas.convert(frame, from: nil)
                view.autoresizingMask = []
                canvas.addSubview(view, positioned: .above, relativeTo: host)
                view.wantsLayer = true
                view.layer?.shadowRadius = 9
                view.layer?.shadowOpacity = light ? 0.18 : 0.33
                view.layer?.shadowOffset = CGSize(width: 0, height: -3)
                view.layer?.shadowPath = CGPath(roundedRect: view.bounds, cornerWidth: 20, cornerHeight: 20, transform: nil)
                defer { view.removeFromSuperview() }
                win.display()
                try await Task.sleep(for: .milliseconds(260))
                try #require(view.window === win && view.visibleRect.width > 120 && view.visibleRect.height > 40)
                try await snapshot(name + "-menu-" + tag)
                let original = sample.model.captureQuality
                let language = sample.model.interfaceLanguage
                func key(_ code: UInt16) throws {
                    let event = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [],
                        timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: panel.windowNumber,
                        context: nil, characters: "", charactersIgnoringModifiers: "", isARepeat: false, keyCode: code))
                    panel.sendEvent(event)
                }
                try key(125)
                #expect(sample.model.captureQuality == original)
                #expect(sample.model.interfaceLanguage == language)
                if tag == "source" {
                    try key(119)
                    try await Task.sleep(for: .milliseconds(240))
                    try await snapshot(name + "-menu-end")
                }
                try key(tag == "quality" ? 36 : 53)
                try await Task.sleep(for: .milliseconds(120))
                #expect(WingpinFlyout.active == nil && !panel.isVisible)
                #expect(sample.model.interfaceLanguage == language)
                if tag == "quality" {
                    #expect(sample.model.captureQuality != original)
                    sample.model.captureQuality = original
                }
            }
            if menus {
                switch scene {
                case "settings": try await renderMenu("language")
                case "controls": try await renderMenu("quality")
                case "model":
                    try await renderMenu("source")
                    try await renderMenu("live", trailing: true)
                case "connections": try await renderMenu("connection")
                default: break
                }
            }
            if scene == "controls" {
                func descendants(_ view: NSView) -> [NSView] {
                    [view] + view.subviews.flatMap(descendants)
                }
                // Exercise the advanced deck on the isolated test window only.
                let position = NSPoint(x: 32 + 378, y: target.height - 32 - 52)
                for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                    let event = try #require(NSEvent.mouseEvent(with: type, location: position, modifierFlags: [],
                        timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: win.windowNumber,
                        context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
                    win.sendEvent(event)
                }
                try await Task.sleep(for: .milliseconds(380))
                try #require(descendants(host).contains { $0 is NSStepper })
                try await snapshot(name + "-advanced")
                if menus { try await renderMenu("effects", trailing: true) }
                let scroll = try #require(descendants(host).compactMap { $0 as? NSScrollView }.first)
                let document = try #require(scroll.documentView)
                document.scrollToVisible(CGRect(x: 0, y: document.frame.maxY - 1, width: 1, height: 1))
                try await Task.sleep(for: .milliseconds(290))
                try #require(scroll.documentVisibleRect.maxY >= document.frame.maxY - 1)
                try await snapshot(name + "-shortcuts")
            }
            if wantsThumbnail {
                let glow = try #require(backgrounds(host).first)
                let initial = try #require(glow.plane.sublayers?.first?.presentation()?.position)
                if let jpeg { preview.receive(jpeg, age: 0) { true } }
                try await Task.sleep(for: .milliseconds(650))
                try await snapshot(name + "-motion")
                let later = try #require(glow.plane.sublayers?.first?.presentation()?.position)
                try #require(initial != later)
            }
            if scene == "settings", ProcessInfo.processInfo.environment["ECU_GLASS_ANIMATION"] == "1" {
                let clock = ContinuousClock()
                let start = clock.now
                for n in 1...144 {
                    if n.isMultiple(of: 12), let jpeg { preview.receive(jpeg, age: 0) { true } }
                    try await clock.sleep(until: start + .milliseconds(n * 42))
                    try await snapshot(name + String(format: "-%03d", n))
                }
            }
        }
    }
}

/// The confirmation must receive normal hit-tested events in its owner.
/// Only local events for this test process’s own invisible window are used.
@MainActor
private struct HistoryClickProbe {
    let window: NSWindow
    let canvas: NSView

    func buttons(_ root: NSView) -> [HistoryDialogButton.Control] {
        if let button = root as? HistoryDialogButton.Control { return [button] }
        return root.subviews.flatMap(buttons)
    }

    func waitForButtons(_ n: Int) async throws {
        for _ in 0..<48 {
            canvas.layoutSubtreeIfNeeded()
            if buttons(canvas).count == n { break }
            try await Task.sleep(for: .milliseconds(14))
        }
        try #require(buttons(canvas).count == n)
        try #require(window.childWindows?.isEmpty != false)
    }

    func event(_ type: NSEvent.EventType, at point: NSPoint) throws -> NSEvent {
        try #require(window.ignoresMouseEvents && !window.isKeyWindow)
        return try #require(NSEvent.mouseEvent(with: type, location: point, modifierFlags: [],
            timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber,
            context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
    }

    func click(_ x: CGFloat, _ top: CGFloat) async throws {
        let point = NSPoint(x: x, y: window.frame.height - top)
        window.sendEvent(try event(.leftMouseDown, at: point))
        window.sendEvent(try event(.leftMouseUp, at: point))
        try await Task.sleep(for: .milliseconds(280))
    }

    func press(delete: Bool, position: CGFloat = 0.5, releaseOutside: Bool = false) async throws {
        try await waitForButtons(2)
        let control = try #require(buttons(canvas).first { $0.deleteAction == delete })
        try #require(control.window === window && control.isEnabled)
        let rect = control.convert(control.bounds, to: nil)
        try #require(rect.width >= 150 && rect.height >= 38)
        let point = NSPoint(x: rect.minX + rect.width * position, y: rect.midY)
        let parent = try #require(canvas.superview)
        let hit = canvas.hitTest(parent.convert(point, from: nil))
        try #require(hit === control, "A layer intercepts the history prompt button")
        // Deliver down, drag, and release through the owning window, never
        // directly to a button, SwiftUI action, or the system event stream.
        let release = releaseOutside ? NSPoint(x: point.x, y: rect.minY - 18) : point
        let down = try event(.leftMouseDown, at: point)
        try #require(control.acceptsFirstMouse(for: down) && !control.mouseDownCanMoveWindow)
        window.sendEvent(down)
        try #require(control.isHighlighted)
        if releaseOutside {
            window.sendEvent(try event(.leftMouseDragged, at: release))
            try #require(!control.isHighlighted)
        }
        window.sendEvent(try event(.leftMouseUp, at: release))
        try await Task.sleep(for: .milliseconds(310))
    }

    func key(_ code: UInt16) async throws {
        let key = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [],
            timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber, context: nil,
            characters: code == 53 ? "\u{1b}" : "\r", charactersIgnoringModifiers: code == 53 ? "\u{1b}" : "\r",
            isARepeat: false, keyCode: code))
        if !window.performKeyEquivalent(with: key) { window.sendEvent(key) }
        try await Task.sleep(for: .milliseconds(120))
    }
}

@MainActor
@Test func historyDeletionIsClickableInTheActualSettingsWindow() async throws {
    _ = NSApplication.shared
    let directory = FileManager.default.temporaryDirectory
        .appendingPathComponent("wingpin-history-\(UUID().uuidString)", isDirectory: true)
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: false,
                                            attributes: [.posixPermissions: 0o700])
    defer { try? FileManager.default.removeItem(at: directory) }
    let file = directory.appendingPathComponent("history.json")
    let store = HistoryStore(file: file)
    let state = AppState(store: PreviewPreferences(), memory: MemoryStore(directory: directory),
                         rehearsal: true, historyStore: store)
    let staged = TaskRecord(id: "to-delete", title: "Sample", state: "done",
                            started: Date(timeIntervalSince1970: 123), mode: "background")
    var pending = staged
    pending.id = "to-keep"
    pending.state = "queued"
    state.tasks = [staged, pending]
    try #require(store.replace(with: state.tasks))
    let saved = try Data(contentsOf: file)
    let window = AppWindows.make("history", state: state, links: HarnessInventory(snapshot: []))
    window.isReleasedWhenClosed = false
    window.alphaValue = 0
    window.ignoresMouseEvents = true
    window.isRestorable = false
    window.orderBack(nil)
    defer { window.close() }
    let host = try #require(window.contentView as? NSHostingView<ArchiveHub>)
    let ui = HistoryClickProbe(window: window, canvas: host)
    try await Task.sleep(for: .milliseconds(340))
    try await ui.click(580, 53)
    try await ui.waitForButtons(2)
    try await ui.key(53)
    try await ui.waitForButtons(0)
    // Immediately reopening after Escape must not inherit a pending key click.
    try await ui.click(580, 53)
    try await ui.waitForButtons(2)
    try await ui.key(36)
    try await ui.key(76)
    try #require(state.tasks == [staged, pending])
    try await ui.press(delete: true, releaseOutside: true)
    try #require(state.tasks == [staged, pending])
    try await ui.press(delete: false)
    try await ui.waitForButtons(0)
    try #require(state.tasks == [staged, pending])
    // The body of the prompt is inert. An outside click cancels and
    // cannot also activate a command on the underlying page.
    try await ui.click(580, 53)
    try await ui.waitForButtons(2)
    try await ui.click(290, 128)
    try await ui.waitForButtons(2)
    try await ui.click(580, 53)
    try await ui.waitForButtons(0)
    try #require(state.tasks == [staged, pending])
    let unchanged = try Data(contentsOf: file)
    try #require(unchanged == saved)
    try await ui.click(580, 53)
    try await ui.press(delete: true)
    try await ui.waitForButtons(0)
    try #require(state.tasks == [pending])
    let onDisk = try JSONDecoder().decode([TaskRecord].self, from: Data(contentsOf: file))
    try #require(onDisk == [pending])
    // A new session normalizes the old queue, but cannot resurrect deleted tasks.
    let reopened = AppState(store: PreviewPreferences(), memory: MemoryStore(directory: directory),
                            rehearsal: true, historyStore: HistoryStore(file: file))
    try #require(reopened.tasks.map(\.id) == [pending.id])
}

@MainActor
private func exerciseHistory(_ window: GlassPreviewWindow, canvas: NSView, state: AppState, name: String,
                             snapshot: @MainActor (String) async throws -> Void) async throws {
    try #require(state.historyStore.file == nil && window.ignoresMouseEvents && !window.isKeyWindow)
    let initial = state.tasks
    try #require(initial.count == 4 && initial.allSatisfy { $0.id.hasPrefix("example-") })
    let ui = HistoryClickProbe(window: window, canvas: canvas)
    try await ui.click(323, 230)
    try await ui.waitForButtons(2)
    try await ui.key(36)
    try #require(state.tasks == initial)
    try await ui.key(53)
    try await ui.waitForButtons(0)
    try #require(state.tasks == initial)
    try await ui.click(613, 85)
    try await ui.waitForButtons(2)
    try await snapshot(name + "-clear")
    try await ui.press(delete: false)
    try #require(state.tasks == initial)

    try await ui.click(140, 169)
    try await snapshot(name + "-detail")
    try await ui.click(606, 85)
    try await ui.press(delete: true, position: 0.15)
    try #require(state.tasks == Array(initial.dropFirst()))
    try await ui.waitForButtons(0)

    try await ui.click(633, 230)
    try await ui.press(delete: true, position: 0.85)
    try #require(state.tasks == [initial[1], initial[3]])
    try await ui.click(612, 85)
    try await ui.waitForButtons(0)
    try #require(state.tasks == [initial[1], initial[3]])

    state.tasks = initial
    try await Task.sleep(for: .milliseconds(200))
    try await ui.click(613, 85)
    try await ui.waitForButtons(2)
    state.tasks.append(TaskRecord(id: "example-later", title: "Late", state: "done", started: Date(), mode: "background"))
    try await Task.sleep(for: .milliseconds(100))
    try await ui.press(delete: true)
    try #require(state.tasks.map(\.id) == [initial[1].id, initial[3].id, "example-later"])
    try await ui.waitForButtons(0)

    // Type into this window's own editor. Do not use the pasteboard or
    // activate the helper. Filtering must not expose a hidden deletion.
    state.tasks = initial
    try await Task.sleep(for: .milliseconds(250))
    func fields(_ view: NSView) -> [NSTextField] {
        if let field = view as? NSTextField, field.isEditable { return [field] }
        return view.subviews.flatMap(fields)
    }
    let search = try #require(fields(canvas).first)
    window.makeFirstResponder(search)
    let editor = try #require(search.currentEditor() as? NSTextView)
    let term = initial[0].title.contains("课堂") ? "课堂" : "lecture"
    editor.insertText(term, replacementRange: NSRange(location: 0, length: 0))
    try #require(!window.isKeyWindow && editor.string == term)
    try #require(window.makeFirstResponder(nil))
    window.displayIfNeeded()
    try await Task.sleep(for: .milliseconds(340))
    try #require(search.stringValue == term)
    try await snapshot(name + "-search")
    try await ui.click(615, 85)
    try await ui.press(delete: true)
    try #require(state.tasks == Array(initial.dropFirst()))
    try #require(window.childWindows?.first == nil)
}

@MainActor
private final class QuestionProbe: ObservableObject {
    @Published var asking = false
    @Published var enabled = true
    @Published var granted = false
}

private struct TestQuestion: View {
    @ObservedObject var probe: QuestionProbe
    var body: some View {
        Button("Show") { probe.asking = true }
            .wingpinPopup(isPresented: $probe.asking, size: .init(width: 374, height: 196), dialog: true) {
                WingpinQuestion(title: "允许前台控制？", message: "仅限隔离测试窗口", confirm: "允许",
                                cancel: { probe.asking = false }) {
                    guard probe.asking, probe.enabled else { return }
                    probe.asking = false
                    probe.granted = true
                }
            }
            .disabled(!probe.enabled)
            .frame(width: 420, height: 280)
    }
}

/// No physical input is posted or captured. The probe changes an in-memory
/// flag only. Return, Escape, disable and parent closure must never grant it.
@MainActor
@Test func glassConfirmationOnlyApprovesAnExplicitClick() async throws {
    _ = NSApplication.shared
    let probe = QuestionProbe()
    let window = GlassPreviewWindow(contentRect: CGRect(x: 10, y: 8, width: 420, height: 280),
                                    styleMask: .borderless, backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    window.isRestorable = false
    window.alphaValue = 0
    window.ignoresMouseEvents = true
    window.contentView = NSHostingView(rootView: TestQuestion(probe: probe))
    window.orderBack(nil)
    defer { window.close() }
    func present(_ step: String) async throws -> WingpinFlyout {
        probe.asking = true
        for _ in 0..<80 where window.childWindows?.first == nil {
            window.contentView?.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(10))
        }
        let panel = try #require(window.childWindows?.first as? WingpinFlyout, "\(step), requested \(probe.asking)")
        try #require(panel.alphaValue == 0 && !panel.isKeyWindow && panel.ignoresMouseEvents)
        return panel
    }
    func key(_ code: UInt16, on panel: WingpinFlyout) throws {
        let event = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [],
            timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: panel.windowNumber, context: nil,
            characters: code == 53 ? "\u{1b}" : "\r", charactersIgnoringModifiers: "", isARepeat: false, keyCode: code))
        panel.sendEvent(event)
    }
    func dismissed() async throws {
        for _ in 0..<80 where probe.asking || window.childWindows?.first != nil {
            try await Task.sleep(for: .milliseconds(10))
        }
        try #require(!probe.asking && window.childWindows?.first == nil)
        #expect(!probe.granted)
    }
    let panel = try await present("initial")
    try key(36, on: panel)
    try key(76, on: panel)
    #expect(probe.asking && !probe.granted)
    try key(53, on: panel)
    try await dismissed()
    _ = try await present("after escape")
    probe.enabled = false
    try await dismissed()
    probe.enabled = true
    let last = try await present("after re-enabling")
    window.close()
    try await dismissed()
    #expect(!last.isVisible)
}
