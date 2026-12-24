import Foundation

/// A global keyboard shortcut: one key plus modifiers. Pure, so the rules
/// (defaults, display, conflicts) are tested without registering anything.
public struct Shortcut: Codable, Equatable, Hashable, Sendable {
    public enum Modifier: String, Codable, CaseIterable, Comparable, Sendable {
        case control, option, shift, cmd
        public var symbol: String {
            switch self {
            case .control: return "⌃"
            case .option: return "⌥"
            case .shift: return "⇧"
            case .cmd: return "⌘"
            }
        }
        /// Carbon `RegisterEventHotKey` modifier bits (cmdKey, shiftKey, optionKey, controlKey).
        public var carbon: UInt32 {
            switch self {
            case .cmd: return 0x0100
            case .shift: return 0x0200
            case .option: return 0x0800
            case .control: return 0x1000
            }
        }
        public static func < (a: Modifier, b: Modifier) -> Bool {
            allCases.firstIndex(of: a)! < allCases.firstIndex(of: b)!
        }
    }

    public var keyCode: UInt16
    public var modifiers: Set<Modifier>

    public init(keyCode: UInt16, modifiers: Set<Modifier>) {
        self.keyCode = keyCode
        self.modifiers = modifiers
    }

    /// "ctrl+space" -> Shortcut; nil when a key is unknown or there is no
    /// non-modifier key.
    public init?(_ combo: String) {
        guard let keys = Keys.parseCombo(combo) else { return nil }
        var mods = Set<Modifier>()
        var key: UInt16?
        for k in keys {
            switch k {
            case "control", "rightcontrol": mods.insert(.control)
            case "option", "rightoption": mods.insert(.option)
            case "shift", "rightshift": mods.insert(.shift)
            case "cmd", "rightcmd": mods.insert(.cmd)
            default:
                guard key == nil, let c = Keys.codes[k], !Keys.isModifier(k) else { return nil }
                key = c
            }
        }
        guard let key else { return nil }
        self.init(keyCode: key, modifiers: mods)
    }

    /// Push to talk, unchanged since 0.1: hold ⌃Space.
    public static let defaultTalk = Shortcut(keyCode: 49, modifiers: [.control])
    /// Open the command box from any app: ⇧⌘Space. Not ⌃⇧Space (the talk
    /// shortcut where macOS holds ⌃Space for input sources), not ⌃⌥ (the
    /// VoiceOver keys), and none of macOS's own Space shortcuts.
    public static let defaultOpen = Shortcut(keyCode: 49, modifiers: [.shift, .cmd])

    public var carbonModifiers: UInt32 { modifiers.reduce(0) { $0 | $1.carbon } }

    /// From NSEvent.ModifierFlags raw bits (same values as CGEventFlags).
    public static func modifiers(fromFlags raw: UInt64) -> Set<Modifier> {
        var m = Set<Modifier>()
        if raw & 0x0004_0000 != 0 { m.insert(.control) }
        if raw & 0x0008_0000 != 0 { m.insert(.option) }
        if raw & 0x0002_0000 != 0 { m.insert(.shift) }
        if raw & 0x0010_0000 != 0 { m.insert(.cmd) }
        return m
    }

    /// "⌃Space", "⌥⌘K".
    public var display: String {
        modifiers.sorted().map(\.symbol).joined() + Self.keyName(keyCode)
    }

    /// For VoiceOver: "Control and Space", "Option, Command and K".
    public var words: String {
        let mods = modifiers.sorted().map { m -> String in
            switch m {
            case .control: return "Control"
            case .option: return "Option"
            case .shift: return "Shift"
            case .cmd: return "Command"
            }
        }
        let parts = mods + [Self.keyName(keyCode)]
        if parts.count == 1 { return parts[0] }
        return parts.dropLast().joined(separator: ", ") + " and " + parts.last!
    }

