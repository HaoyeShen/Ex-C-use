import ArchiveCore
import Foundation

public enum RealtimeVideoReceiver {
    /// Explicit loopback receiver using the WPin video and control protocol.
    case local(URL)
    /// Public GPT-Live 1.2 video track. Native delegation and audio are
    /// handled separately from the WPin coordinate-control protocol.
    case gptLive(apiKey: String)
}

#if canImport(ECUWebRTC)
import ECUWebRTC
import CoreVideo

/// The shared app's content may move or resize, but a single peer/epoch always
/// has one negotiated output canvas. Missing dimensions indicate a legacy peer.
struct RealtimeVideoCanvas: Equatable, Sendable {
    let width: Int
    let height: Int

    init?(width: Int, height: Int) {
        guard CaptureQuality.allCases.contains(where: {
            $0.videoWidth == width && $0.videoHeight == height
        }) else { return nil }
        self.width = width
        self.height = height
    }

    init?(signal: Any?) {
        guard let signal else {
            self.init(width: ScreenVideoRenderer.width, height: ScreenVideoRenderer.height)
            return
        }
        guard let pair = signal as? [Int], pair.count == 2 else { return nil }
        self.init(width: pair[0], height: pair[1])
    }

    var dimensions: [Int] { [width, height] }

    func matches(_ pixels: CVPixelBuffer) -> Bool {
        CVPixelBufferGetWidth(pixels) == width && CVPixelBufferGetHeight(pixels) == height
    }

    /// The renderer centers the redacted window above the reserved marker band.
    /// Its bounds can change, but must always describe this exact canvas.
    func accepts(_ frame: ScreenVideoFrame, marked: Bool) -> Bool {
        let rect = frame.content
        let band = marked ? ScreenVideoRenderer.sequenceBandHeight : 0
        return matches(frame.pixels) && frame.sequence > 0 && frame.sequence <= UInt32.max &&
            rect.size.width > 0 && rect.size.height > 0 && rect.minX >= 0 && rect.minY >= 0 &&
            rect.minX + rect.maxX == CGFloat(width) && rect.minY + rect.maxY == CGFloat(height - band)
    }
}

struct VideoControlRequest: Decodable {
    static let maxID = 1_000_000_000
    struct Point: Decodable { let x: Double; let y: Double }
    struct Step: Decodable {
        let kind: String
        let points: [Point]
        let frameOffset: Int?
        let dx: Int?
        let dy: Int?

        func line(map: (CGPoint) -> CGPoint?) -> String? {
            let mapped = points.compactMap { map(CGPoint(x: $0.x, y: $0.y)) }
            guard mapped.count == points.count else { return nil }
            let positions = mapped.map { "\(Int($0.x)) \(Int($0.y))" }.joined(separator: " ")
            switch (kind, mapped.count) {
            case ("move", 1), ("click", 1), ("double", 1), ("drag", 2):
                return "\(kind) \(positions)"
            case ("scroll", 1):
                guard let dx, let dy, (-1200...1200).contains(dx), (-1200...1200).contains(dy) else { return nil }
                return "scroll \(positions) \(dx) \(dy)"
            default:
                return nil
            }
        }
    }
    let type: String
    let session_epoch: String
    let id: Int
    let frame: UInt64
    let steps: [Step]
}

final class VideoSignalingDelegate: NSObject, URLSessionTaskDelegate, @unchecked Sendable {
    func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }
}

/// Bridges explicit single-app capture to one peer. Data-channel packets
/// are mapped here and sent back to the authenticated hub for SafetyGate
/// evaluation. This object has no input posting interface.
final class RealtimeVideoSession: @unchecked Sendable {
    struct Reference {
        let sequence: UInt64
        let jpegSequence: UInt32?
        let capturedAt: Double
        let content: CGRect
        let mapping: Mapping

        func convert(_ p: CGPoint) -> CGPoint? {
            guard p.x.isFinite, p.y.isFinite, content.contains(p) else { return nil }
            return CGPoint(x: floor((p.x - content.minX) * Double(mapping.shotW) / content.width),
                           y: floor((p.y - content.minY) * Double(mapping.shotH) / content.height))
        }
    }

    enum Event {
        case ready
        case ended(ScreenVideoFeed.End)
        case action(VideoControlRequest, Reference)
    }

