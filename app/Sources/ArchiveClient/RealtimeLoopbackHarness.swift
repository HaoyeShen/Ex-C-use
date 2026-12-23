import ArchiveCore
import CoreGraphics
import CoreImage
import CoreText
import Foundation
import ImageIO
import UniformTypeIdentifiers

/// Isolated 3-step virtual app window (`760x440` logical `@2x` over `380x220` points,
/// matching `ControlFixture --multistep`) rendered into Core Graphics bitmaps so the full
/// WebRTC H.264 + C++20 `ecu-hub` `SafetyGate` + vision-model closed loop can be tested
/// deterministically without touching the user's screen or desktop apps.
public final class MultistepVirtualCanvas: @unchecked Sendable {
    public static let shotW = 760
    public static let shotH = 440
    public static let pointW = 380.0
    public static let pointH = 220.0

    public struct ButtonSpec: Sendable {
        public let index: Int
        public let title: String
        /// Hitbox in top-left `760x440` screenshot pixels.
        public let rect: CGRect
        public var center: CGPoint { CGPoint(x: rect.midX, y: rect.midY) }
    }

    public static let buttons: [ButtonSpec] = [
        ButtonSpec(index: 1, title: "Step 1", rect: CGRect(x: 32, y: 236, width: 216, height: 128)),
        ButtonSpec(index: 2, title: "Step 2", rect: CGRect(x: 272, y: 236, width: 216, height: 128)),
        ButtonSpec(index: 3, title: "Step 3", rect: CGRect(x: 512, y: 236, width: 216, height: 128)),
    ]

