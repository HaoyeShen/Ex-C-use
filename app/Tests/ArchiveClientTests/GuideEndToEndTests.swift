import AppKit
import Foundation
import ImageIO
import Testing
import UniformTypeIdentifiers
@testable import ArchiveClient
@testable import ArchiveCore

/// 可选的引导测试。仅操作 FixtureApp 的合成画面和本地脚本模型，验证标注及输入保护。
/// EX_C_USE_E2E_GUIDE=1 app/scripts/test.sh --filter GuideEndToEndTests
@Suite(.serialized) struct GuideEndToEndTests {
    static let env = ProcessInfo.processInfo.environment
    static let root = BrainProcessTests.root
    static let fixture = root + "/app/build/FixtureApp.app"
    static var enabled: Bool {
        env["EX_C_USE_E2E_GUIDE"] == "1" && FileManager.default.fileExists(atPath: fixture)
            && AXIsProcessTrusted()
    }

    func run(_ path: String, _ args: [String]) throws {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: path)
        p.arguments = args
        try p.run()
        p.waitUntilExit()
    }

    /// FixtureApp's process and its window in global points.
    func launchFixture() async throws -> (NSRunningApplication, CGRect) {
        let prior = Set(NSRunningApplication.runningApplications(withBundleIdentifier: "local.ex-c-use.fixture").map { $0.processIdentifier })
        try run("/usr/bin/open", ["-g", "-n", Self.fixture])
        for _ in 0..<50 {
            try await Task.sleep(nanoseconds: 100_000_000)
            guard let app = NSRunningApplication.runningApplications(withBundleIdentifier: "local.ex-c-use.fixture").first(where: { !prior.contains($0.processIdentifier) && $0.bundleURL?.path == Self.fixture }) else { continue }
            let info = (CGWindowListCopyWindowInfo([.optionAll], kCGNullWindowID) as? [[String: Any]]) ?? []
            let rows = info.filter { ($0[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == app.processIdentifier
                && ($0[kCGWindowLayer as String] as? NSNumber)?.intValue == 0 }
            if let b = rows.first?[kCGWindowBounds as String] as? [String: CGFloat], (b["Width"] ?? 0) > 100 {
                return (app, CGRect(x: b["X"] ?? 0, y: b["Y"] ?? 0, width: b["Width"] ?? 0, height: b["Height"] ?? 0))
            }
        }
        throw CocoaError(.featureUnsupported)
    }

    func jpeg(width: Int, height: Int) throws -> Data {
        let ctx = try #require(CGContext(data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
                                         space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue))
        ctx.setFillColor(CGColor(gray: 0.93, alpha: 1))
        ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
        let image = try #require(ctx.makeImage())
        let out = NSMutableData()
        let dest = try #require(CGImageDestinationCreateWithData(out, UTType.jpeg.identifier as CFString, 1, nil))
        CGImageDestinationAddImage(dest, image, nil)
        #expect(CGImageDestinationFinalize(dest))
        return out as Data
    }

    func waitUntil(_ timeout: Double, _ cond: () -> Bool) async {
        let end = Date().addingTimeInterval(timeout)
        while !cond() && Date() < end { try? await Task.sleep(nanoseconds: 20_000_000) }
    }

    @MainActor @Test(.enabled(if: GuideEndToEndTests.enabled)) func whereDoISearchPointsAtTheSearchField() async throws {
        let (app, window) = try await launchFixture()
        defer { app.terminate() }
        // A frame the size a 2x crop of FixtureApp's window would have.
        let region = DisplayGeometry(id: CGMainDisplayID(), x: window.minX, y: window.minY, widthPt: window.width,
                                     heightPt: window.height, scale: 2)
        let mapping = Mapping(shotW: Int(window.width * 2), shotH: Int(window.height * 2), display: region)
        // A just-launched app builds its accessibility tree a moment after its window.
        var (entries, truncated) = ElementReader.table(of: app, mapping: mapping)
        for _ in 0..<50 where !entries.contains(where: { $0.info.id == "search-field" }) {
            try await Task.sleep(nanoseconds: 100_000_000)
            (entries, truncated) = ElementReader.table(of: app, mapping: mapping)
        }
        let field = try #require(entries.first { $0.info.id == "search-field" }, "FixtureApp's element table: \(entries.map(\.info))")
        let valueBefore = field.ref.value ?? ""

        let n = try #require(field.info.n)
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let tools = fixture.home.appendingPathComponent(".local/bin")
        try FileManager.default.createDirectory(at: tools, withIntermediateDirectories: true)
        let script = tools.appendingPathComponent("claude")
        try """
        #!/bin/sh
        cat <<'EOF'
        say "Type what you want to find in the search box at the top."
        point #\(n) "Search here"
        click 10 10
        type "Jev"
        done "引导演练完成"
        EOF
        """.write(to: script, atomically: true, encoding: .utf8)
        try FileManager.default.setAttributes([.posixPermissions: 0o700], ofItemAtPath: script.path)
        let port = BrainProcessTests().freePort()
        let brain = fixture.brain
        try #require(brain.start(host: "127.0.0.1", port: port, providerSpec: "claude-code:fixture", keys: [:]) == .started)

        var cfg = SessionConfig()
        cfg.brainURL = URL(string: "ws://127.0.0.1:\(port)/v1/session")!
        let owner = try #require(brain.ownerToken(for: cfg.brainURL))
        cfg.ownerToken = owner
        cfg.mode = .guide
        cfg.targetApp = "FixtureApp"
        cfg.captureEnabled = false  // the synthetic frame below stands in for capture
        let overlay = OverlayController()  // never shown: no window, the model still flies
        let s = ClientSession(config: cfg, overlay: overlay)
        let speech = FakeSpeech()
        s.speaker = speech
        var connected = false, finished = false
        var lines: [(String, ExecOutcome)] = []
        var marks: [GuideMark] = []
        s.events.connected = { _ in connected = true }
        // This fixture has no display link. Render the guide while its task
        // still owns the overlay, before the terminal update revokes it.
        var activeTip: CGPoint?
        s.events.commandDone = { c, out in
            lines.append((c.line, out))
            guard out.ok && out.via == "overlay" else { return }
            #expect(!finished && s.isExecuting)
            overlay.model.advance(pointer: .zero, now: BuddyModel.now + 1.5)
            #expect(overlay.model.displayOpacity == 1)
            activeTip = overlay.model.pose.tip
        }
        s.events.guide = { marks.append($0) }
        s.events.task = { t in if t.state == "done" || t.state == "stopped" { finished = true } }
        s.start()
        defer { s.close() }
        await waitUntil(5) { connected }
        #expect(connected)

        let w = mapping.shotW, h = mapping.shotH
        s.sendFrame(CapturedFrame(jpeg: try jpeg(width: w, height: h), seq: 1, ts: s.clock.now(), width: w, height: h,
                                  display: region, changedRect: [0, 0, w, h], cropped: true, windows: 1))
        s.publishTable(seq: 1, mapping: mapping, entries: entries, truncated: truncated)
        try await Task.sleep(nanoseconds: 200_000_000)
        s.sendText("where do I search")
        await waitUntil(15) { finished }
        #expect(finished)

        // Spoken, through the fake TTS.
        #expect(speech.spoken == ["Type what you want to find in the search box at the top."])
        // 语音走 say 事件，只有指向元素的命令可到达执行器。
        let sent = lines.map(\.0)
        #expect(sent == ["point #\(n) \"Search here\""])
        let point = try #require(lines.last?.1)
        #expect(point.ok && point.via == "overlay" && point.observed["id"] == "search-field")
        #expect(!sent.contains { $0.hasPrefix("click") || $0.hasPrefix("type") })  // refused in the brain
        #expect(s.executor.postedCount == 0)

        // The overlay lands on the field (its frame read again just now), with the label.
        let mark = try #require(marks.first)
        let frame = CGRect(x: field.snapshot.frame[0], y: field.snapshot.frame[1], width: field.snapshot.frame[2], height: field.snapshot.frame[3])
        #expect(mark.kind == "point" && mark.label == "Search here" && mark.rect == frame)
        let center = try #require(mark.point)
        #expect(abs(center.x - frame.midX) < 0.5 && abs(center.y - frame.midY) < 0.5)
        let tip = try #require(activeTip)
        #expect(!s.isExecuting && overlay.model.displayOpacity == 0)
        #expect(overlay.model.flight == nil && overlay.model.tracePath == nil)
        let stoppedAt = overlay.model.pose.tip
        overlay.model.advance(pointer: CGPoint(x: 5, y: 10), now: BuddyModel.now + 3)
        #expect(overlay.model.pose.tip == stoppedAt && overlay.model.displayOpacity == 0)
        #expect(abs(tip.x - center.x) < 1 && abs(tip.y - center.y) < 1, "landed at \(tip), field centre \(center)")
        // Guide labels and outlines share the current drawing layer.
        let marksOnScreen = overlay.drawing.store.items
        #expect(marksOnScreen.contains { $0.spec.shape == .label && $0.spec.text == "Search here" && $0.place.anchor.x == center.x && $0.place.anchor.y >= frame.maxY })
        #expect(marksOnScreen.contains { $0.spec.shape == .box && $0.place.rect == frame.insetBy(dx:-4,dy:-4) })
        print("guide e2e: field \(frame), overlay landed at \(tip), label \"Search here\", lines \(sent)")

        // FixtureApp is untouched.
        #expect((field.ref.value ?? "") == valueBefore)
    }
}
