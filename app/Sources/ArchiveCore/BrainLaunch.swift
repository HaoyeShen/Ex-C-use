import CryptoKit
import Foundation

/// Pure logic for starting the local brain from the app: which provider spec,
/// which keys, which command, and what to tell the user when it fails.
/// The process itself lives in ArchiveClient/BrainProcess.swift.
public enum BrainLaunch {
    /// A provider the app offers, with the brain's vendor prefix and key name.
    public struct Provider: Equatable, Sendable {
        public let name: String  // shown in the UI and stored in UserDefaults
        public let vendor: String  // brain spec prefix
        public let keyAccount: String?  // Keychain account = env var name
        public let defaultModel: String
        private let keyHintSource: String
        // Providers live for the process lifetime. Resolve the presentation
        // string on read so switching languages never changes provider identity.
        public var keyHint: String { ECUL10n.text(keyHintSource) }

        init(name: String, vendor: String, keyAccount: String?, defaultModel: String, keyHint: String) {
            self.name = name
            self.vendor = vendor
            self.keyAccount = keyAccount
            self.defaultModel = defaultModel
            keyHintSource = keyHint
        }
        /// Replays a fixed script without looking at the screen: dry run only.
        public var scripted: Bool { vendor == "fake" }
    }

    /// What a change of provider, model or key does to a running setup.
    public enum SettingsChange: Equatable, Sendable {
        /// Nothing is connected (first run): the next connect uses the new settings.
        case nothing
        /// A brain someone else started: reopen the session (re-applies the mode; Demo = dry run).
        case reconnect
        /// The brain the app started: stop it and start it again with the new model and keys.
        case restart
    }

    public static func settingsChange(brainRunning: Bool, sessionOpen: Bool) -> SettingsChange {
        if brainRunning { return .restart }
        return sessionOpen ? .reconnect : .nothing
    }

    /// The mode a session really gets. The Demo model is always a dry run (its
    /// script would click and type blindly) or Guide (which never acts), and
    /// Drive needs consent.
    public static func effectiveMode(requested: InputMode, provider name: String, driveConsent: Bool) -> InputMode {
        if provider(named: name).scripted { return requested == .guide ? .guide : .dryRun }
        if requested == .drive && !driveConsent { return .background }
        return requested
    }

    public static let providers: [Provider] = [
        Provider(name: "OpenRouter", vendor: "openrouter", keyAccount: "OPENROUTER_API_KEY",
                 defaultModel: "anthropic/claude-haiku-5.5", keyHint: "一个密钥接入多个模型，前往 openrouter.ai/keys"),
        Provider(name: "OpenAI", vendor: "openai", keyAccount: "OPENAI_API_KEY",
                 defaultModel: "gpt-6-luna", keyHint: "platform.openai.com/api-keys"),
        Provider(name: "Anthropic", vendor: "anthropic", keyAccount: "ANTHROPIC_API_KEY",
                 defaultModel: "claude-haiku-5-5", keyHint: "console.anthropic.com/settings/keys"),
        Provider(name: "Gemini", vendor: "gemini", keyAccount: "GEMINI_API_KEY",
                 defaultModel: "gemini-3.1-flash-lite", keyHint: "aistudio.google.com/apikey"),
        Provider(name: "DeepSeek", vendor: "deepseek", keyAccount: "DEEPSEEK_API_KEY",
                 defaultModel: "deepseek-flash", keyHint: "platform.deepseek.com/api_keys"),
        Provider(name: "Local", vendor: "ollama", keyAccount: nil,
                 defaultModel: "qwen3-vl:4b-instruct", keyHint: "使用本机 Ollama 运行，无需密钥"),
        Provider(name: ChatGPTPlan.providerName, vendor: "chatgpt", keyAccount: nil,
                 defaultModel: "default", keyHint: "使用本机 Codex CLI 登录，无需 API 密钥"),
        Provider(name: "MCP", vendor: "archive-external", keyAccount: nil,
                 defaultModel: "external", keyHint: "使用已接入客户端的模型"),
        Provider(name: "Codex API Key", vendor: "codex-key", keyAccount: nil,
                 defaultModel: "default", keyHint: "使用本机 Codex API Key 配置的模型"),
        Provider(name: "Claude Code", vendor: "claude-code", keyAccount: nil,
                 defaultModel: "default", keyHint: "使用本机 Claude Code 命令行"),
        Provider(name: "DeepSeek Harness", vendor: "dsh", keyAccount: nil,
                 defaultModel: "deepseek-flash", keyHint: "通过 DeepSeek Harness SDK 规划任务"),
        Provider(name: "Gemini CLI", vendor: "gemini-cli", keyAccount: nil,
                 defaultModel: "default", keyHint: "使用本机 Gemini CLI 命令行"),
        Provider(name: "Demo", vendor: "fake", keyAccount: nil,
                 defaultModel: "demo", keyHint: "使用内置演示脚本，无需密钥或联网"),
    ]

