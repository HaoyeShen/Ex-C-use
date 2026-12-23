#if canImport(ECUWebRTC)
import ArchiveCore
import CoreVideo
import ECUWebRTC
import Foundation
import Network

/// A one-session reference receiver for local model adapters and fixtures.
public final class LocalVideoReceiver: @unchecked Sendable {
    private final class WeakBox: @unchecked Sendable {
        weak var value: LocalVideoReceiver?
        init(_ value: LocalVideoReceiver) { self.value = value }
    }
    private static let registryLock = NSLock()
    private static var registry: [String: WeakBox] = [:]

    static func loopbackReceiver(for path: String) -> LocalVideoReceiver? {
        registryLock.withLock { registry[path]?.value }
    }

    private static let maxHeader = 8_192
    private static let maxBody = 128_000
    private let queue = DispatchQueue(label: "ex_c_use.video.receiver", qos: .userInitiated)
    private let listener: NWListener
    private let peer: ECURTCPeer
    private let path = "/offer/" + UUID().uuidString
    private var offered = false
    private var connection: NWConnection?
    private var bytes = Data()

    /// Allows same-process `local && allowControl` loopback sessions to hand off
    /// IOSurface-backed pixel buffers directly without H.264 encode/decode overhead.
    /// Remote and cross-process sessions always use WebRTC H.264.
    public var allowZeroCopy: Bool = true
    public var onListening: ((URL) -> Void)?
    public var onMessage: ((Data) -> Void)?
    public var onDecodedSequence: ((UInt32) -> Void)?
    public var onVideo: ((CVPixelBuffer) -> Void)?
    /// Emits when a decoded video pixel buffer matches its watermarked sequence at the same timestamp.
    public var onMatchedVideo: ((UInt32, CVPixelBuffer) -> Void)?
    public var onEnded: (() -> Void)?
    private var pendingFrames: [(timestamp: Int64, pixels: CVPixelBuffer)] = []
    private var activeEpoch: String?
    private var canvas: RealtimeVideoCanvas?
    private var stopped = false
    private var revokedEpochs: Set<String> = []
    private let frameLock = NSLock()

    public init?() {
        let parameters = NWParameters.tcp
        parameters.requiredLocalEndpoint = .hostPort(host: "127.0.0.1", port: .any)
        guard let listener = try? NWListener(using: parameters),
              let peer = ECURTCPeer(loopbackOnly: true, publisher: false, audio: false, label: "ecu-control") else { return nil }
        self.listener = listener
        self.peer = peer
        listener.stateUpdateHandler = { [weak self] state in
            guard let self else { return }
            if case .ready = state, let port = self.listener.port,
               let address = URL(string: "http://127.0.0.1:\(port.rawValue)\(self.path)") {
                self.onListening?(address)
            } else if case .failed = state {
                self.onEnded?()
            }
        }
        listener.newConnectionHandler = { [weak self] connection in
            guard let self, !self.offered, self.connection == nil else { connection.cancel(); return }
            self.connection = connection
            self.bytes = Data()
            connection.start(queue: self.queue)
            self.read(connection)
            self.queue.asyncAfter(deadline: .now() + 11) { [weak self, weak connection] in
                guard let self, let connection, self.connection === connection else { return }
                self.finish(connection)
            }
        }
        peer.onMessage = { [weak self] data in self?.onMessage?(data) }
        peer.onFrame = { [weak self] pixels, ts in
            guard let self else { return }
            let accepted = self.frameLock.withLock {
                guard self.activeEpoch != nil, self.canvas?.matches(pixels) == true else { return false }
                self.pendingFrames.append((ts, pixels))
                if self.pendingFrames.count > 12 { self.pendingFrames.removeFirst(self.pendingFrames.count - 12) }
                return true
            }
            if accepted { self.onVideo?(pixels) }
        }
        peer.onFrameSequence = { [weak self] sequence, ts in
            guard let self else { return }
            let matched = self.frameLock.withLock { () -> CVPixelBuffer? in
                if let idx = self.pendingFrames.lastIndex(where: { $0.timestamp == ts }) {
                    let pb = self.pendingFrames[idx].pixels
                    self.pendingFrames.removeFirst(idx + 1)
                    return pb
                }
                return nil
            }
            guard let matched else { return }
            self.onDecodedSequence?(sequence)
            self.onMatchedVideo?(sequence, matched)
        }
        peer.onEnded = { [weak self] in self?.onEnded?() }
        Self.registryLock.withLock { Self.registry[self.path] = WeakBox(self) }
    }

    deinit {
        _ = Self.registryLock.withLock { Self.registry.removeValue(forKey: path) }
    }

    func deliverZeroCopy(epoch: String, sequence: UInt32, pixels: CVPixelBuffer) -> Bool {
        guard allowZeroCopy, sequence > 0 else { return false }
        let allowed = frameLock.withLock {
            activeEpoch == epoch && !revokedEpochs.contains(epoch) && canvas?.matches(pixels) == true
        }
        guard allowed else { return false }
        onVideo?(pixels)
        onDecodedSequence?(sequence)
        onMatchedVideo?(sequence, pixels)
        return true
    }