    let epoch: String
    let receiver: RealtimeVideoReceiver
    let referenceMaxAge: Double
    private let peer: ECURTCPeer
    private let canvas: RealtimeVideoCanvas
    private let clock: SessionClock
    private let http: URLSession
    private let onEvent: (Event) -> Void
    private let onDiagnostic: ((String) -> Void)?
    let allowControl: Bool
    private let state = NSLock()
    private var closed = false
    private var references: [Reference] = []
    private var latestContent: CGRect?
    private var latestMapping: Mapping?
    private var lastID = 0
    private var pendingAction: Int?
    private var completion = RealtimeExecutionBoundary()
    private var providerStarted = false
    private var signaled = false
    private var channelReady = false
    private static let defaultRate = 2_719_000
    private static let minRate = 900_000
    private let maxRate: Int
    private var rate: Int
    private var measuredBandwidth: Double?
    private var lastStats = -Double.infinity
    private var toldProviderVideoIsLive = false
    private var lastRateChange = -Double.infinity
    private var directReceiver: LocalVideoReceiver?
    private let mediaQueue = DispatchQueue(label: "ex_c_use.video.peer", qos: .userInitiated)
    private(set) var feed: ScreenVideoFeed!
    var isActive: Bool { state.withLock { !closed && channelReady && signaled && (local || providerStarted) } }

    private var local: Bool {
        if case .local = receiver { return true }
        return false
    }

    static func localEndpoint(_ address: URL) -> Bool {
        guard let parts = URLComponents(url: address, resolvingAgainstBaseURL: false),
              parts.scheme == "http", parts.user == nil, parts.password == nil, parts.fragment == nil,
              let port = parts.port, (1...65535).contains(port) else { return false }
        return parts.host == "127.0.0.1" || parts.host == "[::1]" || parts.host == "::1"
    }

    init?(epoch: String, receiver: RealtimeVideoReceiver, clock: SessionClock, allowControl: Bool,
          maxBitrate: Int = RealtimeVideoSession.defaultRate,
          videoWidth: Int = ScreenVideoRenderer.width, videoHeight: Int = ScreenVideoRenderer.height,
          referenceMaxAge: Double = 15.0, protocols: [AnyClass]? = nil,
          onDiagnostic: ((String) -> Void)? = nil, onEvent: @escaping (Event) -> Void) {
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 8
        config.timeoutIntervalForResource = 12
        config.connectionProxyDictionary = [:]
        if let protocols { config.protocolClasses = protocols }
        let local: Bool
        switch receiver {
        case .local(let url):
            guard Self.localEndpoint(url) else { return nil }
            local = true
        case .gptLive(let key):
            guard !key.isEmpty, !allowControl else { return nil }
            local = false
        }
        guard let canvas = RealtimeVideoCanvas(width: videoWidth, height: videoHeight),
              let peer = ECURTCPeer(loopbackOnly: local || protocols != nil, publisher: true, audio: !local,
                                    label: local ? "ecu-control" : "oai-events") else { return nil }
        self.canvas = canvas
        self.epoch = epoch
        self.receiver = receiver
        self.maxRate = max(Self.minRate, maxBitrate)
        self.rate = self.maxRate
        self.referenceMaxAge = max(0.05, referenceMaxAge)
        self.peer = peer
        self.clock = clock
        self.allowControl = allowControl
        self.onDiagnostic = onDiagnostic
        self.onEvent = onEvent
        http = URLSession(configuration: config, delegate: VideoSignalingDelegate(), delegateQueue: nil)
        feed = ScreenVideoFeed(marksSequence: allowControl, onFrame: { [weak self] in self?.publish($0) },
                               onEnd: { [weak self] in self?.stop($0) })
        peer.onReady = { [weak self] in self?.becameReady(channel: true) }
        peer.onEnded = { [weak self] in self?.stop(.transport) }
        peer.onMessage = { [weak self] in self?.receive($0) }
    }

    deinit { http.invalidateAndCancel(); peer.close() }

    func start() {
        peer.makeOffer { [weak self] sdp, _ in
            guard let self, let sdp else { self?.stop(.transport); return }
            self.signal(sdp)
        }
        mediaQueue.asyncAfter(deadline: .now() + 16) { [weak self] in
            guard let self, !self.isActive else { return }
            self.stop(.transport)
        }
    }

