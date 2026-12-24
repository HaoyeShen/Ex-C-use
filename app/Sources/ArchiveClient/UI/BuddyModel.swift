import AppKit
import Combine
import ArchiveCore
import QuartzCore
import SwiftUI

/// State of the companion and everything around it (label pill, bubble,
/// confirmation pill, ink). Positions are Quartz global points. Advanced at
/// the display refresh rate by `OverlayController`; views read `pose` and the published fields.
public final class BuddyModel: ObservableObject {
    public struct Pose: Equatable {
        public var tip: CGPoint = .zero
        public var tilt: Double = 0
        public var scale: Double = 1
        public var breath: Double = 0  // 0...1
        public var trail = MotionTrail.Stroke()
        public var shake: CGFloat = 0
        public var time: Double = 0
    }

    public struct Bubble: Equatable {
        public enum Style: Equatable { case transcript, say }
        public var text: String
        public var style: Style
        public var start: Double
        /// Characters visible at `time` (type-on 22 ms per char, capped 0.9 s).
        public func visible(at time: Double) -> Int {
            guard style == .say else { return text.count }
            let per = min(0.022, 0.9 / Double(max(1, text.count)))
            return min(text.count, max(0, Int((time - start) / per)))
        }
        public func expired(at time: Double) -> Bool {
            guard style == .say else { return false }
            let typed = min(0.9, 0.022 * Double(text.count))
            let words = Double(text.split(separator: " ").count)
            return time > start + typed + 3 + 0.04 * words + Theme.Duration.slow
        }
        public func opacity(at time: Double) -> Double {
            guard style == .say else { return 1 }
            let typed = min(0.9, 0.022 * Double(text.count))
            let words = Double(text.split(separator: " ").count)
            let fadeStart = start + typed + 3 + 0.04 * words
            return time < fadeStart ? 1 : max(0, 1 - (time - fadeStart) / Theme.Duration.slow)
        }
    }

    public struct Confirm: Equatable {
        public var id: String
        public var summary: String
        public var total: Double
        public var start: Double
        public var pausedFor: Double = 0
        public var hoverStart: Double?
        public func remaining(at time: Double) -> Double {
            let paused = pausedFor + (hoverStart.map { time - $0 } ?? 0)
            return max(0, total - (time - start - paused))
        }
    }

    /// A drawing on the overlay. Shapes: circle, rect (inspect), highlight,
    /// arrow (from `rect.origin` to `end`), label (a bubble next to `rect`),
    /// text. Fades out over its last `fade` seconds.
    public struct Ink: Identifiable, Equatable {
        public var id = UUID()
        public var shape: String
        public var rect: CGRect  // global points
        public var color: Color
        public var until: Double
        public var text: String?
        /// Arrow head, global points.
        public var end: CGPoint?
        /// Draw only inside these rects (the target app's windows, global
        /// points); nil draws anywhere.
        public var clip: [CGRect]?
        public var fade: Double = 0.8

        public func opacity(at t: Double) -> Double {
            guard fade > 0 else { return t < until ? 1 : 0 }
            return max(0, min(1, (until - t) / fade))
        }
    }

    /// How long Guide ink and points stay up (seconds), fading at the end.
    public static let guideInkSeconds = 6.0

    @Published public var state: BuddyState = .idle
    @Published public var labelText: String = ""
    @Published public private(set) var pose = Pose()
    @Published public var bubble: Bubble? { didSet { retiredBubble = false } }
    private var retiredBubble = false
    var presentedBubble: Bubble? { retiredBubble ? nil : bubble }
    @Published public var confirm: Confirm?
    @Published public var micLevel: Double = 0
    @Published public var ink: [Ink] = []
    @Published public var visible = true { didSet { if !visible { clearEffects(); setAdditionalTips([]) } } }
    // Other actuator targets are visual only. They never move the hardware
    // pointer and never own the prompt, speech bubble, or approval controls.
    @Published public private(set) var additionalTips: [CGPoint] = []