    public let mapping = Mapping(
        shotW: shotW,
        shotH: shotH,
        display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: pointW, heightPt: pointH, scale: 2.0)
    )

    private let lock = NSLock()
    private var stageValue = 0
    private var firstVisibleNsValue: UInt64?
    private var wrongHits = 0
    private var stageTimestamps: [Int: UInt64] = [:]

    public init() {}

    public var stage: Int { lock.withLock { stageValue } }
    public var firstVisibleNs: UInt64? { lock.withLock { firstVisibleNsValue } }
    public var wrongClickCount: Int { lock.withLock { wrongHits } }

    /// Applies an executor line (`click X Y` or `double X Y` in `760x440` shot pixels).
    /// Returns `(hitOK, advancedStage)`.
    public func apply(line: String) -> (ok: Bool, advanced: Bool) {
        let tokens = line.split(whereSeparator: \.isWhitespace).map(String.init)
        guard tokens.count >= 3, (tokens[0] == "click" || tokens[0] == "double"),
              let x = Double(tokens[1]), let y = Double(tokens[2]) else {
            return (false, false)
        }
        let pt = CGPoint(x: x, y: y)
        return lock.withLock {
            let expected = stageValue + 1
            guard let btn = Self.buttons.first(where: { $0.rect.contains(pt) }) else {
                wrongHits += 1
                return (false, false)
            }
            if btn.index == expected {
                let now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
                stageValue += 1
                stageTimestamps[stageValue] = now
                if stageValue == 1 && firstVisibleNsValue == nil {
                    firstVisibleNsValue = now
                }
                return (true, true)
            }
            wrongHits += 1
            return (false, false)
        }
    }

    public func renderFrame(jpegQuality: Double = 0.88) -> (ciImage: CIImage, jpeg: Data, stage: Int)? {
        let st = lock.withLock { stageValue }
        let w = Self.shotW
        let h = Self.shotH
        guard let space = CGColorSpace(name: CGColorSpace.sRGB),
              let ctx = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8,
                                  bytesPerRow: w * 4, space: space,
                                  bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        else { return nil }

        // Dark background matching `ControlFixture --multistep`.
        ctx.setFillColor(red: 0.12, green: 0.12, blue: 0.14, alpha: 1.0)
        ctx.fill(CGRect(x: 0, y: 0, width: w, height: h))

        // Top banner in top-left pixels: x=32, yTop=40, w=696, h=136.
        let bannerColors: [(CGFloat, CGFloat, CGFloat, String)] = [
            (0.12, 0.34, 0.78, "STAGE 0/3 - CLICK STEP 1"),
            (0.85, 0.45, 0.08, "STAGE 1/3 - CLICK STEP 2"),
            (0.52, 0.20, 0.72, "STAGE 2/3 - CLICK STEP 3"),
            (0.12, 0.62, 0.28, "DONE 3/3 - COMPLETED"),
        ]
        let bc = bannerColors[min(max(0, st), 3)]
        let bannerRect = CGRect(x: 32, y: CGFloat(h) - 40 - 136, width: 696, height: 136)
        fillRounded(ctx: ctx, rect: bannerRect, radius: 16, r: bc.0, g: bc.1, b: bc.2)
        drawCenteredText(ctx: ctx, text: bc.3, in: bannerRect, fontSize: 34, bold: true,
                         r: 1.0, g: 1.0, b: 1.0)

        let activeColors: [(CGFloat, CGFloat, CGFloat)] = [
            (0.12, 0.45, 0.92),
            (0.88, 0.48, 0.08),
            (0.56, 0.22, 0.78),
        ]
        for btn in Self.buttons {
            let cgRect = CGRect(x: btn.rect.minX, y: CGFloat(h) - btn.rect.minY - btn.rect.height,
                                width: btn.rect.width, height: btn.rect.height)
            let isDone = btn.index <= st
            let isActive = btn.index == st + 1
            let rgb: (CGFloat, CGFloat, CGFloat) = isDone
                ? (0.45, 0.46, 0.49)
                : (isActive ? activeColors[btn.index - 1] : (0.28, 0.29, 0.32))
            fillRounded(ctx: ctx, rect: cgRect, radius: 16, r: rgb.0, g: rgb.1, b: rgb.2)
            let label = isDone ? "DONE \(btn.title)" : btn.title
            let fg: CGFloat = (isActive || isDone) ? 1.0 : 0.72
            drawCenteredText(ctx: ctx, text: label, in: cgRect, fontSize: 28, bold: true,
                             r: fg, g: fg, b: fg)
        }

        guard let cg = ctx.makeImage() else { return nil }
        let out = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(out, UTType.jpeg.identifier as CFString, 1, nil) else { return nil }
        CGImageDestinationAddImage(dest, cg, [kCGImageDestinationLossyCompressionQuality: jpegQuality] as CFDictionary)
        guard CGImageDestinationFinalize(dest) else { return nil }
        return (CIImage(cgImage: cg), out as Data, st)
    }

    private func fillRounded(ctx: CGContext, rect: CGRect, radius: CGFloat, r: CGFloat, g: CGFloat, b: CGFloat) {
        ctx.saveGState()
        let path = CGPath(roundedRect: rect, cornerWidth: radius, cornerHeight: radius, transform: nil)
        ctx.addPath(path)
        ctx.setFillColor(red: r, green: g, blue: b, alpha: 1.0)
        ctx.fillPath()
        ctx.restoreGState()
    }

    private func drawCenteredText(ctx: CGContext, text: String, in rect: CGRect, fontSize: CGFloat, bold: Bool,
                                  r: CGFloat, g: CGFloat, b: CGFloat) {
        ctx.saveGState()
        ctx.textMatrix = .identity
        let font = CTFontCreateWithName((bold ? "HelveticaNeue-Bold" : "HelveticaNeue") as CFString, fontSize, nil)
        let color = CGColor(red: r, green: g, blue: b, alpha: 1.0)
        let attrs: [NSAttributedString.Key: Any] = [
            NSAttributedString.Key(kCTFontAttributeName as String): font,
            NSAttributedString.Key(kCTForegroundColorAttributeName as String): color,
        ]
        let attrStr = NSAttributedString(string: text, attributes: attrs)
        let line = CTLineCreateWithAttributedString(attrStr)
        var ascent: CGFloat = 0
        var descent: CGFloat = 0
        var leading: CGFloat = 0
        let width = CTLineGetTypographicBounds(line, &ascent, &descent, &leading)
        let tx = rect.midX - CGFloat(width) / 2.0
        let ty = rect.midY - (ascent - descent) / 2.0
        ctx.textPosition = CGPoint(x: tx, y: ty)
        CTLineDraw(line, ctx)
        ctx.restoreGState()
    }
}