    private func signal(_ sdp: String) {
        guard state.withLock({ !closed }) else { return }
        var request: URLRequest
        let message: [String: Any]
        switch receiver {
        case .local(let address):
            request = URLRequest(url: address)
            message = ["protocol": "ecu-video/1", "session_epoch": epoch, "sdp": sdp,
                       "video_canvas": canvas.dimensions]
        case .gptLive(let key):
            request = URLRequest(url: URL(string: "https://api.openai.com/v1/live/sessions")!)
            request.setValue("Bearer \(key)", forHTTPHeaderField: "Authorization")
            message = [
                "session": ["model": "gpt-live-1.2", "instructions":
                    "使用中文。看到共享应用中明显的状态变化时，简短描述变化。只描述看得清的画面。不要声称已执行界面操作。"],
                "transport": ["type": "webrtc", "sdp": sdp],
            ]
        }
        request.httpMethod = "POST"
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.httpBody = try? JSONSerialization.data(withJSONObject: message)
        http.dataTask(with: request) { [weak self] bytes, response, error in
            guard let self, self.state.withLock({ !self.closed }) else { return }
            if let error {
                self.onDiagnostic?("signal_error:\(error.localizedDescription)")
                self.stop(.transport); return
            }
            guard let httpResponse = response as? HTTPURLResponse else {
                self.onDiagnostic?("signal_no_http_response")
                self.stop(.transport); return
            }
            guard let bytes, bytes.count < 256_000,
                  let body = try? JSONSerialization.jsonObject(with: bytes) as? [String: Any] else {
                let preview = bytes.map { String(decoding: $0.prefix(240), as: UTF8.self) } ?? ""
                self.onDiagnostic?("signal_http_\(httpResponse.statusCode):\(preview)")
                self.stop(.transport); return
            }
            let answer: String?
            if self.local, httpResponse.statusCode == 200, body["protocol"] as? String == "ecu-video/1",
               body["session_epoch"] as? String == self.epoch {
                guard RealtimeVideoCanvas(signal: body["video_canvas"]) == self.canvas else {
                    self.stop(.transport)
                    return
                }
                answer = body["sdp"] as? String
                if self.allowControl, body["zero_copy"] as? Bool == true,
                   case .local(let address) = self.receiver,
                   let direct = LocalVideoReceiver.loopbackReceiver(for: address.path) {
                    self.state.withLock {
                        if !self.closed { self.directReceiver = direct }
                    }
                }
            } else if !self.local, httpResponse.statusCode == 201, let transport = body["transport"] as? [String: Any],
                      transport["type"] as? String == "webrtc" {
                answer = transport["sdp"] as? String
            } else {
                let preview = String(decoding: bytes.prefix(280), as: UTF8.self)
                self.onDiagnostic?("signal_unexpected_http_\(httpResponse.statusCode):\(preview)")
                answer = nil
            }
            guard let answer, answer.contains("m=video "), answer.lowercased().contains("h264/90000") else {
                if answer != nil { self.onDiagnostic?("signal_missing_h264_in_answer") }
                self.stop(.transport); return
            }
            self.onDiagnostic?("signal_http_\(httpResponse.statusCode)_answer_ok")
            self.peer.applyAnswer(answer) { [weak self] error in
                if error == nil {
                    self?.onDiagnostic?("peer_answer_applied")
                    self?.becameReady(channel: false)
                } else {
                    self?.onDiagnostic?("peer_apply_answer_error:\(error!.localizedDescription)")
                    self?.stop(.transport)
                }
            }
        }.resume()
    }

    private func becameReady(channel: Bool) {
        let ready = state.withLock {
            guard !closed else { return false }
            let previously = channelReady && signaled
            if channel { channelReady = true } else { signaled = true }
            return !previously && channelReady && signaled && (local || providerStarted)
        }
        if ready { readyEvent() }
    }

    private func readyEvent() {
        peer.setBitrateLimit(Int32(maxRate))
        if local && !allowControl && !send(["type": "ready", "session_epoch": epoch, "control": false]) {
            stop(.transport)
            return
        }
        onEvent(.ready)
    }

