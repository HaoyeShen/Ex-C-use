import AppKit
import ApplicationServices
import Foundation
import ArchiveCore

/// What happened when one command ran.
public struct ExecOutcome: Sendable {
    var submittedAt:Double?=nil
    var needsButtonPresentation = false
    public var ok: Bool
    public var error: String?
    /// How it was done: "ax-press", "ax-focus", "ax-insert", "ax-value", "ax-confirm", "pid-events",
    /// "hid-events", "dry-run", "virtual", "noop".
    public var via: String
    /// Session-clock time when the OS event (or AX call) was issued.
    public var postedAt: Double?
    /// AX read-back and other facts for `computer.command.results.observed`.
    public var observed: [String: String]
    /// The OS events this command maps to (always filled, also in dry-run).
    public var planned: [OSEvent]
    /// Global point the companion should fly to, if any.
    public var cursor: CGPoint?
    /// For the user only (client log, pill), never sent to the brain: may
    /// name other apps, e.g. "Blocked by Slack".
    public var localNote: String?
    /// `point #N`: the element's frame now (global points), for the overlay.
    /// Local only, never sent.
    public var area: CGRect?

    public init(ok: Bool, error: String? = nil, via: String, postedAt: Double? = nil, observed: [String: String] = [:],
                planned: [OSEvent] = [], cursor: CGPoint? = nil)
    {
        self.ok = ok
        self.error = error
        self.via = via
        self.postedAt = postedAt
        self.observed = observed
        self.planned = planned
        self.cursor = cursor
    }

    public var observedJSON: JSONValue {
        var o: [String: JSONValue] = ["via": .string(via)]
        for (k, v) in observed { o[k] = .string(v) }
        return .object(o)
    }
}