#if canImport(ECUWebRTC)
/// Minimal WebSocket bridge between `RealtimeVideoSession` and a real C++20 `ecu-hub`
/// child process so the full `video.control.action -> SafetyGate -> computer.commands ->
/// video.control.result` chain runs without OS TCC permissions.
private final class HubLoopbackBridge: @unchecked Sendable {
    private let process: Process
    private let stdinPipe = Pipe()
    private let stderrPipe = Pipe()
    private let tempDir: URL
    private let ownerToken: String
    private let clock: SessionClock
    private let canvas: MultistepVirtualCanvas
    private let urlSession = URLSession(configuration: .ephemeral)
    private let wsTask: URLSessionWebSocketTask
    private let lock = NSLock()
    private let sendQueue = DispatchQueue(label: "ecu.hub.loopback.send", qos: .userInitiated)
    private let recvQueue = DispatchQueue(label: "ecu.hub.loopback.recv", qos: .userInitiated)
    private var expectedBrainProof = ""
    private var sessionCreatedSem = DispatchSemaphore(value: 0)
    private var sessionCreatedOK = false
    private var beginSem = DispatchSemaphore(value: 0)
    private var beginOK = false
    private var stopFlag = false
    private var onVideoResult: ((Int, Bool, String) -> Void)?
    private var onCommandExecuted: ((String) -> Void)?
    private var onStateChangedFrameNeeded: (() -> Void)?

    init(hubPath: String, canvas: MultistepVirtualCanvas, clock: SessionClock) throws {
        self.canvas = canvas
        self.clock = clock
        self.ownerToken = BrainLaunch.newOwnerToken()
        let shortID = String(UUID().uuidString.prefix(8)).lowercased()
        let dir = URL(fileURLWithPath: "/tmp/ecu-e2e-\(shortID)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        self.tempDir = dir

        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: hubPath)
        proc.arguments = [
            "serve", "--port", "0",
            "--socket", dir.appendingPathComponent("c.sock").path,
            "--app-provider", "fake:demo",
        ]
        var env: [String: String] = [
            "HOME": dir.path,
            "PATH": "/usr/bin:/bin",
            "EX_C_USE_OWNER_TOKEN": ownerToken,
        ]
        if let tmp = ProcessInfo.processInfo.environment["TMPDIR"] { env["TMPDIR"] = tmp }
        proc.environment = env
        proc.standardInput = stdinPipe
        proc.standardError = stderrPipe
        proc.standardOutput = FileHandle.nullDevice

        let wsReadySem = DispatchSemaphore(value: 0)
        var discoveredURL: URL?
        let bufLock = NSLock()
        var stderrText = ""

        stderrPipe.fileHandleForReading.readabilityHandler = { handle in
            let chunk = handle.availableData
            if chunk.isEmpty {
                handle.readabilityHandler = nil
                return
            }
            let str = String(decoding: chunk, as: UTF8.self)
            bufLock.lock()
            stderrText += str
            let match = stderrText.range(of: #"ws://127\.0\.0\.1:\d+/v1/session"#, options: .regularExpression)
            if discoveredURL == nil, let m = match {
                discoveredURL = URL(string: String(stderrText[m]))
                wsReadySem.signal()
            }
            bufLock.unlock()
        }

        try proc.run()
        self.process = proc

        guard wsReadySem.wait(timeout: .now() + 8) == .success, let wsURL = discoveredURL else {
            let capturedErr = bufLock.withLock { stderrText }
            stdinPipe.fileHandleForWriting.closeFile()
            stderrPipe.fileHandleForReading.readabilityHandler = nil
            proc.terminate()
            try? FileManager.default.removeItem(at: dir)
            throw NSError(domain: "HubLoopbackBridge", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: "ecu-hub 启动监听超时: \(capturedErr)"])
        }

        let ws = urlSession.webSocketTask(with: wsURL)
        ws.maximumMessageSize = 16 << 20
        self.wsTask = ws
        ws.resume()
        receiveLoop()
        try handshake()
    }

    func setCallbacks(onExecuted: @escaping (String) -> Void, onResult: @escaping (Int, Bool, String) -> Void, onCanvasAdvance: @escaping () -> Void) {
        lock.withLock {
            self.onCommandExecuted = onExecuted
            self.onVideoResult = onResult
            self.onStateChangedFrameNeeded = onCanvasAdvance
        }
    }

