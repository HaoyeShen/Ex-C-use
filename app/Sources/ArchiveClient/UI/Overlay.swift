import AppKit
import Combine
import QuartzCore
import SwiftUI

/// Transparent panel covering one screen at screen-saver level. Click-through
/// everywhere except over a pill (stop, cancel, now): `OverlayController`
/// turns mouse events on only while the pointer is over one. Never activates
/// Wingpin. `sharingType = .none` keeps it out of ScreenCaptureKit unless the
/// user lets the model see Wingpin.
final class OverlayPanel: NSPanel {
    let displayID: CGDirectDisplayID

    init(screen: NSScreen, displayID: CGDirectDisplayID) {
        self.displayID = displayID
        super.init(contentRect: screen.frame, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
        level = .screenSaver
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        ignoresMouseEvents = true
        isReleasedWhenClosed = false
        hidesOnDeactivate = false
        becomesKeyOnlyIfNeeded = true
        collectionBehavior = [.canJoinAllSpaces, .stationary, .fullScreenAuxiliary, .ignoresCycle]
        sharingType = .none
        setFrame(screen.frame, display: false)
    }
    /// Drive mode lets clicks through this window only while it ignores mouse events.
    override var ignoresMouseEvents: Bool {
        didSet { OwnWindows.set(windowNumber, ignoresMouseEvents: ignoresMouseEvents) }
    }
    override var canBecomeKey: Bool { true }  // Esc on the confirmation pill
    override var canBecomeMain: Bool { false }

    /// Input Wingpin posted itself never reaches the pill: the agent cannot
    /// answer its own question.
    override func sendEvent(_ event: NSEvent) {
        if Self.dropsInjected(event.type, event.cgEvent) { return }
        super.sendEvent(event)
    }

    static let inputTypes: Set<NSEvent.EventType> = [
        .keyDown, .keyUp, .flagsChanged, .leftMouseDown, .leftMouseUp, .rightMouseDown, .rightMouseUp,
        .otherMouseDown, .otherMouseUp,
    ]

    static func dropsInjected(_ type: NSEvent.EventType, _ event: CGEvent?) -> Bool {
        inputTypes.contains(type) && InjectedInput.isOurs(event)
    }
}

struct PillFrameKey: PreferenceKey {
    static var defaultValue: CGRect = .null
    static func reduce(value: inout CGRect, nextValue: () -> CGRect) {
        let n = nextValue()
        if !n.isNull { value = n }
    }
}

/// Everything drawn on one screen: ink, trail, ripple, buddy, bubble, pill.
struct OverlayRootView: View {
    @ObservedObject var model: BuddyModel
    /// Quartz origin of this screen (global points, top-left).
    let origin: CGPoint
    let size: CGSize

    func local(_ p: CGPoint) -> CGPoint { CGPoint(x: p.x - origin.x, y: p.y - origin.y) }

