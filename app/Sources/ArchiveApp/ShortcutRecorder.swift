import AppKit
import ArchiveCore
import SwiftUI

/// Shows a shortcut and records a new one: press Change, then the keys.
/// Esc cancels. A shortcut macOS already uses is refused with the reason;
/// a soft conflict (input source switching) is kept with a warning.
struct ShortcutRecorder: View {
    enum Slot { case open, talk, stop }
    let slot: Slot
    @Binding var active: Slot?
    var current: Shortcut?
    /// The other Wingpin shortcuts: a new one must differ from each.
    var others: [Shortcut?]
    var clearable: Bool
    var onSet: (Shortcut?) -> Void

    private var recording: Bool { active == slot }
    @ViewState private var monitor: Any?
    // Keep the shortcut itself so any warning follows a language change.
    @ViewState private var problem: Shortcut?

    private var conflict: ShortcutRules.Conflict? {
        (problem ?? current).flatMap { ShortcutRules.conflict($0, others: others.compactMap { $0 }) }
    }

    private func key(_ title: String, spoken: String? = nil) -> some View {
        Text(verbatim: title)
            .font(.system(size: 14, weight: .semibold, design: .rounded))
            .monospacedDigit().lineLimit(1).minimumScaleFactor(0.82)
            .foregroundStyle(SettingsPalette.ink)
            .padding(.horizontal, 8).frame(height: 30)
            .background(SettingsPalette.selection, in: RoundedRectangle(cornerRadius: 9))
            .overlay(RoundedRectangle(cornerRadius: 9).strokeBorder(SettingsPalette.divider))
            .accessibilityLabel(Text(verbatim: spoken ?? title))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 7) {
            if let warning = conflict, !recording {
                Label(warning.blocking ? warning.message : ECUL10n.choose("可能与输入法冲突", "Possible input source conflict"),
                      systemImage: "exclamationmark.triangle")
                    .font(.system(size: 13, weight: .medium))
                    .foregroundStyle(warning.blocking ? SettingsPalette.danger : SettingsPalette.caution)
                    .fixedSize(horizontal: false, vertical: true)
                    .help(warning.message).accessibilityLabel(warning.message)
            }
            HStack(spacing: 6) {
                if slot == .stop, !recording {
                    key("Esc × 2", spoken: ECUL10n.choose("连按两次 Esc", "Press Escape twice"))
                }
                if recording {
                    key(ECUL10n.text("按下组合键"))
                } else if let current {
                    key(current.display, spoken: current.words)
                } else if slot != .stop {
                    key(ECUL10n.text("未设置"))
                }
                Spacer(minLength: 0)
                Button(recording ? ECUL10n.text("取消") :
                            (current == nil ? ECUL10n.choose("添加", "Add") : ECUL10n.choose("更改", "Edit"))) {
                    recording ? stop() : start()
                }
                .buttonStyle(SkyButton()).fixedSize()
                if clearable, current != nil, !recording {
                    Button {
                        problem = nil
                        onSet(nil)
                    } label: {
                        Image(systemName: "minus.circle")
                            .accessibilityLabel(ECUL10n.text("移除"))
                    }.buttonStyle(SkyButton()).help(ECUL10n.text("移除")).fixedSize()
                }
            }
        }
        .onChange(of: active) { if !recording { stop() } }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didResignActiveNotification)) { _ in stop() }
        .onDisappear { stop() }
    }

    func start() {
        problem = nil
        guard monitor == nil else { return }
        active = slot
        monitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { e in
            guard active == slot else { return e }
            let s = Shortcut(keyCode: e.keyCode, modifiers: Shortcut.modifiers(fromFlags: UInt64(e.modifierFlags.rawValue)))
            if s.keyCode == Shortcut.escapeKeyCode && s.modifiers.isEmpty {
                stop()
                return nil
            }
            let c = ShortcutRules.conflict(s, others: others.compactMap { $0 })
            problem = c == nil ? nil : s
            if !(c?.blocking ?? false) { onSet(s) }
            stop()
            return nil  // the recorded keys go nowhere else
        }
    }

    func stop() {
        if active == slot { active = nil }
        if let m = monitor { NSEvent.removeMonitor(m) }
        monitor = nil
    }
}