    func setAdditionalTips(_ tips: [CGPoint]) {
        let next = visible && pointerActivity != .ended ? tips.filter { $0.x.isFinite && $0.y.isFinite } : []
        guard next != additionalTips else { return }
        additionalTips = next
        requestFrame?()
    }
    @Published public var skin: PointerSkin = .azure { didSet { if skin != oldValue { clearEffects() } } }
    @Published public var sparkLevel: SparkLevel = .full { didSet { if sparkLevel == .off { clearEffects() } } }
    public var manualSparks = false
    @Published public var showTrail = true {
        didSet { if !showTrail { history.reset(); pose.trail = .init() } }
    }
    private var history=MotionTrail()
    var pointerDisplay: CGRect?
    var pillDisplay: CGPoint?
    private(set) var sparks: [ClickSpark] = []
    private var sparkSerial = 0
    static let sparkLimit = 6
    @Published public private(set) var burstStart: Double?
    @Published public private(set) var ripple: (point: CGPoint, time: Double)? {
        didSet {}
    }

    @Published public var followPointer = false
    /// Actual button state from the input queue, never a prediction from a preview.
    @Published public private(set) var isDragging = false

    func setDragging(_ value: Bool) {
        guard value != isDragging, !value || pointerActivity != .ended else { return }
        isDragging = value
        requestFrame?()
    }
    // Flights and microphone levels are plain properties. A parked display
    // link also needs to wake for those, even before the first pose changes.
    var requestFrame: (() -> Void)?
    static var parkingSpot: CGPoint {
        let s = CGDisplayBounds(CGMainDisplayID())
        return CGPoint(x:s.maxX-96,y:s.minY+88)
    }
    private var lastShown = -Double.infinity
    private var activityUntil = -Double.infinity
    private enum PointerActivity { case transient, executing, ended }
    @Published private var pointerActivity: PointerActivity = .transient
    private var beforePreview: CGPoint?

    // Presentation only. During a pause input is already revoked. A repeated
    // Paused acknowledgement must not extend the original deadline or rearm it.
    static let pauseSeconds: Double = 10
    @Published private(set) var pauseUntil: Double?
    var acceptsPauseLabel: Bool { pointerActivity != .ended || state == .paused }
    var showsStatusPill: Bool {
        guard visible, !labelText.isEmpty else { return false }
        return state == .error || state == .done || (state == .paused && pauseUntil != nil)
    }

    func dismissPause() {
        guard state == .paused else { return }
        set(state: .idle)
    }

    func beginExecution() {
        dismissPause()
        if pointerActivity != .executing { setAdditionalTips([]) }
        pointerActivity = .executing
    }

    /// A fresh, standalone command may briefly show the pointer. A late
    /// movement sample from the previous command must never wake it.
    func beginTransient() {
        dismissPause()
        if pointerActivity == .ended { pointerActivity = .transient }
    }

    func endExecution(paused: Bool = false) {
        // Freeze at the last rendered position. Do not finish a planned flight
        // or trace after the user has received the terminal task update.
        // A speculative preview was never a real input location.
        let tip = beforePreview ?? pose.tip
        pointerActivity = .ended
        if !paused { setAdditionalTips([]) }
        setDragging(false)
        beforePreview = nil
        previewing = false
        flight = nil
        flightRipples = false
        tracePath = nil
        holdUntil = nil
        velocity = .zero
        lastShown = -.infinity
        activityUntil = -.infinity
        clearEffects()
        if bubble?.style == .say { retiredBubble = true }
        if !paused { pillRect = nil; pillDisplay = nil }
        // Do not leave the previous task's caption on screen. The answer
        // stays available in the console, independent Live transcripts remain.
        set(state: paused ? .paused : .idle)
        pose = Pose(tip: tip, time: pose.time)
        let pending = landing
        landing.removeAll()
        // Release async waiters, but never run an actual landing action on cancellation.
        for item in pending { item.cancel?() }
    }