    var body: some View {
        let pose = model.pose
        let peers = model.additionalTips
        let tip = local(pose.tip)
        let center = Theme.Buddy.center(at: tip)
        let bounds = CGRect(origin: .zero, size: size)
        let onThisScreen = bounds.insetBy(dx: -60, dy: -60).contains(tip)
        let ownsTip = bounds.contains(tip)
        ZStack(alignment: .topLeading) {
            Color.clear
            if !model.ink.isEmpty { InkLayer(inks: model.ink, origin: origin, time: pose.time) }
            if model.visible, model.showTrail, !pose.trail.points.isEmpty, !Theme.Motion.reduce {
                AzureTrail(points:pose.trail.points.map(local),opacity:pose.trail.opacity)
            }
            if model.visible {
                ForEach(model.sparks) { spark in
                    if spark.visible(at:pose.time), bounds.insetBy(dx:-ClickSpark.extent,dy:-ClickSpark.extent).contains(local(spark.point)) {
                        ClickSparkView(spark:spark,time:pose.time,level:model.sparkLevel)
                            .position(local(spark.point))
                    }
                }
            }
            if model.visible && model.displayOpacity > 0 {
                ForEach(peers.indices, id: \.self) { index in
                    let target = peers[index]
                    let position = local(target)
                    if bounds.insetBy(dx: -Theme.Buddy.size, dy: -Theme.Buddy.size).contains(position) {
                        let tap = model.sparks.last { $0.point == target && $0.visible(at: pose.time) }
                        BuddyView(state: model.state, micLevel: model.micLevel, time: pose.time,
                                  breath: pose.breath, burst: nil, skin: model.skin,
                                  pressAge: tap.map { pose.time - $0.time }, dragging: false, travel: 0)
                            .position(Theme.Buddy.center(at: position))
                            .opacity(model.displayOpacity)
                            .accessibilityHidden(true).allowsHitTesting(false)
                    }
                }
            }
            if model.visible && onThisScreen && model.displayOpacity > 0 {
                let tap = model.sparks.last { spark in
                    spark.visible(at: pose.time) && abs(spark.point.x - pose.tip.x) < 2 &&
                        abs(spark.point.y - pose.tip.y) < 2
                }
                BuddyView(state: model.state, micLevel: model.micLevel, time: pose.time, breath: pose.breath,
                          burst: model.burstStart.map { pose.time - $0 }, skin: model.skin,
                          pressAge: tap.map { pose.time - $0.time }, dragging: model.isDragging,
                          travel: abs(pose.tilt) / Theme.Buddy.maxTilt)
                    .scaleEffect(Theme.Motion.reduce ? 1 : pose.scale, anchor: Theme.Buddy.anchor)
                    .rotationEffect(.degrees(Theme.Motion.reduce ? 0 : pose.tilt * 0.48), anchor: Theme.Buddy.anchor)
                    .position(x: center.x + pose.shake, y: center.y)
                    .opacity(model.displayOpacity)
                    .allowsHitTesting(false)
            }
            if model.visible, ownsTip, let b = model.presentedBubble {
                let flip = center.x + 24 + 240 > size.width
                let w: CGFloat = 264, h: CGFloat = 140
                // Tail tip sits 16 pt from the body centre (bubble edge 24 pt).
                let x = flip ? center.x - 16 - w / 2 : center.x + 16 + w / 2
                SpeechBubble(bubble: b, time: pose.time, tailOnLeft: !flip)
                    .frame(width: w, height: h, alignment: flip ? .trailing : .leading)
                    .position(x: min(max(w/2,x),size.width-w/2), y: min(max(h/2,center.y),size.height-h/2))
                    .allowsHitTesting(false)
            }
            if ownsTip && (model.showsStatusPill || model.confirm != nil) {
                PillLayout(center:center,screen:size) {
                    PillContent(model: model, time: pose.time)
                        .background(GeometryReader { g in
                            Color.clear.preference(key: PillFrameKey.self, value: g.frame(in: .named("overlay")))
                        })
                }
            }
        }
        .coordinateSpace(name: "overlay")
        .frame(width: size.width, height: size.height)
        .onPreferenceChange(PillFrameKey.self) { r in
            if r.isNull || r.isEmpty {
                if model.pillDisplay == origin { model.pillRect = nil; model.pillDisplay = nil }
            } else if ownsTip {
                model.pillDisplay = origin
                model.pillRect = r.offsetBy(dx: origin.x, dy: origin.y)
            }
        }
        .accessibilityHidden(model.confirm == nil)
    }
}

/// All ink on one screen, drawn in one canvas. Shapes are clipped to their
/// `clip` rects (the target app's windows); labels are not, so a label next
/// to a window edge stays readable.
struct InkLayer: View {
    let inks: [BuddyModel.Ink]
    let origin: CGPoint
    let time: Double