    /// Every Keychain account the app can store (Settings > Models > API keys).
    public static var keyAccounts: [String] { providers.compactMap(\.keyAccount) }

    /// The accounts handed to the brain the app starts: the selected
    /// provider's key, the Live model's key, and the OpenAI key, which the
    /// brain uses for push-to-talk speech-to-text and the safety checker (it
    /// falls back to an offline checker without one). Other saved keys stay
    /// in the Keychain.
    public static func brainKeyAccounts(provider name: String, liveProvider: String) -> [String] {
        let liveVendor = liveProvider.split(separator: ":").first.map { $0.lowercased() } ?? ""
        let liveKey = ["gemini-live": "GEMINI_API_KEY", "gemini": "GEMINI_API_KEY", "gemini-duplex": "GEMINI_API_KEY",
                       "openai-realtime": "OPENAI_API_KEY", "realtime": "OPENAI_API_KEY",
                       "openai": "OPENAI_API_KEY"][liveVendor]
        var out: [String] = []
        for a in [provider(named: name).keyAccount, liveKey, "OPENAI_API_KEY"].compactMap({ $0 }) where !out.contains(a) {
            out.append(a)
        }
        return out
    }

    /// A model API key the app's own environment may carry (exported in a
    /// shell the app was opened from, or set with launchctl): any `*_API_KEY`
    /// and every Keychain account name, in any case (public #1220).
    static func isInheritedAPIKeyEnv(_ name: String) -> Bool {
        let upper = name.uppercased()
        return upper.hasSuffix("_API_KEY") || keyAccounts.contains(upper)
    }

    /// Environment for the brain the app starts: the app's own environment
    /// without inherited model API keys (public #1220: the app names only the
    /// companies whose key is saved in it, so only those keys may reach its
    /// brain), plus the Keychain keys (child process only; never arguments,
    /// files or the WebSocket), plus the key names (never values) so the brain
    /// can say where its key came from, plus the exit-with-app switch: the
    /// brain quits when the app closes its stdin, so a crashed app never
    /// leaves a brain with stale keys behind. A brain started by hand keeps
    /// its own environment; this is only the app's launch.
    public static func childEnvironment(base: [String: String], keys: [String: String],
                                        ownerToken: String? = nil) -> [String: String] {
        var env = base.filter { !isInheritedAPIKeyEnv($0.key) }
        env.removeValue(forKey: ownerTokenEnv)  // only the token made for this launch
        let given = keys.filter { !$0.value.isEmpty }
        for (k, v) in given { env[k] = v }
        if let ownerToken { env[ownerTokenEnv] = ownerToken }
        env["EX_C_USE_APP_KEYS"] = given.keys.sorted().joined(separator: ",")
        env["EX_C_USE_EXIT_WITH_APP"] = "1"
        return env
    }

    /// The brain reads its owner token from here once at start and removes
    /// it from its environment (public #958).
    public static let ownerTokenEnv = "EX_C_USE_OWNER_TOKEN"