    static let named: [UInt16: String] = [
        49: "Space", 36: "Return", 48: "Tab", 51: "Delete", 53: "Esc", 117: "Fwd Delete",
        115: "Home", 119: "End", 116: "Page Up", 121: "Page Down",
        123: "←", 124: "→", 125: "↓", 126: "↑",
        122: "F1", 120: "F2", 99: "F3", 118: "F4", 96: "F5", 97: "F6", 98: "F7", 100: "F8",
        101: "F9", 109: "F10", 103: "F11", 111: "F12", 105: "F13", 107: "F14", 113: "F15",
        106: "F16", 64: "F17", 79: "F18", 80: "F19", 90: "F20",
    ]

    public static func keyName(_ code: UInt16) -> String {
        if let n = named[code] { return n }
        if let k = Keys.codes.first(where: { $0.value == code && $0.key.count == 1 && $0.key != "+" })?.key {
            return k.uppercased()
        }
        return "Key \(code)"
    }

    public static let escapeKeyCode: UInt16 = Keys.escapeKeyCode
    static let functionKeys: Set<UInt16> = [122, 120, 99, 118, 96, 97, 98, 100, 101, 109, 103, 111, 105, 107, 113, 106, 64, 79, 80, 90]
    public var isFunctionKey: Bool { Self.functionKeys.contains(keyCode) }
}

/// What macOS itself holds on this Mac. With more than one keyboard input
/// source, macOS switches the source on ⌃Space (and ⌃⌥Space), which is also
/// Wingpin's talk shortcut: holding it then changes the keyboard layout
/// instead of talking. Pure: the caller reads the two preference values.
public enum SystemShortcuts {
    /// The talk shortcut on a Mac where macOS holds ⌃Space: hold ⌃⇧Space.
    public static let fallbackTalk = Shortcut(keyCode: 49, modifiers: [.control, .shift])

    /// The enabled input-source shortcuts, from `AppleSymbolicHotKeys` in
    /// `com.apple.symbolichotkeys` (60 = previous source, 61 = next source).
    /// A Mac that never changed them has no entry: the macOS defaults apply.
    public static func inputSourceShortcuts(symbolicHotKeys: [String: Any]?) -> [Shortcut] {
        let defaults: [(id: String, shortcut: Shortcut)] = [
            ("60", Shortcut(keyCode: 49, modifiers: [.control])),
            ("61", Shortcut(keyCode: 49, modifiers: [.control, .option])),
        ]
        var out: [Shortcut] = []
        for d in defaults {
            guard let entry = symbolicHotKeys?[d.id] as? [String: Any] else {
                out.append(d.shortcut)
                continue
            }
            guard (entry["enabled"] as? NSNumber)?.boolValue ?? false else { continue }
            let parameters = ((entry["value"] as? [String: Any])?["parameters"] as? [NSNumber]) ?? []
            guard parameters.count >= 3, let key = UInt16(exactly: parameters[1].intValue) else {
                out.append(d.shortcut)
                continue
            }
            out.append(Shortcut(keyCode: key, modifiers: Shortcut.modifiers(fromFlags: parameters[2].uint64Value)))
        }
        return out
    }

    /// Keyboard layouts and input methods among `AppleEnabledInputSources`
    /// (`com.apple.HIToolbox`); the emoji palette and press-and-hold do not count.
    public static func keyboardSources(_ enabled: [[String: Any]]?) -> Int {
        (enabled ?? []).filter { ($0["InputSourceKind"] as? String) != "Non Keyboard Input Method" }.count
    }

    /// True when macOS acts on `s` itself: it switches the input source.
    public static func holds(_ s: Shortcut, symbolicHotKeys: [String: Any]?, keyboardSources: Int) -> Bool {
        keyboardSources > 1 && inputSourceShortcuts(symbolicHotKeys: symbolicHotKeys).contains(s)
    }