    var body: some View {
        Canvas { ctx, size in
            for ink in inks {
                var c = ctx
                c.opacity = ink.opacity(at: time)
                let r = ink.rect.offsetBy(dx: -origin.x, dy: -origin.y)
                if let clip = ink.clip, ink.shape != "label" {
                    var p = Path()
                    for w in clip { p.addRect(w.offsetBy(dx: -origin.x, dy: -origin.y)) }
                    c.clip(to: p)
                }
                switch ink.shape {
                case "circle":
                    c.stroke(Path(ellipseIn: r), with: .color(ink.color), lineWidth: 3)
                case "highlight":
                    let p = Path(roundedRect: r.insetBy(dx: -3, dy: -3), cornerRadius: 6)
                    c.fill(p, with: .color(ink.color.opacity(0.14)))
                    c.stroke(p, with: .color(ink.color), lineWidth: 2.5)
                case "arrow":
                    guard let e = ink.end else { continue }
                    Self.arrow(&c, from: r.origin, to: CGPoint(x: e.x - origin.x, y: e.y - origin.y), color: ink.color)
                case "label":
                    Self.label(&c, ink.text ?? "", near: r, size: size, color: ink.color)
                case "text":
                    c.draw(c.resolve(Text(ink.text ?? "").font(Theme.Typography.headline).foregroundColor(ink.color)),
                           at: CGPoint(x: r.midX, y: r.midY))
                default:  // rect (inspect)
                    c.stroke(Path(roundedRect: r, cornerRadius: 6), with: .color(ink.color),
                             style: StrokeStyle(lineWidth: 2, dash: [6, 4]))
                }
            }
        }
        .allowsHitTesting(false)
    }

    static func arrow(_ c: inout GraphicsContext, from a: CGPoint, to b: CGPoint, color: Color) {
        let angle = atan2(b.y - a.y, b.x - a.x), head: CGFloat = 14
        var line = Path()
        line.move(to: a)
        line.addLine(to: CGPoint(x: b.x - cos(angle) * head * 0.6, y: b.y - sin(angle) * head * 0.6))
        c.stroke(line, with: .color(color), style: StrokeStyle(lineWidth: 3, lineCap: .round))
        var tip = Path()
        tip.move(to: b)
        tip.addLine(to: CGPoint(x: b.x - cos(angle - .pi / 7) * head, y: b.y - sin(angle - .pi / 7) * head))
        tip.addLine(to: CGPoint(x: b.x - cos(angle + .pi / 7) * head, y: b.y - sin(angle + .pi / 7) * head))
        tip.closeSubpath()
        c.fill(tip, with: .color(color))
    }