/// Runs parsed commands in one of three modes.
///
/// * dry-run: plans OS events, posts nothing.
/// * background: AX first (press, focus, insert text, confirm), else
///   `CGEventPostToPid` to the target app; the real pointer never moves.
/// * drive: real `CGEventPost` to the HID stream (moves the pointer).
///
/// Tracks held keys and buttons and releases them on stop, NACK or crash.
/// Every posted event carries `ExCUse.eventTag`.
public final class Executor {
    public var mode: InputMode
    // Only between commands on the serial input queue. A release must go
    // through the same path as its press. A later mode cannot borrow a PID,
    // selection or pointer position from a different target.
    func switchRoute(to next: InputMode) -> Bool {
        guard (mode == .background || mode == .drive),
              (next == .background || next == .drive) else { return false }
        if mode == next { return true }
        guard held.isEmpty else { return false }
        lastPID = nil
        keyPID = nil
        lastFocused = nil
        selectedAll = nil
        lastPoint = nil
        heldLock.withLock { pressOrigin = nil }
        mode = next
        return true
    }
    /// App name or bundle id to aim background input at; nil = the app under the point.
    public var targetApp: String?
    public let poster: EventPoster
    public let clock: SessionClock
    // Status snapshots run on main while the input queue may be adding a
    // key or moving a held button. Never share mutating Swift array storage.
    private let heldLock = NSLock()
    private var heldState = HeldState()
    private var pressOrigin: CGPoint?
    public var held: HeldState { heldLock.withLock { heldState } }
    /// Where the last posted pointer event went, and where the held mouse
    /// button went down (global points). A stop lets go there, not over
    /// whatever the pointer was dragged onto.
    var lastPoint: CGPoint?
    var onMotion: ((CGPoint, Bool) -> Void)?
    var onButtonChange: ((Bool) -> Void)?
    var responsive = false
    var requireCaptureBinding = false
    var cancelled:(() -> Bool)?
    struct Interrupted: Error {}
    public var pressedAt: CGPoint? { heldLock.withLock { pressOrigin } }
    /// Our own pid, never targeted.
    let ownPID = ProcessInfo.processInfo.processIdentifier
    /// Where the last pid-targeted command went (keyboard follows the last click).
    public private(set) var lastPID: pid_t?
    /// Background mode tries AX before events. Off = always CGEventPostToPid.
    public var preferAX = true
    /// OS events actually posted (not planned), for proofs and tests.
    public private(set) var postedCount = 0
    /// Element focused by the last background click, used by `type`.
    var lastFocused: AXNode?
    /// Only the next command can use a verified background Cmd+A.
    private(set) var selectedAll: SelectedAll?
    /// Drive mode with a target app refuses clicks that would land on another
    /// app's window. Sessions set this from the capture mode: on in Private
    /// mode, off when the whole screen is shared (the agent may act on any window).
    public var restrictClicksToTarget = true
    /// Drive mode with a target app: every on-screen window that can take the
    /// click now, front to back, marked when the target owns it; nil when the
    /// target is not running. Replaceable in tests.
    public lazy var windowStack: () -> [StackedWindow]? = { [unowned self] in
        guard let name = self.targetApp, let pid = Apps.find(name)?.processIdentifier else { return nil }
        guard let info = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] else {
            return []
        }
        let own = OwnWindows.snapshot()
        return Self.clickStack(info, target: pid, own: self.ownPID, ownClickThrough: own.clickThrough, ownTakingClicks: own.takingClicks)
    }

    /// The windows a HID click can land on, front to back, from
    /// CGWindowListCopyWindowInfo rows (already front to back, all layers):
    /// floating panels, banners, the Dock, menus and popovers count like any
    /// window, so another app's on top of the target blocks the point. Rows
    /// with alpha 0 are dropped. Wingpin's own windows are dropped only when
    /// they ignore mouse events (`ownClickThrough`, by window number), and
    /// the parts of those that still take clicks (`ownTakingClicks`, Quartz
    /// global points) go on top as blocking.
    static func clickStack(_ info: [[String: Any]], target pid: pid_t, own: pid_t,
                           ownClickThrough: Set<Int>, ownTakingClicks: [CGRect]) -> [StackedWindow] {
        var out = ownTakingClicks.map {
            StackedWindow(x: Double($0.minX), y: Double($0.minY), w: Double($0.width), h: Double($0.height),
                          isTarget: false, owner: "Wingpin", pid: own, layer: 1000)
        }
        for w in info {
            guard let b = w[kCGWindowBounds as String] as? [String: CGFloat] else { continue }
            if let a = (w[kCGWindowAlpha as String] as? NSNumber)?.doubleValue, a <= 0 { continue }
            let owner = (w[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value
            let layer = (w[kCGWindowLayer as String] as? NSNumber)?.intValue ?? 0
            if owner == own, let n = (w[kCGWindowNumber as String] as? NSNumber)?.intValue, ownClickThrough.contains(n) { continue }
            out.append(StackedWindow(x: Double(b["X"] ?? 0), y: Double(b["Y"] ?? 0), w: Double(b["Width"] ?? 0), h: Double(b["Height"] ?? 0),
                                     isTarget: owner == pid && owner != own, owner: w[kCGWindowOwnerName as String] as? String,
                                     pid: owner, layer: layer))
        }
        return out
    }
    /// The `off_target_window` error line for the brain, plus a note for the
    /// user only. Another app's name never goes to the brain or a model: the
    /// error says just "blocked by another app's window", and the owner's name
    /// (kCGWindowOwnerName; "Window Server" for the menu bar) goes into the
    /// local note for the client log and the pill.
    static func offTarget(app: String, blocker: StackedWindow?) -> (error: String, localNote: String?) {
        guard let blocker else {
            return ("off_target_window: that point is not on a visible part of \(app)'s windows (a gap or the border "
                + "around them); aim inside a visible part of the app", nil)
        }
        let name = blocker.owner.flatMap { $0.isEmpty ? nil : $0 }
        return ("off_target_window: blocked by another app's window", name.map { "Blocked by \($0)" } ?? "Blocked by another window")
    }

    /// The real pointer (Quartz points), where a press without a point lands.
    public var pointerLocation: () -> (x: Double, y: Double) = {
        let p = CGEvent(source: nil)?.location ?? .zero
        return (Double(p.x), Double(p.y))
    }

    /// System hit-test at a Quartz global point, returning the pid that
    /// actually receives mouse input there (used to distinguish a click-through
    /// system container window, such as the Dock's full-screen overlay, from
    /// a real occluding window). Replaceable in tests.
    public var hitTestPID: (CGPoint) -> pid_t? = { point in
        var element: AXUIElement?
        guard AXUIElementCopyElementAtPosition(AXUIElementCreateSystemWide(), Float(point.x), Float(point.y), &element) == .success,
              let element else { return nil }
        var pid: pid_t = 0
        guard AXUIElementGetPid(element, &pid) == .success, pid > 0 else { return nil }
        return pid
    }

    /// The frontmost app's pid: where drive-mode key events land.
    public var frontmostPID: () -> pid_t? = { Apps.frontmost?.processIdentifier }
    /// Private mode: the process instance capture is bound to (the app the
    /// user shares). The session sets it; nil falls back to the target app
    /// by name, taken once per command.
    public var boundTarget: () -> ProcessIdentity? = { nil }
    /// The process instance is still the one running under its pid.
    public var targetAlive: (ProcessIdentity) -> Bool = { ProcessIdentity.stillBound($0, current: ProcessIdentity.of($0.pid)) }

    /// Resolve the actual receiving process, never a partial display name.
    var bundleIDForPID: (pid_t) -> String? = { NSRunningApplication(processIdentifier: $0)?.bundleIdentifier }

    func keyTarget() -> ProcessIdentity? {
        if let bound = boundTarget() { return bound.pid == ownPID ? nil : bound }
        guard !requireCaptureBinding else { return nil }
        return targetApp.flatMap { Apps.find($0)?.processIdentifier }.flatMap { ProcessIdentity.of($0) }
    }

    struct TargetLeftFront: Error {}
    /// Keys refused before they are posted; `message` is the outcome's error.
    struct RefusedKeys: Error { let message: String }
    static let sessionChordRefused = "bad_command: system chord (lock, log out or Force Quit) is never sent"
    static let appOnlyChordRefused = "bad_command: system shortcut (app search, app switcher, screenshot, Dock, "
        + "VoiceOver or a focus key) is not sent while keys go only to the shared app"
    static let modifiedTypeRefused = "bad_command: text is not typed while cmd or control is held (it would run "
        + "shortcuts); release them first"
    /// Chords loginwindow handles even when posted to one process (control+cmd+q
    /// posted to one pid locked a Mac): refused in every acting mode.
    static let sessionChords: [Set<String>] = [
        ["control", "cmd", "q"], ["cmd", "shift", "q"], ["cmd", "option", "shift", "q"],
        ["cmd", "option", "escape"], ["cmd", "option", "shift", "escape"],
    ]
    /// System shortcuts refused where keys go only to the shared app (Private
    /// Drive, Background), whether or not posting to a process reaches the
    /// system: app search, the app switcher, screenshots, the Dock, VoiceOver
    /// and the keyboard focus keys (menu bar, Dock, status menus).
    static let appOnlyChords: [Set<String>] = [
        ["cmd", "space"], ["cmd", "option", "space"], ["cmd", "tab"], ["cmd", "shift", "tab"],
        ["cmd", "option", "d"], ["cmd", "f5"], ["cmd", "option", "f5"],
        ["control", "f2"], ["control", "f3"], ["control", "f8"],
    ] + ["3", "4", "5"].flatMap { k -> [Set<String>] in [["cmd", "shift", k], ["cmd", "shift", "control", k]] }
    /// The chord as compared: names normalized, right-hand modifiers as left,
    /// fn and globe dropped (only control, cmd, option, shift and the main key count).
    static func chordKeys(_ keys: [String]) -> Set<String> {
        Set(keys.compactMap { name in
            let k = Keys.normalize(name) ?? name.lowercased()
            let base = k.hasPrefix("right") && k != "right" ? String(k.dropFirst(5)) : k
            return base == "fn" || base == "globe" ? nil : base
        })
    }
    /// Why these keys down together are never sent, or nil.
    static func refusedChord(_ keys: [String], appOnly: Bool) -> String? {
        let set = chordKeys(keys)
        if sessionChords.contains(set) { return sessionChordRefused }
        return appOnly && appOnlyChords.contains(set) ? appOnlyChordRefused : nil
    }
    static func isSessionChord(_ keys: [String]) -> Bool { sessionChords.contains(chordKeys(keys)) }
    /// Keys go only to the shared app: Private Drive and Background.
    var keysStayInApp: Bool { mode == .background || (mode == .drive && targetApp != nil && restrictClicksToTarget) }
    /// cmd or control is down, so typed text would run shortcuts.
    var shortcutModifierHeld: Bool { !Self.chordKeys(held.keys).isDisjoint(with: ["cmd", "control"]) }
    static let shortcutFlags = (Keys.modifierFlags["cmd"] ?? 0) | (Keys.modifierFlags["control"] ?? 0)
    /// Private Drive: the shared app's pid once keys went to it.
    private(set) var keyPID: pid_t?
    static func isKey(_ e: OSEvent) -> Bool { e.kind == .keyDown || e.kind == .keyUp || e.kind == .unicode }
    static let keysOffTarget = "target_not_front: the shared app is not in front; keys would reach another app"
    static let targetChanged = "target_changed: the shared app left the front while typing; stopped and released held keys"
    /// How long drive mode waits for the target to come forward after a click.
    public var frontmostWait: Double = 0.5
    /// How long `axType` polls `AXValue` after an AX write returns success, so
    /// asynchronous AX trees (Chromium/Electron `contenteditable`) settle before
    /// falling back to key events (which would otherwise insert a duplicate copy).
    public var axTypeSettleTimeout: Double = 0.2
    var axTypeSleep: (useconds_t) -> Void = { usleep($0) }

    public init(mode: InputMode, targetApp: String? = nil, poster: EventPoster? = nil, clock: SessionClock = SessionClock()) {
        self.mode = mode
        self.targetApp = targetApp
        // Dry-run and Guide never get a poster that can reach the OS.
        self.poster = poster ?? (mode == .dryRun || mode == .guide ? RecordingPoster() : CGEventPoster())
        self.clock = clock
    }

    public var inputBackend: String {
        switch mode {
        case .dryRun, .guide: return "none"
        case .background: return "ax+pid"
        case .drive: return "cgevent"
        }
    }

    /// Guide mode's refusal, for every command that is not guide-safe.
    public static let guideRefusal = "guide_mode: Guide never acts; point, circle or say instead"

    // MARK: - Target resolution

    public func targetPID(at point: CGPoint?) -> pid_t? {
        if let name = targetApp {
            // Private capture already resolved the exact process. A cheap
            // pid/start-time check avoids enumerating running apps per key
            // and cannot select a different instance after a relaunch.
            if let bound=boundTarget() {
                return bound.pid != ownPID && targetAlive(bound) ? bound.pid:nil
            }
            if requireCaptureBinding {return nil}
            return Apps.find(name)?.processIdentifier
        }
        if let p = point, let pid = Apps.pidAt(p, excluding: [ownPID]) { return pid }
        if let last = lastPID { return last }
        if let f = Apps.frontmost?.processIdentifier, f != ownPID { return f }
        return nil
    }

    // MARK: - Execute

    /// Marks the time this executor acts, so nothing it posts can approve
    /// the confirmation pill.
    var injected = InjectedInput.shared

    public func execute(_ cmd: Command, mapping: Mapping?, dragHz: Int = 0) -> ExecOutcome {
        execute(cmd, mapping: mapping, dragHz: dragHz, videoClick: false)
    }

    func execute(_ cmd: Command, mapping: Mapping?, dragHz: Int, videoClick: Bool) -> ExecOutcome {
        injected.begin()
        defer { injected.end() }
        let selection = selectedAll
        selectedAll = nil
        // Guide never acts: refused before planning, so nothing is posted or held.
        if mode == .guide && !cmd.isGuideSafe {
            return ExecOutcome(ok: false, error: Self.guideRefusal, via: "none")
        }
        // Lock, log out and Force Quit chords: never, whatever the mode or the
        // path (AX, pid or HID), including keys held earlier. Where keys go only
        // to the shared app, no system shortcut either. Text typed while cmd or
        // control is held would be shortcuts too.
        if mode != .dryRun && mode != .guide {
            if case .press(let keys) = cmd, let why = Self.refusedChord(held.keys + keys, appOnly: keysStayInApp) {
                return ExecOutcome(ok: false, error: why, via: "none")
            }
            if case .type = cmd, shortcutModifierHeld {
                return ExecOutcome(ok: false, error: Self.modifiedTypeRefused, via: "none")
            }
        }
        if cmd.element != nil {  // only executeElement acts on table ids
            return ExecOutcome(ok: false, error: "bad_command: element commands need an element table", via: "none")
        }
        if case .open(let name) = cmd { return open(name) }
        // The picture travels with the wire command; the session calls copyPicture.
        if case .copyRegion = cmd { return copyPicture(nil) }
        var planHeld = held
        var planned: [OSEvent]
        do {
            planned = try EventPlanner.plan(cmd, mapping: mapping, held: &planHeld,
                                            responsive: responsive, dragHz: dragHz)
        } catch EventPlanner.PlanError.mouseHeld {
            return ExecOutcome(ok: false, error: "mouse_held: release mouse before clicking, scrolling or starting another drag", via: "none")
        } catch {
            return ExecOutcome(ok: false, error: "no_frame_mapping", via: "none")
        }
        // Use the point the agent planned and the gate checked. If the user
        // moved the real pointer away, require a fresh aim before pressing.
        // The native window check and HID event use this same exact point.
        if mode == .drive, case .holdMouse = cmd, !planned.isEmpty {
            let point = pointerLocation()
            if let lastPoint, hypot(point.x - lastPoint.x, point.y - lastPoint.y) > 2 {
                return ExecOutcome(ok: false, error: "stale_target", via: "none")
            }
            planned[0].x = lastPoint.map { Double($0.x) } ?? point.x
            planned[0].y = lastPoint.map { Double($0.y) } ?? point.y
        }
        let cursor: CGPoint? = cmd.point.flatMap { p in
            mapping.map { m in let g = m.toGlobal(Double(p.x), Double(p.y)); return CGPoint(x: g.x, y: g.y) }
        }
        if cmd.isShow {  // points and ink: the overlay draws them, in every mode
            return ExecOutcome(ok: true, via: "overlay", postedAt: clock.now(), cursor: cursor)
        }
        switch mode {
        case .guide:
            // Only guide-safe commands get here, and they plan no input
            // (a wait plans a sleep, which the session runs off this queue).
            return ExecOutcome(ok: true, via: "noop", postedAt: clock.now(), cursor: cursor)
        case .dryRun:
            heldLock.withLock { heldState = planHeld }
            for e in planned { try? poster.post(e, to: .system) }
            return ExecOutcome(ok: true, via: cmd.isMutating || cursor != nil ? "dry-run" : "noop", postedAt: clock.now(),
                               planned: planned, cursor: cursor)
        case .drive:
            // A release without a point (`release_mouse`) always goes through.
            if targetApp != nil, restrictClicksToTarget, planned.contains(where: { $0.kind == .mouseDown || $0.kind == .scroll || ($0.kind == .mouseUp && $0.x != nil) }) {
                // HID events land on the frontmost window under the point:
                // refuse any where that is not the target app's.
                guard let stack = windowStack() else {
                    return ExecOutcome(ok: false, error: "no_target_app", via: "none", planned: planned, cursor: cursor)
                }
                let expectedTargetPID = self.keyTarget()?.pid ?? self.targetApp.flatMap { Apps.find($0)?.processIdentifier }
                if let off = CaptureSource.offTarget(planned, stack: stack, pointer: pointerLocation(), passesThrough: { [self] w, p in
                    guard w.layer != 0, let blockerPID = w.pid, blockerPID != self.ownPID, let expectedTargetPID else { return false }
                    guard let actualPID = self.hitTestPID(CGPoint(x: p.x, y: p.y)) else { return false }
                    return actualPID != blockerPID && actualPID == expectedTargetPID
                }) {
                    let msg = Self.offTarget(app: targetApp ?? "the target app", blocker: off.blocker)
                    var out = ExecOutcome(ok: false, error: msg.error, via: "none", planned: planned, cursor: cursor)
                    out.localNote = msg.localNote
                    return out
                }
            }
            // Private mode: HID keys go to whatever app is in front, and focus
            // can move between the chunks of one long `type`. Each key down
            // and each typed chunk first checks the bound target is still the
            // frontmost app; on a change nothing more is typed and held keys
            // are let go. (Whole-display Drive acts on any app, as before.)
            // Keys go to the shared app's process, not the HID stream, so a
            // panel that takes keyboard focus while the app stays in front
            // (Spotlight, Alfred, the emoji picker) and system shortcuts
            // (screenshots) never get them. Clicks stay HID events.
            var keyGuard: (() -> Bool)?
            var keysTo: PostTarget?
            if targetApp != nil, restrictClicksToTarget {
                if planned.contains(where: { $0.kind == .keyDown || $0.kind == .unicode }) {
                    guard let target = keyTarget() else {
                        releaseAll()  // keys an earlier `hold` line left down
                        return ExecOutcome(ok: false, error: "no_target_app", via: "none", planned: planned, cursor: cursor)
                    }
                    // A click just before may still be bringing it forward: wait
                    // for the first key only, never once anything was typed.
                    guard waitFrontmost(target.pid), targetAlive(target) else {
                        releaseAll()
                        return ExecOutcome(ok: false, error: Self.keysOffTarget, via: "none", planned: planned, cursor: cursor)
                    }
                    keyGuard = { [unowned self] in
                        self.frontmostPID() == target.pid && self.targetAlive(target) &&
                            (!self.requireCaptureBinding || self.boundTarget() == target)
                    }
                    keyPID = target.pid
                }
                // A release goes where its key went down.
                keysTo = keyPID.map { .process($0) }
            }
            let t = clock.now()
            do {
                try postAll(planned, to: .system, keysTo: keysTo, beforeKey: keyGuard)
            } catch is TargetLeftFront {
                // Keys stop only on the pid path, so what went out went to the pid.
                return ExecOutcome(ok: false, error: Self.targetChanged, via: keysTo != nil ? "pid-events" : "hid-events",
                                   postedAt: t, planned: planned, cursor: cursor)
            } catch let refused as RefusedKeys {
                return ExecOutcome(ok: false, error: refused.message, via: "none", planned: planned, cursor: cursor)
            } catch {
                return ExecOutcome(ok: false, error: "\(error)", via: "hid-events", planned: planned, cursor: cursor)
            }
            // Keys posted to the shared app's process are not HID events.
            let via = planned.isEmpty ? "noop"
                : keysTo != nil && planned.allSatisfy({ Self.isKey($0) || $0.kind == .sleep }) ? "pid-events" : "hid-events"
            return ExecOutcome(ok: true, via: via, postedAt: t, planned: planned, cursor: cursor)
        case .background:
            return background(cmd, planned: planned, planHeld: planHeld, cursor: cursor, selection: selection, videoClick: videoClick)
        }
    }

    /// `beforeKey`: checked before each key down and unicode chunk; false
    /// stops the batch (held keys are released) with `TargetLeftFront`.
    /// `keysTo`: where key and unicode events go instead of `target`
    /// (Private Drive: the shared app's pid).
    func postAll(_ evs: [OSEvent], to target: PostTarget, keysTo: PostTarget? = nil,
                 videoButton: ProcessMouse.Hit? = nil, beforeKey: (() -> Bool)? = nil) throws {
        let dragging = evs.first?.kind == .mouseMove && evs.contains { $0.kind == .mouseDrag }
        do {
            // Pin only this drag to a single freshly hit-tested window. The
            // synthetic move must not redirect the press to a hover panel.
            var dragWindow: ProcessMouse.Hit?
            if responsive && dragging, poster is CGEventPoster, case .process(let pid) = target,
               let origin = ProcessMouse.dragOrigin(evs) {
                if cancelled?() == true { throw Interrupted() }
                guard let hit = ProcessMouse.hit(pid: pid, point: origin) else { throw PostError.noMatchingWindow }
                dragWindow = hit
            }
            var originLatency: Double = 0
            for (index, e) in evs.enumerated() {
                if cancelled?()==true {throw Interrupted()}
                if e.kind == .sleep, dragging, cancelled != nil, poster is CGEventPoster {
                    // Optional sampled input remains interruptible. A late
                    // wake-up must not add up across slices of a single wait.
                    let dwell = Double(e.ms) / 1000
                    // Only the sampled path has endpoint sleeps. On a cold
                    // target the first post can also stall the receiver's
                    // run loop. Allow for both queues after a slow post.
                    let extra = index == 2 ? Self.sampledDeliveryAllowance(originLatency) : 0
                    let due = clock.now() + dwell + extra
                    while true {
                        if cancelled?()==true {throw Interrupted()}
                        let left = due - clock.now()
                        if left <= 0 { break }
                        usleep(useconds_t(ceil(min(0.004, left)*1_000_000)))
                    }
                    continue
                }
                if let beforeKey, e.kind == .keyDown || e.kind == .unicode, !beforeKey() { throw TargetLeftFront() }
                // Lock, log out and Force Quit chords reach loginwindow even when
                // posted to one process: never, in any acting mode, however the
                // keys were held. Nor system shortcuts where keys stay in the
                // app, nor text while cmd or control is down.
                if e.kind == .keyDown, let key = e.key, let why = Self.refusedChord(held.keys + [key], appOnly: keysStayInApp) {
                    throw RefusedKeys(message: why)
                }
                if e.kind == .unicode, shortcutModifierHeld || e.flags & Self.shortcutFlags != 0 {
                    throw RefusedKeys(message: Self.modifiedTypeRefused)
                }
                if let videoButton, let mouse = poster as? CGEventPoster,
                   case .process = target, e.kind == .mouseDown || e.kind == .mouseUp {
                    try mouse.post(e, to: target, dragWindow: videoButton, videoButton: true)
                } else if index < 2, let dragWindow, let mouse = poster as? CGEventPoster {
                    if requireCaptureBinding, case .process(let pid) = target {
                        guard let id = boundTarget(), id.pid == pid, targetAlive(id) else { throw PostError.noMatchingWindow }
                    }
                    let before = clock.now()
                    try mouse.post(e, to: target, dragWindow: dragWindow)
                    originLatency += clock.now() - before
                } else {
                    try poster.post(e, to: Self.isKey(e) ? keysTo ?? target : target)
                }
                if e.kind != .sleep { postedCount += 1 }
                let at = e.x.flatMap { x in e.y.map { CGPoint(x: x, y: $0) } }
                // Track only events actually posted, including partial chords and drags.
                switch e.kind {
                case .keyDown:
                    heldLock.withLock {
                        if let key = e.key, !heldState.keys.contains(key) { heldState.keys.append(key) }
                    }
                case .keyUp: heldLock.withLock { heldState.keys.removeAll { $0 == e.key } }
                case .mouseDown:
                    heldLock.withLock {
                        heldState.button = e.button
                        pressOrigin = at ?? lastPoint
                    }
                    onButtonChange?(true)
                case .mouseUp:
                    heldLock.withLock {
                        heldState.button = nil
                        pressOrigin = nil
                    }
                    onButtonChange?(false)
                default: break
                }
                if let at {
                    lastPoint = at
                    if e.kind == .mouseDrag || (e.kind == .mouseMove && (dragging || evs.count==1)) {
                        onMotion?(at,dragging && e.kind == .mouseMove)
                    }
                }
            }
        } catch {
            releaseAll()
            throw error
        }
    }

    static func sampledDeliveryAllowance(_ latency: Double) -> Double {
        guard latency > 0.004 else { return 0 }
        return min(0.020, latency * 2 + 0.004)
    }

    /// Each guarded command authorizes a single mutation. Never retry a
    /// write, fall through to unbound typing, or infer Return from the URL.
    func guardedAddress(_ request: BrowserAddressGuard.Request, task: String, process: ProcessIdentity,
                        previous: BrowserAddressGuard.Pending?, probe: () -> BrowserAddressGuard.Focus?)
        -> (ExecOutcome, BrowserAddressGuard.Pending?) {
        let stale: (ExecOutcome, BrowserAddressGuard.Pending?) = (BrowserAddressGuard.stale, nil)
        func valid() -> Bool {
            guard mode == .background, requireCaptureBinding, preferAX, held.isEmpty,
                  boundTarget() == process, process.pid != ownPID, targetAlive(process),
                  let bundle = bundleIDForPID(process.pid), SecureFieldMask.chromiumBrowsers.contains(bundle)
            else { return false }
            return cancelled?() != true
        }
        lastFocused = nil
        selectedAll = nil
        guard valid(), !task.isEmpty,
              request.action == .fill || previous?.permits(request, task: task, process: process) == true,
              let focus = probe(), valid(), !focus.field.isSecure else { return stale }
        injected.begin()
        defer { injected.end() }
        switch request.action {
        case .fill:
            guard let attribute = focus.field.replacementAttribute, focus.accepts(request),
                  focus.stillFocused(), valid() else { return stale }
            let via = attribute == kAXValueAttribute ? "ax-value" : "ax-insert"
            let at = clock.now()
            // The renderer may publish the new AX value one IPC tick later.
            // Poll only the same native omnibox under the original focus
            // deadline. One write, exact bytes, no submission on uncertainty.
            guard focus.field.set(attribute, request.url),
                  waitForAXValue(focus.field, whileValid: { valid() && focus.stillFocused() },
                                 matching: { $0.utf8.elementsEqual(request.url.utf8) }) != nil else {
                return (ExecOutcome(ok: false, error: "interrupted", via: via, postedAt: at), nil)
            }
            lastPID = process.pid
            let pending = BrowserAddressGuard.Pending(task: task, process: process, fill: request, bar: focus.bar)
            return (ExecOutcome(ok: true, via: via, postedAt: at), pending)
        case .submit:
            var state = held
            guard previous?.bar.matches(focus.bar) == true,
                  let events = try? EventPlanner.plan(.press(keys: ["return"]), mapping: nil, held: &state)
            else { return stale }
            let at = clock.now()
            let count = postedCount
            lastPID = process.pid
            do {
                try postAll(events, to: .process(process.pid), beforeKey: {
                    valid() && focus.accepts(request) && focus.stillFocused() && valid()
                })
            } catch is TargetLeftFront where postedCount == count {
                return stale
            } catch is Interrupted where postedCount == count {
                return stale
            } catch {
                return (ExecOutcome(ok: false, error: "interrupted", via: "pid-events", postedAt: at), nil)
            }
            guard valid() else {
                return (ExecOutcome(ok: false, error: "interrupted", via: "pid-events", postedAt: at), nil)
            }
            return (ExecOutcome(ok: true, via: "pid-events", postedAt: at), nil)
        }
    }

    func background(_ cmd: Command, planned: [OSEvent], planHeld: HeldState, cursor: CGPoint?, selection: SelectedAll?,
                    videoClick: Bool = false) -> ExecOutcome {
        func fail(_ why: String) -> ExecOutcome { ExecOutcome(ok: false, error: why, via: "none", planned: planned, cursor: cursor) }

        switch cmd {
        case .say, .done, .note, .taskAdd, .taskActivate, .taskDone:
            return ExecOutcome(ok: true, via: "noop", postedAt: clock.now(), planned: planned)
        case .wait(let ms):
            usleep(useconds_t(max(0, ms)) * 1000)
            return ExecOutcome(ok: true, via: "noop", postedAt: clock.now(), planned: planned)
        case .inspect:
            guard let p = cursor, let pid = targetPID(at: p) else { return fail("no_target_app") }
            let node = AXNode.application(pid: pid).element(at: p)
            return ExecOutcome(ok: true, via: "ax-read", postedAt: clock.now(), observed: node?.summary ?? [:], planned: planned, cursor: cursor)
        default:
            break
        }

        guard let pid = targetPID(at: cursor), pid != ownPID else { return fail("no_target_app") }
        var keyGuard: (() -> Bool)?
        if requireCaptureBinding && planned.contains(where: { $0.kind == .keyDown || $0.kind == .unicode }) {
            guard let target = boundTarget(), target.pid == pid else { return fail("stale_target") }
            keyGuard = { [unowned self] in self.boundTarget() == target && self.targetAlive(target) }
        }
        if !held.isEmpty && lastPID != pid {
            releaseAll()
            return fail("target_changed")
        }
        // A shortcut such as Cmd+L can replace focus. Do not fall back to a
        // previously clicked page field if the new AX focus has not settled.
        if case .press = cmd { lastFocused = nil }
        lastPID = pid
        if let selection, case .type(let text) = cmd {
            return replaceSelection(selection, text: text, pid: pid, requested: nil, planned: planned)
        }
        lazy var app = AXNode.application(pid: pid)

        // AX first.
        switch preferAX ? cmd : .wait(ms: 0) {
        case .click(_, _, let button, let count) where button == .left && count == 1:
            if let p = cursor, let hit = app.elementOrDeepest(at: p) {
                if let out = axClick(hit, pid:pid, planned: planned, cursor: p, videoClick: videoClick && planHeld.isEmpty) { return out }
            }
        case .type(let text):
            if let out = axType(text, app: app, planned: planned, stillBound: keyGuard) { return out }
        case .press(let keys) where Self.isSelectAll(keys, held: planHeld):
            if let node = app.focused, node.pid == pid, node.isText, !node.isSecure {
                guard let process = ProcessIdentity.of(pid) else { return fail("stale_target") }
                return selectAll(field: AXTextField(node), pid: pid, planned: planned) { requested in
                    guard ProcessIdentity.stillBound(process, current: ProcessIdentity.of(pid)),
                          let focused = app.focused, focused.pid == pid, CFEqual(focused.element, node.element),
                          focused.isText, !focused.isSecure, focused.enabled else { return false }
                    return requested.map { CFEqual($0.element, focused.element) } ?? true
                }
            }
        case .press(let keys) where held.isEmpty && keys.count == 1 && (keys[0] == "return" || keys[0] == "escape"):
            // Chromium's AXConfirm can accept an omnibox suggestion without
            // navigating. Send the requested physical Return once, to this PID.
            // Never synthesize it from a URL or add it to a type command.
            if keys[0] == "return", let bundle = bundleIDForPID(pid),
               SecureFieldMask.chromiumBrowsers.contains(bundle) { break }
            if let out = axPress(keys[0], app: app, planned: planned, stillBound: keyGuard) { return out }
        default:
            break
        }

        // Fallback: events to the process; the real pointer stays put.
        let t = clock.now()
        let countBefore = postedCount
        do {
            try postAll(planned, to: .process(pid), beforeKey: keyGuard)
        } catch is TargetLeftFront {
            // Only an entirely unsent command can be retried as stale.
            return fail(postedCount == countBefore ? "stale_target" : "target_changed")
        } catch let refused as RefusedKeys {
            return fail(refused.message)
        } catch {
            return fail("\(error)")
        }
        var observed: [String: String] = ["pid": String(pid)]
        // Don't do six extra cross-process reads on pointer and key events.
        // Focus used by the safety gate is sampled separately in publishState.
        if case .type = cmd, let f = app.focused {
            observed.merge(f.summary, uniquingKeysWith: { a, _ in a })
        }
        return ExecOutcome(ok: true, via: planned.isEmpty ? "noop" : "pid-events", postedAt: t, observed: observed, planned: planned, cursor: cursor)
    }

    /// Resolve a label or icon inside a nested button. Remain inside the
    /// requested process and the clicked point. Never retry an ambiguous press.
    func axClick(_ hit: AXNode, pid: pid_t, planned: [OSEvent], cursor: CGPoint, videoClick: Bool = false) -> ExecOutcome? {
        var node: AXNode? = hit
        for _ in 0..<12 {
            guard let n=node else { break }
            guard n.pid == pid else { return ExecOutcome(ok:false,error:"off_target_element",via:"none") }
            let info = n.clickInfo, role = info.role
            if ["AXWindow","AXApplication","AXWebArea","AXScrollArea","AXMenuBar"].contains(role) { break }
            if let frame = info.frame, !frame.contains(cursor) { break }
            let text = AXNode.textRoles.contains(role)
            let actions = n.actions
            let offersPress = actions.contains(kAXPressAction)
            if (text || AXNode.pressRoles.contains(role) || offersPress) && !info.enabled {
                return ExecOutcome(ok:false,error:"element_disabled",via:"none")
            }
            if text {
                let t = clock.now()
                guard n.set(kAXFocusedAttribute, kCFBooleanTrue) else { return nil }
                let focused = AXNode.application(pid:pid).focused.map { CFEqual($0.element,n.element) } ?? false
                guard focused else { return nil }
                lastFocused = n
                var obs = n.summary
                obs["focused"] = "true"
                return ExecOutcome(ok:true,via:"ax-focus",postedAt:t,observed:obs,planned:planned,cursor:cursor)
            }
            if offersPress, let frame=info.frame, frame.contains(cursor) {
                if videoClick, CFEqual(hit.element, n.element), role == kAXButtonRole,
                   actions == [kAXPressAction],
                   let result = pressVideoButton(n, info: info, cursor: cursor, planned: planned) {
                    return result
                }
                // A custom control may advertise AXPress as AXGroup/AXImage.
                // Do not promote a non-interactive container to a random child.
                return pressOnce(n,cursor:cursor,planned:planned,summary:info.summary)
            }
            if AXNode.pressRoles.contains(role) { break }
            node = info.parent
        }
        return nil
    }

    static func videoButtonPlan(_ events: [OSEvent], point: CGPoint, button: CGRect, window: CGRect) -> Bool {
        // A plain, unmodified click in the interior of a fully visible button.
        guard button.width > 4, button.height > 4, window.contains(button),
              button.insetBy(dx: 2, dy: 2).contains(point),
              events.map(\.kind) == [.mouseMove, .mouseDown, .mouseUp] else { return false }
        return events.allSatisfy {
            $0.x == point.x && $0.y == point.y && $0.flags == 0 && $0.button == .left && $0.clickState == 1
        }
    }

    /// AXPress can hold the caller through AppKit's highlight animation.
    /// Only a coordinate click on a direct, plain push button may use its
    /// bound window instead. Element commands always perform their AX action.
    private func pressVideoButton(_ node: AXNode, info: AXNode.ClickInfo, cursor: CGPoint,
                                  planned: [OSEvent]) -> ExecOutcome? {
        guard mode == .background, requireCaptureBinding, poster is CGEventPoster,
              let parent = info.parent, parent.role == kAXWindowRole, parent.subrole == kAXStandardWindowSubrole,
              let bounds = parent.frame, let button = info.frame,
              Self.videoButtonPlan(planned, point: cursor, button: button, window: bounds),
              case .absent = SecureFieldMask.string(node.element, kAXSubroleAttribute),
              ProcessMouse.supportsBoundClicks else { return nil }
        let stale = ExecOutcome(ok: false, error: "stale_target", via: "none")
        guard let target = boundTarget(), target.pid == node.pid, parent.pid == target.pid,
              target.pid != ownPID, let hit = ProcessMouse.uniqueButtonWindow(pid: target.pid, at: cursor, frame: bounds)
        else { return stale }
        // Re-hit immediately before down. Do not send a hover that could
        // open a panel or deliver a follow-up AXPress if the outcome is unclear.
        guard cancelled?() != true, targetAlive(target), boundTarget() == target,
              let same = AXNode.application(pid: target.pid).elementOrDeepest(at: cursor),
              CFEqual(node.element, same.element), same.frame == button,
              same.attr(kAXEnabledAttribute) as? Bool == true,
              ProcessMouse.uniqueButtonWindow(pid: target.pid, at: cursor, frame: bounds) == hit,
              boundTarget() == target, targetAlive(target), cancelled?() != true else { return stale }
        let stamp = clock.now()
        let count = postedCount
        let pair = Array(planned.dropFirst())
        do {
            try postAll(pair, to: .process(target.pid), videoButton: hit)
            var out = ExecOutcome(ok: true, via: "pid-events", postedAt: stamp, observed: info.summary, planned: pair, cursor: cursor)
            out.needsButtonPresentation = true
            return out
        } catch {
            let posted = postedCount != count
            return ExecOutcome(ok: false, error: posted ? "interrupted" : "stale_target",
                               via: posted ? "pid-events" : "none", planned: pair, cursor: cursor)
        }
    }

    func pressOnce(_ node:AXNode, cursor:CGPoint?, planned:[OSEvent], summary:[String:String]? = nil) -> ExecOutcome? {
        let t = clock.now()
        let status = AXUIElementPerformAction(node.element,kAXPressAction as CFString)
        switch status {
        case .success:
            return ExecOutcome(ok:true,via:"ax-press",postedAt:t,observed:summary ?? node.summary,planned:planned,cursor:cursor)
        case .actionUnsupported, .notImplemented:
            return nil // only an explicitly unsupported action may fall back
        case .invalidUIElement:
            return ExecOutcome(ok:false,error:"stale_target",via:"none")
        default:
            return ExecOutcome(ok:false,error:"press_unconfirmed: check the app before retrying",via:"ax-press",
                               observed:["status":String(status.rawValue)],cursor:cursor)
        }
    }

    /// Testable seam for `axType`: wraps the AX attributes of one focused text field.
    struct AXTextField {
        var isSecure: Bool
        var readValue: () -> String?
        var isSettable: (String) -> Bool
        var set: (String, String) -> Bool
        var summary: () -> [String: String]
        var readRange: () -> NSRange? = { nil }
        var safeToVerify: () -> Bool = { true }
        var isWebEditor: () -> Bool = { false }
        var setRange: (NSRange) -> Bool = { _ in false }
        var replacementAttribute: String? {
            [kAXSelectedTextAttribute, kAXValueAttribute].first(where: isSettable)
        }

        init(_ node: AXNode) {
            let role = node.role
            isSecure = AXSearch.isSecure(role: role, subrole: node.subrole)
            readValue = { node.value }
            isSettable = { node.isSettable($0) }
            set = { node.set($0, $1 as CFString) }
            // Never ask the target for the text a second time in the receipt.
            // The verified value below belongs to this exact focus generation.
            summary = { ["role": role] }
            safeToVerify = {
                guard case .value(let role) = SecureFieldMask.string(node.element, kAXRoleAttribute),
                      AXNode.textRoles.contains(role) else { return false }
                switch SecureFieldMask.string(node.element, kAXSubroleAttribute) {
                case .value(let subrole): return !AXSearch.isSecure(role: role, subrole: subrole)
                case .absent: return !AXSearch.isSecure(role: role, subrole: "")
                case .failed: return false
                }
            }
            // Only an actual multi-line web editor can report a phantom
            // paragraph terminator. The omnibox and single-line fields cannot.
            isWebEditor = {
                guard node.role == kAXTextAreaRole else { return false }
                var ancestor = node.parent
                for _ in 0..<10 {
                    guard let next = ancestor else { return false }
                    if next.role == "AXWebArea" { return true }
                    ancestor = next.parent
                }
                return false
            }
            readRange = {
                guard let raw = node.attr(kAXSelectedTextRangeAttribute), CFGetTypeID(raw) == AXValueGetTypeID() else { return nil }
                var r = CFRange()
                guard AXValueGetValue(raw as! AXValue, .cfRange, &r) else { return nil }
                return NSRange(location: r.location, length: r.length)
            }
            setRange = { range in
                var r = CFRange(location: range.location, length: range.length)
                guard let value = AXValueCreate(.cfRange, &r) else { return false }
                return node.set(kAXSelectedTextRangeAttribute, value)
            }
        }

        init(isSecure: Bool = false, readValue: @escaping () -> String?, isSettable: @escaping (String) -> Bool,
             set: @escaping (String, String) -> Bool, summary: @escaping () -> [String: String] = { ["role": "AXTextArea"] })
        {
            self.isSecure = isSecure
            self.readValue = readValue
            self.isSettable = isSettable
            self.set = set
            self.summary = summary
        }
    }

    struct SelectedAll {
        let pid: pid_t
        let field: AXTextField
        let matchesFocus: (AXNode?) -> Bool
        let range: NSRange
        let valueHash: Int  // detect edits without retaining the field's text
    }

    static func isSelectAll(_ keys: [String], held: HeldState) -> Bool {
        held.isEmpty && keys.count == 2 && keys.contains("a") && (keys.contains("cmd") || keys.contains("rightcmd"))
    }

    /// A background app can ignore posted shortcuts. Verify the selection
    /// in the field before acknowledging Cmd+A.
    func selectAll(field: AXTextField, pid: pid_t, planned: [OSEvent], matchesFocus: @escaping (AXNode?) -> Bool) -> ExecOutcome {
        selectedAll = nil
        let t = clock.now()
        guard !field.isSecure, matchesFocus(nil), field.safeToVerify(), let value = field.readValue() else {
            return ExecOutcome(ok: false, error: "stale_target", via: "none")
        }
        let range = NSRange(location: 0, length: value.utf16.count)
        guard field.isSettable(kAXSelectedTextRangeAttribute), field.setRange(range), field.readRange() == range else {
            return ExecOutcome(ok: false, error: "selection_unverified", via: "none")
        }
        selectedAll = SelectedAll(pid: pid, field: field, matchesFocus: matchesFocus, range: range, valueHash: value.hashValue)
        return ExecOutcome(ok: true, via: "ax-select-all", postedAt: t, planned: planned)
    }

    /// Refocusing can collapse the selection. Replace in place and check the
    /// whole result, even when the original text already matched.
    func replaceSelection(_ selection: SelectedAll, text: String, pid: pid_t, requested: AXNode?, planned: [OSEvent]) -> ExecOutcome {
        let field = selection.field
        guard mode == .background, preferAX, held.isEmpty, selection.pid == pid, selection.matchesFocus(requested),
              field.safeToVerify(), let value = field.readValue(), value.utf16.count == selection.range.length,
              value.hashValue == selection.valueHash, field.readRange() == selection.range else {
            return ExecOutcome(ok: false, error: "stale_target", via: "none")
        }
        guard let attribute = field.replacementAttribute else {
            // No write attempted. This differs from an unverified write.
            return ExecOutcome(ok: false, error: "replacement_unsupported", via: "none")
        }
        return replaceAll(in: field, attribute: attribute, before: value, with: text, planned: planned) {
            selection.matchesFocus(requested)
        }
    }

    private func replaceAll(in field: AXTextField, attribute: String, before: String, with text: String,
                            planned: [OSEvent], whileValid: () -> Bool) -> ExecOutcome {
        let expected = Self.normalizeAXText(text)
        let original = Self.normalizeAXText(before)
        guard !field.isSecure, field.safeToVerify(), whileValid(), cancelled?() != true else {
            return ExecOutcome(ok: false, error: "stale_target", via: "none")
        }
        let t = clock.now()
        let via = attribute == kAXSelectedTextAttribute ? "ax-insert" : "ax-value"
        var webEditor: Bool?
        func matches(_ value: String) -> Bool {
            let actual = Self.normalizeAXText(value)
            if actual == expected { return true }
            // Some editable web blocks expose one extra paragraph end.
            // Require independent evidence in both the pre- and post-state.
            guard !expected.isEmpty, !expected.hasSuffix("\n"), original.hasSuffix("\n"),
                  actual != original, actual == expected + "\n" else { return false }
            if webEditor == nil { webEditor = field.isWebEditor() }
            return webEditor == true && field.readRange() == NSRange(location: text.utf16.count, length: 0)
        }
        guard field.set(attribute, text),
              waitForAXValue(field, replacement: true, whileValid: whileValid, matching: matches) != nil else {
            // An ambiguous write must never be retried as an append.
            return ExecOutcome(ok: false, error: "replacement_unverified", via: via, postedAt: t)
        }
        return ExecOutcome(ok: true, via: via, postedAt: t, observed: field.summary(), planned: planned)
    }

    static func normalizeAXText(_ s: String) -> String {
        s.replacingOccurrences(of: "\r\n", with: "\n")
            .replacingOccurrences(of: "\r", with: "\n")
            .replacingOccurrences(of: "\u{00A0}", with: " ")
    }

    static func occurrenceCount(of needle: String, in haystack: String) -> Int {
        guard !needle.isEmpty else { return 0 }
        var count = 0
        var start = haystack.startIndex
        while let range = haystack.range(of: needle, range: start..<haystack.endIndex) {
            count += 1
            start = range.upperBound
        }
        return count
    }

    /// True when `after` reflects inserting `text` into `before`, allowing
    /// editor normalization (e.g. Electron/Chromium `contenteditable` reporting
    /// `"\n"` when empty and `text + "\n"` after insert, or NBSP spaces).
    static func didAXInsert(_ text: String, before: String, after: String, requireCountIncrease: Bool) -> Bool {
        let normText = normalizeAXText(text)
        guard !normText.isEmpty else { return false }
        let normBefore = normalizeAXText(before)
        let normAfter = normalizeAXText(after)
        guard normAfter != normBefore, normAfter.contains(normText) else { return false }
        if requireCountIncrease && normBefore.contains(normText) {
            return occurrenceCount(of: normText, in: normAfter) > occurrenceCount(of: normText, in: normBefore)
        }
        return true
    }

    func waitForAXValue(_ field: AXTextField, replacement: Bool = false,
                        whileValid: () -> Bool = { true }, onInvalid: () -> Void = {},
                        matching accept: (String) -> Bool) -> String? {
        // Read immediately. Give a slow full-field replacement one extra
        // settling interval without resending or extending the task deadline.
        guard !field.isSecure else { return nil }
        let budget = min(0.5, max(0, axTypeSettleTimeout * (replacement ? 2 : 1)))
        let maxPolls = Int((budget * 100).rounded())
        let deadline = ProcessInfo.processInfo.systemUptime + budget
        for attempt in 0...maxPolls {
            guard cancelled?() != true, whileValid(), field.safeToVerify(), cancelled?() != true else { onInvalid(); return nil }
            if let after = field.readValue(), accept(after) {
                guard cancelled?() != true, whileValid(), field.safeToVerify(), cancelled?() != true else { onInvalid(); return nil }
                return after
            }
            if attempt == maxPolls || ProcessInfo.processInfo.systemUptime >= deadline { break }
            axTypeSleep(10_000)
        }
        return nil
    }

    /// Insert text into the focused text element of the app.
    func axType(_ text: String, app: AXNode, planned: [OSEvent], requested: AXNode? = nil,
                stillBound: (() -> Bool)? = nil) -> ExecOutcome? {
        let stale = ExecOutcome(ok: false, error: "stale_target", via: "none")
        // A newly focused field always wins. A cached handle alone is never
        // evidence that AX focus survived a shortcut, navigation or task end.
        func focused() -> AXNode? {
            app.focused ?? lastFocused.flatMap {
                ($0.attr(kAXFocusedAttribute) as? Bool) == true ? $0 : nil
            }
        }
        guard let node = focused(), node.pid == app.pid, node.isText else { return requested == nil ? nil : stale }
        if let requested, !CFEqual(node.element, requested.element) { return stale }
        return axType(text, field: AXTextField(node), planned: planned) {
            guard stillBound?() != false, let current = focused() else { return false }
            return CFEqual(current.element, node.element)
        }
    }

    func axType(_ text: String, field: AXTextField, planned: [OSEvent],
                stillBound: (() -> Bool)? = nil) -> ExecOutcome? {
        guard !text.isEmpty else { return nil }
        let stale = ExecOutcome(ok: false, error: "stale_target", via: "none")
        func valid() -> Bool {
            cancelled?() != true && stillBound?() != false && (field.isSecure || field.safeToVerify()) && cancelled?() != true
        }
        guard valid() else { return stale }
        let initial = field.isSecure ? "" : field.readValue()
        let before = initial ?? ""
        // Cmd+L selects the current address. If AXSelectedText is unavailable,
        // AXValue must replace that selection, never append to the old URL.
        if !before.isEmpty, let range = field.readRange(),
           range == NSRange(location: 0, length: before.utf16.count) {
            let attribute = field.replacementAttribute
            guard valid(), field.readValue() == before, field.readRange() == range,
                  stillBound?() != false else { return stale }
            // A read-only AX bridge has not attempted a write. Native key
            // events can still replace its selection in the same process.
            guard let attribute else { return nil }
            return replaceAll(in: field, attribute: attribute, before: before, with: text, planned: planned) {
                stillBound?() != false
            }
        }
        func attempt(_ attribute: String, value: String, via: String, appending: Bool) -> ExecOutcome? {
            guard field.isSettable(attribute) else { return nil }
            guard valid() else { return stale }
            let t = clock.now()
            // An AX timeout can arrive after the app has applied the change.
            guard field.set(attribute, value) else {
                return ExecOutcome(ok: false, error: "interrupted", via: via, postedAt: t)
            }
            if field.isSecure {
                return ExecOutcome(ok: true, via: via, postedAt: t, observed: field.summary(), planned: planned)
            }
            // A stable, readable no-op can use the next input transport.
            // An ambiguous result must never turn into a second write.
            var invalid = false, unchanged = false, changed = false
            let after = waitForAXValue(field, whileValid: { stillBound?() != false }, onInvalid: { invalid = true }) { value in
                if value == initial { unchanged = true } else { changed = true }
                return Self.didAXInsert(text, before: before, after: value, requireCountIncrease: appending)
            }
            if let after {
                var obs = field.summary()
                obs["value"] = after
                return ExecOutcome(ok: true, via: via, postedAt: t, observed: obs, planned: planned)
            }
            guard !invalid, unchanged, !changed, valid(), field.readValue() == initial else {
                return ExecOutcome(ok: false, error: "interrupted", via: via, postedAt: t)
            }
            return nil
        }
        if let outcome = attempt(kAXSelectedTextAttribute, value: text, via: "ax-insert", appending: false) {
            return outcome
        }
        // Chromium empty contenteditable blocks can expose a newline sentinel.
        let nextValue = (before == "\n" || before == "\r\n") && !text.hasPrefix("\n") ? text : before + text
        // Never overwrite an unknown existing value to emulate an append.
        guard initial != nil else { return valid() ? nil : stale }
        if let outcome = attempt(kAXValueAttribute, value: nextValue, via: "ax-value", appending: true) {
            return outcome
        }
        return valid() ? nil : stale
    }

    /// Return confirms and Escape cancels the focused element when supported.
    /// After an AX timeout the action may already have landed. Do not replay it.
    func axPress(_ key: String, app: AXNode, planned: [OSEvent], stillBound: (() -> Bool)?) -> ExecOutcome? {
        let action: String
        switch key {
        case "return": action = kAXConfirmAction
        case "escape": action = kAXCancelAction
        default: return nil
        }
        guard let f = app.focused else { return nil }
        guard f.pid == app.pid else { return ExecOutcome(ok: false, error: "stale_target", via: "none") }
        guard f.actions.contains(action) else { return nil }
        guard let current = app.focused, CFEqual(f.element, current.element),
              stillBound?() != false, cancelled?() != true else {
            return ExecOutcome(ok: false, error: "stale_target", via: "none")
        }
        let t = clock.now()
        let status = AXUIElementPerformAction(f.element, action as CFString)
        return Self.axKeyResult(status, postedAt: t, planned: planned, summary: f.summary)
    }

    static func axKeyResult(_ status: AXError, postedAt: Double, planned: [OSEvent],
                            summary: @autoclosure () -> [String: String]) -> ExecOutcome? {
        switch status {
        case .success:
            return ExecOutcome(ok: true, via: "ax-confirm", postedAt: postedAt, observed: summary(), planned: planned)
        case .actionUnsupported, .notImplemented:
            return nil
        case .invalidUIElement:
            return ExecOutcome(ok: false, error: "stale_target", via: "none")
        default:
            return ExecOutcome(ok: false, error: "press_unconfirmed: 请先核对操作结果，避免重复提交。",
                               via: "ax-confirm", postedAt: postedAt, observed: ["status": String(status.rawValue)], planned: planned)
        }
    }

    // MARK: - open "name"

    /// Name -> app or folder on this Mac (OpenTarget), else a running app by
    /// name or bundle id. Replaceable in tests.
    public var resolveOpen: (String) -> OpenTarget? = { name in
        let fm = FileManager.default
        let isFolder: (String) -> Bool = { p in
            var dir: ObjCBool = false
            return fm.fileExists(atPath: p, isDirectory: &dir) && dir.boolValue && !NSWorkspace.shared.isFilePackage(atPath: p)
        }
        if let t = OpenTarget.resolve(name, home: fm.homeDirectoryForCurrentUser.path, isFolder: isFolder,
                                      list: { (try? fm.contentsOfDirectory(atPath: $0)) ?? [] }) {
            return t
        }
        if !name.hasPrefix("/"), !name.hasPrefix("~"), let url = Apps.find(name)?.bundleURL { return .app(path: url.path) }
        return ApplicationNames.installed(name)
    }

    /// Opens the app (NSWorkspace) or the folder (in Finder). `activate`:
    /// bring it forward (drive); background opens without taking focus.
    /// Returns an error string or nil. Replaceable in tests.
    public var performOpen: (OpenTarget, Bool) -> String? = { target, activate in
        let ws = NSWorkspace.shared
        let cfg = NSWorkspace.OpenConfiguration()
        cfg.activates = activate
        let done = DispatchSemaphore(value: 0)
        var failed = false
        switch target {
        case .link(let url, let browser):
            if let browser {
                ws.open([url], withApplicationAt: browser, configuration: cfg) { _, e in
                    failed = e != nil
                    done.signal()
                }
            } else {
                ws.open(url, configuration: cfg) { _, e in
                    failed = e != nil
                    done.signal()
                }
            }
        case .app(let path):
            ws.openApplication(at: URL(fileURLWithPath: path), configuration: cfg) { _, e in
                failed = e != nil
                done.signal()
            }
        case .folder(let path):
            // Finder, never the folder's default handler: a folder only ever shows in Finder.
            guard let finder = ws.urlForApplication(withBundleIdentifier: "com.apple.finder") else { return "open_failed" }
            ws.open([URL(fileURLWithPath: path, isDirectory: true)], withApplicationAt: finder, configuration: cfg) { _, e in
                failed = e != nil
                done.signal()
            }
        }
        if done.wait(timeout: .now() + 5) == .timedOut { return "open_timeout" }
        return failed ? "open_failed" : nil
    }

    /// Set by the session. Missing capture identity must never select a default browser.
    public var targetBrowser: () -> URL? = { nil }
    public var defaultHandler: (URL) -> URL? = { NSWorkspace.shared.urlForApplication(toOpen: $0) }

    /// With a target app, `open` may only bring that app forward.
    func isTargetApp(_ path: String) -> Bool {
        guard let t = targetApp?.lowercased() else { return true }
        let url = URL(fileURLWithPath: path).standardizedFileURL
        if let running = Apps.find(t)?.bundleURL?.standardizedFileURL, running == url { return true }
        if url.deletingPathExtension().lastPathComponent.lowercased() == t { return true }
        return Bundle(url: url)?.bundleIdentifier?.lowercased() == t
    }

    /// `open "name"`: no input events. Dry-run resolves and reports only.
    /// Background opens without bringing anything forward; drive brings it
    /// forward. A session with a target app opens only that app. Drive
    /// reports only the opened app's display name for verification.
    func open(_ name: String) -> ExecOutcome {
        func fail(_ why: String) -> ExecOutcome { ExecOutcome(ok: false, error: why, via: "none") }
        // execute() refuses this first in Guide; kept here too so no path opens an app.
        if mode == .guide { return fail(Self.guideRefusal) }
        let target: OpenTarget
        do {
            if let url = try OpenTarget.linkURL(name) {
                var browser: URL?
                if targetApp != nil {
                    guard url.scheme?.lowercased() != "mailto", let app = targetBrowser() else {
                        return fail("off_target_app")
                    }
                    browser = app
                }
                target = .link(url: url, browser: browser)
            } else {
                guard let resolved = resolveOpen(name) else { return fail("open_not_found") }
                target = resolved
            }
        } catch let error as OpenTarget.LinkError {
            return fail(error.rawValue)
        } catch {
            return fail("open_invalid_url")
        }
        let kind: String
        switch target {
        case .link(let url, _):
            kind = url.scheme?.lowercased() == "mailto" ? "draft" : "url"
        case .app(let path):
            kind = "app"
            if !isTargetApp(path) { return fail("off_target_app") }
        case .folder:
            kind = "folder"
            if targetApp != nil { return fail("off_target_app") }
        }
        if mode == .dryRun {
            return ExecOutcome(ok: true, via: "dry-run", postedAt: clock.now(), observed: ["open": kind])
        }
        let t = clock.now()
        if let err = performOpen(target, mode == .drive) { return fail(err) }
        // Background opens without bringing the app forward, so nothing says
        // where the next keys go: a `press cmd+l` straight after `open
        // "Safari"` came back as no_target_app, or went to the app used before.
        // The app just opened is now the one that receives pointless commands
        // (keys, typing) until a click names another.
        if mode == .background, held.isEmpty {
            switch target {
            case .app(let path):
                if let pid = runningPID(path) { lastPID = pid }
            case .link(let url, let browser):
                // A following key must not go to the app used before the link.
                lastPID = (browser ?? defaultHandler(url)).flatMap { runningPID($0.path) }
            case .folder: break
            }
        }
        var observed = ["open": kind]
        if mode == .drive, case .app(let path) = target, let pid = runningPID(path),
           let app = NSRunningApplication(processIdentifier: pid), app.bundleURL?.path == path {
            observed["opened_app"] = app.localizedName
        }
        return ExecOutcome(ok: true, via: "workspace", postedAt: t, observed: observed)
    }

    // MARK: - copy X Y W H

    /// Largest picture accepted for the clipboard (a full 1280 px frame as PNG is well under this).
    public static let maxClipboardPNG = 12 * 1024 * 1024

    /// Puts PNG data on the general pasteboard. Replaceable in tests.
    public var writeClipboard: (Data) -> Bool = { png in
        guard NSImage(data: png) != nil else { return false }
        let pb = NSPasteboard.general
        pb.clearContents()
        return pb.setData(png, forType: .png)
    }

    /// `copy X Y W H`: the picture the brain sent with the command goes to the
    /// clipboard. No input events. Dry-run reports only; Guide refuses.
    public func copyPicture(_ png: Data?) -> ExecOutcome {
        func fail(_ why: String) -> ExecOutcome { ExecOutcome(ok: false, error: why, via: "none") }
        if mode == .guide { return fail(Self.guideRefusal) }
        guard let png, !png.isEmpty, png.count <= Self.maxClipboardPNG,
              png.starts(with: [0x89, 0x50, 0x4E, 0x47]) else { return fail("bad_command: copy came without a picture") }
        if mode == .dryRun {
            return ExecOutcome(ok: true, via: "dry-run", postedAt: clock.now(), observed: ["copied": "picture"])
        }
        let t = clock.now()
        guard writeClipboard(png) else { return fail("copy_failed") }
        return ExecOutcome(ok: true, via: "clipboard", postedAt: t, observed: ["copied": "picture"])
    }

    /// The running process for an app bundle path. Replaceable in tests.
    public var runningPID: (String) -> pid_t? = { path in
        let url = URL(fileURLWithPath: path).standardizedFileURL
        return NSWorkspace.shared.runningApplications.first { $0.bundleURL?.standardizedFileURL == url }?.processIdentifier
    }

    // MARK: element commands (press #N, type #N "...", focus #N)

    /// Act on an element of an `ax.elements` table. Refuses an element that
    /// is not in the target app (`off_target_element`) and one whose role,
    /// name or frame changed since the table was sent (`stale_target`).
    /// Dry-run only re-reads it. Otherwise the AX action comes first; when the
    /// element has none, the command falls back to a click or typed keys at
    /// the element (the same path, and checks, as pixel commands).
    /// `axOnly` (the brain's fast safety path): never fall back to a click or
    /// typed keys at the element's centre when AX focus or press fails;
    /// refuse with `ax_focus_failed` instead, so the brain checks the line
    /// the normal way before it is sent again.
    private struct ValidatedElement {
        let pid: pid_t
        let now: ElementSnapshot
        let center: CGPoint?
    }

    private enum ValidationResult {
        case success(ValidatedElement)
        case failure(ExecOutcome)
    }

    private func validateElement(_ node: AXNode, expected: ElementSnapshot, mapping: Mapping?,
                                 nativeScope: NativeWindowScope? = nil,
                                 nativeAllowed: (() -> Bool)? = nil,
                                 revalidatedWindows: inout [UInt32: NativeWindowScope]) -> ValidationResult {
        func fail(_ why: String, _ detail: String? = nil) -> ValidationResult {
            .failure(ExecOutcome(ok: false, error: why, via: "none", observed: detail.map { ["detail": $0] } ?? [:]))
        }
        let pid: pid_t
        if let scope = nativeScope {
            guard mapping == scope.mapping else { return fail("stale_target", "display changed") }
            if scope.privateMode {
                guard boundTarget() == scope.identity else { return fail("off_target_element") }
            }
            let current: NativeWindowScope?
            if let cached = revalidatedWindows[scope.info.id] {
                current = cached
            } else if let revalidated = NativeWindows.revalidate(scope, privateMode: scope.privateMode,
                                                                 bound: scope.privateMode ? boundTarget() : nil) {
                revalidatedWindows[scope.info.id] = revalidated
                current = revalidated
            } else {
                current = nil
            }
            guard let current, let center = expected.center,
                  current.visible.contains(where: { $0.contains(CGPoint(x: center.x, y: center.y)) }),
                  AXSearch.belongs(node, to: current.frame) else {
                return fail("stale_target", "window changed or is no longer visible")
            }
            pid = scope.identity.pid
        } else {
            guard let name = targetApp else { return fail("no_target_app") }
            if requireCaptureBinding {
                guard let bound = boundTarget(), targetAlive(bound) else { return fail("no_target_app") }
                pid = bound.pid
            } else {
                guard let found = Apps.find(name)?.processIdentifier else { return fail("no_target_app") }
                pid = found
            }
        }
        guard expected.pid == pid, node.pid == pid else { return fail("off_target_element") }
        let now = ElementReader.snapshot(node)
        if let why = ElementCheck.changed(expected, now) { return fail("stale_target", why) }
        guard let now else { return fail("stale_target", "element gone") }
        guard nativeAllowed?() != false else { return fail("stale_target", "capture changed") }
        return .success(ValidatedElement(pid: pid, now: now, center: now.center.map { CGPoint(x: $0.x, y: $0.y) }))
    }

    /// Execute multiple independent `press #N` actions concurrently via Accessibility (`AXPress`)
    /// after validating window scope, element state, and capture safety once per unique window.
    public func executeConcurrentPress(_ items: [(node: AXNode, expected: ElementSnapshot, nativeScope: NativeWindowScope?)],
                                       mapping: Mapping?, nativeAllowed: @escaping () -> Bool) -> [ExecOutcome] {
        guard !items.isEmpty else { return [] }
        selectedAll = nil
        if mode == .guide { return items.map { _ in ExecOutcome(ok: false, error: Self.guideRefusal, via: "none") } }
        injected.begin()
        defer { injected.end() }

        var windowCache: [UInt32: NativeWindowScope] = [:]
        var outcomes: [ExecOutcome?] = Array(repeating: nil, count: items.count)
        var ready: [(index: Int, node: AXNode, center: CGPoint?, pid: pid_t)] = []

        for (idx, item) in items.enumerated() {
            switch validateElement(item.node, expected: item.expected, mapping: mapping,
                                   nativeScope: item.nativeScope, nativeAllowed: nativeAllowed,
                                   revalidatedWindows: &windowCache) {
            case .failure(let err):
                outcomes[idx] = err
            case .success(let valid):
                if !valid.now.enabled {
                    outcomes[idx] = ExecOutcome(ok: false, error: "element_disabled", via: "none")
                } else if item.node.isSecure || item.node.isText || !item.node.actions.contains(kAXPressAction) {
                    outcomes[idx] = Self.axFocusFailed
                } else if !held.isEmpty && lastPID != valid.pid {
                    releaseAll()
                    outcomes[idx] = ExecOutcome(ok: false, error: "target_changed", via: "none")
                } else if mode == .dryRun {
                    outcomes[idx] = ExecOutcome(ok: true, via: "dry-run", postedAt: clock.now(),
                                                observed: item.node.summary, cursor: valid.center)
                } else {
                    lastPID = valid.pid
                    ready.append((idx, item.node, valid.center, valid.pid))
                }
            }
        }

        if !ready.isEmpty {
            let slotLock = NSLock()
            DispatchQueue.concurrentPerform(iterations: ready.count) { pos in
                let target = ready[pos]
                guard nativeAllowed() else {
                    let aborted = ExecOutcome(ok: false, error: "stale_target", via: "none",
                                              observed: ["detail": "capture changed"])
                    slotLock.withLock { outcomes[target.index] = aborted }
                    return
                }
                let result = self.pressOnce(target.node, cursor: target.center, planned: [])
                    ?? Self.axFocusFailed
                slotLock.withLock { outcomes[target.index] = result }
            }
        }
        return outcomes.map { $0 ?? ExecOutcome(ok: false, error: "concurrent_press_incomplete", via: "none") }
    }

    public func executeElement(_ cmd: Command, node: AXNode, expected: ElementSnapshot, mapping: Mapping?,
                               axOnly: Bool = false, nativeScope: NativeWindowScope? = nil,
                               nativeAllowed: (() -> Bool)? = nil) -> ExecOutcome {
        injected.begin()
        defer { injected.end() }
        let selection = selectedAll
        selectedAll = nil
        func fail(_ why: String, _ detail: String? = nil) -> ExecOutcome {
            ExecOutcome(ok: false, error: why, via: "none", observed: detail.map { ["detail": $0] } ?? [:])
        }
        if mode == .guide && !cmd.isGuideSafe { return fail(Self.guideRefusal) }
        var windowCache: [UInt32: NativeWindowScope] = [:]
        let valid: ValidatedElement
        switch validateElement(node, expected: expected, mapping: mapping, nativeScope: nativeScope,
                               nativeAllowed: nativeAllowed, revalidatedWindows: &windowCache) {
        case .failure(let err): return err
        case .success(let v): valid = v
        }
        let pid = valid.pid
        let now = valid.now
        let center = valid.center
        if cmd.isShow {
            // Re-read and checked like any element line; then only shown.
            var out = ExecOutcome(ok: true, via: "overlay", postedAt: clock.now(), observed: node.summary, cursor: center)
            if now.frame.count == 4 { out.area = CGRect(x: now.frame[0], y: now.frame[1], width: now.frame[2], height: now.frame[3]) }
            return out
        }
        if case .focusElement = cmd {} else if !now.enabled { return fail("element_disabled") }
        if mode == .dryRun {
            return ExecOutcome(ok: true, via: "dry-run", postedAt: clock.now(), observed: node.summary, cursor: center)
        }
        if !held.isEmpty && lastPID != pid {
            releaseAll()
            return fail("target_changed")
        }
        lastPID = pid
        let app = AXNode.application(pid: pid)
        let t = clock.now()

        func focus() -> Bool {
            guard nativeAllowed?() != false else { return false }
            guard node.set(kAXFocusedAttribute, kCFBooleanTrue) else { return false }
            lastFocused = node
            return true
        }
        // The pixel path at the element's centre, for elements without the AX action.
        func atCenter(_ c: Command) -> ExecOutcome {
            guard nativeAllowed?() != false else { return fail("stale_target", "capture changed") }
            if axOnly { return Self.axFocusFailed }
            guard let p = center, let m = mapping, let shot = m.toShot(Double(p.x), Double(p.y)) else {
                return fail("no_frame_mapping")
            }
            switch c {
            case .click: return execute(.click(x: shot.x, y: shot.y, button: .left, count: 1), mapping: m)
            default: return execute(c, mapping: m)
            }
        }

        switch cmd {
        case .pressElement:
            if node.isText {
                if focus() { return ExecOutcome(ok: true, via: "ax-focus", postedAt: t, observed: node.summary, cursor: center) }
            } else if node.actions.contains(kAXPressAction) {
                if let out = pressOnce(node,cursor:center,planned:[]) { return out }
                if axOnly { return Self.axFocusFailed }
                let old = preferAX
                preferAX = false
                defer { preferAX = old }
                return atCenter(.click(x: 0, y: 0, button: .left, count: 1))
            }
            return atCenter(.click(x: 0, y: 0, button: .left, count: 1))
        case .focusElement:
            if focus() { return ExecOutcome(ok: true, via: "ax-focus", postedAt: t, observed: node.summary, cursor: center) }
            return atCenter(.click(x: 0, y: 0, button: .left, count: 1))
        case .typeElement(_, let text):
            if let selection {
                var out = replaceSelection(selection, text: text, pid: pid, requested: node, planned: [])
                if out.ok { out.cursor = center }
                return out
            }
            var out = typeIntoElement(text, pid: pid, mapping: mapping, focus: focus, axOnly: axOnly,
                                      axInsert: { self.axType(text, app: app, planned: [], requested: node, stillBound: nativeAllowed) },
                                      clickCenter: { atCenter(.click(x: 0, y: 0, button: .left, count: 1)) })
            if out.ok { out.cursor = center }
            return out
        default:
            return fail("bad_command: not an element command")
        }
    }

    /// `type #N`: focus the field (or click it), insert the text through AX,
    /// else fall back to key events. In drive mode key events go to the
    /// system, that is to the frontmost app, and AX focus does not bring the
    /// target forward, so the fallback runs only while the target is
    /// frontmost: if it is not, the element's centre is clicked (the pixel
    /// path, with its window checks) and the target must then be frontmost,
    /// otherwise nothing is typed (`off_target_element`). Background mode
    /// posts keys to the target's pid, so it needs no such check.
    /// `axOnly`: no click at the centre; a field that refuses AX focus, or a
    /// drive-mode target that is not frontmost, refuses with `ax_focus_failed`.
    static let axFocusFailed = ExecOutcome(ok: false, error: "ax_focus_failed", via: "none",
                                           observed: ["detail": "the field refused AX focus; nothing was clicked or typed"])

    func typeIntoElement(_ text: String, pid: pid_t, mapping: Mapping?, focus: () -> Bool, axOnly: Bool = false,
                         axInsert: () -> ExecOutcome?, clickCenter: () -> ExecOutcome) -> ExecOutcome {
        var clicked = false
        if !focus() {
            if axOnly { return Self.axFocusFailed }
            let c = clickCenter()
            guard c.ok else { return c }
            clicked = true
        }
        if let out = axInsert() { return out }
        if mode == .drive && frontmostPID() != pid {
            if !clicked {
                if axOnly { return Self.axFocusFailed }
                let c = clickCenter()
                guard c.ok else { return c }
            }
            guard waitFrontmost(pid) else {
                return ExecOutcome(ok: false, error: "off_target_element", via: "none",
                                   observed: ["detail": "target app is not frontmost; keys would reach another app"])
            }
        }
        let prevPreferAX = preferAX
        preferAX = false
        defer { preferAX = prevPreferAX }
        return execute(.type(text: text), mapping: mapping)  // keys to the focused field
    }

    func waitFrontmost(_ pid: pid_t) -> Bool {
        let deadline = Date().addingTimeInterval(frontmostWait)
        while true {
            if frontmostPID() == pid { return true }
            if !(Date() < deadline) { return false }  // `<` only: see #1167
            usleep(20_000)
        }
    }

    // MARK: - Stop

    /// Release every held key and button. Returns the names released
    /// (for `computer.input.nack.released`).
    @discardableResult
    public func releaseAll() -> [String] {
        lastFocused = nil
        selectedAll = nil
        // Take the button and its original coordinates together. Never call
        // UI callbacks or the event poster while holding the snapshot lock.
        let (names, hadButton, evs) = heldLock.withLock {
            let names = heldState.names
            let hadButton = heldState.button != nil
            let origin = pressOrigin.map { (x: Double($0.x), y: Double($0.y)) }
            let events = EventPlanner.releaseAll(&heldState, at: origin)
            pressOrigin = nil
            return (names, hadButton, events)
        }
        guard !names.isEmpty else { return [] }
        if hadButton { onButtonChange?(false) }
        switch mode {
        case .dryRun, .guide: break
        case .drive:
            // Private Drive posted keys to the shared app: release them there.
            let keys: PostTarget = keyPID.map { .process($0) } ?? .system
            for e in evs { try? poster.post(e, to: Self.isKey(e) ? keys : .system) }
        case .background:
            if let pid = lastPID { for e in evs { try? poster.post(e, to: .process(pid)) } }
        }
        return names
    }
}
