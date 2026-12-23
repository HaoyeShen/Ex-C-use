import Foundation

/// What stops a typed or spoken request before Wingpin can act on it,
/// checked when the request is made, so a missing permission is named in the
/// answer card instead of the request going nowhere.
///
/// The usual case is an install done by someone else (or by an AI agent in a
/// terminal): the permissions end up on the terminal, not on Wingpin.app,
/// and Wingpin "does not take input". Each problem says it is Wingpin that
/// needs the switch, where the switch is, and what to do after.
public enum InputReadiness {
    public enum Input: Sendable { case typed, spoken }

    public enum Microphone: String, Codable, Sendable {
        case allowed
        case notAsked = "not-asked"
        case denied
        case restricted
    }

    /// The app's own grants, read without prompting.
    public struct Permissions: Equatable, Sendable {
        /// `CGPreflightScreenCaptureAccess()`. It can say no while capture
        /// works (right after a grant, or after an update), so it is never
        /// the only evidence: see `screenFramesSeen`.
        public var screenRecording: Bool
        public var accessibility: Bool
        public var microphone: Microphone
        /// A real screen frame (not the gray self-test frame) arrived from
        /// the capture stream within `framesSeenWindow`. ScreenCaptureKit
        /// delivers no frame without the grant, so this proves it works.
        public var screenFramesSeen: Bool

        public init(screenRecording: Bool, accessibility: Bool, microphone: Microphone,
                    screenFramesSeen: Bool = false) {
            self.screenRecording = screenRecording
            self.accessibility = accessibility
            self.microphone = microphone
            self.screenFramesSeen = screenFramesSeen
        }

        /// Screen Recording works: macOS says so, or a frame just proved it.
        public var screenRecordingWorks: Bool { screenRecording || screenFramesSeen }
    }

    /// How recent a captured frame must be to count as proof of the grant.
    public static let framesSeenWindow: TimeInterval = 5

    /// True when `lastFrame` is within `framesSeenWindow` before `now`.
    public static func framesSeen(lastFrame: Date?, now: Date = Date()) -> Bool {
        guard let lastFrame else { return false }
        let age = now.timeIntervalSince(lastFrame)
        return age >= 0 && age <= framesSeenWindow
    }

    public struct Problem: Equatable, Sendable {
        /// Stable name, also written to the status file `ecu-client doctor` reads.
        public let id: String
        /// Short, for the companion (40 characters at most).
        public let short: String
        /// What is missing and how to fix it.
        public let full: String
    }

    static var settings: String { ECUL10n.text("系统设置 → 隐私与安全性") }

    public static func screenRecording() -> Problem {
        Problem(id: "screen-recording", short: ECUL10n.text("请为 Wingpin 开启屏幕录制"),
                full: ECUL10n.choose("Wingpin 无法查看屏幕：尚未获得屏幕录制权限。请打开 \(settings) → ", "Wingpin needs screen recording access. Go to \(settings) → ")
                    + ECUL10n.text("屏幕录制，开启 Wingpin（不是终端），然后退出并重开应用。")
                    + ECUL10n.text("若已开启但仍提示，请先用「-」移除再用「+」重新添加。"))
    }

    /// Settings note for a switch that is on in System Settings but does not
    /// hold for this copy of Wingpin: macOS keeps the grant of an older build
    /// (an update or a rebuild changes the signature). Nil when nothing is off.
    public static func staleGrantNote(_ p: Permissions, controlName: String = ControlPermission.name()) -> String? {
        var off: [String] = []
        if !p.screenRecordingWorks { off.append(ECUL10n.text("屏幕录制")) }
        if !p.accessibility { off.append(controlName == "Accessibility" ? ECUL10n.text("辅助功能") : controlName) }
        guard !off.isEmpty else { return nil }
        return ECUL10n.choose("系统设置中已开启？更新或重签后 macOS 可能保留了旧版授权记录。请在 \(off.joined(separator: "、")) 中选中 Wingpin，", "Already enabled? macOS can retain old permissions after an update. Select Wingpin under \(off.joined(separator: " and ")). ")
            + ECUL10n.text("用「-」移除并用「+」重新添加当前应用，然后退出重开。")
    }

    public static func accessibility(controlName: String = ControlPermission.name()) -> Problem {
        let localName = controlName == "Accessibility" ? ECUL10n.text("辅助功能") : controlName
        return Problem(id: "accessibility",
                short: controlName == "Accessibility" ? ECUL10n.text("请为 Wingpin 开启辅助功能") : ECUL10n.text("请在保护覆盖中允许 Wingpin"),
                full: ECUL10n.choose("Wingpin 无法读取或操作其他应用：尚未获得\(localName)权限。请打开 \(settings) → \(localName)，", "Wingpin needs \(localName) permission to read or control other apps. Go to \(settings) → \(localName). ")
                    + ECUL10n.text("开启 Wingpin（不是终端）。若已开启，请关闭后再开，或移除后重新添加当前应用。"))
    }