    private func handshake() throws {
        let nonce = BrainLaunch.newOwnerToken()
        let appProof = BrainLaunch.ownerProof(token: ownerToken, role: .app, nonce: nonce)
        let brainProof = BrainLaunch.ownerProof(token: ownerToken, role: .brain, nonce: nonce)
        lock.withLock { expectedBrainProof = brainProof }

        let disp = DisplayInfo(id: 1, widthPt: MultistepVirtualCanvas.pointW, heightPt: MultistepVirtualCanvas.pointH,
                               scale: 2.0, originX: 0, originY: 0)
        let create = SessionCreate(displays: [disp], mode: .background, inputBackend: "event-poster",
                                   targetApp: "ECUFixtureLoopback", capture: .app, confirmations: false,
                                   capabilities: [EventType.axResult])
        var data = (try? JSONValue.from(create)) ?? [:]
        if case .object(var o) = data {
            o["owner_nonce"] = .string(nonce)
            o["owner_proof"] = .string(appProof)
            data = .object(o)
        }
        try sendSync(envelope: Envelope(type: EventType.sessionCreate, ts: clock.now(), data: data))
        guard sessionCreatedSem.wait(timeout: .now() + 6) == .success,
              lock.withLock({ sessionCreatedOK }) else {
            throw NSError(domain: "HubLoopbackBridge", code: 2, userInfo: [NSLocalizedDescriptionKey: "ecu-hub session.created 握手失败"])
        }
    }

    func sendFrame(seq: UInt32, jpeg: Data, changed: Bool, ts: Double, mapping: Mapping? = nil) {
        let m = mapping ?? canvas.mapping
        let meta = FrameMeta(seq: seq, width: m.shotW, height: m.shotH,
                             display: m.display.id, scale: m.display.scale,
                             changedRect: changed ? [0, 0, m.shotW, m.shotH] : [],
                             region: [0, 0, m.display.widthPt, m.display.heightPt],
                             windows: 1, captured: ts)
        if let metaVal = try? JSONValue.from(meta) {
            try? sendSync(envelope: Envelope(type: EventType.mediaFrameMeta, ts: ts, data: metaVal))
        }
        let binary = MediaFrame(kind: .jpeg, ts: ts, seq: seq, payload: jpeg).encoded()
        sendQueue.sync {
            let sem = DispatchSemaphore(value: 0)
            wsTask.send(.data(binary)) { _ in sem.signal() }
            _ = sem.wait(timeout: .now() + 2)
        }
    }

    func beginVideoControl(epoch: String) -> Bool {
        let payload: JSONValue = .object(["session_epoch": .string(epoch)])
        try? sendSync(envelope: Envelope(type: "video.control.begin", ts: clock.now(), data: payload))
        guard beginSem.wait(timeout: .now() + 4) == .success else { return false }
        return lock.withLock { beginOK }
    }

    func dispatchVideoAction(epoch: String, id: Int, expectedSeq: UInt32, lines: [String]) {
        let payload: JSONValue = .object([
            "session_epoch": .string(epoch),
            "id": .number(Double(id)),
            "expected_seq": .number(Double(expectedSeq)),
            "lines": .array(lines.map { .string($0) }),
        ])
        try? sendSync(envelope: Envelope(type: "video.control.action", ts: clock.now(), data: payload))
    }

    private func sendSync(envelope: Envelope) throws {
        let text = try envelope.encoded()
        var outErr: Error?
        sendQueue.sync {
            let sem = DispatchSemaphore(value: 0)
            wsTask.send(.string(text)) { err in
                outErr = err
                sem.signal()
            }
            _ = sem.wait(timeout: .now() + 3)
        }
        if let outErr { throw outErr }
    }

    private func receiveLoop() {
        wsTask.receive { [weak self] result in
            guard let self else { return }
            if self.lock.withLock({ self.stopFlag }) { return }
            switch result {
            case .failure:
                return
            case .success(let msg):
                if case .string(let s) = msg, let data = s.data(using: .utf8),
                   let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                   let type = obj["type"] as? String {
                    let payload = (obj["data"] as? [String: Any]) ?? [:]
                    self.recvQueue.async { [weak self] in
                        self?.handle(type: type, payload: payload)
                    }
                }
                self.receiveLoop()
            }
        }
    }

