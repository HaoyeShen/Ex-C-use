import Foundation

/// What the companion says when something goes wrong, in two sizes: a plain
/// line that fits the 40-character overlay label, and the full reason for the
/// answer card. Pure, so every message is testable without a window.
public struct CompanionNotice: Equatable, Sendable {
    /// The overlay label's limit, in characters.
    public static let limit = 40

    /// At most `limit` characters, plain words, never cut mid-word.
    public let short: String
    /// Everything we know, for the answer card.
    public let full: String

    public init(short: String, full: String) {
        self.short = Self.fit(short)
        self.full = full
    }

    /// `text` on one line within `limit` characters: whole words, then "…".
    public static func fit(_ text: String, limit: Int = limit) -> String {
        let one = text.split(whereSeparator: \.isNewline).joined(separator: " ")
            .split(separator: " ", omittingEmptySubsequences: true).joined(separator: " ")
        guard one.count > limit else { return one }
        var out = ""
        for word in one.split(separator: " ") {
            let next = out.isEmpty ? String(word) : out + " " + word
            if next.count > limit - 1 { break }
            out = next
        }
        if out.isEmpty { out = String(one.prefix(limit - 1)) }  // one long word
        while let last = out.last, ",;:-".contains(last) { out.removeLast() }
        return out + "…"
    }

    // MARK: - Errors from the brain (`error` events)

    /// A plain line for an `error` event. Short messages pass as they are;
    /// long ones get a plain summary by code, and the card keeps the message.
    public static func error(code: String, message: String) -> CompanionNotice {
        let msg = message.trimmingCharacters(in: .whitespacesAndNewlines)
        if msg.count <= limit, !msg.isEmpty { return CompanionNotice(short: msg, full: withNextStep(msg, code: code)) }
        let lower = msg.lowercased()
        let short: String
        switch code {
        case "timeout":
            short = "Took too long, so I stopped"
        case "stuck":
            short = "Stuck on the same step, so I stopped"
        case "max_turns":
            short = "Ran out of steps before finishing"
        case "unverified":
            short = "Done, but I could not confirm it"
        case "instant":
            short = "That command did not run"
        case "insert":
            short = "Insert did not run"
        case "agent_acting":
            short = "Another agent is acting"
        case "acting_lock":
            short = "Cannot create the acting lock"
        case "audio", "audio_busy", "audio_empty":
            short = "I could not hear that"
        case "capture_start":
            short = "Screen capture stopped"
        default:
            short = modelProblem(lower)?.short ?? "That did not work"
        }
        return CompanionNotice(short: short, full: withNextStep(msg.isEmpty ? short : msg, code: code))
    }

    /// The next step for each model failure, in the words the service uses.
    static let keyStep = "Re-enter the key in Settings > Models."
    static let quotaStep = "Wait a minute or pick another model."
    static let slowStep = "Try again, or pick a faster model."
    static let networkStep = "Check your connection or proxy, then try again."

    static func modelProblem(_ lower: String) -> (short: String, step: String)? {
        if lower.contains("401") || lower.contains("403") || lower.contains("api key") || lower.contains("unauthorized") {
            return ("The model refused the key", keyStep)
        } else if lower.contains("429") || lower.contains("quota") || lower.contains("rate limit") {
            return ("The model is busy or out of quota", quotaStep)
        } else if lower.contains("timed out") || lower.contains("took longer") || lower.contains("timeout") {
            return ("The model took too long", slowStep)
        } else if lower.contains("connect") || lower.contains("network") || lower.contains("offline") {
            return ("Could not reach the model", networkStep)
        }
        return nil
    }

    /// The card says what to do next for a model failure, unless the brain
    /// already did (it leads its message with the step).
    static func withNextStep(_ full: String, code: String) -> String {
        let named = ["timeout", "stuck", "max_turns", "unverified", "instant", "insert", "agent_acting", "acting_lock",
                     "audio", "audio_busy", "audio_empty", "capture_start"]
        guard !named.contains(code), let step = modelProblem(full.lowercased())?.step else { return full }
        let known = [keyStep, quotaStep, slowStep, networkStep, "Re-enter the key", "Wait a minute",
                     "Try again in a minute", "Check your connection"]
        if known.contains(where: { full.contains($0) }) { return full }
        return full + (full.hasSuffix(".") ? " " : ". ") + step
    }

