import ApplicationServices
import CoreGraphics
import Foundation
import ArchiveCore

/// Where OS events go.
public enum PostTarget: Hashable, Sendable {
    /// The HID event stream (drive mode): moves the real pointer.
    case system
    /// One process (background mode): the real pointer does not move.
    case process(pid_t)
}

public protocol EventPoster: AnyObject {
    func post(_ e: OSEvent, to target: PostTarget) throws
}

public enum PostError: Error, CustomStringConvertible, Equatable {
    case createFailed(String)
    case noPostAccess
    case noMatchingWindow
    case unsupportedWindowCoordinates
    public var description: String {
        switch self {
        case .createFailed(let k): return "could not create \(k) event"
        case .noPostAccess: return "no permission to post events (Accessibility)"
        case .noMatchingWindow: return "stale_target: no visible target window at this point"
        case .unsupportedWindowCoordinates: return "window coordinates unavailable: choose an accessibility button"
        }
    }
}

/// Records events instead of posting them (dry-run and tests).
public final class RecordingPoster: EventPoster {
    public private(set) var log: [(OSEvent, PostTarget)] = []
    public init() {}
    public func post(_ e: OSEvent, to target: PostTarget) throws { log.append((e, target)) }
    public func clear() { log.removeAll() }
}

/// Builds CGEvents tagged with `ExCUse.eventTag` and posts them.
public final class CGEventPoster: EventPoster {
    let source: CGEventSource?
    /// Last position we sent to each target, used for button events without coordinates.
    var lastPoint: [PostTarget: CGPoint] = [:]

    public init() {
        source = CGEventSource(stateID: .privateState)
        source?.userData = ExCUse.eventTag
        // Let our events through right after real user input.
        source?.localEventsSuppressionInterval = 0
    }

    public static var canPost: Bool { CGPreflightPostEventAccess() }

    var gameMode = false
    private var mouseNumber = 0
    private var pressTime: [PostTarget:Double] = [:]
    private var pressedWindow: [PostTarget:ProcessMouse.Hit] = [:]

    public static func windowID(pid: pid_t, at p: CGPoint) -> CGWindowID? {
        ProcessMouse.hit(pid:pid,point:p)?.number
    }

    func tag(_ ev: CGEvent, flags: UInt64) {
        ev.setIntegerValueField(.eventSourceUserData, value: ExCUse.eventTag)
        ev.flags = CGEventFlags(rawValue: flags)
    }

    func deliver(_ ev: CGEvent, _ target: PostTarget) {
        switch target {
        case .system: ev.post(tap: .cghidEventTap)
        case .process(let pid): ev.postToPid(pid)
        }
    }

    func mouseTypes(_ b: MouseButton) -> (down: CGEventType, up: CGEventType, drag: CGEventType, cg: CGMouseButton) {
        switch b {
        case .left: return (.leftMouseDown, .leftMouseUp, .leftMouseDragged, .left)
        case .right: return (.rightMouseDown, .rightMouseUp, .rightMouseDragged, .right)
        case .middle: return (.otherMouseDown, .otherMouseUp, .otherMouseDragged, .center)
        }
    }

    func currentPoint(_ target: PostTarget) -> CGPoint {
        if let p = lastPoint[target] { return p }
        return CGEvent(source: nil)?.location ?? .zero
    }

    private var downStrokes: [String: KeyStroke] = [:]

    public func post(_ e: OSEvent, to target: PostTarget) throws {
        try post(e, to: target, dragWindow: nil)
    }

    func post(_ e: OSEvent, to target: PostTarget, dragWindow: ProcessMouse.Hit?,
              videoButton: Bool = false) throws {
        let point = (e.x != nil && e.y != nil) ? CGPoint(x: e.x!, y: e.y!) : currentPoint(target)
        switch e.kind {
        case .sleep:
            if e.ms > 0 { usleep(useconds_t(e.ms) * 1000) }
        case .mouseMove, .mouseDown, .mouseUp, .mouseDrag:
            let t = mouseTypes(e.button)
            let type: CGEventType
            switch e.kind {
            case .mouseMove: type = .mouseMoved
            case .mouseDown: type = t.down
            case .mouseUp: type = t.up
            default: type = t.drag
            }
            // Click dwell is strictly for clicks. A drag has its own planner
            // and must never inherit a hidden delay from mouse-up.
            if e.kind == .mouseDrag { pressTime[target] = nil }
            if e.kind == .mouseUp, let began = pressTime[target] {
                // Only a verified app-local push button uses the short
                // interval. General clicks and game inputs keep their timing.
                let dwell = videoButton ? 1.0 / 240 : (gameMode ? 0.017 : 0.026)
                let remaining = dwell - (ProcessInfo.processInfo.systemUptime - began)
                if remaining > 0 { usleep(useconds_t(min(dwell,remaining)*1_000_000)) }
            }
            if e.kind == .mouseDown { mouseNumber = mouseNumber % 30000 + 1 }
            let ev: CGEvent
            switch target {
            case .process(let pid):
                let continuation = e.kind == .mouseDrag || e.kind == .mouseUp
                let bound = continuation ? pressedWindow[target] : dragWindow
                guard let hit = bound ?? ProcessMouse.hit(pid:pid,point:point) else {
                    throw PostError.noMatchingWindow
                }
                ev = try ProcessMouse.make(e,type:type,point:point,hit:hit,number:mouseNumber)
                if e.kind == .mouseDown { pressedWindow[target] = hit }
            case .system:
                guard let mouse = CGEvent(mouseEventSource: source, mouseType: type,
                                          mouseCursorPosition: point, mouseButton: t.cg) else {
                    throw PostError.createFailed(e.kind.rawValue)
                }
                ev = mouse
            }
            if e.kind == .mouseDown || e.kind == .mouseUp {
                ev.setIntegerValueField(.mouseEventClickState, value: Int64(e.clickState))
                ev.setIntegerValueField(.mouseEventNumber, value: Int64(mouseNumber))
            }
            if e.kind == .mouseDown { pressTime[target] = ProcessInfo.processInfo.systemUptime }
            if e.kind == .mouseUp { pressedWindow[target] = nil; pressTime[target] = nil }
            tag(ev, flags: e.flags)
            deliver(ev, target)
            lastPoint[target] = point
        case .keyDown, .keyUp:
            // Character keys follow the user's layout (AZERTY code 0 is "q").
            guard let key = e.key, let stroke = downStrokes[key] ?? KeyboardLayout.shared.resolveStroke(key),
                let ev = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(stroke.code), keyDown: e.kind == .keyDown)
            else { throw PostError.createFailed(e.kind.rawValue) }
            tag(ev, flags: e.flags | stroke.flags)
            deliver(ev, target)
            downStrokes[key] = e.kind == .keyDown ? stroke : nil
        case .unicode:
            let units = Array((e.text ?? "").utf16)
            for down in [true, false] {
                guard let ev = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: down) else {
                    throw PostError.createFailed("unicode")
                }
                units.withUnsafeBufferPointer { ev.keyboardSetUnicodeString(stringLength: units.count, unicodeString: $0.baseAddress) }
                tag(ev, flags: e.flags)
                deliver(ev, target)
            }
        case .scroll:
            guard let ev = CGEvent(scrollWheelEvent2Source: source, units: .line, wheelCount: 2, wheel1: Int32(e.dy), wheel2: Int32(e.dx), wheel3: 0) else {
                throw PostError.createFailed("scroll")
            }
            ev.location = point
            tag(ev, flags: e.flags)
            deliver(ev, target)
        }
    }
}