    private func handle(type: String, payload: [String: Any]) {
        switch type {
        case EventType.sessionCreated:
            let proof = (payload["owner_proof"] as? String) ?? ""
            let ok = lock.withLock { () -> Bool in
                let matched = BrainLaunch.proofsMatch(proof, expectedBrainProof)
                sessionCreatedOK = matched
                return matched
            }
            _ = ok
            sessionCreatedSem.signal()

        case "video.control.result":
            let id = (payload["id"] as? Int) ?? 0
            let ok = (payload["ok"] as? Bool) ?? false
            let status = (payload["status"] as? String) ?? ""
            if id == 0 {
                lock.withLock { beginOK = ok }
                beginSem.signal()
            } else {
                let cb = lock.withLock { onVideoResult }
                cb?(id, ok, status)
            }

        case "computer.commands":
            guard let cmds = payload["cmds"] as? [[String: Any]] else { return }
            var resultsArr: [CommandResult] = []
            var anyAdvanced = false
            for cmd in cmds {
                guard let cid = cmd["cmd_id"] as? String, let line = cmd["line"] as? String else { continue }
                let applied = canvas.apply(line: line)
                if applied.ok, let ep = cmd["video_epoch"] as? String {
                    let callback = lock.withLock { onCommandExecuted }
                    callback?(ep)
                }
                if applied.advanced { anyAdvanced = true }
                let obs: JSONValue = .object([
                    "via": .string("loopback-fixture"),
                    "stage": .number(Double(canvas.stage)),
                ])
                resultsArr.append(CommandResult(
                    cmdID: cid,
                    ok: applied.ok,
                    at: clock.now(),
                    error: applied.ok ? nil : "missed_target",
                    observed: obs
                ))
            }
            if let rVal = try? JSONValue.from(CommandResults(results: resultsArr)) {
                try? sendSync(envelope: Envelope(type: EventType.commandResults, ts: clock.now(), data: rVal))
            }
            if anyAdvanced, let advanceCb = lock.withLock({ onStateChangedFrameNeeded }) {
                DispatchQueue.global(qos: .userInteractive).async { advanceCb() }
            }

        default:
            break
        }
    }

    func close() {
        lock.withLock { stopFlag = true }
        wsTask.cancel(with: .normalClosure, reason: nil)
        urlSession.invalidateAndCancel()
        stderrPipe.fileHandleForReading.readabilityHandler = nil
        try? stdinPipe.fileHandleForWriting.close()
        if process.isRunning {
            let deadline = Date().addingTimeInterval(2)
            while process.isRunning && Date() < deadline { Thread.sleep(forTimeInterval: 0.02) }
            if process.isRunning { process.terminate() }
            process.waitUntilExit()
        }
        try? FileManager.default.removeItem(at: tempDir)
    }
}