    /// A bubble below the target (above it near the bottom edge), kept on screen.
    static func label(_ c: inout GraphicsContext, _ text: String, near r: CGRect, size: CGSize, color: Color) {
        guard !text.isEmpty else { return }
        let t = c.resolve(Text(text).font(Theme.Typography.headline).foregroundColor(.white))
        let m = t.measure(in: CGSize(width: 280, height: 60))
        let w = m.width + 20, h = m.height + 10
        let below = r.maxY + 10 + h < size.height
        let x = min(max(8, r.midX - w / 2), size.width - w - 8)
        let y = below ? r.maxY + 10 : r.minY - 10 - h
        let box = CGRect(x: x, y: y, width: w, height: h)
        c.fill(Path(roundedRect: box, cornerRadius: h / 2), with: .color(color))
        c.draw(t, in: box.insetBy(dx: 10, dy: 5))
    }
}

/// Confirmation pill when a confirm is pending, else the label pill.
struct PillContent: View {
    @ObservedObject var model: BuddyModel
    let time: Double
    var body: some View {
        Group {
            if let c = model.confirm {
                ConfirmPill(summary: c.summary, remaining: c.remaining(at: time), total: c.total, hovering: c.hoverStart != nil,
                            onApprove: { model.answerConfirm(true, source: $0) }, onCancel: { model.answerConfirm(false) })
                    .onHover { model.hoverConfirm($0) }
            } else if model.showsStatusPill {
                LabelPill(state: model.state, text: model.labelText, time: time, skin:model.skin, onStop: { model.onStop?() })
            }
        }
        .animation(Theme.Motion.snappy, value: model.state)
    }
}

/// CADisplayLink retains its target. Keep the controller weak so closing
/// Wingpin never leaves a clock running on the main run loop.
private final class FrameTarget: NSObject {
    weak var owner: OverlayController?
    @objc func frame(_ sender: CADisplayLink) {
        guard let owner else { sender.invalidate(); return }
        owner.step()
    }
}

/// A single, display-synchronised clock for every screen. An idle, detached
/// companion consumes zero animation ticks and never samples the mouse.
public final class OverlayController {
    public let model: BuddyModel
    /// The drawing layer: shapes, ink and the answer card (DrawOverlay.swift).
    public let drawing = DrawOverlayController()
    let controlNotice = ControlNotice()
    public var controlEdgeEnabled: Bool {
        get { controlNotice.edge }
        set { controlNotice.edge = newValue }
    }
    var panels: [OverlayPanel] = []
    private var displayRects: [CGRect] = []
    private var link: CADisplayLink?
    private var watches: Set<AnyCancellable> = []
    private var showing = false
    private var drawingWasActive = false
    private var fastRefresh = false
    private var maxFPS: Float = 60
    private var lastPill: CGRect?
    private var noticeControls: [CGRect] = []
    private var topInsets: [CGFloat] = []
    private let target = FrameTarget()
    var isParked: Bool { link?.isPaused ?? true }

    private func wake() {
        if let link, link.isPaused { link.isPaused = false }
    }

    private func setFrameRate(_ high: Bool) {
        let preferred = min(maxFPS,high ? 120 : 60)
        link?.preferredFrameRateRange = CAFrameRateRange(minimum:min(preferred,30),maximum:preferred,preferred:preferred)
        fastRefresh = high
    }

