import AppKit
import SwiftUI

/// A transient child window, shared by the console, the menu-bar item and
/// drawings. It never promotes a drawing or the status item to the main window.
/// Keyboard handling is local to the key panel. Only outside *clicks* are
/// observed across apps, and no event contents are retained.
@MainActor
final class WingpinFlyout: NSPanel {
    private(set) static var active: WingpinFlyout?
    private weak var source: NSView?
    private weak var owner: NSWindow?
    private var ownerWasKey = false
    private var monitors: [Any] = []
    private var observers: [NSObjectProtocol] = []
    private var end: (() -> Void)?
    private var handleKey: ((NSEvent) -> Bool)?
    private var dialog = false
    private var activeOwner: Bool { owner?.isVisible == true && source?.window === owner }
    override var canBecomeKey: Bool { !ignoresMouseEvents && alphaValue > 0 }
    override var canBecomeMain: Bool { false }

    /// Coordinates here are AppKit screen points, including negative origins.
    static func placement(for size: CGSize, anchor: CGRect, visible: CGRect,
                          centered: Bool = false, scrollable: Bool = false) -> CGRect {
        let area = visible.insetBy(dx: 7, dy: 7)
        let width = min(size.width, area.width)
        var height = min(size.height, area.height)
        let below = anchor.minY - area.minY - 7
        let above = area.maxY - anchor.maxY - 7
        if scrollable, !centered {
            height = min(height, max(100, max(above, below)))
            height = WingpinMenu.wholeRows(fitting: height)
        }
        let x = min(max(area.minX, anchor.midX - width / 2), area.maxX - width)
        let idealY = centered ? anchor.midY - height / 2 :
            (below >= height || below >= above ? anchor.minY - height - 7 : anchor.maxY + 7)
        let y = min(max(area.minY, idealY), area.maxY - height)
        return CGRect(x: x.rounded(), y: y.rounded(), width: width, height: height)
    }

    @discardableResult
    static func open<Content: View>(at source: NSView, point: CGPoint? = nil, size: CGSize,
                                    scrollable: Bool = false, dialog: Bool = false,
                                    key: ((NSEvent) -> Bool)? = nil,
                                    onClose: @escaping () -> Void = {},
                                    @ViewBuilder content: (_ dismiss: @escaping () -> Void) -> Content) -> WingpinFlyout? {
        guard let owner = source.window, owner.isVisible, !source.isHiddenOrHasHiddenAncestor,
              !source.visibleRect.isEmpty else { return nil }
        let rect = point.map { CGRect(origin: $0, size: .zero) }
            ?? owner.convertToScreen(source.convert(source.visibleRect, to: nil))
        let anchor = dialog ? owner.frame : rect
        guard let screen = NSScreen.screens.first(where: { $0.frame.contains(CGPoint(x: anchor.midX, y: anchor.midY)) })
                ?? owner.screen else { return nil }
        // Opening another menu must never stand in for dismissing a consent
        // question. Only an explicit choice inside the question can approve it.
        if active?.dialog == true { return nil }
        active?.dismiss()
        let frame = placement(for: size, anchor: anchor, visible: screen.visibleFrame,
                              centered: dialog, scrollable: scrollable)
        let panel = WingpinFlyout(contentRect: frame, styleMask: [.borderless, .nonactivatingPanel],
                                  backing: .buffered, defer: false)
        panel.source = source
        panel.owner = owner
        panel.ownerWasKey = owner.isKeyWindow
        panel.dialog = dialog
        panel.end = onClose
        panel.handleKey = key
        panel.isReleasedWhenClosed = false
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = true
        panel.isRestorable = false
        panel.isMovable = false
        panel.hidesOnDeactivate = false
        panel.animationBehavior = .none
        panel.sharingType = .none
        panel.appearance = source.effectiveAppearance
        panel.level = NSWindow.Level(rawValue: max(owner.level.rawValue, NSWindow.Level.popUpMenu.rawValue))
        panel.collectionBehavior = [.transient, .ignoresCycle, .fullScreenAuxiliary, .moveToActiveSpace]
        let view = FirstClickHostingView(rootView: content { [weak panel] in panel?.dismiss() }
            .modifier(WingpinFlyoutChrome()))
        view.sizingOptions = []
        panel.contentView = view
        panel.setFrame(frame, display: false)
        OwnWindows.set(panel.windowNumber, ignoresMouseEvents: false)
        active = panel
        if !(source is NSStatusBarButton) { owner.addChildWindow(panel, ordered: .above) }
        panel.watch(owner)
        if panel.canBecomeKey {
            panel.makeKeyAndOrderFront(nil)
        } else {
            panel.orderBack(nil)
        }
        return panel
    }

    private func watch(_ owner: NSWindow) {
        func stop(on name: Notification.Name, object: AnyObject?) {
            observers.append(NotificationCenter.default.addObserver(forName: name, object: object, queue: .main) {
                [weak self] _ in MainActor.assumeIsolated { self?.dismiss() }
            })
        }
        for name in [NSWindow.willCloseNotification, NSWindow.didMiniaturizeNotification,
                     NSWindow.didMoveNotification, NSWindow.didResizeNotification, NSWindow.didChangeScreenNotification] {
            stop(on: name, object: owner)
        }
        stop(on: NSApplication.didResignActiveNotification, object: nil)
        stop(on: NSApplication.didHideNotification, object: nil)
        stop(on: NSApplication.didChangeScreenParametersNotification, object: nil)
        if let clip = source?.enclosingScrollView?.contentView {
            stop(on: NSView.boundsDidChangeNotification, object: clip)
        }
        guard canBecomeKey else { return }
        let clicks: NSEvent.EventTypeMask = [.leftMouseDown, .rightMouseDown, .otherMouseDown]
        if let local = NSEvent.addLocalMonitorForEvents(matching: clicks.union(.scrollWheel), handler: { [weak self] event in
            guard let self, event.window !== self, self.isVisible else { return event }
            let inOwner = event.window === self.owner
            let onButton = inOwner && self.source is WingpinAnchor.Anchor && self.source.map {
                $0.bounds.contains($0.convert(event.locationInWindow, from: nil))
            } == true
            let consume = (self.dialog && inOwner) || (onButton && event.type == .leftMouseDown)
            self.dismiss()
            return consume ? nil : event
        }) { monitors.append(local) }
        if let global = NSEvent.addGlobalMonitorForEvents(matching: clicks, handler: { [weak self] _ in
            self?.dismiss()
        }) { monitors.append(global) }
    }