    /// The talk shortcut for a user who never picked one: ⌃Space, or ⌃⇧Space
    /// when macOS holds ⌃Space on this Mac.
    public static func defaultTalk(symbolicHotKeys: [String: Any]?, keyboardSources: Int) -> Shortcut {
        holds(Shortcut.defaultTalk, symbolicHotKeys: symbolicHotKeys, keyboardSources: keyboardSources)
            ? fallbackTalk : Shortcut.defaultTalk
    }

    /// Shown in the popover on the launch where a saved ⌃Space was changed.
    public static func movedNote(from old: Shortcut = Shortcut.defaultTalk, to new: Shortcut = fallbackTalk) -> String {
        ECUL10n.choose("按住说话快捷键已自动改为 \(new.display)，因为本机系统将 \(old.display) 用于切换输入法。可在「操作体验 → 高级设置 → 快捷键」中修改。",
                "Push to talk moved to \(new.display) because macOS uses \(old.display) to switch input sources. Change it in Controls → Advanced → Shortcuts.")
    }

    /// Shown in Settings > Shortcuts and the popover when the chosen shortcut is one macOS holds.
    public static func note(_ s: Shortcut) -> String {
        ECUL10n.choose("\(s.display) 会切换本机输入法，请改用其他快捷键，例如 \(fallbackTalk.display)。",
                "\(s.display) switches input sources. Try a different shortcut such as \(fallbackTalk.display).")
    }
}

/// "Is a key saved" answers, remembered for a few seconds. The popover asks
/// for every provider on each redraw while its model card shows, and each
/// answer is a Keychain query. `clear()` after a key is saved or removed.
public final class KeyPresence {
    private var seen: [String: (saved: Bool, at: Date)] = [:]
    private let lookup: (String) -> Bool
    private let now: () -> Date
    public let ttl: TimeInterval

    public init(ttl: TimeInterval = 5, now: @escaping () -> Date = Date.init, lookup: @escaping (String) -> Bool) {
        self.ttl = ttl
        self.now = now
        self.lookup = lookup
    }

    public func has(_ account: String) -> Bool {
        let t = now()
        // Compare with `<` only: on the macOS 27.3 SDK `Date >=` is back-deployed and
        // weakly imported, and macOS 27.2 does not export it (#1167).
        if let hit = seen[account], t.timeIntervalSince(hit.at) < ttl, !(t < hit.at) { return hit.saved }
        let saved = lookup(account)
        seen[account] = (saved, t)
        return saved
    }

    public func clear() { seen.removeAll() }
}

/// Which talk and stop shortcuts are safe to use. A `blocking` conflict is
/// refused in Settings; a warning is shown but the shortcut is kept.
public enum ShortcutRules {
    public struct Conflict: Equatable, Sendable {
        public var message: String
        public var blocking: Bool
    }

    struct Known {
        var combo: String
        var name: String
        var blocking = true
    }