/// Self-contained closed-loop WebRTC + Vision-Model runner (optionally routed through
/// real C++20 `ecu-hub` `SafetyGate`) against the isolated `MultistepVirtualCanvas`.
public enum RealtimeLoopbackHarness {
    public static func runMultistep(
        modelSpec: String,
        task: String = "请依次点击界面中的 Step 1、Step 2、Step 3，并在看到 DONE 3/3 - COMPLETED 后回复 DONE。",
        hubPath: String? = nil,
        expectMinActions: Int = 3,
        maxSteps: Int = 10,
        coordinateSpace: RealtimeCoordinateSpace? = nil,
        simulatedModelDelayMs: Int = 0,
        dropFrameEveryN: Int = 0,
        bitrateCapBps: Int32? = nil,
        simulateResizeAtStage: Int? = nil,
        // Explicit injection lets a caller use an approved credential without
        // placing it in process arguments, the Hub environment or test reports.
        apiKeyProvider: ((String) -> String?)? = nil,
        scriptedDecision: ((RealtimeVideoAgent.MatchedObservation, Int) -> RealtimeVisionAction)? = nil
    ) throws -> RealtimeVisionRunReport {
        let clock = SessionClock()
        let canvas = MultistepVirtualCanvas()
        guard let renderer = ScreenVideoRenderer(), let receiver = LocalVideoReceiver() else {
            throw NSError(domain: "RealtimeLoopbackHarness", code: 1, userInfo: [NSLocalizedDescriptionKey: "初始化视频编解码管道失败"])
        }
        let ciContext = CIContext(options: [.cacheIntermediates: false])

        var hubBridge: HubLoopbackBridge?
        if let hubPath, !hubPath.isEmpty {
            hubBridge = try HubLoopbackBridge(hubPath: hubPath, canvas: canvas, clock: clock)
        }
        defer { hubBridge?.close() }

        let listeningSem = DispatchSemaphore(value: 0)
        var listenURL: URL?
        let agent = RealtimeVideoAgent(receiver: receiver)
        agent.onVisibleMilestone = { canvas.firstVisibleNs }
        receiver.onListening = { url in
            listenURL = url
            listeningSem.signal()
        }
        receiver.start()
        defer { receiver.stop() }
        guard listeningSem.wait(timeout: .now() + 5) == .success, let url = listenURL else {
            throw NSError(domain: "RealtimeLoopbackHarness", code: 2, userInfo: [NSLocalizedDescriptionKey: "LocalVideoReceiver 监听失败"])
        }

        let seqLock = NSLock()
        var videoSeq: UInt64 = 0
        var jpegSeq: UInt32 = 0
        var droppedCount = 0
        var resizeTriggered = false
        var activeMapping = canvas.mapping
        var lastHubFrameAt = -Double.infinity
        var lastRenderedStage = -1
        var cachedRendered: (ciImage: CIImage, jpeg: Data, stage: Int)?
        var pushFrameClosure: ((Bool) -> Void)?
        agent.onDroppedFramesCount = { seqLock.withLock { droppedCount } }

        let readySem = DispatchSemaphore(value: 0)
        let sessionRef = Box<RealtimeVideoSession?>(nil)
        let epoch = UUID().uuidString

        guard let session = RealtimeVideoSession(
            epoch: epoch,
            receiver: .local(url),
            clock: clock,
            allowControl: true,
            referenceMaxAge: 20.0,
            onEvent: { event in
                switch event {
                case .ready:
                    readySem.signal()
                case .ended:
                    break
                case .action(let req, let ref):
                    let lines = req.steps.compactMap { $0.line(map: ref.convert) }
                    guard !lines.isEmpty, lines.count == req.steps.count else {
                        sessionRef.value?.complete(req.id, ok: false, status: "bad_coordinates")
                        return
                    }
                    if let bridge = hubBridge {
                        let expectedSeq = ref.jpegSequence ?? UInt32(ref.sequence)
                        bridge.dispatchVideoAction(epoch: epoch, id: req.id, expectedSeq: expectedSeq, lines: lines)
                    } else {
                        var allOK = true
                        var anyAdv = false
                        for l in lines {
                            let applied = canvas.apply(line: l)
                            if !applied.ok { allOK = false }
                            if applied.ok { sessionRef.value?.noteExecutedCommand(epoch: epoch) }
                            if applied.advanced { anyAdv = true }
                        }
                        if anyAdv { pushFrameClosure?(true) }
                        sessionRef.value?.complete(req.id, ok: allOK, status: allOK ? "executed" : "missed_target")
                    }
                }
            }
        ) else {
            throw NSError(domain: "RealtimeLoopbackHarness", code: 3, userInfo: [NSLocalizedDescriptionKey: "RealtimeVideoSession 初始化失败"])
        }
        sessionRef.value = session

        hubBridge?.setCallbacks(
            onExecuted: { session.noteExecutedCommand(epoch: $0) },
            onResult: { id, ok, status in
                session.complete(id, ok: ok, status: status)
            },
            onCanvasAdvance: {
                pushFrameClosure?(true)
            }
        )

        let pushFrame: (Bool) -> Void = { force in
            seqLock.lock()
            // Use the same capture boundary as the client. A snapshot may be in
            // flight when the execution receipt is delivered.
            let sampledAt = clock.now()
            let curStage = canvas.stage
            let changed = force || curStage != lastRenderedStage || cachedRendered == nil
            if changed {
                cachedRendered = canvas.renderFrame()
                lastRenderedStage = curStage
            }
            guard let snap = cachedRendered else {
                seqLock.unlock()
                return
            }
            videoSeq += 1
            let vSeq = videoSeq
            let curMapping = activeMapping
            let shouldDrop = !changed && dropFrameEveryN > 0 && Int(vSeq) > 2 && Int(vSeq).isMultiple(of: dropFrameEveryN)
            if shouldDrop {
                droppedCount += 1
                seqLock.unlock()
                return
            }
            let now = clock.now()
            var jSeq: UInt32? = hubBridge == nil ? nil : jpegSeq
            if let bridge = hubBridge, (changed || jpegSeq == 0 || now - lastHubFrameAt >= 0.5) {
                jpegSeq += 1
                jSeq = jpegSeq
                lastHubFrameAt = now
                bridge.sendFrame(seq: jpegSeq, jpeg: snap.jpeg, changed: changed, ts: now, mapping: curMapping)
            }
            seqLock.unlock()

            if let frame = renderer.render(snap.ciImage, mapping: curMapping, sequence: vSeq,
                                           capturedAt: sampledAt, context: ciContext, markSequence: true,
                                           jpegSequence: jSeq) {
                session.feed.submit(frame)
            }
        }
        pushFrameClosure = pushFrame

        // Send frame 1 into ecu-hub before `session.start()` / `video.control.begin` if active.
        if let bridge = hubBridge, let snap = canvas.renderFrame() {
            let now = clock.now()
            seqLock.lock()
            cachedRendered = snap
            lastRenderedStage = snap.stage
            jpegSeq = 1
            lastHubFrameAt = now
            seqLock.unlock()
            bridge.sendFrame(seq: 1, jpeg: snap.jpeg, changed: true, ts: now)
        }

        session.start()
        defer { session.stop(.user) }
        guard readySem.wait(timeout: .now() + 12) == .success else {
            throw NSError(domain: "RealtimeLoopbackHarness", code: 4, userInfo: [NSLocalizedDescriptionKey: "WebRTC 通道建立超时"])
        }
        if let bridge = hubBridge, !bridge.beginVideoControl(epoch: epoch) {
            throw NSError(domain: "RealtimeLoopbackHarness", code: 5, userInfo: [NSLocalizedDescriptionKey: "ecu-hub video.control.begin 被拒绝"])
        }
        if let cap = bitrateCapBps {
            session.setVideoBitrateCap(cap)
        }
        guard session.controlReady() else {
            throw NSError(domain: "RealtimeLoopbackHarness", code: 6, userInfo: [NSLocalizedDescriptionKey: "发布端发送 ready 失败"])
        }

        let heartbeatQueue = DispatchQueue(label: "ecu.loopback.heartbeat", qos: .userInteractive)
        let timer = DispatchSource.makeTimerSource(queue: heartbeatQueue)
        timer.schedule(deadline: .now(), repeating: .milliseconds(33))
        timer.setEventHandler { pushFrame(false) }
        timer.resume()
        defer { timer.cancel() }

        let baseFn = scriptedDecision ?? (modelSpec == "fake:multistep" ? defaultScriptedDecision(canvas: canvas) : nil)
        let wrappedFn: ((RealtimeVideoAgent.MatchedObservation, Int) -> RealtimeVisionAction)?
        if let baseFn, (simulatedModelDelayMs > 0 || simulateResizeAtStage != nil) {
            wrappedFn = { obs, round in
                if let targetStage = simulateResizeAtStage {
                    let trigger = seqLock.withLock { () -> Bool in
                        guard !resizeTriggered, canvas.stage == targetStage else { return false }
                        resizeTriggered = true
                        activeMapping = Mapping(shotW: 640, shotH: 360,
                                                display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 320, heightPt: 180, scale: 2.0))
                        return true
                    }
                    if trigger {
                        // Submit resized geometry frame BEFORE the model returns its pre-resize action.
                        pushFrame(true)
                        Thread.sleep(forTimeInterval: 0.06)
                    }
                }
                if simulatedModelDelayMs > 0 {
                    Thread.sleep(forTimeInterval: Double(simulatedModelDelayMs) / 1000.0)
                }
                return baseFn(obs, round)
            }
        } else {
            wrappedFn = baseFn
        }
        return agent.run(modelSpec: modelSpec, task: task, maxSteps: maxSteps,
                         expectMinActions: expectMinActions, coordinateSpace: coordinateSpace,
                         apiKeyProvider: apiKeyProvider, scriptedDecision: wrappedFn)
    }

    public static func defaultScriptedDecision(canvas: MultistepVirtualCanvas) -> (RealtimeVideoAgent.MatchedObservation, Int) -> RealtimeVisionAction {
        return { obs, _ in
            let w = obs.content.width
            let h = obs.content.height
            let st = canvas.stage
            if st >= 3 {
                return .done(summary: "DONE 3/3 - COMPLETED")
            }
            let btn = MultistepVirtualCanvas.buttons[st]
            let rx = btn.center.x / Double(MultistepVirtualCanvas.shotW) * w
            let ry = btn.center.y / Double(MultistepVirtualCanvas.shotH) * h
            return .click(x: rx, y: ry, raw: "click \(Int(rx.rounded())) \(Int(ry.rounded()))")
        }
    }
}