    var displayOpacity: Double {
        if confirm != nil { return 1 }
        if state == .paused { return pauseUntil == nil ? 0 : 1 }
        if pointerActivity == .executing { return 1 }
        if pointerActivity == .ended { return 0 }
        if followPointer || state != .idle || presentedBubble != nil || confirm != nil || previewing || flight != nil || tracePath != nil
            || holdUntil != nil || pose.time < activityUntil { return 1 }
        if Theme.Motion.reduce { return 0 }
        return max(0,min(1,1-(pose.time-lastShown)/0.2))
    }
    // When parked the model need not wake SwiftUI every 16 ms.
    var canRest: Bool {
        (!followPointer || pointerActivity != .transient) &&
        (state == .idle || (state == .paused && pauseUntil == nil)) &&
        presentedBubble == nil && confirm == nil && flight == nil && !previewing &&
        holdUntil == nil && tracePath == nil && ink.isEmpty && sparks.isEmpty && ripple == nil &&
        burstStart == nil && landing.isEmpty && rawLevel == 0 && micLevel < 0.01 &&
        (displayOpacity == 0 || (pointerActivity == .executing && pose.trail.points.isEmpty))
    }
    /// Global frame of the visible pill (for click routing), set by the view.
    public var pillRect: CGRect?
    public var onStop: (() -> Void)?
    public var onConfirm: ((String, Bool) -> Void)?

    var flight: Flight?
    private var landing: [(time: Double, arrived: () -> Void, cancel: (() -> Void)?)] = []
    var velocity = CGPoint.zero
    var lastAdvance: Double = 0
    var lastStateChange: Double = 0
    var errorStart: Double?
    var stateReset: Double?
    var rawLevel: Double = 0

    public init() {
        pose.tip = Self.parkingSpot
    }

    func rehome() {
        setAdditionalTips([])
        history.reset()
        flight = nil
        velocity = .zero
        var p = Pose()
        p.tip = Self.parkingSpot
        p.time = pose.time
        pose = p
    }

    public static var now: Double { CACurrentMediaTime() }

    // MARK: - Commands from the session

    public func setLabel(_ label: String, detail: String? = nil) {
        let s = BuddyState(label: label)
        set(state: s, text: s == .working ? String((detail ?? label).prefix(28)) : (s == .idle ? "" : label))
    }

    public func set(state s: BuddyState, text: String? = nil) {
        let changed = s != state
        if changed, s == .paused {
            pauseUntil = clock() + Self.pauseSeconds
            requestFrame?()
        } else if changed, state == .paused {
            pauseUntil = nil
            setAdditionalTips([])
            pillRect = nil
            pillDisplay = nil
        }
        state = s
        labelText = text ?? s.protocolLabel
        if changed {
            lastStateChange = Self.now
            let shown = OverlayCopy.label(s, labelText)
            Announcer.shared.announce(ECUL10n.choose("Wingpin，\(shown.isEmpty ? "空闲" : shown)",
                                                    "Wingpin, \(shown.isEmpty ? "Idle" : shown)"))
        }
        errorStart = s == .error ? Self.now : nil
        if s == .done { burstStart = Self.now }
        stateReset = (s == .error || s == .done) ? Self.now + 4 : nil
        if s != .waiting, let c = confirm {
            // Never drop a pending confirmation silently: the brain is blocked
            // on the reply. Leaving the waiting state answers no.
            confirm = nil
            cancelPreview()  // the previewed line will not run
            onConfirm?(c.id, false)
        }
    }

    /// A few plain words on the pill: 40 characters at most, never cut mid-word.
    public func showError(_ text: String) { set(state: .error, text: CompanionNotice.fit(text)) }

    public func say(_ text: String) { bubble = Bubble(text: text, style: .say, start: Self.now) }
    public func transcript(_ text: String) { bubble = Bubble(text: text, style: .transcript, start: Self.now) }

    /// Who answered the confirmation pill; logged with every approval.
    public enum ConfirmSource: String, Sendable {
        case click, key
        case accessibility = "accessibility action"
        case program  // Wingpin itself: a time-out, a state change, a demo
    }