    /// A fresh owner token for each brain the app starts: 32 random bytes
    /// as hex. The app sends it in session.create so the brain knows the
    /// session is the app that started it, the only client whose Drive
    /// consent, confirmations and Live provider count as the user's
    /// settings. Kept in memory only: never in arguments, files or logs.
    public static func newOwnerToken() -> String {
        var rng = SystemRandomNumberGenerator()  // the system CSPRNG
        return (0..<32).map { _ in String(format: "%02x", UInt8.random(in: 0...255, using: &rng)) }.joined()
    }

    /// Who signs an owner proof. The two labels keep the app's proof from
    /// being replayed as the brain's.
    public enum OwnerRole: String, Sendable {
        case app = "ex_c_use owner app\n"
        case brain = "ex_c_use owner brain\n"
    }

    /// hex HMAC-SHA256(token, role + nonce). The token never crosses the
    /// socket: the app sends a fresh nonce and its proof in session.create,
    /// and opens nothing to a brain whose session.created lacks the brain's.
    public static func ownerProof(token: String, role: OwnerRole, nonce: String) -> String {
        let mac = HMAC<SHA256>.authenticationCode(for: Data((role.rawValue + nonce).utf8),
                                                  using: SymmetricKey(data: Data(token.utf8)))
        return mac.map { String(format: "%02x", $0) }.joined()
    }

    /// What the app says when another program holds the port of the brain it
    /// would start. That program gets no session.
    public static func foreignListenerNote(url: String) -> String {
        let place = localEndpoint(url).map { "port \($0.port)" } ?? "the brain's port"
        return "A Wingpin brain this app did not start is using \(place), so Wingpin did not connect to it. "
            + "Quit that brain, or to use a brain you started yourself, turn off Start the brain automatically "
            + "in Settings > Brain."
    }

    /// The brain URL's port and the next `count` are all held by other programs.
    public static func portsTakenMessage(port: Int, count: Int) -> String {
        "Port \(port) and the next \(count) are used by other programs (not a Wingpin brain), so Wingpin's brain "
            + "could not start. Quit one of them (to see which: lsof -nP -iTCP:\(port) -sTCP:LISTEN), "
            + "or set another port in Settings > Brain."
    }

    /// What the app says when auto-start is on but the brain it started is
    /// not there to prove itself; it opens no session then.
    public static let ownBrainMissingNote = "The brain Wingpin started is not running, so Wingpin did not connect. Retry, "
        + "or to use a brain you started yourself, turn off Start the brain automatically in Settings > Brain."

    /// Constant-time comparison of two proofs.
    public static func proofsMatch(_ a: String, _ b: String) -> Bool {
        let x = Array(a.utf8), y = Array(b.utf8)
        guard x.count == y.count else { return false }
        return zip(x, y).reduce(UInt8(0)) { $0 | ($1.0 ^ $1.1) } == 0
    }

    /// In-memory fingerprint of the keys a brain was started with, so a
    /// changed key restarts it. Hasher is seeded per process; never persisted.
    public static func fingerprint(_ keys: [String: String]) -> Int {
        var h = Hasher()
        for (k, v) in keys.filter({ !$0.value.isEmpty }).sorted(by: { $0.key < $1.key }) {
            h.combine(k)
            h.combine(v)
        }
        return h.finalize()
    }

    /// Plain words when the app talks to a brain it did not start: keys saved
    /// in the app are not pushed to it.
    public static func externalBrainNote(brainURL: String, provider name: String, keySaved: Bool) -> String {
        let p = provider(named: name)
        var note = "Using the brain already running at \(brainURL)."
        if let account = p.keyAccount, keySaved {
            note += " Your \(p.name) key is saved in Wingpin, but this brain was started outside the app and uses its own environment (\(account))."
        }
        return note
    }