    private func publish(_ frame: ScreenVideoFrame) {
        guard feed.active, isActive else { return }
        if local && !canvas.accepts(frame, marked: allowControl) {
            stop(.target)
            return
        }
        let now = clock.now()
        let buffered = peer.bufferedAmount
        // A congested channel should not accumulate visual metadata or obsolete pixels.
        // The peer separately applies WebRTC bandwidth estimation to the video track.
        let estimate = state.withLock { measuredBandwidth }
        if now - lastStats >= 1 {
            lastStats = now
            peer.videoStatistics { [weak self] report in
                guard let self else { return }
                let outgoing = (report["availableOutgoingBitrate"] as? NSNumber)?.doubleValue
                self.state.withLock { self.measuredBandwidth = outgoing.flatMap { $0.isFinite && $0 > 0 ? $0 : nil } }
            }
        }
        if now - lastRateChange >= 0.5 {
            let next = Self.bitrateCeiling(buffered: buffered, estimate: estimate, current: rate, maxRate: maxRate)
            if next != rate { rate = next; lastRateChange = now; peer.setBitrateLimit(Int32(next)) }
        }
        // Rendering a filtered frame can take longer than a frame interval.
        // Pace the local live track on handoff to WebRTC. The original capture
        // clock still governs the age limit, action references and frame fence.
        let mediaTime = local && allowControl ? now : frame.capturedAt
        guard buffered < 48_000, frame.capturedAt.isFinite, frame.capturedAt >= 0, frame.capturedAt <= now,
              now - frame.capturedAt <= 0.20 else { return }
        let direct = (local && allowControl) ? state.withLock({ closed ? nil : directReceiver }) : nil
        if let direct {
            let ref = Reference(sequence: frame.sequence, jpegSequence: frame.jpegSequence,
                                capturedAt: frame.capturedAt, content: frame.content, mapping: frame.mapping)
            state.withLock {
                guard !closed else { return }
                latestContent = frame.content
                latestMapping = frame.mapping
                references.removeAll { now - $0.capturedAt > referenceMaxAge }
                references.append(ref)
                if references.count > 600 { references.removeFirst(references.count - 600) }
            }
            if !send(["type": "frame", "session_epoch": epoch, "frame": frame.sequence,
                      "captured_at": frame.capturedAt,
                      "content": [frame.content.minX, frame.content.minY, frame.content.width, frame.content.height]]) {
                stop(.transport)
                return
            }
            if frame.sequence <= UInt32.max,
               direct.deliverZeroCopy(epoch: epoch, sequence: UInt32(frame.sequence), pixels: frame.pixels) {
                return
            }
            // Fall back to WebRTC H.264 if zero-copy was disabled or unavailable.
        }
        guard peer.publish(frame.pixels, atNanoseconds: Int64(mediaTime * 1_000_000_000)) else { return }
        if !local {
            if !toldProviderVideoIsLive {
                toldProviderVideoIsLive = true
                if !send(["type": "session.thinking.append", "event_id": UUID().uuidString,
                          "delegation_id": NSNull(), "content": ECUL10n.text("已开始共享一个应用的实时画面。")]) {
                    stop(.transport)
                }
            }
            return
        }
        guard allowControl else { return }
        if direct != nil { return }
        let ref = Reference(sequence: frame.sequence, jpegSequence: frame.jpegSequence,
                            capturedAt: frame.capturedAt, content: frame.content, mapping: frame.mapping)
        state.withLock {
            guard !closed else { return }
            latestContent = frame.content
            latestMapping = frame.mapping
            references.removeAll { now - $0.capturedAt > referenceMaxAge }
            references.append(ref)
            if references.count > 600 { references.removeFirst(references.count - 600) }
        }
        if !send(["type": "frame", "session_epoch": epoch, "frame": frame.sequence,
                  "captured_at": frame.capturedAt,
                  "content": [frame.content.minX, frame.content.minY, frame.content.width, frame.content.height]]) {
            stop(.transport)
        }
    }

    static func bitrateCap(buffered: UInt64, estimate: Double?, current: Int) -> Int {
        bitrateCeiling(buffered: buffered, estimate: estimate, current: current, maxRate: defaultRate)
    }

    static func bitrateCeiling(buffered: UInt64, estimate: Double?, current: Int, maxRate: Int) -> Int {
        if buffered > 24_000 { return minRate }
        guard buffered < 4_000 else { return current }
        let cap = max(minRate, maxRate)
        guard let estimate, estimate.isFinite, estimate > 0 else { return cap }
        let ceiling = max(Double(minRate), min(Double(cap), estimate * 0.8))
        // WebRTC's own congestion controller governs pacing below this cap.
        // Apply hysteresis so a single statistics sample cannot cause oscillation.
        if ceiling < Double(current) * 0.85 || ceiling > Double(current) * 1.15 {
            return Int(ceiling)
        }
        return current
    }