    /// Common macOS system and app shortcuts (US layout key codes).
    static let known: [Known] = [
        Known(combo: "cmd+space", name: "Spotlight"),
        Known(combo: "option+cmd+space", name: "访达搜索"),
        Known(combo: "control+cmd+space", name: "表情与符号"),
        Known(combo: "cmd+tab", name: "切换应用"),
        Known(combo: "shift+cmd+tab", name: "切换应用"),
        Known(combo: "cmd+`", name: "切换窗口"),
        Known(combo: "cmd+q", name: "退出应用"),
        Known(combo: "shift+cmd+q", name: "退出登录"),
        Known(combo: "control+cmd+q", name: "锁定屏幕"),
        Known(combo: "option+cmd+escape", name: "强制退出"),
        Known(combo: "cmd+w", name: "关闭窗口"),
        Known(combo: "cmd+h", name: "隐藏应用"),
        Known(combo: "option+cmd+h", name: "隐藏其他应用"),
        Known(combo: "cmd+m", name: "最小化窗口"),
        Known(combo: "cmd+,", name: "打开设置"),
        Known(combo: "control+cmd+f", name: "切换全屏"),
        Known(combo: "cmd+c", name: "复制"),
        Known(combo: "cmd+v", name: "粘贴"),
        Known(combo: "cmd+x", name: "剪切"),
        Known(combo: "cmd+z", name: "撤销"),
        Known(combo: "shift+cmd+z", name: "重做"),
        Known(combo: "cmd+a", name: "全选"),
        Known(combo: "cmd+s", name: "保存"),
        Known(combo: "cmd+p", name: "打印"),
        Known(combo: "cmd+n", name: "新建"),
        Known(combo: "cmd+o", name: "打开"),
        Known(combo: "cmd+f", name: "查找"),
        Known(combo: "cmd+t", name: "新建标签页"),
        Known(combo: "shift+cmd+3", name: "截屏"),
        Known(combo: "shift+cmd+4", name: "截屏"),
        Known(combo: "shift+cmd+5", name: "截屏"),
        Known(combo: "shift+cmd+/", name: "帮助"),
        Known(combo: "control+up", name: "调度中心"),
        Known(combo: "control+down", name: "显示应用窗口"),
        Known(combo: "control+left", name: "切换桌面"),
        Known(combo: "control+right", name: "切换桌面"),
        Known(combo: "control+space", name: "切换到上一个输入法", blocking: false),
        Known(combo: "control+option+space", name: "切换到下一个输入法", blocking: false),
    ]

    static let table: [Shortcut: Known] = {
        var t: [Shortcut: Known] = [:]
        for k in known { if let s = Shortcut(k.combo) { t[s] = k } }
        return t
    }()

    /// Nil when `s` is fine. `other` is the other Wingpin shortcut (talk vs stop).
    public static func conflict(_ s: Shortcut, other: Shortcut? = nil) -> Conflict? {
        if s.keyCode == Shortcut.escapeKeyCode {
            return Conflict(message: ECUL10n.text("已保留 Esc 用于停止操作。连按两次 Esc 可停止所有任务。"), blocking: true)
        }
        if let other, other == s {
            return Conflict(message: ECUL10n.text("按住说话和停止操作需要使用不同的快捷键。"), blocking: true)
        }
        let strong = s.modifiers.subtracting([.shift])
        if strong.isEmpty && !s.isFunctionKey {
            return Conflict(message: ECUL10n.text("请加上 ⌃、⌥ 或 ⌘，以免打字时误触。"), blocking: true)
        }
        if let k = table[s] {
            let message = k.blocking
                ? ECUL10n.choose("macOS 已将 \(s.display) 用于「\(k.name)」，请选择其他快捷键。",
                "macOS uses \(s.display) for \(ECUL10n.text(k.name)). Choose another shortcut.")
                : ECUL10n.choose("有多个输入法时，macOS 可能会用 \(s.display) \(k.name)。",
                "With multiple input sources, macOS may use \(s.display) to \(ECUL10n.text(k.name)).")
            return Conflict(message: message, blocking: k.blocking)
        }
        return nil
    }

    /// True when Settings may save `s`.
    public static func allowed(_ s: Shortcut, other: Shortcut? = nil) -> Bool {
        !(conflict(s, other: other)?.blocking ?? false)
    }

    /// The same rules against every other Wingpin shortcut (talk, stop, open).
    public static func conflict(_ s: Shortcut, others: [Shortcut]) -> Conflict? {
        if s.keyCode != Shortcut.escapeKeyCode, others.contains(s) {
            return Conflict(message: ECUL10n.choose("Wingpin 已在使用 \(s.display)，请选择其他快捷键。",
                "Wingpin already uses \(s.display). Choose another shortcut."), blocking: true)
        }
        return conflict(s, other: nil)
    }

    public static func allowed(_ s: Shortcut, others: [Shortcut]) -> Bool {
        !(conflict(s, others: others)?.blocking ?? false)
    }
}