    /// No approval counts in the first `approveSettle` seconds of a pill: an
    /// input already on its way (a Return from the agent's typed line, a
    /// click near where the pill appears) cannot press it.
    public static let approveSettle = 0.5
    var clock: () -> Double = { BuddyModel.now }
    /// Why the input being handled now cannot be the user's (it was posted
    /// by Wingpin, or the executor is acting), or nil.
    var injectedReason: () -> String? = { BuddyModel.liveInjectedReason() }
    /// Local log lines (approvals and ignored approvals, with their source).
    public var onLog: ((String) -> Void)?

    static func liveInjectedReason() -> String? {
        if let e = (NSApp as NSApplication?)?.currentEvent, InjectedInput.isOurs(e.cgEvent) {
            return "the event was posted by Wingpin"
        }
        return InjectedInput.shared.posting ? "Wingpin was posting input" : nil
    }

    /// Why this approval does not count, or nil.
    static func approvalRefusal(sinceShown: Double, injected: String?) -> String? {
        if sinceShown < approveSettle { return "it came less than \(approveSettle) s after the pill appeared" }
        return injected
    }

    public func requestConfirm(id: String, summary: String, countdown: Double) {
        confirm = Confirm(id: id, summary: summary, total: max(1, countdown), start: clock())
        set(state: .waiting, text: "Waiting for you")
        let shown = OverlayCopy.confirmation(summary)
        let seconds = Int(countdown.rounded(.up))
        Announcer.shared.announce(ECUL10n.choose("Wingpin 请求 \(shown)，将在 \(seconds) 秒内超时",
            "Wingpin requests \(shown). \(seconds) \(seconds == 1 ? "second" : "seconds") remaining."), high: true)
    }

    /// A "no" always counts. A "yes" counts only from the user: never in the
    /// first `approveSettle` seconds, never from input Wingpin posted.
    public func answerConfirm(_ approved: Bool, source: ConfirmSource = .program) {
        guard let c = confirm else { return }
        if approved {
            if let why = Self.approvalRefusal(sinceShown: clock() - c.start, injected: injectedReason()) {
                onLog?("confirmation \(c.id): approval by \(source.rawValue) ignored: \(why)")
                return
            }
            onLog?("confirmation \(c.id) approved (\(source.rawValue))")
        }
        confirm = nil
        if !approved { cancelPreview() }  // declined or timed out: the previewed line will not run
        onConfirm?(c.id, approved)
        set(state: approved ? .working : .idle)
    }

    public func hoverConfirm(_ inside: Bool) {
        guard var c = confirm else { return }
        let t = Self.now
        if inside, c.hoverStart == nil { c.hoverStart = t }
        if !inside, let h = c.hoverStart { c.pausedFor += t - h; c.hoverStart = nil }
        confirm = c
    }

    public func setMicLevel(_ level: Double) {
        rawLevel = min(1, max(0, level))
        if rawLevel > 0 { requestFrame?() }
    }

    public func draw(_ i: Ink) {
        ink.append(i)
        if ink.count > 24 { ink.removeFirst(ink.count - 24) }
    }

    /// `clear`, and Esc: every drawing goes at once.
    public func clearInk() {
        if !ink.isEmpty { ink.removeAll() }
        holdUntil = nil
        tracePath = nil
        clearEffects()
    }

    /// While set and in the future, the companion stays where it landed
    /// instead of following the pointer (a Guide point).
    public private(set) var holdUntil: Double?

    /// Guide: fly to a target and stay there for `hold` seconds. The user's
    /// real pointer never moves: only the overlay does.
    public func point(to target: CGPoint, hold: Double = BuddyModel.guideInkSeconds) {
        guard pointerActivity != .ended else { return }
        fly(to: target, rippleOnLanding: false)
        holdUntil = Self.now + hold + (flight?.duration ?? 0)
    }

    /// The current flight (or where it parked) is a gate preview: nothing was
    /// clicked, so it lands with no ripple and `cancelPreview` takes it back.
    public private(set) var previewing = false
    /// Whether the current flight ends with a click ripple.
    var flightRipples = true