    private func receive(_ bytes: Data) {
        guard let object = try? JSONSerialization.jsonObject(with: bytes) as? [String: Any],
              let type = object["type"] as? String else { return }
        if !local {
            let preview = String(decoding: bytes.prefix(240), as: UTF8.self)
            onDiagnostic?("datachannel_\(type):\(preview)")
            if type == "session.started" {
                let ready = state.withLock {
                    guard !closed, !providerStarted else { return false }
                    providerStarted = true
                    return channelReady && signaled
                }
                if ready { readyEvent() }
            } else if type == "session.closed" || type == "error" { stop(.transport) }
            return
        }
        guard object["session_epoch"] as? String == epoch, isActive else { return }
        if type == "stop" {
            stop(.user)
            return
        }
        guard type == "action", allowControl,
              let action = try? JSONDecoder().decode(VideoControlRequest.self, from: bytes),
              (1...VideoControlRequest.maxID).contains(action.id),
              (1...8).contains(action.steps.count) else { return }
        let now = clock.now()
        let (reference, status) = state.withLock { () -> (Reference?, String) in
            guard !closed else { return (nil, "closed") }
            guard action.id > lastID else { return (nil, "duplicate") }
            lastID = action.id
            guard pendingAction == nil else { return (nil, "busy") }
            guard let reference = references.first(where: {
                $0.sequence == action.frame && now - $0.capturedAt <= referenceMaxAge &&
                    $0.content == latestContent && $0.mapping == latestMapping
            }) else { return (nil, "stale_frame") }
            pendingAction = action.id
            completion = RealtimeExecutionBoundary(expected: action.steps.count)
            return (reference, "")
        }
        guard let reference else {
            report(action.id, ok: false, status: status)
            return
        }
        onEvent(.action(action, reference))
        mediaQueue.asyncAfter(deadline: .now() + 65) { [weak self] in
            guard let self, self.state.withLock({ self.pendingAction == action.id }) else { return }
            self.stop(.transport)
        }
    }

    private func send(_ object: [String: Any]) -> Bool {
        guard state.withLock({ !closed }), let data = try? JSONSerialization.data(withJSONObject: object) else { return false }
        return peer.sendMessage(data)
    }

    func controlReady() -> Bool {
        send(["type": "ready", "session_epoch": epoch, "control": true])
    }

    func setVideoBitrateCap(_ bps: Int32) {
        rate = Int(bps)
        peer.setBitrateLimit(bps)
    }

    /// Only one control action may be in flight. Count completions from this
    /// session's authenticated video commands, including the last step of a drag.
    func noteExecutedCommand(epoch: String, buttonPresentation: Bool = false, axPressAt: Double? = nil) {
        state.withLock {
            guard self.epoch == epoch, !closed, pendingAction != nil else { return }
            completion.finished(at: clock.now(), buttonPresentation: buttonPresentation, axPressAt: axPressAt)
        }
    }

    /// Both captured_at and capture_after use this publisher's SessionClock. Transport
    /// arrival timestamps cannot tell whether a frame was already in the encoder.
    @discardableResult
    func complete(_ id: Int, ok: Bool, status: String) -> Double? {
        let boundary = state.withLock { () -> Double? in
            guard !closed, pendingAction == id else { return nil }
            pendingAction = nil
            // A frame captured after the last command but before the hub's ACK
            // may already be in flight. Use it only after the ACK verifies all
            // steps. On ambiguity or rejection always require a fresh sample.
            return completion.boundary(ok: ok, resultAt: clock.now())
        }
        guard let boundary else { return nil }
        return report(id, ok: ok, status: status, after: boundary)
    }

    @discardableResult
    private func report(_ id: Int, ok: Bool, status: String, after: Double? = nil) -> Double? {
        let boundary = after ?? clock.now()
        guard send(["type": "result", "session_epoch": epoch, "id": id, "ok": ok,
                    "status": status, "capture_after": boundary]) else {
            stop(.transport)
            return nil
        }
        return boundary
    }

    func stop(_ reason: ScreenVideoFeed.End) {
        var direct: LocalVideoReceiver?
        let changed = state.withLock {
            guard !closed else { return false }
            closed = true
            direct = directReceiver
            directReceiver = nil
            references.removeAll()
            pendingAction = nil
            return true
        }
        guard changed else { return }
        direct?.revokeZeroCopy(epoch: epoch)
        peer.revoke()
        peer.onReady = nil
        peer.onMessage = nil
        peer.onEnded = nil
        feed.end(reason)
        http.invalidateAndCancel()
        // Some WebRTC callbacks run on its signaling thread: close elsewhere.
        mediaQueue.async { [peer] in peer.close() }
        onEvent(.ended(reason))
    }
}
#endif