    /// 识别 Authorization 中除 Bearer、Basic 之外的认证方式。
    static let authSchemes = #"(?:Token|ApiKey|API-Key|OAuth|Digest|Negotiate|Hawk|Mutual|HOBA|MAC|HMAC|AWS4-HMAC-SHA256|SCRAM-SHA-[0-9]+)"#

    /// 敏感字段识别规则、替换文本和是否忽略大小写。
    static let redactPatterns: [(String, String, Bool)] = [
        (#"\b(Bearer|Basic)\s+[A-Za-z0-9._~+/=\-]{6,}"#, "$1 [redacted]", true),
        (#"(authorization"?\s*[:=]\s*"?"# + authSchemes + #"\s+)[^\s"',;&}]{6,}"#, "$1[redacted]", true),
        (#"(authorization"?\s*[:=]\s*"?)(?!\s*(?:(?:Bearer|Basic)|"# + authSchemes + #")\b)[^\r\n"']+"#,
         "$1[redacted]", true),
        (#"([?&;](?:key|api[_-]?key|apikey|access[_-]?token|token|secret|sig|signature"#
            + #"|x-amz-signature|x-amz-security-token|x-amz-credential|x-goog-signature|x-goog-credential)=)"#
            + #"[^&\s"'<>]+"#, "$1[redacted]", true),
        (#"((?:x-goog-api-key|x-api-key|api[_-]?key|access[_-]?token|authorization)"?\s*[:=]\s*"?)"#
            + #"(?!Bearer\b|Basic\b|"# + authSchemes + #"\b)[^\s"',;&}]{6,}"#, "$1[redacted]", true),
        (#"(\b(?:signature|accountkey|sharedaccesskey|sharedaccesssignature)"?\s*=\s*"?)[^\s"',;&}]{6,}"#,
         "$1[redacted]", true),
        (#"\bsk-[A-Za-z0-9_\-]{8,}"#, "[redacted]", false),
        (#"\bgsk_[A-Za-z0-9]{16,}"#, "[redacted]", false),
        (#"\bxai-[A-Za-z0-9]{16,}"#, "[redacted]", false),
        (#"\bxox[abposr]-[A-Za-z0-9\-]{8,}"#, "[redacted]", false),
        (#"\bvck_[A-Za-z0-9_\-]{16,}"#, "[redacted]", false),
        (#"\bAIza[0-9A-Za-z_\-]{30,}"#, "[redacted]", false),
        (#"\beyJ[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{4,}\.[A-Za-z0-9_-]{4,}"#, "[redacted]", false),
    ]

    /// user:password@ in a URL (a proxy URL in a connection error): from the
    /// first "://" to the last "@" of the whitespace-free token, as the
    /// brain does (the password may hold "/" or "@"). The host stays.
    static func scrubURLCredentials(_ text: String) -> String {
        guard text.contains("://") else { return text }
        var out = ""
        var token = ""
        func flush() {
            if let scheme = token.range(of: "://"), let at = token.range(of: "@", options: .backwards),
               at.lowerBound > scheme.upperBound {
                out += token[..<scheme.upperBound] + "[redacted]" + token[at.lowerBound...]
            } else {
                out += token
            }
            token = ""
        }
        for ch in text {
            if ch.isWhitespace {
                flush()
                out.append(ch)
            } else {
                token.append(ch)
            }
        }
        flush()
        return out
    }

    /// Scrub key values and common token shapes from text shown in the UI or
    /// copied into a report. `secrets` are replaced longest first, so a key
    /// that starts with a shorter one never leaves its tail visible.
    public static func redact(_ text: String, secrets: [String]) -> String {
        var t = text
        for s in Set(secrets).filter({ $0.count >= 8 }).sorted(by: { $0.count > $1.count }) {
            t = t.replacingOccurrences(of: s, with: "[redacted]")
        }
        t = scrubURLCredentials(t)
        for (p, r, ci) in redactPatterns {
            t = t.replacingOccurrences(of: p, with: r, options: ci ? [.regularExpression, .caseInsensitive] : .regularExpression)
        }
        return t
    }

    /// Every Keychain account a key may be saved under: each provider's, the
    /// Live models' and any other the app stored (`stored`, read from the
    /// Keychain). A report scrubs them all: an older brain log may come from
    /// another provider than the one selected now.
    public static func everyKeyAccount(stored: [String]) -> [String] {
        var out: [String] = []
        let known = providers.compactMap(\.keyAccount) + ["GEMINI_API_KEY", "OPENAI_API_KEY"]
        for a in known + stored where !a.isEmpty && !out.contains(a) { out.append(a) }
        return out
    }

    public static func provider(named name: String) -> Provider {
        providers.first { $0.name.lowercased() == name.lowercased() } ?? providers[0]
    }

    /// What to run once before the Local model works: the exact `ollama pull`
    /// for the model that will be used (the default when the field is empty).
    /// Wingpin never downloads it, so the onboarding names the command.
    public static func localPullHint(model: String) -> String {
        let m = model.trimmingCharacters(in: .whitespacesAndNewlines)
        let local = provider(named: "Local")
        let name = m.isEmpty ? local.defaultModel : m
        let size = name == local.defaultModel ? " (a 3.3 GB download)" : ""
        return "Ollama on this Mac. No key, no cloud. Install Ollama, then run ollama pull \(name) once in "
            + "Terminal\(size). Wingpin never downloads it for you."
    }

    /// "OpenRouter" + "google/gemini-3.1-flash-lite" -> "openrouter:google/gemini-3.1-flash-lite".
    public static func spec(provider name: String, model: String) -> String {
        let p = provider(named: name)
        let m = model.trimmingCharacters(in: .whitespacesAndNewlines)
        return "\(p.vendor):\(m.isEmpty ? p.defaultModel : m)"
    }

    /// An absolute WebSocket endpoint from the app's Brain settings.
    public static func sessionURL(_ value: String) -> URL? {
        let trimmed = value.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let components = URLComponents(string: trimmed),
              let scheme = components.scheme?.lowercased(), ["ws", "wss"].contains(scheme),
              let host = components.host, !host.isEmpty,
              components.fragment == nil,
              components.port.map({ (1...65535).contains($0) }) ?? true
        else { return nil }
        return components.url
    }

    /// Host and port when the brain URL points at this Mac (the only case the app starts a brain).
    public static func localEndpoint(_ urlString: String) -> (host: String, port: Int)? {
        guard let u = URL(string: urlString), let host = u.host?.lowercased(),
              ["127.0.0.1", "localhost", "::1"].contains(host) else { return nil }
        return (host == "localhost" ? "127.0.0.1" : host, u.port ?? 18765)
    }

    public struct Command: Equatable, Sendable {
        public let executable: String
        public let arguments: [String]
    }

    public enum LaunchError: Error, Equatable {
        case notInstalled
        case unsupportedCommand
    }

    /// 本地服务及其管理命令只使用当前应用内的原生程序。
    public static func hubExecutable(bundlePath: String,
                                     isExecutable: (String) -> Bool = FileManager.default.isExecutableFile(atPath:)) throws -> String {
        let path = bundlePath + "/Contents/MacOS/ecu-hub"
        guard isExecutable(path) else { throw LaunchError.notInstalled }
        return path
    }

    /// The repo root when the app runs from `<root>/app/build/Wingpin.app`.
    public static func rootNextTo(bundlePath: String) -> String {
        URL(fileURLWithPath: bundlePath).deletingLastPathComponent().deletingLastPathComponent()
            .deletingLastPathComponent().path
    }

    /// Voice settings for the brain the app starts. `local` keeps the audio on
    /// this Mac: speech-to-text goes to a Whisper server on 127.0.0.1 (the
    /// brain refuses any other host). `language` is an ISO 639-1 code, "" =
    /// detect. Command and setting names stay English whatever it is.
    public struct Voice: Equatable, Sendable {
        public var local: Bool
        public var language: String
        /// A speech model the brain runs on this Mac (LocalSpeechModel id),
        /// "" = none. When set it is the speech-to-text, whatever `local` says.
        public var model: String
        public init(local: Bool = false, language: String = "", model: String = "") {
            self.local = local
            self.language = language
            self.model = model
        }

        public static let localSTT = "whisper-local"
        public static let localURL = "http://127.0.0.1:8178/v1"

        /// Shown in Settings > Voice; English names, codes as Whisper takes them.
        public static let languages: [(code: String, name: String)] = [
            ("", "Detect automatically"), ("en", "English"), ("es", "Spanish"), ("fr", "French"),
            ("de", "German"), ("pt", "Portuguese (Brazil)"), ("ar", "Arabic"), ("hi", "Hindi"),
            ("zh", "Chinese"), ("ja", "Japanese"), ("ko", "Korean"), ("ru", "Russian"),
        ]

        /// Extra `serve` arguments. Only known codes pass, so a stored value
        /// can never inject another flag.
        public var serveArguments: [String] {
            var out: [String] = []
            if let m = LocalSpeechModel.named(model) {
                out += ["--stt", m.id]  // a speech model the brain runs itself
            } else if local {
                out += ["--stt", Self.localSTT]
            }
            if Self.languages.contains(where: { $0.code == language && !$0.code.isEmpty }) {
                out += ["--stt-language", language]
            }
            return out
        }

        /// Whether the disclosure may say "your voice stays on this Mac" and
        /// leave out the Live model's company. The setting alone is not
        /// enough (a brain someone else started ignores it, and our own may
        /// not have restarted yet): true only when the connected brain
        /// reported local speech-to-text (`session.created.voice_local`).
        /// Before it reports, or for an older brain, false.
        public static func staysLocal(brainReported: Bool?) -> Bool { brainReported == true }
    }

    public static func command(bundlePath: String, host: String, port: Int, providerSpec: String,
                               extraArguments: [String] = [],
                               isExecutable: (String) -> Bool = FileManager.default.isExecutableFile(atPath:)) throws -> Command {
        let executable = try hubExecutable(bundlePath: bundlePath, isExecutable: isExecutable)
        return Command(executable: executable, arguments: [
            "serve", "--host", host, "--port", String(port), "--app-provider", providerSpec
        ] + extraArguments)
    }

    public static func tool(bundlePath: String, arguments: [String],
                            isExecutable: (String) -> Bool = FileManager.default.isExecutableFile(atPath:)) throws -> Command {
        guard let operation = arguments.first, ["notes", "speech-model", "update"].contains(operation) else {
            throw LaunchError.unsupportedCommand
        }
        return Command(executable: try hubExecutable(bundlePath: bundlePath, isExecutable: isExecutable),
                       arguments: arguments)
    }

    public static var notInstalledMessage: String { ECUL10n.text("找不到可执行的内置服务 ecu-hub，请重新安装 Wingpin。") }

    public static func explain(logTail: String, port: Int) -> String {
        let t = logTail
        if t.contains("Library not loaded") || t.contains("code signature") || t.contains("Bad CPU type") {
            return ECUL10n.text("Wingpin 内置服务组件受损，请重新安装或替换应用。")
        }
        if t.contains("already in use") || t.contains("Address already in use") || t.contains("Errno 48") {
            return ECUL10n.choose("端口 \(port) 已被其他程序占用，请退出占用程序或在设置中更换地址。", "Port \(port) is in use. Close the other program or change the address in Settings.")
        }
        if t.contains("must be private") {
            return ECUL10n.text("目录 ~/.ex-c-use 权限过宽，请执行：chmod 700 ~/.ex-c-use")
        }
        let last = t.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }.last { !$0.isEmpty }
        if let last, !last.isEmpty {
            return ECUL10n.choose("本地服务已停止：\(last.prefix(160))", "Local service stopped — \(last.prefix(160))")
        }
        return ECUL10n.text("本地服务未能启动，请查看 ~/Library/Logs/Ex C-use/brain.log")
    }
}
