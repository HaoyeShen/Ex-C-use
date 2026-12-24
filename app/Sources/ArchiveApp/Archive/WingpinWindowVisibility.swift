import AppKit

/// Background effects and thumbnails should cost nothing while their window
/// is closed, hidden, minimized or completely occluded. A visible non-key
/// panel still counts (an action may have focused the shared app).
@MainActor
class WingpinWindowVisibility: NSView {
    private(set) var isShowing = false
    private var suspended = false
    var visibilityChanged: (Bool) -> Void = { _ in }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    override func viewWillMove(toWindow next: NSWindow?) {
        if next !== window {
            NotificationCenter.default.removeObserver(self)
            NSWorkspace.shared.notificationCenter.removeObserver(self)
            setShowing(false)
        }
        super.viewWillMove(toWindow: next)
    }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        guard let window else { return }
        let center = NotificationCenter.default
        center.removeObserver(self)
        for name in [NSWindow.didChangeOcclusionStateNotification, NSWindow.didMiniaturizeNotification,
                     NSWindow.didDeminiaturizeNotification, NSWindow.didBecomeKeyNotification,
                     NSWindow.didChangeScreenNotification] {
            center.addObserver(self, selector: #selector(refresh), name: name, object: window)
        }
        center.addObserver(self, selector: #selector(hidden), name: NSWindow.willCloseNotification, object: window)
        center.addObserver(self, selector: #selector(hidden), name: NSApplication.didHideNotification, object: nil)
        center.addObserver(self, selector: #selector(refresh), name: NSApplication.didUnhideNotification, object: nil)
        let workspace = NSWorkspace.shared.notificationCenter
        workspace.removeObserver(self)
        for name in [NSWorkspace.screensDidSleepNotification, NSWorkspace.willSleepNotification,
                     NSWorkspace.sessionDidResignActiveNotification] {
            workspace.addObserver(self, selector: #selector(suspendView), name: name, object: nil)
        }
        for name in [NSWorkspace.screensDidWakeNotification, NSWorkspace.didWakeNotification,
                     NSWorkspace.sessionDidBecomeActiveNotification] {
            workspace.addObserver(self, selector: #selector(resumeView), name: name, object: nil)
        }
        suspended = false
        refresh()
    }
    @objc private func suspendView() { suspended = true; hidden() }
    @objc private func resumeView() { suspended = false; refresh() }
    override func viewDidHide() { super.viewDidHide(); hidden() }
    override func viewDidUnhide() { super.viewDidUnhide(); refresh() }

    @objc private func hidden() { setShowing(false) }
    @objc func refresh() {
        setShowing(!suspended && window?.isVisible == true && window?.isMiniaturized == false &&
                   window?.occlusionState.contains(.visible) == true &&
                   !isHiddenOrHasHiddenAncestor && !NSApp.isHidden)
    }
    private func setShowing(_ value: Bool) {
        guard value != isShowing else { return }
        isShowing = value
        visibilityChanged(value)
    }
}