    private func resetClock() {
        link?.invalidate()
        link = nil
        guard showing, let screen = NSScreen.screens.max(by: { $0.maximumFramesPerSecond < $1.maximumFramesPerSecond }) else { return }
        maxFPS = Float(max(1,screen.maximumFramesPerSecond))
        target.owner = self
        let displayLink = screen.displayLink(target: target,selector:#selector(FrameTarget.frame(_:)))
        link = displayLink
        setFrameRate(true)
        displayLink.add(to:.main,forMode:.common)
    }
    var observer: NSObjectProtocol?

    public init(model: BuddyModel = BuddyModel()) {
        self.model = model
    }

    public func show() {
        showing = true
        drawing.show()
        rebuild()
        watches.removeAll()
        model.requestFrame = { [weak self] in self?.wake() }
        controlNotice.objectWillChange.sink { [weak self] _ in self?.wake() }.store(in:&watches)
        model.objectWillChange.sink { [weak self] _ in self?.wake() }.store(in:&watches)
        drawing.store.objectWillChange.sink { [weak self] _ in self?.wake() }.store(in:&watches)
        if observer == nil {
            observer = NotificationCenter.default.addObserver(
                forName: NSApplication.didChangeScreenParametersNotification, object: nil, queue: .main
            ) { [weak self] _ in
                self?.drawing.rebuild()
                self?.rebuild()
            }
        }
    }

    public func hide() {
        showing = false
        controlNotice.stop()
        link?.invalidate()
        link = nil
        watches.removeAll()
        model.requestFrame = nil
        if let observer { NotificationCenter.default.removeObserver(observer); self.observer = nil }
        lastPill = nil
        panels.forEach { $0.orderOut(nil) }
        OwnWindows.setTakingClicks([])
        OwnWindows.setTakingClicks([],source:"notice")
        noticeControls = []
        drawing.hide()
    }

    /// Let the model see Wingpin: include the overlay in screen capture.
    public func setVisibleToCapture(_ on: Bool) {
        visibleToCapture = on
        panels.forEach { $0.sharingType = on ? .readOnly : .none }
    }

    /// True when the user lets the model see Wingpin: then anything on the
    /// pill can reach the model through a frame.
    public private(set) var visibleToCapture = false

    /// Window numbers to exclude from capture by id (belt and braces).
    public var windowNumbers: [Int] { panels.map(\.windowNumber) }

    func rebuild() {
        for p in panels {
            p.orderOut(nil)
            OwnWindows.set(p.windowNumber, ignoresMouseEvents: false)  // the number may go to another window of ours
        }
        model.pillRect = nil
        model.pillDisplay = nil
        displayRects = []
        topInsets = []
        panels = NSScreen.screens.map { screen in
            let id = (screen.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber)?.uint32Value ?? CGMainDisplayID()
            let p = OverlayPanel(screen: screen, displayID: id)
            let b = CGDisplayBounds(id)
            displayRects.append(b)
            let top = max(screen.safeAreaInsets.top, screen.frame.maxY - screen.visibleFrame.maxY)
            topInsets.append(top)
            let layer = OverlayRootView(model: model, origin: b.origin, size: b.size)
                .overlay(alignment:.top) { ControlNoticeLayer(notice:controlNotice,screenID:id,top:top) }
                .ignoresSafeArea()
            let host = NSHostingView(rootView: layer)
            p.contentView = host
            p.orderFrontRegardless()
            OwnWindows.set(p.windowNumber, ignoresMouseEvents: p.ignoresMouseEvents)
            return p
        }
        if let current = controlNotice.display,
           !panels.contains(where: { $0.displayID == current }), let fallback = panels.first {
            controlNotice.follow(fallback.displayID)
        }
        if !displayRects.contains(where:{ $0.contains(model.pose.tip) }) {
            model.rehome()
        }
        resetClock()
    }

    func step() {
        let pointer = Displays.pointer
        model.pointerDisplay = displayRects.first { $0.contains(pointer) }
        let now = BuddyModel.now
        if !model.canRest { model.advance(pointer: pointer, now: now) }
        let hasDrawings = !drawing.store.items.isEmpty
        if hasDrawings || drawingWasActive { drawing.step(pointer:pointer,now:now) }
        drawingWasActive = hasDrawings
        // Clicks pass through except over a pill.
        let pill = model.showsStatusPill || model.confirm != nil ? model.pillRect?.insetBy(dx: -2, dy: -2) : nil
        // The pill takes clicks once the pointer reaches it, so drive mode
        // treats it as a window on top even while the panel lets clicks through.
        if pill != lastPill {
            OwnWindows.setTakingClicks(pill.map { [$0] } ?? [])
            lastPill = pill
        }
        let zones: [CGRect]
        if let id = controlNotice.display, let i = panels.firstIndex(where: { $0.displayID == id }) {
            zones = controlNotice.controls(screen:displayRects[i],top:topInsets[i])
        } else {
            zones = []
        }
        if noticeControls != zones {
            noticeControls = zones
            OwnWindows.setTakingClicks(zones,source:"notice")
        }
        let overControl = (pill?.contains(pointer) ?? false) || zones.contains { $0.contains(pointer) }
        for (index, p) in panels.enumerated() {
            let receive = overControl && displayRects[index].contains(pointer)
            if p.ignoresMouseEvents == receive { p.ignoresMouseEvents = !receive }
        }
        let active = model.flight != nil || !model.sparks.isEmpty || !model.pose.trail.points.isEmpty || model.tracePath != nil || model.followPointer
        if active != fastRefresh { setFrameRate(active) }
        if model.canRest && pill == nil && zones.isEmpty && !hasDrawings && !drawingWasActive { link?.isPaused = true }
    }
}