public struct GPTLiveProbeReport: Codable, Sendable {
    public let endpoint: String
    public let model: String
    public let httpStatus: Int?
    public let signaledReady: Bool
    public let activeSession: Bool
    public let framesSubmitted: Int
    public let eventsObserved: [String]
    public let elapsedMs: Double
}

/// Isolated single-canvas probe of OpenAI's real `/v1/live/sessions` WebRTC signaling
/// and H.264 track (`allowControl: false`, never shares the desktop).
public enum GPTLiveProbe {
    public static func run(apiKey: String, durationSeconds: TimeInterval = 5.0) -> GPTLiveProbeReport {
        let startNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        let clock = SessionClock()
        let canvas = MultistepVirtualCanvas()
        let ciContext = CIContext(options: [.cacheIntermediates: false])
        let lock = NSLock()
        var diagnostics: [String] = []
        var ready = false
        var active = false
        var httpCode: Int?

        let readyOrEnd = DispatchSemaphore(value: 0)
        guard let renderer = ScreenVideoRenderer(),
              let snap = canvas.renderFrame() else {
            return GPTLiveProbeReport(endpoint: "https://api.openai.com/v1/live/sessions",
                                      model: "gpt-live-1.2", httpStatus: nil,
                                      signaledReady: false, activeSession: false,
                                      framesSubmitted: 0, eventsObserved: ["renderer_init_failed"],
                                      elapsedMs: Double(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - startNs) / 1e6)
        }

        guard let session = RealtimeVideoSession(
            epoch: UUID().uuidString,
            receiver: .gptLive(apiKey: apiKey),
            clock: clock,
            allowControl: false,
            onDiagnostic: { msg in
                lock.withLock {
                    diagnostics.append(msg)
                    if msg.hasPrefix("signal_http_"),
                       let codePart = msg.dropFirst("signal_http_".count).split(separator: "_").first,
                       let code = Int(codePart) {
                        httpCode = code
                    } else if msg.hasPrefix("signal_unexpected_http_"),
                              let codePart = msg.dropFirst("signal_unexpected_http_".count).split(separator: ":").first,
                              let code = Int(codePart) {
                        httpCode = code
                    }
                }
            },
            onEvent: { event in
                switch event {
                case .ready:
                    lock.withLock { ready = true; active = true }
                    readyOrEnd.signal()
                case .ended(let reason):
                    lock.withLock { diagnostics.append("ended:\(reason)") }
                    readyOrEnd.signal()
                case .action:
                    break
                }
            }
        ) else {
            return GPTLiveProbeReport(endpoint: "https://api.openai.com/v1/live/sessions",
                                      model: "gpt-live-1.2", httpStatus: nil,
                                      signaledReady: false, activeSession: false,
                                      framesSubmitted: 0, eventsObserved: ["session_init_failed"],
                                      elapsedMs: Double(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - startNs) / 1e6)
        }

        session.start()
        defer { session.stop(.user) }

        _ = readyOrEnd.wait(timeout: .now() + min(max(2.0, durationSeconds), 12.0))
        var submitted = 0
        if session.isActive {
            let until = Date().addingTimeInterval(min(3.0, durationSeconds))
            var seq: UInt64 = 1
            while Date() < until && session.isActive {
                if let frame = renderer.render(snap.ciImage, mapping: canvas.mapping, sequence: seq,
                                               capturedAt: clock.now(), context: ciContext, markSequence: false) {
                    session.feed.submit(frame)
                    submitted += 1
                    seq += 1
                }
                Thread.sleep(forTimeInterval: 0.1)
            }
        }
        let endNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        return lock.withLock {
            GPTLiveProbeReport(
                endpoint: "https://api.openai.com/v1/live/sessions",
                model: "gpt-live-1.2",
                httpStatus: httpCode,
                signaledReady: ready,
                activeSession: active || session.isActive,
                framesSubmitted: submitted,
                eventsObserved: diagnostics,
                elapsedMs: Double(endNs - startNs) / 1e6
            )
        }
    }
}

private final class Box<T>: @unchecked Sendable {
    var value: T
    init(_ v: T) { self.value = v }
}
#endif