    override func sendEvent(_ event: NSEvent) {
        if !activeOwner && (event.type == .keyDown || event.type == .leftMouseUp) { dismiss(); return }
        if event.type == .keyDown {
            if event.keyCode == 53 { dismiss(); return }
            if dialog && (event.keyCode == 36 || event.keyCode == 76) { return }
            if handleKey?(event) == true { return }
        }
        super.sendEvent(event)
    }

    override func cancelOperation(_ sender: Any?) { dismiss() }

    override func resignKey() {
        super.resignKey()
        // Do not close during a key-window transition started by dismiss().
        if Self.active === self { dismiss() }
    }

    func dismiss() {
        guard Self.active === self else { return }
        Self.active = nil
        let closeAction = end
        end = nil
        handleKey = nil
        monitors.forEach { NSEvent.removeMonitor($0) }
        monitors.removeAll()
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        observers.removeAll()
        let restore = ownerWasKey && isKeyWindow && NSApp.isActive
        parent?.removeChildWindow(self)
        orderOut(nil)
        close()
        if restore, let owner, owner.isVisible, owner.canBecomeKey, NSApp.keyWindow == nil {
            owner.makeKey()
        }
        closeAction?()
    }
}

private struct WingpinFlyoutChrome: ViewModifier {
    @Environment(\.accessibilityReduceMotion) private var reduce
    @SwiftUI.State private var appeared = false

    func body(content: Content) -> some View {
        content
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .background { WingpinGlassSurface() }
            .clipShape(RoundedRectangle(cornerRadius: 20, style: .continuous))
            .overlay { WingpinGlassRim() }
            .scaleEffect(appeared || reduce ? 1 : 0.972, anchor: .center)
            .opacity(appeared || reduce ? 1 : 0.86)
            .animation(reduce ? nil : .spring(duration: 0.20, bounce: 0.10), value: appeared)
            .onAppear { appeared = true }
    }
}

/// A noninteractive anchor tracks the actual button, not a cached mouse point.
/// A removed, reused or disabled control must not leave an actionable menu.
struct WingpinAnchor: NSViewRepresentable {
    final class Anchor: NSView {
        weak var panel: WingpinFlyout?
        var signature: AnyHashable?
        var request = 0
        var closing = false
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        override func viewWillMove(toWindow newWindow: NSWindow?) {
            if window != nil && newWindow !== window { cancel() }
            super.viewWillMove(toWindow: newWindow)
        }
        func cancel() {
            let wasPresented = panel != nil
            panel?.dismiss()
            panel = nil
            if !wasPresented { request &+= 1 }
            closing = false
        }
    }
    @Binding var presented: Bool
    var signature: AnyHashable?
    var show: (NSView, @escaping () -> Void) -> WingpinFlyout?
    @Environment(\.isEnabled) private var enabled
    @Environment(\.colorScheme) private var scheme

    func makeNSView(context: Context) -> Anchor { Anchor() }

    func updateNSView(_ anchor: Anchor, context: Context) {
        guard presented else { anchor.cancel(); return }
        guard !anchor.closing else { return }
        if anchor.panel != nil {
            if !enabled || anchor.signature != signature { anchor.panel?.dismiss() }
            return
        }
        anchor.request &+= 1
        let request = anchor.request
        let binding = $presented
        let close = { [weak anchor] in
            guard let anchor, anchor.request == request else { return }
            anchor.closing = true
            DispatchQueue.main.async { [weak anchor] in
                guard let anchor, anchor.request == request else { return }
                if binding.wrappedValue { binding.wrappedValue = false }
                anchor.panel = nil
                anchor.closing = false
            }
        }
        DispatchQueue.main.async { [weak anchor] in
            guard let anchor, anchor.request == request, binding.wrappedValue else { return }
            guard enabled else { close(); return }
            anchor.signature = signature
            anchor.appearance = NSAppearance(named: scheme == .dark ? .darkAqua : .aqua)
            anchor.panel = show(anchor, close)
            if anchor.panel == nil { close() }
        }
    }

    static func dismantleNSView(_ anchor: Anchor, coordinator: ()) { anchor.cancel() }
}

public extension View {
    /// The search/preview/confirmation surface shares menu positioning,
    /// dismissal and window ownership. Never map Return to permission.
    func wingpinPopup<Body: View>(isPresented: Binding<Bool>, size: CGSize,
                                  dialog: Bool = false, identity: AnyHashable? = nil,
                                  @ViewBuilder content: @escaping () -> Body) -> some View {
        background {
            WingpinAnchor(presented: isPresented, signature: identity) { view, close in
                WingpinFlyout.open(at: view, size: size, dialog: dialog, onClose: close) { _ in
                    content()
                }
            }
        }
    }
}