    public static func microphone(_ state: Microphone) -> Problem? {
        switch state {
        case .allowed, .notAsked:
            return nil  // not asked yet: starting the mic asks macOS
        case .denied:
            return Problem(id: "microphone", short: ECUL10n.text("请为 Wingpin 开启麦克风"),
                           full: ECUL10n.choose("Wingpin 无法接收语音：麦克风权限已关闭。请打开 \(settings) → 麦克风开启 Wingpin，或直接输入文字。", "Microphone access is off. Enable Wingpin under \(settings) → Microphone or enter a task using the keyboard."))
        case .restricted:
            return Problem(id: "microphone", short: ECUL10n.text("当前设备限制了麦克风"),
                           full: ECUL10n.text("Wingpin 无法接收语音：麦克风受系统策略或屏幕使用时间限制，请改用文字输入。"))
        }
    }

    /// Every problem for this input, most basic first. Screen Recording and
    /// Accessibility matter in every mode: without Accessibility, frames are
    /// held (password fields cannot be hidden), so the model sees nothing.
    public static func problems(_ p: Permissions, for input: Input,
                                controlName: String = ControlPermission.name()) -> [Problem] {
        var out: [Problem] = []
        if input == .spoken, let mic = microphone(p.microphone) { out.append(mic) }
        if !p.screenRecordingWorks { out.append(screenRecording()) }
        if !p.accessibility { out.append(accessibility(controlName: controlName)) }
        return out
    }

    /// The problem that stops this request, nil when it can go.
    public static func blocking(_ p: Permissions, for input: Input,
                                controlName: String = ControlPermission.name()) -> Problem? {
        problems(p, for: input, controlName: controlName).first
    }

    // MARK: - Status file for `ecu-client doctor`

    /// What the app found, written to Application Support so `ecu-client doctor`
    /// (run in a terminal, whose own permissions are a different app's) can
    /// say what Wingpin.app itself is missing. No keys, no text, no paths
    /// other than the app's own.
    public struct Status: Codable, Equatable, Sendable {
        public var version = 1
        public var checkedAt: String
        public var appPath: String
        /// What macOS's preflight says.
        public var screenRecording: Bool
        /// A captured frame arrived in the last few seconds. True with
        /// `screenRecording` false means the preflight was wrong.
        public var screenFramesSeen: Bool
        public var accessibility: Bool
        public var microphone: Microphone
        /// "saved", "missing" or "not-needed" for the selected model.
        public var modelKey: String
        public var provider: String
        /// Nil when the talk shortcut works.
        public var talkShortcutProblem: String?
        public var problems: [String]

        enum CodingKeys: String, CodingKey {
            case version, checkedAt = "checked_at", appPath = "app_path", screenRecording = "screen_recording"
            case screenFramesSeen = "screen_frames_seen", accessibility, microphone, modelKey = "model_key", provider
            case talkShortcutProblem = "talk_shortcut_problem", problems
        }

        public init(checkedAt: Date, appPath: String, permissions p: Permissions, provider: String,
                    modelKey: String, talkShortcutProblem: String?) {
            self.checkedAt = ISO8601DateFormatter().string(from: checkedAt)
            self.appPath = appPath
            screenRecording = p.screenRecording
            screenFramesSeen = p.screenFramesSeen
            accessibility = p.accessibility
            microphone = p.microphone
            self.provider = provider
            self.modelKey = modelKey
            self.talkShortcutProblem = talkShortcutProblem
            var ids = InputReadiness.problems(p, for: .spoken).map(\.id)
            if modelKey == "missing" { ids.append("model-key") }
            if talkShortcutProblem != nil { ids.append("talk-shortcut") }
            problems = ids
        }
    }

    public static func statusURL(home: URL = FileManager.default.homeDirectoryForCurrentUser) -> URL {
        home.appendingPathComponent("Library/Application Support/Ex C-use/readiness.json")
    }

    /// Writes the status, readable by this user only. Never throws: a status
    /// that cannot be written only means doctor says "not recorded".
    public static func write(_ status: Status, to url: URL = statusURL()) {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        guard let data = try? enc.encode(status) else { return }
        let dir = url.deletingLastPathComponent()
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true,
                                                 attributes: [.posixPermissions: 0o700])
        guard (try? data.write(to: url, options: .atomic)) != nil else { return }
        try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: url.path)
    }
}