    /// The gate is deciding a line that acts at `target`: fly there now, as
    /// feedback only. No ripple on landing; the line itself, if it comes,
    /// flies again with the normal `fly(to:)`.
    public func preview(to target: CGPoint) {
        guard pointerActivity != .ended else { return }
        let prior = beforePreview ?? flight?.end ?? pose.tip
        fly(to: target, rippleOnLanding: false, action:true)
        beforePreview = prior
        previewing = true
    }

    /// The previewed line will not run (blocked, declined, timed out, stopped,
    /// or dropped by the brain): end the flight and go back to the pointer,
    /// instead of staying parked on a target nothing acts on. No ripple.
    public func cancelPreview(pointer: CGPoint = Displays.pointer) {
        guard previewing else { return }
        previewing = false
        holdUntil = nil
        let prior = beforePreview
        beforePreview = nil
        guard followPointer && pointerActivity == .transient else {
            flight = nil
            velocity = .zero
            flightRipples = false
            lastShown = -.infinity
            activityUntil = -.infinity
            var parked = Pose()
            parked.time = pose.time
            parked.tip = pointerActivity == .executing ? prior ?? pose.tip : Self.parkingSpot
            history.reset()
            pose = parked
            return
        }
        let home = PointerMotion.home(pointer,display:pointerDisplay)
        var p = pose
        p.trail = .init()
        p.tilt = 0
        p.scale = 1
        if Theme.Motion.reduce {
            p.tip = home
            flight = nil
        } else {
            flight = Flight.plan(from: p.tip, to: home, at: Self.now)
        }
        pose = p
        flightRipples = false
    }

    /// Fly the tip to a global point; `then` runs 50 ms after landing (the click).
    public func fly(to target: CGPoint, rippleOnLanding: Bool = true, action:Bool = false, then: (() -> Void)? = nil) {
        guard pointerActivity != .ended else { return }
        startFlight(to: target, rippleOnLanding: rippleOnLanding, action: action, then: then, cancel: nil)
    }

    private func startFlight(to target: CGPoint, rippleOnLanding: Bool, action: Bool,
                             then: (() -> Void)?, cancel: (() -> Void)?) {
        requestFrame?()
        beforePreview = nil
        let t = Self.now
        holdUntil = nil
        activityUntil = t + 0.6
        let samePreview = flight?.end == target && (!rippleOnLanding || previewing)
        previewing = false
        flightRipples = rippleOnLanding
        velocity = .zero
        // Approval can arrive mid-flight. Do not brake and accelerate again.
        if samePreview && then == nil { return }
        if !rippleOnLanding && then == nil && hypot(pose.tip.x-target.x,pose.tip.y-target.y)<0.8 {
            flight = nil
            pose.tip = target
            pose.trail = .init()
            pose.tilt = 0
            pose.scale = 1
            return
        }
        if Theme.Motion.reduce {
            pose.tip = target
            flight = nil
            if let then { landing.append((t + 0.15, then, cancel)) }
            return
        }
        flight = action ? Flight.action(from:pose.tip,to:target,at:t) : Flight.plan(from:pose.tip,to:target,at:t)
        if let then, let f = flight { landing.append((f.startTime + f.duration + 0.05, then, cancel)) }
    }

    /// Ink: fly to the start of `points`, then move along them for `duration`
    /// seconds, like a hand holding the pen. Returns when the ink starts
    /// (seconds from now). Reduce Motion: no flight, no trace, 0.
    @discardableResult
    public func trace(_ points: [CGPoint], duration: Double) -> Double {
        guard pointerActivity != .ended, let first = points.first, !Theme.Motion.reduce else { return 0 }
        fly(to: first, rippleOnLanding: false)
        let t = Self.now
        let begin = (flight.map { $0.startTime + $0.duration } ?? t) + 0.05
        tracePath = (points, begin, duration)
        holdUntil = begin + duration + 1.5
        return begin - t
    }

    var tracePath: (points: [CGPoint], start: Double, duration: Double)?

    /// For previews that need to wait until the pointer reaches its target.
    @MainActor public func flyAndLand(to target: CGPoint) async {
        guard pointerActivity != .ended else { return }
        await withCheckedContinuation { (c: CheckedContinuation<Void, Never>) in
            startFlight(to: target, rippleOnLanding: true, action: false,
                        then: { c.resume() }, cancel: { c.resume() })
        }
    }