    // MARK: - The connection to the brain

    /// Lost the connection; Wingpin is trying again by itself.
    public static func reconnecting(reason: String, attempt: Int, of total: Int) -> CompanionNotice {
        let why = reason.trimmingCharacters(in: .whitespacesAndNewlines)
        return CompanionNotice(
            short: "连接断开，正在重连",
            full: "Wingpin 与本地服务断开连接" + (why.isEmpty ? "" : "（\(why)）")
                + "。正在自动重连（第 \(attempt)/\(total) 次），恢复前不会执行操作。")
    }

    /// Back after a lost connection.
    public static let reconnected = CompanionNotice(
        short: "已恢复连接",
        full: "Wingpin 已重新连接本地服务。断连时正在进行的任务已停止，如需继续请重新发起。")

    /// Every try failed: the user decides what next.
    public static func gaveUp(reason: String, tries: Int) -> CompanionNotice {
        let why = reason.trimmingCharacters(in: .whitespacesAndNewlines)
        return CompanionNotice(
            short: "无法连接本地服务",
            full: "Wingpin 重试 \(tries) 次后仍无法连接本地服务" + (why.isEmpty ? "" : "（\(why)）")
                + "。请检查设置中的服务配置，或稍后再试。")
    }

    // MARK: - Live

    /// Keep this in sync with ArchiveHub.models. The bundled Hub only accepts
    /// local dictation engines, so a cloud --stt would never work.
    public static func liveRefused(model: LocalSpeechModel?, whisperServer: Bool) -> CompanionNotice {
        let zh = "实时协作会向所选实时模型共享麦克风和画面。"
        let en = " Live shares your mic and screen with its model."
        let route = "任务模型 → 高级设置"
        let path = "Task Model → Advanced"
        if let model {
            let action = whisperServer ? "停用离线模型，并关闭“本地语音识别”" : "停用离线模型"
            let step = whisperServer ? "disable the offline model and turn off Local speech recognition" : "disable the offline model"
            return CompanionNotice(
                short: ECUL10n.choose("\(model.name) 已启用，实时协作已关闭", "\(model.name) is picked: Live is off"),
                full: ECUL10n.choose("请在“\(route)”中\(action)。\(zh)",
                                     "To use Live, \(step) under \(path).\(en)"))
        }
        if whisperServer {
            return CompanionNotice(
                short: ECUL10n.choose("已开启本地语音识别，实时协作已关闭", "Local speech recognition: Live is off"),
                full: ECUL10n.choose("请在“\(route)”中关闭“本地语音识别”。\(zh)",
                                     "To use Live, turn off Local speech recognition under \(path).\(en)"))
        }
        return CompanionNotice(
            short: ECUL10n.choose("当前服务未允许实时协作", "This server has Live disabled"),
            full: ECUL10n.choose("请在“任务模型”中重新连接。若仍无法开启，请检查服务的本地语音限制，或改用新版内置服务。",
                                 "To use Live, reconnect under Task Model. If it is still unavailable, check the server’s local speech policy or use the updated built-in server."))
    }
}

/// When to try the brain again after the connection drops: a few quick tries
/// that back off, then stop and say so. Pure, so the schedule is testable.
public struct ReconnectPolicy: Equatable, Sendable {
    public let delays: [Double]

    public init(delays: [Double] = [0.5, 1, 2, 4, 8]) { self.delays = delays }

    public var tries: Int { delays.count }

    /// Seconds before try `attempt` (1-based), or nil when every try is used.
    public func delay(before attempt: Int) -> Double? {
        attempt >= 1 && attempt <= delays.count ? delays[attempt - 1] : nil
    }
}
