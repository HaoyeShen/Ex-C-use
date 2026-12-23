import Foundation
import ArchiveCore

/// One WebSocket to the brain (`/v1/session`). Text frames are JSON
/// envelopes, binary frames are media. Callbacks arrive on the main queue.
public final class BrainConnection: NSObject, URLSessionWebSocketDelegate {
    public let url: URL
    public var onEvent: ((Envelope) -> Void)?
    public var onMedia: ((MediaFrame) -> Void)?
    public var onOpen: (() -> Void)?
    public var onClose: ((String) -> Void)?
    var task: URLSessionWebSocketTask?
    private var session: URLSession?
    private var closedManually = false
    public private(set) var isOpen = false
    public private(set) var sentFrames = 0
    public private(set) var sentEvents = 0

    public init(url: URL) { self.url = url }

    public func connect() {
        closedManually = false
        session?.invalidateAndCancel()
        let wsSession = URLSession(configuration: .ephemeral, delegate: self, delegateQueue: nil)
        session = wsSession
        let t = wsSession.webSocketTask(with: url)
        t.maximumMessageSize = 16 << 20
        task = t
        t.resume()
        receive(for: t)
    }

    public func close() {
        closedManually = true
        onEvent = nil
        onMedia = nil
        onOpen = nil
        onClose = nil
        let active = task
        task = nil
        isOpen = false
        active?.cancel(with: .normalClosure, reason: nil)
        session?.invalidateAndCancel()
        session = nil
    }

    /// Tests read outgoing events here (no socket needed).
    var sentTap: ((Envelope) -> Void)?

    public func send(_ env: Envelope) {
        guard let text = try? env.encoded() else { return }
        sentEvents += 1
        sentTap?(env)
        guard let active = task, !closedManually else { return }
        active.send(.string(text)) { [weak self, weak active] err in
            guard let self, let active else { return }
            if let err { self.closed(err.localizedDescription, from: active, prefix: "send failed: ") }
        }
    }

    public func send(media: MediaFrame) {
        sentFrames += 1
        guard let active = task, !closedManually else { return }
        active.send(.data(media.encoded())) { [weak self, weak active] err in
            guard let self, let active else { return }
            if let err { self.closed(err.localizedDescription, from: active, prefix: "send failed: ") }
        }
    }

    func receive(for active: URLSessionWebSocketTask) {
        active.receive { [weak self, weak active] result in
            guard let self, let active else { return }
            switch result {
            case .failure(let e):
                self.closed(e.localizedDescription, from: active)
            case .success(let msg):
                guard !self.closedManually, self.task === active else { return }
                if case .string(let s) = msg, let env = try? Envelope.decode(s) {
                    DispatchQueue.main.async { self.onEvent?(env) }
                } else if case .data(let d) = msg, let m = try? MediaFrame.decode(d) {
                    DispatchQueue.main.async { self.onMedia?(m) }
                }
                self.receive(for: active)
            }
        }
    }

    func closed(_ why: String, from origin: URLSessionWebSocketTask? = nil, prefix: String = "") {
        guard !closedManually else { return }
        if let origin, task !== origin { return }
        guard isOpen || task != nil else { return }
        isOpen = false
        task = nil
        session?.invalidateAndCancel()
        session = nil
        let handler = onClose
        DispatchQueue.main.async { handler?(prefix + why) }
    }

    public func urlSession(_ session: URLSession, webSocketTask: URLSessionWebSocketTask, didOpenWithProtocol protocol: String?) {
        guard !closedManually, task === webSocketTask else { return }
        isOpen = true
        let handler = onOpen
        DispatchQueue.main.async { handler?() }
    }

    public func urlSession(_ session: URLSession, webSocketTask: URLSessionWebSocketTask,
                           didCloseWith closeCode: URLSessionWebSocketTask.CloseCode, reason: Data?)
    {
        let r = reason.map { String(decoding: $0, as: UTF8.self) } ?? ""
        closed("closed (\(closeCode.rawValue))\(r.isEmpty ? "" : ": " + r)", from: webSocketTask)
    }
}