    func revokeZeroCopy(epoch: String) {
        frameLock.withLock {
            revokedEpochs.insert(epoch)
            if activeEpoch == epoch { activeEpoch = nil }
            pendingFrames.removeAll()
        }
    }

    public func start() { listener.start(queue: queue) }

    public func stop() {
        _ = Self.registryLock.withLock { Self.registry.removeValue(forKey: path) }
        frameLock.withLock {
            stopped = true
            if let activeEpoch { revokedEpochs.insert(activeEpoch) }
            activeEpoch = nil
            pendingFrames.removeAll()
        }
        peer.revoke()
        queue.async { [self] in
            listener.cancel()
            connection?.cancel()
            connection = nil
            peer.close()
        }
    }

    @discardableResult
    public func send(_ data: Data) -> Bool { peer.sendMessage(data) }

    private func finish(_ conn: NWConnection) {
        guard connection === conn else { return }
        connection = nil
        bytes = Data()
        conn.cancel()
    }

    private func reply(_ conn: NWConnection, status: String, body: Data = Data()) {
        var response = Data(("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\n" +
                             "Content-Length: \(body.count)\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n").utf8)
        response.append(body)
        conn.send(content: response, completion: .contentProcessed { [weak self] _ in self?.finish(conn) })
    }

    private func read(_ conn: NWConnection) {
        conn.receive(minimumIncompleteLength: 1, maximumLength: 16_384) { [weak self] data, _, complete, error in
            guard let self, self.connection === conn else { return }
            guard error == nil, let data, !data.isEmpty else { self.finish(conn); return }
            self.bytes.append(data)
            if self.parse(conn) { return }
            if complete { self.finish(conn) } else { self.read(conn) }
        }
    }

    /// Handles only the one HTTP request used by WPin, with a bounded body
    /// and an unguessable endpoint printed by the process that requested it.
    private func parse(_ conn: NWConnection) -> Bool {
        let bad = "400 Bad Request"
        guard let marker = bytes.range(of: Data([13, 10, 13, 10])) else {
            if bytes.count <= Self.maxHeader { return false }
            reply(conn, status: bad)
            return true
        }
        guard marker.lowerBound <= Self.maxHeader, let head = String(data: bytes[..<marker.lowerBound], encoding: .ascii)
        else { reply(conn, status: bad); return true }
        let lines = head.components(separatedBy: "\r\n")
        guard lines.first == "POST \(path) HTTP/1.1" else { reply(conn, status: "404 Not Found"); return true }
        var headers: [String: String] = [:]
        for line in lines.dropFirst() {
            let parts = line.split(separator: ":", maxSplits: 1)
            guard parts.count == 2, headers[parts[0].lowercased()] == nil else { reply(conn, status: bad); return true }
            headers[parts[0].lowercased()] = parts[1].trimmingCharacters(in: .whitespaces)
        }
        guard headers["origin"] == nil, headers["transfer-encoding"] == nil,
              headers["content-type"] == "application/json",
              let rawLength = headers["content-length"], let length = Int(rawLength), (1...Self.maxBody).contains(length)
        else { reply(conn, status: bad); return true }
        let body = bytes[marker.upperBound...]
        if body.count < length { return false }
        guard body.count == length,
              let object = try? JSONSerialization.jsonObject(with: body) as? [String: Any],
              object["protocol"] as? String == "ecu-video/1", let epoch = object["session_epoch"] as? String,
              UUID(uuidString: epoch) != nil, let offer = object["sdp"] as? String,
              let canvas = RealtimeVideoCanvas(signal: object["video_canvas"]),
              peer.expectVideo(width: canvas.width, height: canvas.height) else {
            reply(conn, status: bad)
            return true
        }
        offered = true
        let negotiated = frameLock.withLock { () -> Bool? in
            guard !stopped, !revokedEpochs.contains(epoch) else { return nil }
            activeEpoch = epoch
            self.canvas = canvas
            return allowZeroCopy
        }
        guard let acceptZeroCopy = negotiated else { finish(conn); return true }
        peer.makeAnswer(offer) { [weak self, weak conn] answer, _ in
            guard let self, let conn else { return }
            self.queue.async {
                guard self.connection === conn else { return }
                guard let answer, let response = try? JSONSerialization.data(withJSONObject: [
                    "protocol": "ecu-video/1", "session_epoch": epoch, "sdp": answer,
                    "zero_copy": acceptZeroCopy, "video_canvas": canvas.dimensions,
                ]) else {
                    self.reply(conn, status: "422 Unprocessable Content")
                    return
                }
                self.reply(conn, status: "200 OK", body: response)
            }
        }
        return true
    }
}
#endif
