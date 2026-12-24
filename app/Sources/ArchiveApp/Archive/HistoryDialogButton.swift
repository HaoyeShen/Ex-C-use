import AppKit
import ArchiveCore
import SwiftUI

/// The two actions in the history prompt live in the same window as the
/// cards. AppKit tracks a complete press and release on the native button;
/// the glass and dimming layers never receive clicks over its bounds.
struct HistoryDialogButton: NSViewRepresentable {
    let delete: Bool
    let action: () -> Void
    @Environment(\.isEnabled) private var enabled

    final class Control: NSButton {
        var deleteAction = false
        var invoke: (() -> Void)?
        private var armed = false

        private func inside(_ event: NSEvent) -> Bool {
            guard isEnabled, let window, event.window === window, window.isVisible,
                  !isHiddenOrHasHiddenAncestor else { return false }
            let pt = convert(event.locationInWindow, from: nil)
            // An NSHostingView without clipping can expose a visibleRect as
            // large as the owner window. The release must be in this button.
            return bounds.contains(pt) && visibleRect.contains(pt)
        }
        // Let the owner window deliver down, drag and up normally. Avoid the
        // nested tracking loop, which loses the release on panel transitions.
        override func mouseDown(with event: NSEvent) {
            armed = inside(event)
            highlight(armed)
        }
        override func mouseDragged(with event: NSEvent) {
            highlight(armed && inside(event))
        }
        override func mouseUp(with event: NSEvent) {
            let shouldSend = armed && inside(event)
            disarm()
            if shouldSend { _ = sendAction(action, to: target) }
        }
        func disarm() {
            armed = false
            highlight(false)
        }
        override func viewWillMove(toWindow newWindow: NSWindow?) {
            disarm()
            super.viewWillMove(toWindow: newWindow)
        }
        override var mouseDownCanMoveWindow: Bool { false }
        override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
        // The default NSButton key equivalent schedules a delayed click.
        // Dismiss synchronously so a new prompt cannot inherit that click.
        override func performKeyEquivalent(with event: NSEvent) -> Bool {
            guard !deleteAction, event.type == .keyDown, event.keyCode == 53,
                  event.modifierFlags.intersection([.command, .option, .control, .shift]).isEmpty,
                  let window, event.window === window, isEnabled, !isHiddenOrHasHiddenAncestor else { return false }
            disarm()
            if !event.isARepeat { _ = sendAction(action, to: target) }
            return true
        }
        override func keyDown(with event: NSEvent) {
            if event.keyCode == 36 || event.keyCode == 76 { return }
            super.keyDown(with: event)
        }
        @objc func clicked(_ sender: NSButton) {
            guard sender === self, isEnabled, window?.isVisible == true, !isHiddenOrHasHiddenAncestor else { return }
            invoke?()
        }

        override func draw(_ dirtyRect: NSRect) {
            let dark = effectiveAppearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua
            let path = NSBezierPath(roundedRect: bounds.insetBy(dx: 0.75, dy: 0.75), xRadius: 11, yRadius: 11)
            let top: NSColor, bottom: NSColor
            if deleteAction {
                top = NSColor(srgbRed: 0.80, green: 0.18, blue: 0.31, alpha: 1)
                bottom = NSColor(srgbRed: 0.67, green: 0.10, blue: 0.25, alpha: 1)
            } else {
                top = NSColor(white: 1, alpha: dark ? 0.21 : 0.95)
                bottom = NSColor(srgbRed: 0.63, green: 0.78, blue: 1, alpha: dark ? 0.15 : 0.36)
            }
            NSGradient(starting: top, ending: bottom)?.draw(in: path, angle: isFlipped ? 90 : -90)
            if isHighlighted {
                NSColor.black.withAlphaComponent(0.16).setFill()
                path.fill()
            }
            (dark || deleteAction ? NSColor.white.withAlphaComponent(0.32) :
                NSColor.systemBlue.withAlphaComponent(0.21)).setStroke()
            path.lineWidth = 1
            path.stroke()
            let text = NSAttributedString(string: title, attributes: [
                .font: NSFont.systemFont(ofSize: 15, weight: .semibold),
                .foregroundColor: (deleteAction || dark) ? NSColor.white :
                    NSColor(srgbRed: 0.08, green: 0.19, blue: 0.33, alpha: 1)
            ])
            text.draw(at: NSPoint(x: (bounds.width - text.size().width) / 2,
                                  y: (bounds.height - text.size().height) / 2))
        }
    }

    func makeNSView(context: Context) -> Control {
        let b = Control(frame: .zero)
        b.isBordered = false
        b.setButtonType(.momentaryPushIn)
        b.setContentHuggingPriority(.defaultLow, for: .horizontal)
        b.setContentHuggingPriority(.defaultLow, for: .vertical)
        b.deleteAction = delete
        b.target = b
        b.action = #selector(Control.clicked(_:))
        b.identifier = .init(delete ? "history.confirm" : "history.cancel")
        b.setAccessibilityIdentifier(b.identifier?.rawValue)
        b.keyEquivalent = delete ? "" : "\u{1b}"
        b.keyEquivalentModifierMask = []
        return b
    }

    func updateNSView(_ b: Control, context: Context) {
        b.title = delete ? ECUL10n.choose("删除", "Delete") : ECUL10n.text("取消")
        b.setAccessibilityLabel(b.title)
        b.isEnabled = enabled
        b.invoke = action
        b.needsDisplay = true
    }

    static func dismantleNSView(_ b: Control, coordinator: ()) {
        b.disarm()
        b.invoke = nil
        b.target = nil
        b.action = nil
    }
}
