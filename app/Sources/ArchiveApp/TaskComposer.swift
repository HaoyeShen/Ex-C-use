import AppKit
import ArchiveCore
import SwiftUI

/// Keep Return local to the task editor. A window-wide shortcut would also
/// fire while editing a provider, choosing a candidate or answering a prompt.
final class TaskTextView: NSTextView {
    enum KeyAction: Equatable { case system, submit, newLine, ignore }

    static func action(keyCode: UInt16, flags: NSEvent.ModifierFlags,
                       marked: Bool, repeated: Bool) -> KeyAction {
        guard keyCode == 36 || keyCode == 76 else { return .system }
        guard !marked else { return .system }
        guard !repeated else { return .ignore }
        let modifiers = flags.intersection([.shift, .command, .option, .control])
        if modifiers == .shift { return .newLine }
        return modifiers.isEmpty ? .submit : .ignore
    }

    var change: ((String) -> Void)?
    var focused: ((Bool) -> Void)?
    var submit: ((String) -> Void)?
    var hint = "" { didSet { if oldValue != hint { needsDisplay = true } } }

    override func keyDown(with event: NSEvent) {
        switch Self.action(keyCode: event.keyCode, flags: event.modifierFlags,
                           marked: hasMarkedText(), repeated: event.isARepeat) {
        case .system:
            super.keyDown(with: event)
        case .newLine:
            insertNewline(nil)
        case .submit:
            guard !string.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return }
            submit?(string)
        case .ignore:
            break
        }
    }

    override func didChangeText() {
        super.didChangeText()
        needsDisplay = true
        if !hasMarkedText() { change?(string) }
    }

    override func unmarkText() {
        let composing = hasMarkedText()
        super.unmarkText()
        if composing { change?(string) }
    }

    override func becomeFirstResponder() -> Bool {
        let ok = super.becomeFirstResponder()
        if ok { focused?(true) }
        return ok
    }

    override func resignFirstResponder() -> Bool {
        let ok = super.resignFirstResponder()
        if ok { focused?(false) }
        return ok
    }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        guard string.isEmpty, !hasMarkedText(), let font else { return }
        let style = NSMutableParagraphStyle()
        style.lineBreakMode = .byTruncatingTail
        (hint as NSString).draw(in: bounds.insetBy(dx: 0, dy: textContainerInset.height),
                                withAttributes: [.font: font, .foregroundColor: NSColor(SettingsPalette.hint),
                                                 .paragraphStyle: style])
    }
}

struct TaskComposer: NSViewRepresentable {
    @Binding var text: String
    @Binding var focused: Bool
    let placeholder: String
    let submit: (String) -> Void

    private static let font = NSFont.systemFont(ofSize: 14, weight: .medium)
    private static let lineHeight = ceil(font.ascender - font.descender + font.leading)

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSScrollView()
        scroll.drawsBackground = false
        scroll.borderType = .noBorder
        scroll.hasHorizontalScroller = false
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.scrollerStyle = .overlay
        let editor = TaskTextView(frame: CGRect(x: 0, y: 0, width: 230, height: 21))
        editor.isRichText = false
        editor.importsGraphics = false
        editor.isAutomaticQuoteSubstitutionEnabled = false
        editor.isAutomaticDashSubstitutionEnabled = false
        editor.isAutomaticTextReplacementEnabled = false
        editor.isAutomaticSpellingCorrectionEnabled = false
        editor.isAutomaticLinkDetectionEnabled = false
        editor.isContinuousSpellCheckingEnabled = false
        editor.allowsUndo = true
        editor.drawsBackground = false
        editor.textColor = NSColor(SettingsPalette.ink)
        editor.insertionPointColor = NSColor(SettingsPalette.accent)
        editor.font = Self.font
        editor.isVerticallyResizable = true
        editor.isHorizontallyResizable = false
        editor.minSize = NSSize(width: 0, height: Self.lineHeight + 4)
        editor.maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
        editor.autoresizingMask = [.width]
        editor.textContainer?.containerSize = NSSize(width: 230, height: CGFloat.greatestFiniteMagnitude)
        editor.textContainer?.widthTracksTextView = true
        editor.textContainer?.lineFragmentPadding = 0
        editor.textContainerInset = NSSize(width: 0, height: 2)
        editor.setAccessibilityIdentifier("task-composer")
        scroll.documentView = editor
        return scroll
    }

    func updateNSView(_ scroll: NSScrollView, context: Context) {
        guard let editor = scroll.documentView as? TaskTextView else { return }
        let help = ECUL10n.choose("回车发送，Shift + 回车换行", "Return to send, Shift + Return for a new line")
        editor.hint = placeholder
        editor.toolTip = help
        editor.setAccessibilityLabel(placeholder)
        editor.setAccessibilityHelp(help)
        editor.change = { value in if text != value { text = value } }
        editor.focused = { value in
            DispatchQueue.main.async { if focused != value { focused = value } }
        }
        editor.submit = submit
        // A SwiftUI refresh, including a language switch, must not replace
        // ongoing IME composition or move the insertion point.
        if !editor.hasMarkedText(), editor.string != text {
            editor.string = text
            let end = NSRange(location: (text as NSString).length, length: 0)
            editor.setSelectedRange(end)
            editor.scrollRangeToVisible(end)
        }
    }

    func sizeThatFits(_ proposal: ProposedViewSize, nsView: NSScrollView, context: Context) -> CGSize? {
        let width = proposal.width.flatMap { $0.isFinite ? $0 : nil } ?? 270
        let line = Self.lineHeight
        let value = (text + "\u{200B}") as NSString
        let box = value.boundingRect(with: NSSize(width: max(width - 1, 1), height: line * 5),
                                     options: [.usesLineFragmentOrigin, .usesFontLeading],
                                     attributes: [.font: Self.font])
        return CGSize(width: width, height: max(line, min(ceil(box.height), line * 5)) + 4)
    }

    static func dismantleNSView(_ view: NSScrollView, coordinator: ()) {
        guard let editor = view.documentView as? TaskTextView else { return }
        editor.change = nil
        editor.submit = nil
        editor.focused = nil
    }
}