    func clearEffects() {
        history.reset()
        if !pose.trail.points.isEmpty {pose.trail = .init()}
        sparks.removeAll(keepingCapacity: true)
        if ripple != nil { ripple = nil }
    }

    public func clickRipple(at p: CGPoint) { pulse(at:p, time:Self.now) }

    func pulse(at p: CGPoint, time: Double, simulation: Bool = false, count: Int = 1,
               limit: Int = BuddyModel.sparkLimit) {
        guard visible, sparkLevel != .off, p.x.isFinite, p.y.isFinite else { return }
        ripple = (p,time)
        for index in 0..<max(1,min(3,count)) {
            sparkSerial &+= 1
            sparks.append(ClickSpark(id:sparkSerial,point:p,time:time+0.105*Double(index),simulation:simulation))
        }
        if sparks.count > limit { sparks.removeFirst(sparks.count - limit) }
    }

    func manualClick(at p: CGPoint) {
        guard manualSparks else { return }
        clickRipple(at:p)
    }

    // A successful executor result, including a distinct hollow dry-run
    // marker. Movement, scrolling and safety previews cannot fake a click.
    func didExecute(_ command: Command, result: ExecOutcome, batchSize: Int = 1) {
        guard pointerActivity != .ended, result.ok, let p = result.cursor else { return }
        let count: Int
        switch command {
        case .click(_,_,_,let n): count = n
        case .double: count = 2
        case .pressElement: count = 1
        default: return
        }
        // A normal single action keeps the historical six-spark budget. A
        // confirmed multi-point batch can show up to three pulses per target.
        pulse(at: p, time: Self.now, simulation: result.via == "dry-run", count: count,
              limit: max(Self.sparkLimit, 3 * min(batchSize, 32)))
    }

    /// Only the executor may feed streamed motion. Re-starting an easing
    /// curve for every move would leave the tip stranded during a 60 Hz drag.
    func postedMotion(_ point:CGPoint, at now:Double, began:Bool=false) {
        guard pointerActivity != .ended, point.x.isFinite, point.y.isFinite else { return }
        beforePreview = nil
        requestFrame?()
        activityUntil=now+0.48
        holdUntil=nil
        previewing=false
        flightRipples=false
        flight=nil
        tracePath=nil
        if began {history.reset()}
        var p=pose
        p.tip=point
        p.tilt=0
        p.scale=1
        if visible && showTrail && !Theme.Motion.reduce {
            history.record(point,at:now)
            p.trail=history.stroke(at:now)
        } else {p.trail = .init()}
        pose=p
    }

    // MARK: - Frame step

    public func advance(pointer: CGPoint, now t: Double = BuddyModel.now) {
        // A timed-out confirmation can update the pose synchronously. Resolve
        // it before taking the frame snapshot, or this step overwrites the park.
        if let c = confirm, c.remaining(at: t) <= 0 { answerConfirm(false) }
        if let deadline = pauseUntil, t >= deadline {
            pauseUntil = nil
            setAdditionalTips([])
            if confirm == nil { pillRect = nil; pillDisplay = nil }
        }
        let dt = lastAdvance == 0 ? 1.0 / 60 : min(0.05, t - lastAdvance)
        lastAdvance = t
        var p = pose
        p.time = t
        // mic level: 40 ms attack, 180 ms release
        let tau = rawLevel > micLevel ? 0.04 : 0.18
        let lv = micLevel + (rawLevel - micLevel) * (1 - exp(-dt / tau))
        if abs(lv - micLevel) > 0.002 { micLevel = lv }
        else if rawLevel == 0 && micLevel != 0 { micLevel = 0 }

        let tracing=tracePath != nil || flight != nil
        if tracing && visible && showTrail && !Theme.Motion.reduce && history.samples.isEmpty {
            history.record(p.tip,at:max(0,t-dt))
        }
        if let tr = tracePath, t >= tr.start, flight.map({ $0.finished(at: t) }) ?? true {
            flight = nil  // landed on the pen's start
            let done = t >= tr.start + tr.duration
            p.tip = (done ? tr.points.last : Polyline.point(tr.points, at: (t - tr.start) / max(tr.duration, 0.01))) ?? p.tip
            p.trail = .init()
            p.tilt = 0
            p.scale = 1
            if done { tracePath = nil }
        } else if let f = flight {
            let pz = f.pose(at: t)
            p.tip = pz.point
            p.tilt = pz.tilt
            p.scale = pz.scale
            if f.finished(at: t) {
                flight = nil
                activityUntil = t + 0.42
                p.trail = .init()
                p.tilt = 0
                p.scale = 1
                if flightRipples { pulse(at:f.end,time:t) }
            }
        } else if pointerActivity == .transient && followPointer && state != .working && state != .waiting && !previewing && !(holdUntil.map { t < $0 } ?? false) {
            // Stop should wait for the user's pointer instead of running away.
            let nearPill = pillRect?.insetBy(dx:-24,dy:-30).contains(pointer) ?? false
            if nearPill && state != .idle {
                velocity = .zero
            } else {
                let target = PointerMotion.home(pointer,display:pointerDisplay)
                p.tip = PointerMotion.follow(from:p.tip,velocity:&velocity,to:target,dt:dt,
                                             speed:Theme.Buddy.speed.factor,reduce:Theme.Motion.reduce)
            }
            p.trail = .init()
        }
        if visible && showTrail && !Theme.Motion.reduce {
            if tracing {history.record(p.tip,at:t)}
            p.trail=history.stroke(at:t)
            if let last=history.samples.last, t-last.time > MotionTrail.lifetime {history.reset()}
        } else {
            history.reset()
            p.trail = .init()
        }
        // idle breathing 2 s after the last state change
        if !Theme.Motion.reduce, flight == nil, t - lastStateChange > 2 {
            p.breath = (1 - cos(2 * .pi * (t - lastStateChange - 2) / Theme.Buddy.breathPeriod)) / 2
        } else {
            p.breath = 0
        }
        // error shake: 3 cycles, 6 pt, 0.4 s
        if let e = errorStart, t - e < 0.4, !Theme.Motion.reduce {
            p.shake = 6 * sin((t - e) / 0.4 * 3 * 2 * .pi) * (1 - (t - e) / 0.4)
        } else {
            p.shake = 0
        }
        if let r = stateReset, t > r { stateReset = nil; set(state: .idle, text: "") }
        if let b = bubble, b.expired(at: t) { bubble = nil }
        if ink.contains(where: { $0.until < t }) { ink.removeAll { $0.until < t } }
        if let h = holdUntil, t >= h { holdUntil = nil; velocity = .zero }
        if let r = ripple, t - r.time > 0.6 { ripple = nil }
        if !sparks.isEmpty { sparks.removeAll { t >= $0.time + ClickSpark.duration } }
        if let b = burstStart, t - b > 0.7 { burstStart = nil }
        if state != .idle || presentedBubble != nil || confirm != nil || previewing || flight != nil || tracePath != nil
            || holdUntil != nil || t < activityUntil { lastShown = t }
        pose = p
        // An arrival can synchronously stop the task and discard all other
        // callbacks. Commit this frame first, then take one callback at a time.
        for _ in 0..<landing.count {
            guard let index = landing.firstIndex(where: { $0.time <= t }) else { break }
            landing.remove(at: index).arrived()
        }
    }
}

/// VoiceOver announcements, throttled to one per 1.5 s (high priority skips the throttle).
public final class Announcer {
    public static let shared = Announcer()
    var last: Double = 0
    public func announce(_ text: String, high: Bool = false) {
        let t = CACurrentMediaTime()
        guard high || t - last > 1.5 else { return }
        last = t
        let priority: NSAccessibilityPriorityLevel = high ? .high : .medium
        NSAccessibility.post(element: NSApp as Any, notification: .announcementRequested,
                             userInfo: [.announcement: text, .priority: priority.rawValue])
    }
}
