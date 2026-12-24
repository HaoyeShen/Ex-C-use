import AppKit
import AVFoundation
import Combine
import ArchiveClient
import ArchiveCore
import Security

/// One executed line and its six clocks (ms), for the popover and History.
struct Step: Identifiable, Codable, Equatable {
    enum Status: String, Codable { case done, active, waiting, todo, failed }
    var id: String  // cmd_id
    var line: String
    var text: String
    // Optional for records saved before the interface could change languages.
    var activity: Activity?
    struct Activity: Codable, Equatable {
        let zh: String
        let en: String
        var display: String { ECUL10n.choose(zh, en) }
    }
    var displayText: String {
        if let activity { return activity.display }
        guard !line.isEmpty, let command = CommandParser.parse(line)?.command else { return text }
        return command.activityLabel
    }
    var status: Status
    var ok = true
    var via = ""
    var see: Double?, send: Double?, think: Double?, act: Double?, app: Double?, check: Double?
    var batchReceiptMs: Double?  // cumulative from batch dispatch, excluded from totalMs
    var waitedMs: Double?  // confirmation wait inside Act
    var totalMs: Double { [see, send, think, act, app, check].compactMap { $0 }.reduce(0, +) }
}

struct TaskRecord: Identifiable, Codable, Equatable {
    /// A UUID the app assigns when it first sees the task. Older history.json
    /// records kept the brain's task id here; they still load.
    var id: String
    /// "<brain session>/<task id>": the brain numbers tasks from 1 in every
    /// session, so the raw task id is not unique. Nil in older records.
    var run: String?
    var title: String
    var state: String  // active | queued | done | stopped | failed
    var started: Date
    var ended: Date?
    var mode: String
    var notes: [String] = []
    var steps: [Step] = []
    var duration: Double { (ended ?? Date()).timeIntervalSince(started) }
    var landed: Bool { state == "done" }

    /// A compatibility spelling still used by some task.dismiss replies.
    /// Map only this known terminal value, never unknown states.
    static func historyState(_ value: String) -> String {
        value == "dismissed" ? "stopped" : value
    }
}

/// A request waiting for the brain. A string literal is a typed request.
struct PendingText: Equatable, ExpressibleByStringLiteral {
    var text: String
    var replay = false
    var provider: String? = nil
    init(text: String, replay: Bool = false, provider: String? = nil) {
        self.text = text
        self.replay = replay
        self.provider = provider
    }
    init(stringLiteral value: String) { self.init(text: value) }
}

/// History bookkeeping: brain events land on the record of their own run.
enum TaskBook {
    static func run(session: String?, task: String) -> String { "\(session ?? "")/\(task)" }

    /// Applies a task update; a task first seen gets a new record (fresh
    /// UUID, start time and mode) even when an older run had the same task id.
    static func update(_ t: TaskUpdated, session: String?, mode: String, in tasks: inout [TaskRecord], now: Date = Date()) {
        let key = run(session: session, task: t.task_id)
        let state = TaskRecord.historyState(t.state)
        let terminal = t.isTerminal || state == "stopped"
        if let i = tasks.firstIndex(where: { $0.run == key }) {
            tasks[i].state = state
            tasks[i].title = t.title
            if let n = t.notes { tasks[i].notes = n }
            if terminal { tasks[i].ended = tasks[i].ended ?? now }
        } else {
            let ended: Date? = terminal ? now : nil
            tasks.insert(TaskRecord(id: UUID().uuidString, run: key, title: t.title, state: state, started: now, ended: ended,
                                    mode: mode, notes: t.notes ?? []), at: 0)
        }
        tasks = retainingHistory(tasks, session: session)
    }

    /// Keep the newest 200 finished records and this session's unfinished
    /// runs. An unfinished record of an earlier session (the app or the brain
    /// quit mid-task) never finishes, so it counts toward the 200 like a
    /// finished one instead of staying forever.
    static func retainingHistory(_ tasks: [TaskRecord], session: String?) -> [TaskRecord] {
        let prefix = run(session: session, task: "")
        var kept = 0
        return tasks.filter { task in
            if task.state == "active" || task.state == "queued", task.run?.hasPrefix(prefix) ?? false { return true }
            kept += 1
            return kept <= 200
        }
    }

    /// The active task of this session (never a stale record from history).
    static func activeIndex(session: String?, in tasks: [TaskRecord]) -> Int? {
        let prefix = run(session: session, task: "")
        return tasks.firstIndex { $0.state == "active" && ($0.run?.hasPrefix(prefix) ?? false) }
    }

    /// Records a finished command as a step of the active task, matching
    /// command ids within that record only.
    static func record(_ step: Step, session: String?, in tasks: inout [TaskRecord]) {
        guard let i = activeIndex(session: session, in: tasks) else { return }
        if let j = tasks[i].steps.firstIndex(where: { $0.id == step.id }) { tasks[i].steps[j] = step } else { tasks[i].steps.append(step) }
    }

    /// Marks any active or queued tasks as stopped immediately so the UI
    /// reflects user stop even when the brain connection is idle or closed.
    @discardableResult
    static func stopActive(in tasks: inout [TaskRecord], now: Date = Date()) -> Bool {
        var changed = false
        for i in tasks.indices where tasks[i].state == "active" || tasks[i].state == "queued" {
            tasks[i].state = "stopped"
            tasks[i].ended = tasks[i].ended ?? now
            for j in tasks[i].steps.indices where tasks[i].steps[j].status == .active || tasks[i].steps[j].status == .waiting {
                tasks[i].steps[j].status = .failed
            }
            changed = true
        }
        return changed
    }

    /// The step a clock report belongs to: command ids restart with each
    /// brain session, so only this session's records are searched.
    static func stepIndex(cmd: String, session: String?, in tasks: [TaskRecord]) -> (Int, Int)? {
        let prefix = run(session: session, task: "")
        for i in tasks.indices where tasks[i].run?.hasPrefix(prefix) ?? false {
            if let j = tasks[i].steps.firstIndex(where: { $0.id == cmd }) { return (i, j) }
        }
        return nil
    }
}

enum ConnectionStatus: Equatable { case off, connecting, connected, unreachable(String) }

/// The brain uses Listening between tasks even when the client microphone is closed.
struct MenuBarActivity {
    let label: BuddyState
    let microphoneOpen: Bool

    var displayLabel: BuddyState {
        guard label == .idle || label == .listening else { return label }
        return microphoneOpen ? .listening : .idle
    }

    var isActive: Bool {
        microphoneOpen || label == .thinking || label == .working || label == .waiting
    }
}

/// A persisted user choice. Only concrete modes ever go on an input command.
enum ControlChoice: Hashable {
    case fixed(InputMode)
    case automatic

    static let choices: [Self] = [.fixed(.dryRun), .automatic, .fixed(.background), .fixed(.drive), .fixed(.guide)]
    var initialMode: InputMode {
        if case .fixed(let mode) = self { return mode }
        return .background
    }
    var stored: String { self == .automatic ? "auto" : initialMode.rawValue }

    static func load(from store: UserDefaults) -> Self {
        let saved = store.string(forKey: "mode") ?? ""
        if saved == "auto", store.bool(forKey: "driveConsent") { return .automatic }
        return .fixed(InputMode(rawValue: saved) ?? .background)
    }
}

/// App-wide state. Settings persist in UserDefaults, history in Application
/// Support, API keys in the Keychain (never in files).
final class AppState: ObservableObject {
    /// Where settings persist. `--self-test` swaps in a throwaway suite before
    /// `shared` is first touched, so a test never changes the user's settings.
    /// Only the app's entry points set it. Tests pass their own store to
    /// `init(store:)` instead: tests run in parallel, and one that swapped this
    /// global changed the settings another test's AppState read.
    static var store = UserDefaults.standard
    /// Where task memory lives; `--self-test` points it at its own folder.
    static var memoryDirectory = MemoryStore.defaultDirectory
    private static let interfaceLanguageKey = "interfaceLanguage"
    static let shared: AppState = {
        // Startup notes may be generated in init. Resolve the display language
        // first, without changing the system, speech or model preferences.
        let mainUI = store === UserDefaults.standard
        if mainUI {
            ECUL10n.set(ECUInterfaceLanguage(stored: store.string(forKey: interfaceLanguageKey)))
        }
        let state = AppState(memory: MemoryStore(directory: memoryDirectory))
        if mainUI { state.observeInterfaceLanguage() }
        return state
    }()

    @Published var interfaceLanguage: ECUInterfaceLanguage {
        didSet {
            guard interfaceLanguage != oldValue else { return }
            defaults.set(interfaceLanguage.rawValue, forKey: Self.interfaceLanguageKey)
            refreshInterfaceLanguage?()
        }
    }
    @Published private(set) var languageRevision: UInt64 = 0
    private var languageObserver: AnyCancellable?
    private var refreshInterfaceLanguage: (() -> Void)?

    /// Only the live app owns the process language. A preview, a second state
    /// or a self-test must never override it or change the user's settings.
    func observeInterfaceLanguage(center: NotificationCenter = .default,
                                  preferred: @escaping () -> [String] = { Locale.preferredLanguages },
                                  apply: @escaping (ECUInterfaceLanguage) -> Void = { ECUL10n.set($0) }) {
        var last: ECUInterfaceLanguage?
        refreshInterfaceLanguage = { [weak self] in
            guard let self else { return }
            let next = self.interfaceLanguage.resolved(preferredLanguages: preferred())
            guard next != last else { return }
            last = next
            apply(next)
            self.languageRevision &+= 1
        }
        // macOS can update the preferred list while the app is inactive.
        languageObserver = center.publisher(for: NSLocale.currentLocaleDidChangeNotification)
            .merge(with: center.publisher(for: NSApplication.didBecomeActiveNotification))
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in
                guard self?.interfaceLanguage == .system else { return }
                self?.refreshInterfaceLanguage?()
            }
        refreshInterfaceLanguage?()
    }

    @Published private(set) var modeChoice: ControlChoice {
        didSet {
            guard modeChoice != oldValue else { return }
            defaults.set(modeChoice.stored, forKey: "mode")
            currentRoute = .background
            if let active = session {
                active.close()
                session = nil
                status = .off
                stopRealtimeVisual(reason: nil)
                cancelFirstLook(ECUL10n.text("已停止：模式已切换。"))
                // Live sends no request that would reconnect: without a new
                // session its open mic would stream to nothing.
                if live { connect() }
            } else if realtimeVisual && choiceRequiresReset(modeChoice) {
                stopRealtimeVisual(reason: nil)
            }
        }
    }
    var mode: InputMode {
        get { modeChoice.initialMode }
        set { modeChoice = .fixed(newValue) }
    }
    @Published private(set) var currentRoute: InputMode = .background
    func chooseMode(_ choice: ControlChoice) {
        guard !inputPaused else { return }
        if choice == .automatic || choice == .fixed(.drive) {
            guard driveConsent else { return }
        }
        modeChoice = choice
    }
    var automaticInput: Bool {
        modeChoice == .automatic && driveConsent && forcedMode == nil && effectiveMode == .background
    }
    var automaticStatus: String {
        if !automaticInput { return ECUL10n.text("模拟运行，不会操作鼠标和键盘") }
        if inputPaused { return ECUL10n.text("已停止，等待允许新操作") }
        if status != .connected { return ECUL10n.text("模型按步骤选择前后台，优先后台") }
        if let limitation = session?.automaticInputLimitation { return limitation }
        guard session?.automaticInputEnabled == true else { return ECUL10n.text("等待自动模式连接") }
        return currentRoute == .drive ? ECUL10n.text("当前前台 · 移动鼠标或按键可接管") : ECUL10n.text("当前后台 · 需要时由模型切到前台")
    }
    @Published var brainURL: String { didSet { defaults.set(brainURL, forKey: "brainURL") } }
    @Published var provider: String {
        didSet {
            defaults.set(provider, forKey: "provider")
            if provider != "MCP", provider != "Demo" { personalProvider = provider }
            if !pickingFirstModel { providerPickedForMe = false }  // the user chose: never picked again
        }
    }
    @Published var model: String {
        didSet {
            defaults.set(model, forKey: "model")
            if provider != "MCP", provider != "Demo" { personalModel = model }
            if !pickingFirstModel { providerPickedForMe = false }  // a typed model is kept at the next launch too
        }
    }
    /// Secondary built-in model kept available even while primary mode is `"MCP"`.
    @Published var personalProvider: String {
        didSet { defaults.set(personalProvider, forKey: "personalProvider") }
    }
    @Published var personalModel: String {
        didSet { defaults.set(personalModel, forKey: "personalModel") }
    }
    /// Built-in model spec usable even while `"MCP"` handles external clients.
    var activePersonalTaskSpec: String? {
        guard !personalProvider.isEmpty, personalProvider != "MCP", personalProvider != "Demo" else { return nil }
        let p = BrainLaunch.provider(named: personalProvider)
        if p.vendor == "chatgpt" {
            return chatgptSignIn.usable ? BrainLaunch.spec(provider: personalProvider, model: personalModel) : nil
        }
        if let account = p.keyAccount, !keyIsSaved(account) {
            return nil
        }
        return BrainLaunch.spec(provider: personalProvider, model: personalModel)
    }
    /// The provider came from `ModelChoice.firstWorking`, not from the user,
    /// so a better one found later (a Codex sign-in, a pulled Ollama model)
    /// may replace it. Any choice the user makes clears it.
    var providerPickedForMe: Bool {
        get { defaults.object(forKey: "providerPickedForMe") as? Bool ?? false }
        set { defaults.set(newValue, forKey: "providerPickedForMe") }
    }
    var pickingFirstModel = false
    @Published var driveConsent: Bool {
        didSet {
            defaults.set(driveConsent, forKey: "driveConsent")
            if !driveConsent && (mode == .drive || modeChoice == .automatic) { mode = .background }
        }
    }
    /// Ask before sending, deleting, paying or entering credentials (default
    /// on). Off: Wingpin asks only before quitting an app or closing a window
    /// or tab. Sent to the brain in session.create.
    @Published var confirmRisky: Bool { didSet { defaults.set(confirmRisky, forKey: "confirmRisky"); captureChanged(oldValue != confirmRisky) } }
    @Published var countdown: Int {
        didSet {
            let clamped = min(10, max(1, countdown))
            if clamped != countdown {
                countdown = clamped
                return
            }
            defaults.set(countdown, forKey: "countdown")
            session?.confirmCountdown = Double(countdown)
        }
    }
    @Published var maxConsecutiveRefusals: Int {
        didSet {
            let clamped = SessionCreate.clampMaxConsecutiveRefusals(maxConsecutiveRefusals)
            if clamped != maxConsecutiveRefusals { maxConsecutiveRefusals = clamped }
            guard oldValue != clamped else { return }
            defaults.set(clamped, forKey: "maxConsecutiveRefusals")
            session?.setMaxConsecutiveRefusals(clamped)
        }
    }
    @Published var showBuddy: Bool { didSet { defaults.set(showBuddy, forKey: "showBuddy"); overlay.model.visible = showBuddy } }
    @Published var edgeGlow: Bool {
        didSet { defaults.set(edgeGlow, forKey:"archive.edge"); overlay.controlEdgeEnabled = edgeGlow }
    }
    static func savedGameMode(in store: UserDefaults) -> Bool {
        (store.object(forKey: "archive.gameMode") as? Bool)
            ?? (store.object(forKey: "archive.quickResponse") as? Bool) ?? true
    }

    @Published var gameMode: Bool {
        didSet {
            guard oldValue != gameMode else { return }
            defaults.set(gameMode, forKey:"archive.gameMode")
            session?.setGameMode(gameMode)
        }
    }
    @Published var followCursor: Bool { didSet { defaults.set(followCursor, forKey: "azure.follow"); overlay.model.followPointer = followCursor } }
    @Published var pointerSkin: PointerSkin {
        didSet { defaults.set(pointerSkin.rawValue, forKey:"azure.skin"); overlay.model.skin = pointerSkin }
    }
    @Published var sparkLevel: SparkLevel {
        didSet { defaults.set(sparkLevel.rawValue, forKey:"azure.effect"); overlay.model.sparkLevel = sparkLevel }
    }
    @Published var manualSparks: Bool {
        didSet { defaults.set(manualSparks, forKey:"azure.manual"); overlay.model.manualSparks = manualSparks }
    }
    @Published var cursorTrail: Bool {
        didSet { defaults.set(cursorTrail, forKey:"azure.trail"); overlay.model.showTrail = cursorTrail }
    }
    @Published var speed: Double { didSet { defaults.set(speed, forKey: "speed") } }
    @Published var letModelSeeArchive: Bool { didSet { defaults.set(letModelSeeArchive, forKey: "seeArchive") } }
    /// Drawings (Settings > General): the model may draw on screen, sees its
    /// own drawings in the frames (on by default, so it can check them), and
    /// the companion glides at this speed.
    @Published var drawingOn: Bool {
        didSet { defaults.set(drawingOn, forKey: "drawingOn"); overlay.drawing.store.setPaused(!drawingOn) }
    }
    @Published var drawingsVisible: Bool {
        didSet {
            defaults.set(drawingsVisible, forKey: "drawingsVisible")
            overlay.drawing.setVisibleToModel(drawingsVisible)
            captureChanged(oldValue != drawingsVisible)
        }
    }
    @Published var cursorSpeed: Theme.Buddy.Speed {
        didSet { defaults.set(cursorSpeed.rawValue, forKey: "cursorSpeed"); Theme.Buddy.speed = cursorSpeed }
    }
    @Published var onboarded: Bool { didSet { defaults.set(onboarded, forKey: "onboarded") } }
    /// `screen` (default): the whole display goes to the model. `app`: Private
    /// mode, only `privateApp`'s windows.
    @Published var captureMode: CaptureMode { didSet { defaults.set(captureMode.rawValue, forKey: "captureMode"); captureChanged(oldValue != captureMode) } }
    @Published var captureQuality: CaptureQuality { didSet { defaults.set(captureQuality.rawValue, forKey: "captureQuality"); captureChanged(oldValue != captureQuality) } }
    @Published var showRealtimeVisualOption: Bool {
        didSet {
            defaults.set(showRealtimeVisualOption, forKey: "showRealtimeVisualOption")
            if !showRealtimeVisualOption { stopRealtimeVisual(reason: nil) }
        }
    }
    @Published var privateApp: String { didSet { defaults.set(privateApp, forKey: "privateApp"); captureChanged(oldValue != privateApp && captureMode == .app) } }
    /// The companies the user accepted in the disclosure (what Wingpin
    /// sends, and to whom). Stored as a set, so turning Live on or switching
    /// the model to a company not in it asks again before any frame or audio
    /// goes there.
    @Published var consent: Disclosure.Consent {
        didSet { defaults.set(consent.stored, forKey: "disclosureRecipients") }
    }
    /// Live was asked for, but its company is not accepted yet: the
    /// disclosure names it, and accepting turns Live on.
    @Published var wantsLive = false
    @Published var wantsPersonalDisclosure = false
    private var personalRecipients: [String] {
        let config = brainConfigText
        let env = ProcessInfo.processInfo.environment
        return Disclosure.recipients(provider: personalProvider, model: personalModel, liveProvider: nil,
                                     openAIKey: false, localBaseURL: localBaseURL, voiceLocal: true,
                                     decider: nil, brainSpecs: [],
                                     baseURL: { Disclosure.baseURL(vendor: $0, env: env, configText: config) })
    }

    /// Who receives data right now (with the Live model while Live is on or asked for).
    var shownRecipients: [String] {
        var list = recipients(includeLive: live || wantsLive)
        if wantsPersonalDisclosure, provider == "MCP", !personalProvider.isEmpty {
            for r in personalRecipients where !list.contains(r) { list.append(r) }
        }
        return list
    }
    /// Accepted, and the acceptance covers everyone who would receive data now.
    /// No frame is sent before this (connect() waits for it).
    var disclosureAccepted: Bool { consent.covers(shownRecipients) }
    /// Set when something wanted to connect before the disclosure was accepted.
    @Published var needsDisclosure = false {
        didSet { if needsDisclosure { sharedFramePreview.clear() } }
    }
    /// Shows the disclosure window (set by the app delegate).
    var showDisclosure: () -> Void = {}

    @Published var autoStartBrain: Bool { didSet { defaults.set(autoStartBrain, forKey: "autoStartBrain") } }
    /// Settings > Startup: check GitHub for a signed newer release once a day.
    /// Off by default: until it is on, or the user clicks "Check for Updates...",
    /// Wingpin makes no update request. It only tells; it never downloads by itself.
    @Published var updateDaily: Bool { didSet { defaults.set(updateDaily, forKey: "updateDailyCheck") } }
    /// Set by the update controller: one line in the popover when the daily check found a release.
    @Published var updateNote: String?
    /// Told after each brain start (updates: two failures in a row offer the previous version).
    var brainHealth: (Bool) -> Void = { _ in }
    /// The popover's "Download…" on the update note (set by the app delegate).
    var openUpdate: () -> Void = {}
    /// "Voice stays on this Mac": speech-to-text on a local Whisper server (README: Voice that stays on your Mac).
    @Published var voiceLocal: Bool { didSet { defaults.set(voiceLocal, forKey: "voiceLocal") } }
    /// Spoken language, ISO 639-1 ("" = detect).
    @Published var voiceLanguage: String { didSet { defaults.set(voiceLanguage, forKey: "voiceLanguage") } }
    /// How much pointer motion counts as "you took control" in Drive and Dry-run.
    @Published var pointerTolerance: PointerTolerance {
        didSet {
            defaults.set(pointerTolerance.rawValue, forKey: "pointerTolerance")
            if pointerTolerance != oldValue, session != nil { connect() }  // the input tap reads it at session start
        }
    }

    // Spoken replies (Settings > Voice). Applied to the next session.
    @Published var voiceOn: Bool { didSet { defaults.set(voiceOn, forKey: "voiceOn"); speechChanged() } }
    @Published var voiceEngine: SpeechSettings.Engine { didSet { defaults.set(voiceEngine.rawValue, forKey: "voiceEngine"); speechChanged() } }
    @Published var voiceName: String { didSet { defaults.set(voiceName, forKey: "voiceName"); speechChanged() } }
    @Published var voiceRate: Double { didSet { defaults.set(voiceRate, forKey: "voiceRate"); speechChanged() } }

    /// The Live model's voice plays only with Speak replies on (opt-in, off by
    /// default) and never in a quiet session.
    var liveVoice: Bool { voiceOn && !quietSessions }

    var speechSettings: SpeechSettings {
        SpeechSettings(enabled: voiceOn, engine: voiceEngine, voice: voiceName.isEmpty ? nil : voiceName, rate: voiceRate)
    }

    /// The running session keeps its engine; swap it for the new settings.
    func speechChanged() {
        session?.speakLive = liveVoice
        session?.setSpeech(speechSettings, key: { KeychainStore.read(account: "OPENAI_API_KEY") })
    }

    /// "Play a test reply" (onboarding and Settings > Voice): one fixed line in
    /// the picked voice. No microphone, no brain. The cloud voice sends only
    /// this line to OpenAI, and only with its key saved; otherwise it plays on this Mac.
    static let testReplyText = "Hi, I'm Wingpin. Hold the talk keys and tell me what to do."
    var testVoice: SpeechEngine?

    func playTestReply(_ text: String = AppState.testReplyText) {
        testVoice?.stop()
        var s = speechSettings
        s.enabled = true
        testVoice = Speech.make(s, openAIKey: { KeychainStore.read(account: "OPENAI_API_KEY") })
        testVoice?.speak(text)
    }

    /// Opens onboarding again (Settings > General). Set by the app delegate.
    var runOnboarding: () -> Void = {}

    /// Installation defaults and the settings reset must use the same keys.
    /// Never replace the microphone or memory choice when restoring shortcuts.
    struct DefaultShortcuts: Equatable {
        static let preferredTalk = Shortcut(keyCode: 49, modifiers: [.control, .option])
        let open = Shortcut(keyCode: 8, modifiers: [.control, .option])
        let talk: Shortcut

        init(symbolicHotKeys: [String: Any]?, keyboardSources: Int) {
            func taken(_ s: Shortcut) -> Bool {
                SystemShortcuts.holds(s, symbolicHotKeys: symbolicHotKeys, keyboardSources: keyboardSources)
            }
            let fallback = SystemShortcuts.fallbackTalk
            talk = taken(Self.preferredTalk) && !taken(fallback) ? fallback : Self.preferredTalk
        }

        func applying(to current: CompanionSettings) -> CompanionSettings {
            var updated = current
            updated.open = open
            updated.talk = talk
            updated.stop = nil
            return updated
        }
    }

    func restoreShortcuts(_ defaults: DefaultShortcuts) {
        let updated = defaults.applying(to: companion)
        guard updated != companion else { return }
        talkMovedNote = nil
        companion = updated
    }

    /// Shortcuts, microphone and memory (one JSON value in UserDefaults).
    @Published var companion: CompanionSettings {
        didSet {
            companion.save(to: defaults)
            if companion.talk != oldValue.talk || companion.stop != oldValue.stop || companion.open != oldValue.open {
                shortcutsChanged?()
            }
            if companion.memoryEnabled != oldValue.memoryEnabled { sendMemory() }
        }
    }
    /// Set by the app delegate: re-register the global shortcuts.
    var shortcutsChanged: (() -> Void)?
    /// A shortcut another app or macOS already holds, in plain words.
    @Published var shortcutNote: String?
    /// Why the open shortcut does not work on this Mac (set when shortcuts
    /// are registered); nil when it works. Settings and onboarding show it.
    @Published var openShortcutNote: String?
    /// The open shortcut, only when it works on this Mac.
    var workingOpenShortcut: Shortcut? { openShortcutNote == nil ? companion.open : nil }
    /// Set on the launch where a saved ⌃Space was changed to ⌃⇧Space.
    @Published var talkMovedNote: String?
    /// The latest answer Wingpin gave in words (Copy / Insert).
    @Published var answer: String? {
        didSet { if realtimeAnswer != nil { realtimeAnswer = nil } }
    }
    @Published var realtimeAnswer: RealtimeNotice?
    var displayedAnswer: String? { realtimeAnswer?.text ?? answer }
    @Published var answerNote: String?
    /// The card holds what went wrong (an error, a lost connection), not an
    /// answer: it says so and offers no Insert.
    @Published var answerIsProblem = false
    /// Tries the brain again by itself after the connection drops.
    let reconnectPolicy = ReconnectPolicy()
    /// The try in progress after a drop; 0 when connected or not recovering.
    private(set) var reconnectAttempt = 0
    private var reconnectWork: DispatchWorkItem?
    let memory: MemoryStore
    let loginItem: LaunchAtLogin
    let microphones: AudioInputListing
    var pasteboard: PasteboardWriting = SystemPasteboard()

    @Published var status: ConnectionStatus = .off {
        didSet { if status != .connected { sharedFramePreview.clear() } }
    }
    @Published var label: BuddyState = .idle {
        didSet { if label == .paused { sharedFramePreview.clear() } }
    }
    @Published var tasks: [TaskRecord] = []
    let historyStore: HistoryStore
    private var removedHistoryRuns = Set<String>()
    @Published var draft = ""
    @Published var listening = false
    @Published var live = false
    @Published var liveDetail: String?
    @Published var realtimeVisual = false
    @Published var realtimeNotice: RealtimeNotice?
    var realtimeVisualDetail: String? {
        get { realtimeNotice?.text }
        set { realtimeNotice = newValue.map(RealtimeNotice.transient) }
    }
    var pendingRealtimeTask: String?
    var realtimeBridgeBox: AnyObject?
    var realtimeVisualTaskID: String?
    /// Explicit offline dictation model. An empty selection uses the default dictation path.
    @Published var speechModel: String {
        didSet {
            guard speechModel != oldValue else { return }
            defaults.set(speechModel, forKey: "speechModel")
            if !speechModel.isEmpty { setLive(false) }
            brainSettingsChanged()
        }
    }
    @Published var liveProvider: String { didSet { defaults.set(liveProvider, forKey: "liveProvider") } }
    /// One line about the brain: who runs it, or what went wrong, in plain words.
    @Published var brainNote: String?
    /// "Use my ChatGPT plan": is the user's Codex CLI there and signed in (category only).
    @Published var chatgptSignIn: ChatGPTPlan.SignIn = .unchecked
    /// Onboarding's "Signed in on this Mac": each agent CLI's own status check (category only).
    @Published var agentAccounts: [AgentCLI: AgentAccount] = [:]
    /// The onboarding page a first run left off on (`OnboardingStep.key`), so a
    /// relaunch (macOS asks to quit and reopen after Screen Recording) resumes there.
    var onboardingResumeStep: String? {
        get { defaults.string(forKey: "onboardingStep") }
        set { defaults.set(newValue, forKey: "onboardingStep") }
    }
    /// The first-run dry run: nil = not run, else what happened.
    @Published var demo: DemoState = .idle
    /// The first look (onboarding's agent page): running now. While it is,
    /// sessions capture nothing and the brain runs the Demo model with no key.
    var firstLook = false
    /// What the first look did, for the agent page.
    @Published var firstLookState: DemoState = .idle
    /// Milliseconds from the button to the task's end, shown on the agent page.
    @Published var firstLookMS: Int?
    var firstLookTaskID: String?
    var firstLookStarted: TimeInterval?

    enum DemoState: Equatable { case idle, running, done(planned: Int, said: String), failed(String) }

    let defaults: UserDefaults
    let overlay = OverlayController()
    var hideCommandBox: () -> Void = {}
    let brain = BrainProcess()
    /// Keychain read for the brain we start; `--self-test` reads nothing.
    var brainKeys: ([String]) -> [String: String] = { KeychainStore.keys(for: $0) }
    let modelCatalog = ModelCatalogStore()
    /// The account names saved in the Keychain (no values); `--self-test` lists none.
    var savedKeyAccounts: () -> [String] = { KeychainStore.accounts() }
    /// Is a key saved for this account (existence only); `--shot` answers without the Keychain.
    var keyIsSaved: (String) -> Bool = { AppState.keyPresence.has($0) }
    /// Remembered for a few seconds: the popover's model card asks on every redraw.
    static let keyPresence = KeyPresence(lookup: { KeychainStore.has(account: $0) })
    /// This app's own grants, read without prompting; replaced in tests.
    var readPermissions: () -> InputReadiness.Permissions = { PermissionsModel.current }
    /// Models Ollama has pulled on this Mac (loopback only, no proxy); replaced in tests.
    lazy var listOllamaModels: (@escaping ([String]) -> Void) -> Void = { [unowned self] done in
        AppState.pulledOllamaModels(baseURL: self.localBaseURL, done: done)
    }
    /// `codex login status` into `chatgptSignIn`; replaced in tests (no process runs).
    lazy var checkCodexSignIn: (@escaping () -> Void) -> Void = { [unowned self] done in
        self.checkChatGPTPlan(then: done)
    }
    /// "Sign in with ChatGPT": where `codex login` stands.
    @Published var chatgptSigningIn: ChatGPTPlan.SignInProgress = .idle
    var cancelChatGPTSignIn: (() -> Void)?
    /// Runs `codex login`; replaced in tests (no process, no browser). Calls
    /// `page` with a sign-in link it printed and `done(exit code, timed out)`
    /// on the main queue; returns a cancel action.
    lazy var runCodexLogin: (CodexLaunch, @escaping (URL) -> Void, @escaping (Int32?, Bool) -> Void) -> () -> Void
        = { launch, page, done in AppState.codexLogin(launch, page: page, done: done) }
    /// Where `codex` is and what it runs with; nil when it is not installed. Replaced in tests.
    lazy var findCodex: () -> CodexLaunch? = { AppState.codexLaunch() }
    /// Restart our brain so its Codex app-server reads a new sign-in; replaced in tests.
    lazy var restartBrainForNewSignIn: () -> Void = { [unowned self] in self.restartOwnedBrain() }
    /// Writes what the app found for `ecu-client doctor`; replaced in tests so no file is written.
    var recordReadiness: (InputReadiness.Status) -> Void = { InputReadiness.write($0) }
    /// `--self-test` sessions: no screen capture (plain gray frames instead),
    /// no input tap, no Drop flight and no voice, so its dry run asks for no
    /// permission, records nothing, draws nothing on screen and stays silent.
    var quietSessions = false
    var pendingText: [PendingText] = []
    var forcedMode: InputMode?
    let sharedFramePreview = SharedFramePreview()
    var session: ClientSession? {
        didSet { if oldValue !== session { sharedFramePreview.clear() } }
    }
    var previewAllowed: Bool {
        status == .connected && label != .paused && !inputPaused && !needsDisclosure
    }
    let mic: any MicrophoneStreaming
    var audioSeq: UInt32 = 0
    /// Monotonic clock for the microphone arrival watchdog; replaced in tests.
    var audioClock: () -> TimeInterval = { ProcessInfo.processInfo.systemUptime }
    /// Runs repeated audio arrival checks while capture is active; returns a
    /// cancel function. Replaced in tests so no timer runs.
    var startAudioWatch: (@escaping () -> Void) -> () -> Void = { tick in
        let timer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { _ in tick() }
        return { timer.invalidate() }
    }
    private var audioWatch = MicrophoneAudioWatch()
    private let audioWatchLock = NSLock()
    private var stopAudioWatch: (() -> Void)?
    private var audioGeneration = 0
    private var audioWarningShowing = false
    static let noAudioWarning = "No microphone audio"
    var confirmStarted: [String: Date] = [:]
    /// The brain session task and command ids belong to (set on connect).
    var brainSession: String? {
        didSet { if brainSession != oldValue { removedHistoryRuns.removeAll() } }
    }

    /// `store`: where settings persist (default: `AppState.store`, read once here).
    init(store: UserDefaults = AppState.store, memory: MemoryStore = MemoryStore(),
         loginItem: LaunchAtLogin = LaunchAtLogin(), microphones: AudioInputListing = CoreAudioInputs(),
         mic: any MicrophoneStreaming = MicStreamer(), rehearsal: Bool = false, historyStore: HistoryStore? = nil) {
        self.historyStore = historyStore ?? (rehearsal ? .transient : .device)
        self.defaults = store
        self.memory = memory
        self.loginItem = loginItem
        self.microphones = microphones
        self.mic = mic
        let d = store
        interfaceLanguage = ECUInterfaceLanguage(stored: d.string(forKey: Self.interfaceLanguageKey))
        // Not ⌃Space on a Mac where macOS switches the input source on it: the
        // default, and a saved ⌃Space once (the popover says so). Sample and
        // self-test settings keep the plain default.
        var talkMoved = false
        var talkMovedFrom = Shortcut.defaultTalk
        if Bundle.main.bundleIdentifier == "local.ex-c-use", d === UserDefaults.standard,
           d.data(forKey:CompanionSettings.defaultsKey) == nil {
            let keys = DefaultShortcuts(symbolicHotKeys: AppState.symbolicHotKeys,
                                        keyboardSources: AppState.keyboardSources)
            talkMovedFrom = DefaultShortcuts.preferredTalk
            talkMoved = keys.talk != talkMovedFrom
            companion = keys.applying(to: CompanionSettings())
        } else if d === UserDefaults.standard {
            let loaded = CompanionSettings.load(from:d,symbolicHotKeys:AppState.symbolicHotKeys,
                                                keyboardSources:AppState.keyboardSources)
            companion = loaded.settings
            talkMoved = loaded.moved
        } else {
            companion = CompanionSettings.load(from:d)
        }
        modeChoice = ControlChoice.load(from: d)
        brainURL = d.string(forKey:"brainURL") ?? ArchiveProfile.brainURL
        let initialProvider: String
        let initialModel: String
        if rehearsal {
            initialProvider = "Demo"
            initialModel = "demo"
        } else if let saved = d.string(forKey: "provider") {
            initialProvider = saved
            initialModel = d.string(forKey: "model") ?? BrainLaunch.provider(named: saved).defaultModel
        } else if Self.existingInstall(d) {
            // An install from before the first-model pick saved the provider
            // only when it changed: its implicit choice was OpenAI. Keep it
            // (and save it), so the consent it gave names the same company.
            let kept = d.string(forKey: "model") ?? "gpt-6-luna"
            initialProvider = "OpenAI"
            initialModel = kept
            d.set("OpenAI", forKey: "provider")
            d.set(kept, forKey: "model")
        } else {
            // Never chosen: the first model that works with what is already on
            // this Mac (saved keys now; the Codex and Ollama checks refine it
            // in pickFirstModel). Nothing is sent before the disclosure names
            // this provider's company.
            let first = ModelChoice.firstWorking(keySaved: { AppState.keyPresence.has($0) }, chatgpt: .unchecked,
                                                 ollamaModels: [])
            initialProvider = first.provider
            initialModel = first.model
            // didSet does not run in init: save the pick, or the next launch
            // would see an existing install and fall back to OpenAI.
            d.set(first.provider, forKey: "provider")
            d.set(first.model, forKey: "model")
            d.set(true, forKey: "providerPickedForMe")
        }
        provider = initialProvider
        model = initialModel
        let savedPersonal = d.string(forKey: "personalProvider") ?? ""
        if !savedPersonal.isEmpty, savedPersonal != "MCP", savedPersonal != "Demo" {
            personalProvider = savedPersonal
            personalModel = d.string(forKey: "personalModel") ?? BrainLaunch.provider(named: savedPersonal).defaultModel
        } else if initialProvider != "MCP", initialProvider != "Demo" {
            personalProvider = initialProvider
            personalModel = initialModel
        } else {
            personalProvider = ""
            personalModel = ""
        }
        showRealtimeVisualOption = d.object(forKey: "showRealtimeVisualOption") as? Bool ?? true
        driveConsent = d.bool(forKey: "driveConsent")
        confirmRisky = d.object(forKey: "confirmRisky") as? Bool ?? true
        let storedCountdown = d.object(forKey: "countdown") as? Int ?? 3
        countdown = min(10, max(1, storedCountdown))
        let storedRefusals = d.object(forKey: "maxConsecutiveRefusals") as? Int ?? SessionCreate.defaultMaxConsecutiveRefusals
        maxConsecutiveRefusals = SessionCreate.clampMaxConsecutiveRefusals(storedRefusals)
        showBuddy = d.object(forKey: "showBuddy") as? Bool ?? true
        edgeGlow = d.object(forKey:"archive.edge") as? Bool ?? true
        gameMode = Self.savedGameMode(in: d)
        followCursor = d.bool(forKey: "azure.follow")
        pointerSkin = PointerSkin(rawValue:d.string(forKey:"azure.skin") ?? "") ?? .azure
        sparkLevel = SparkLevel(rawValue:d.string(forKey:"azure.effect") ?? "") ?? .full
        manualSparks = d.bool(forKey:"azure.manual")
        cursorTrail = d.object(forKey:"azure.trail") as? Bool ?? true
        speed = d.object(forKey: "speed") as? Double ?? 0.5
        letModelSeeArchive = d.bool(forKey: "seeArchive")
        drawingOn = d.object(forKey: "drawingOn") as? Bool ?? true
        drawingsVisible = d.object(forKey: "drawingsVisible") as? Bool ?? true
        cursorSpeed = Theme.Buddy.Speed(rawValue: d.string(forKey: "cursorSpeed") ?? "") ?? .normal
        onboarded = d.bool(forKey: "onboarded")
        captureMode = CaptureMode(rawValue: d.string(forKey: "captureMode") ?? "") ?? .defaultMode
        captureQuality = CaptureQuality(rawValue: d.string(forKey: "captureQuality") ?? "") ?? .defaultQuality
        privateApp = d.string(forKey: "privateApp") ?? ""
        consent = Disclosure.Consent()
        speechModel = LocalSpeechModel.named(d.string(forKey: "speechModel"))?.id ?? ""
        liveProvider = LiveProviders.forApp(d.string(forKey: "liveProvider"))
        autoStartBrain = d.object(forKey: "autoStartBrain") as? Bool ?? true
        updateDaily = d.bool(forKey: "updateDailyCheck")  // off unless turned on
        voiceLocal = d.bool(forKey: "voiceLocal")
        voiceLanguage = d.string(forKey: "voiceLanguage") ?? ""
        // Answers are written on screen; speaking them is opt-in (off until turned on).
        voiceOn = d.object(forKey: "voiceOn") as? Bool ?? false
        voiceEngine = SpeechSettings.Engine(rawValue: d.string(forKey: "voiceEngine") ?? "") ?? .system  // cloud is opt-in
        voiceName = d.string(forKey: "voiceName") ?? ""
        voiceRate = d.object(forKey: "voiceRate") as? Double ?? 0.5
        pointerTolerance = PointerTolerance(rawValue: d.string(forKey: "pointerTolerance") ?? "") ?? .standard
        tasks = self.historyStore.load()
        // Before the set existed a plain flag was stored. An old `true`
        // counts as accepted for the current recipients (Live off): turning
        // Live on, or a new company, asks again.
        if rehearsal {return}
        consent = Disclosure.Consent.load(stored: d.stringArray(forKey: "disclosureRecipients"),
                                          legacyAccepted: d.bool(forKey: "disclosureAccepted"),
                                          legacyRecipients: { self.recipients(includeLive: false) })
        if d.object(forKey: "disclosureAccepted") != nil {
            d.set(consent.stored, forKey: "disclosureRecipients")
            d.removeObject(forKey: "disclosureAccepted")
        }
        if talkMoved { talkMovedNote = SystemShortcuts.movedNote(from: talkMovedFrom) }
        Theme.Buddy.speed = cursorSpeed  // didSet does not run in init
        overlay.controlEdgeEnabled = edgeGlow
        overlay.model.followPointer = followCursor
        overlay.model.skin = pointerSkin
        overlay.model.sparkLevel = sparkLevel
        overlay.model.manualSparks = manualSparks
        overlay.model.showTrail = cursorTrail
        overlay.drawing.setVisibleToModel(drawingsVisible)
        if !drawingOn { overlay.drawing.store.setPaused(true) }
    }

    /// macOS's own shortcut table and enabled keyboards (read-only preferences).
    static var symbolicHotKeys: [String: Any]? {
        UserDefaults(suiteName: "com.apple.symbolichotkeys")?.dictionary(forKey: "AppleSymbolicHotKeys")
    }
    static var keyboardSources: Int {
        SystemShortcuts.keyboardSources(
            UserDefaults(suiteName: "com.apple.HIToolbox")?.array(forKey: "AppleEnabledInputSources") as? [[String: Any]])
    }

    var providerSpec: String { BrainLaunch.spec(provider: provider, model: model) }

    /// Voice flags for the brain we start (a brain someone else runs keeps its own).
    /// The voice is set to stay on this Mac: the Whisper server or a speech
    /// model downloaded in Settings > Voice. Live, which streams the mic, stays off.
    var voiceKeptLocal: Bool { voiceLocal || !speechModel.isEmpty }
    var brainArguments: [String] { BrainLaunch.Voice(local: voiceLocal, language: voiceLanguage, model: speechModel).serveArguments }

    /// What the connected brain says about its speech-to-text
    /// (`session.created.voice_local`); nil before it says so or for an older brain.
    @Published var brainReportsVoiceLocal: Bool?
    /// Explicit Live policy is independent from dictation. A legacy brain
    /// reporting local voice without this capability still blocks streaming.
    @Published var brainPermitsLive: Bool?
    var liveBlocked: Bool { voiceKeptLocal || !(brainPermitsLive ?? (brainReportsVoiceLocal != true)) }
    /// The planner, safety check and speech-to-text the connected brain
    /// reported (`session.created`; speech-to-text only when it leaves the
    /// Mac). A brain the app did not start can use other companies than the
    /// settings say, so the disclosure names these too (public #1250).
    @Published var brainReportsSpecs: [String] = []

    /// Check the *prospective* disclosure too, before wantsLive or live is set.
    private func localVoice(includingLive: Bool) -> Bool {
        BrainLaunch.Voice.staysLocal(brainReported: brainReportsVoiceLocal) && (!includingLive || liveBlocked)
    }
    var voiceStaysLocal: Bool { localVoice(includingLive: live || wantsLive) }

    /// "Voice stays on this Mac" turned on or off: Live streams the microphone
    /// to its model, so turning it on ends Live; then restart our brain.
    func setVoiceLocal(_ on: Bool) {
        voiceLocal = on
        if on { setLive(false) }
        brainSettingsChanged()
    }

    // MARK: - What leaves the Mac

    /// Who receives data: the model's company, the Live model's (only while
    /// Live is on), OpenAI when its key is saved (speech-to-text and the
    /// safety check), and whoever the connected brain reported it uses.
    func recipients(includeLive: Bool,forDisplay:Bool=false) -> [String] {
        // Parse a single snapshot for all providers. Only display refreshes
        // may use the existing short-lived, existence-only Keychain cache.
        let config = brainConfigText
        let env = ProcessInfo.processInfo.environment
        func base(_ vendor:String)->String? { Disclosure.baseURL(vendor:vendor,env:env,configText:config) }
        let saved = forDisplay ? keyIsSaved("OPENAI_API_KEY") : KeychainStore.has(account:"OPENAI_API_KEY")
        let liveSpec = LiveProviders.forApp(liveProvider)
        var recipients = Disclosure.recipients(provider: provider, model: model, liveProvider: includeLive ? liveSpec : nil,
                              openAIKey:saved,localBaseURL:base("ollama"),voiceLocal:localVoice(includingLive: includeLive),
                              decider:brainReportsDecider ?? Disclosure.deciderSpec(env:env,configText:config),
                              brainSpecs:brainReportsSpecs,baseURL:base)
        if includeLive, !liveBlocked,
           let host = Disclosure.liveEndpointHost(provider: liveSpec, environment: env),
           !recipients.contains(host) { recipients.append(host) }
        return recipients
    }

    /// Where the Local (Ollama) model runs, as the brain will read it.
    var localBaseURL: String? { brainBaseURL(vendor: "ollama") }

    /// What the connected brain says its safety checker is
    /// (`session.created.decider`); nil before it says so.
    @Published var brainReportsDecider: String?

    /// The safety checker: what the connected brain reported, else what the
    /// brain the app starts will read (environment, then its config file).
    var deciderSpec: String? {
        if let reported = brainReportsDecider { return reported }
        return Disclosure.deciderSpec(env: ProcessInfo.processInfo.environment, configText: brainConfigText)
    }

    var brainConfigText: String? {
        let config = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".config/ex-c-use/config.toml")
        return try? String(contentsOf: config, encoding: .utf8)
    }

    /// A vendor's custom base URL as the brain will read it (environment, then
    /// its config file); nil for the company's own API. The onboarding key
    /// check sends the key there, as the brain will.
    func brainBaseURL(vendor: String) -> String? {
        Disclosure.baseURL(vendor: vendor, env: ProcessInfo.processInfo.environment, configText: brainConfigText)
    }

    /// Who receives per-app notes (the planner only), named like the disclosure.
    var notesRecipient: String? {
        Disclosure.notesRecipient(provider: provider, model: model, localBaseURL: localBaseURL)
    }

    var disclosureText: String {
        Disclosure.firstRun(recipients: shownRecipients, voiceLocal: voiceStaysLocal, memoryOn: companion.memoryEnabled)
    }

    /// The app Private mode shares, nil when none is picked.
    var sharedApp: String? { privateApp.isEmpty ? nil : privateApp }

    var menuBarActivity: MenuBarActivity {
        MenuBarActivity(label: status == .connected ? label : .idle, microphoneOpen: listening || live)
    }

    /// The streaming indicator line, while connected.
    var sendingText: String {
        let recipients = recipients(includeLive: live, forDisplay: true)
        let active = menuBarActivity.isActive
        if ECUL10n.isEnglish {
            return Disclosure.indicator(capture: captureMode, targetApp: sharedApp, recipients: recipients,
                                        active: active, voiceLocal: voiceStaysLocal)
        }
        let target = recipients.joined(separator: "、")
        let localVoice = voiceStaysLocal ? "。语音仅在本机处理" : ""
        switch captureMode {
        case .screen:
            guard !recipients.isEmpty else { return "屏幕、语音和应用文字仅在本机处理" }
            let shared = voiceStaysLocal ? "屏幕和应用文字" : "屏幕、语音和应用文字"
            return (active ? "正在向\(target)共享\(shared)" : "仅在你发起操作时向\(target)共享\(shared)") + localVoice
        case .app:
            guard let app = sharedApp else { return "请先在设置中选择一个共享应用" }
            guard !recipients.isEmpty else { return "仅共享\(app)，数据仅在本机处理" }
            return (active ? "正在向\(target)共享\(app)，仅限该应用" : "仅在你发起操作时向\(target)共享\(app)，仅限该应用") + localVoice
        }
    }

    /// Apps Private mode can share: running apps with a Dock icon, not Wingpin.
    static func shareableApps() -> [String] {
        let own = ProcessInfo.processInfo.processIdentifier
        let names = NSWorkspace.shared.runningApplications
            .filter { $0.activationPolicy == .regular && $0.processIdentifier != own }
            .compactMap(\.localizedName)
        return Array(Set(names)).sorted { $0.localizedCaseInsensitiveCompare($1) == .orderedAscending }
    }

    /// A capture change takes effect on a fresh session.
    func captureChanged(_ changed: Bool) {
        if changed { sharedFramePreview.clear() }
        if changed && realtimeVisual && (captureMode != .app || sharedApp == nil) {
            stopRealtimeVisual(reason: nil)
        }
        guard changed, session != nil else { return }
        connect()
    }

    func acceptDisclosure() {
        let wanted = needsDisclosure  // something tried to connect before
        let liveWanted = wantsLive
        consent.accept(shownRecipients)
        needsDisclosure = false
        wantsLive = false
        wantsPersonalDisclosure = false
        if liveWanted {
            setLive(true)  // connects too when needed
        } else if wanted || !pendingText.isEmpty || demo == .running {
            connect()
        }
    }

    /// Shown under the disclosure when it comes back: the companies added
    /// since the user last agreed (nil on the first run).
    var disclosureNewLine: String? {
        consent.accepted == nil ? nil : Disclosure.newRecipientsLine(consent.unaccepted(shownRecipients))
    }

    var menuBarTitle: String {
        Disclosure.menuBarTitle(capture: captureMode, targetApp: sharedApp, recipients: recipients(includeLive: live),
                                active: menuBarActivity.isActive)
    }

    /// What the session gets: Demo forces dry run whatever the mode switch says.
    var effectiveMode: InputMode {
        BrainLaunch.effectiveMode(requested: forcedMode ?? mode, provider: provider, driveConsent: driveConsent)
    }

    /// Keychain accounts handed to the brain we start, as environment variables
    /// of that process only: the selected provider's, the Live model's, and
    /// OpenAI's (speech-to-text, safety checker). Read only for our own brain.
    var keyAccountsForBrain: [String] {
        var list = BrainLaunch.brainKeyAccounts(provider: provider, liveProvider: LiveProviders.forApp(liveProvider))
        if provider == "MCP", !personalProvider.isEmpty, personalProvider != "MCP", personalProvider != "Demo",
           let personalKey = BrainLaunch.provider(named: personalProvider).keyAccount, !list.contains(personalKey) {
            list.append(personalKey)
        }
        return list
    }

    /// What to say when the app uses a brain it did not start.
    var externalBrainNote: String {
        let account = BrainLaunch.provider(named: provider).keyAccount
        return BrainLaunch.externalBrainNote(brainURL: brainURL, provider: provider,
                                             keySaved: account.map { KeychainStore.has(account: $0) } ?? false)
    }

    /// Checks this app's own permissions for a request, records what it found
    /// for `ecu-client doctor`, and returns the problem that stops the request.
    /// `--self-test` sessions use gray frames and ask for nothing, so nothing stops them.
    func checkReadiness(for input: InputReadiness.Input) -> InputReadiness.Problem? {
        let permissions = currentPermissions()
        recordStatus(permissions)
        guard !quietSessions else { return nil }
        return InputReadiness.blocking(permissions, for: input)
    }

    /// The grants macOS reports, plus whether this session's capture just
    /// delivered a real frame: the Screen Recording preflight can say no
    /// while capture works, and a frame is the better evidence.
    func currentPermissions(now: Date = Date()) -> InputReadiness.Permissions {
        var p = readPermissions()
        p.screenFramesSeen = InputReadiness.framesSeen(lastFrame: session?.lastScreenFrameAt, now: now)
        return p
    }

    /// Writes the status file `ecu-client doctor` reads (no keys, no text).
    func recordStatus(_ permissions: InputReadiness.Permissions? = nil) {
        let account = BrainLaunch.provider(named: provider).keyAccount
        let key = account.map { keyIsSaved($0) ? "saved" : "missing" } ?? "not-needed"
        recordReadiness(InputReadiness.Status(checkedAt: Date(), appPath: Bundle.main.bundlePath,
                                              permissions: permissions ?? currentPermissions(), provider: provider,
                                              modelKey: key, talkShortcutProblem: shortcutNote))
    }

    /// Plain-words check before a real run: does the picked provider have a key?
    var missingKey: String? {
        let p = BrainLaunch.provider(named: provider)
        guard let account = p.keyAccount, !KeychainStore.has(account: account) else { return nil }
        return "\(p.name) needs a key. Paste it in Settings > Models."
    }

    var current: TaskRecord? { tasks.first { $0.state == "active" } }
    var recent: [TaskRecord] { Array(tasks.filter { $0.state != "active" }.prefix(3)) }

    // MARK: - Session

    private var connectionAttempt = UUID()

    /// Start the local brain if needed (and allowed), then open the session.
    func connect() {
        reconnectWork?.cancel()  // a connect now replaces a scheduled retry
        reconnectWork = nil
        let attempt = UUID()
        connectionAttempt = attempt
        session?.close()
        session = nil
        brainReportsVoiceLocal = nil  // the next brain says for itself
        brainPermitsLive = nil
        brainReportsSpecs = []
        brainReportsDecider = nil
        // Nothing is captured or sent before the user accepted the disclosure.
        // The first look is the one exception: it captures nothing, its brain
        // runs the Demo model with no keys on this Mac (OnboardingFlow.firstLookAllowed).
        guard disclosureAccepted || firstLook else {
            status = .off
            needsDisclosure = true
            showDisclosure()
            return
        }
        guard let url = BrainLaunch.sessionURL(brainURL) else {
            let why = "Enter a valid ws:// or wss:// address in Settings > Brain."
            status = .unreachable(why)
            brainNote = why
            failPending(why)
            endLiveWithoutSession()
            return
        }
        if firstLook, !OnboardingFlow.firstLookAllowed(autoStartBrain: autoStartBrain, brainURL: url.absoluteString,
                                                       sessionOpen: false) {
            status = .off
            failPending("The first look needs Wingpin to start its own brain on this Mac (Settings > Brain).")
            return
        }
        status = .connecting
        guard autoStartBrain, BrainLaunch.localEndpoint(url.absoluteString) != nil else {
            brainNote = brain.running ? nil : externalBrainNote  // keys are never pushed to a brain we did not start
            openSession(at: url)
            return
        }
        brainNote = brain.running ? nil : ECUL10n.choose("正在启动本机服务", "Starting the local service")
        ensureBrain(url.absoluteString) { [weak self] outcome in
            // A newer connect() owns the session now; this completion is stale.
            guard let self, self.connectionAttempt == attempt else { return }
            if case .failed = outcome { self.brainHealth(false) } else if outcome == .started { self.brainHealth(true) }
            switch outcome {
            case .started:
                self.brainNote = self.brain.movedNote  // nil unless another program held the port
                self.openSession(at: url)
            case .alreadyRunning where !self.brain.running:
                // Something this app did not start holds the brain's port: it
                // could be another user's process or a sandboxed app, so it
                // gets no session. A brain the user runs
                // on purpose works with "Start the brain automatically" off.
                let why = BrainLaunch.foreignListenerNote(url: url.absoluteString)
                self.brainNote = why
                self.status = .unreachable(why)
                self.failPending(why)
                self.endLiveWithoutSession()
            case .alreadyRunning:
                self.brainNote = nil
                self.openSession(at: url)
            case .failed(let why):
                self.brainNote = why
                self.status = .unreachable(why)
                self.failPending(why)
                self.endLiveWithoutSession()
                if self.reconnectAttempt > 0 { self.recover(after: why) }  // a retry that failed: the next one
            }
        }
    }

    /// Starts the brain we own (or finds one running), then calls `done` on
    /// the main queue; replaced in tests so no real brain starts.
    lazy var ensureBrain: (String, @escaping (BrainProcess.Outcome) -> Void) -> Void = { [unowned self] url, done in
        let accounts = self.brainAccounts
        let read = self.brainKeys
        self.brain.ensure(brainURL: url, providerSpec: self.brainProviderSpec, arguments: self.brainArguments,
                          keys: { read(accounts) }, done: done)
    }

    /// No session can open (the brain did not start, for example after a
    /// mode change reconnected Live): Live turns off and closes the mic
    /// instead of showing Listening with audio going nowhere.
    private func endLiveWithoutSession() {
        guard live else { return }
        endLive(notify: false)
        overlay.model.showError(ECUL10n.text("实时语音未开启，暂无可对话服务"))
    }

    private func restartOwnedBrain() {
        reconnectWork?.cancel()
        reconnectWork = nil
        reconnectAttempt = 0
        let attempt = UUID()
        connectionAttempt = attempt
        session?.close()
        session = nil
        status = .connecting
        brainNote = ECUL10n.text("正在重启本机服务")
        DispatchQueue.global().async { [self] in
            brain.stop()
            DispatchQueue.main.async { [weak self] in
                guard let self, self.connectionAttempt == attempt else { return }
                self.connect()
            }
        }
    }

    /// A key or the model changed: restart the brain we started so it picks them up.
    func brainSettingsChanged() {
        if realtimeVisual && !Self.supportsRealtimeVisionSpec(providerSpec) {
            stopRealtimeVisual(reason: nil)
        }
        // Before the consent (a brain left from the first look), never connect:
        // connect() would ask for the disclosure, and accepting it would start
        // a capturing session before the permissions page. Stop the brain; the
        // first connect after the consent starts it with the chosen model.
        if !disclosureAccepted && !firstLook {
            if brainIsRunning() { stopOwnBrain() }
            return
        }
        switch BrainLaunch.settingsChange(brainRunning: brainIsRunning(), sessionOpen: session != nil) {
        case .nothing:
            return
        case .reconnect:
            connect()  // re-apply the effective mode (Demo = dry run)
        case .restart:
            restartOwnedBrain()
        }
    }

    /// Is the brain this app started running; replaced in tests.
    lazy var brainIsRunning: () -> Bool = { [unowned self] in self.brain.running }
    /// Stops the brain this app started, off the main thread; replaced in tests.
    lazy var stopOwnBrain: () -> Void = { [unowned self] in
        DispatchQueue.global().async { self.brain.stop() }
    }

    /// Applies a provider or model change; replaced in tests to count calls.
    lazy var applyBrainSettings: () -> Void = { [unowned self] in self.brainSettingsChanged() }

    /// Onboarding's model cards. On Run onboarding again while connected, the
    /// running brain and session switch to the new model at once, so frames
    /// never keep going to the old company while the menu bar names the new
    /// one; on a first run nothing is connected yet and nothing else happens.
    /// ChatGPT plan restarts through `setUseChatGPTPlan`.
    func chooseModel(_ name: String) {
        providerPickedForMe = false  // the user chose, even the card the app had picked
        if name == ChatGPTPlan.providerName { setUseChatGPTPlan(true); return }
        guard provider != name else { return }
        if name == "Demo" {
            useDemoModel()
        } else {
            provider = name
            model = ModelChoice.preselectedModel(provider: name)
        }
        applyBrainSettings()
    }

    func failPending(_ why: String) {
        pendingText.removeAll()
        if firstLook {
            firstLookState = .failed(why)
            endFirstLook()
            return
        }
        if demo == .running {
            demo = .failed(why)
            forcedMode = nil  // the next session uses the mode the user picked
        }
    }

    func openSession(at url: URL) {
        session?.close()
        session = nil
        var cfg = SessionConfig()
        if let own = brain.ownerConnection(for: url) {
            // Only the brain this app started, at the address it bound.
            cfg.brainURL = own.url
            cfg.ownerToken = own.token
        } else if autoStartBrain, BrainLaunch.localEndpoint(url.absoluteString) != nil {
            // Auto-start on and a local address, but no brain of ours to prove
            // itself (it exited, or never started): never fall back to a
            // session without the proof.
            let why = BrainLaunch.ownBrainMissingNote
            brainNote = why
            status = .unreachable(why)
            failPending(why)
            endLiveWithoutSession()
            if reconnectAttempt > 0 { recover(after: why) }
            return
        } else {
            cfg.brainURL = url
        }
        cfg.mode = effectiveMode
        cfg.driveConsent = driveConsent
        cfg.automaticInput = automaticInput
        cfg.captureMode = captureMode
        cfg.targetApp = captureMode == .app ? sharedApp : nil  // Private mode: input and capture stay in that app
        cfg.confirmations = confirmRisky
        cfg.confirmCountdown = Double(countdown)
        cfg.maxConsecutiveRefusals = maxConsecutiveRefusals
        cfg.captureEnabled = disclosureAccepted
        cfg.pointerTolerance = pointerTolerance
        cfg.capture.apply(captureQuality)
        cfg.capture.gameMode = gameMode
        cfg.capture.includeOwnWindows = letModelSeeArchive
        overlay.setVisibleToCapture(letModelSeeArchive)
        cfg.drawingsVisible = drawingsVisible
        overlay.drawing.setVisibleToModel(drawingsVisible)
        cfg.speakLive = liveVoice
        cfg.speech = speechSettings
        // Read only when the cloud voice is picked; it stays in this process.
        cfg.speechKey = { KeychainStore.read(account: "OPENAI_API_KEY") }
        // Push to talk's last path: Apple's speech, on this Mac only.
        cfg.onDeviceSpeech = AppleOnDeviceSpeech()
        cfg.speechLocale = SpeechFallback.locale(voiceLanguage: voiceLanguage)
        if quietSessions || firstLook {
            cfg = Self.withoutCapture(cfg, drawOnScreen: !quietSessions)
        }
        let s = ClientSession(config: cfg, overlay: overlay)
        wire(s)
        status = .connecting
        session = s
        s.start()
    }

    /// What the app does with a session's events. Separate from opening it,
    /// so tests can drive a session that never connects anywhere.
    func wire(_ s: ClientSession) {
        currentRoute = .background
        s.events.inputMode = { [weak self, weak s] route in
            guard let self, let s, self.session === s else { return }
            self.currentRoute = route
        }
        s.events.previewInvalidated = { [weak self, weak s] in
            guard let self, let s, self.session === s else { return }
            self.sharedFramePreview.clear()
        }
        s.events.frame = { [weak self, weak s] frame in
            guard let self, self.sharedFramePreview.visible, let s, self.session === s else { return }
            guard self.previewAllowed, s.permitsPreview,
                  SharedFramePreview.matches(mode: self.captureMode, target: self.sharedApp,
                                             config: s.config, windows: frame.windows) else {
                self.sharedFramePreview.clear()
                return
            }
            let age = s.clock.now() - min(frame.captured ?? frame.ts, frame.ts)
            self.sharedFramePreview.receive(frame.jpeg, age: age) { [weak self, weak s] in
                guard let self, let s else { return false }
                return self.session === s && self.previewAllowed && s.permitsPreview
            }
        }
        s.events.executionStarted = { [weak self, weak s] in
            guard let self, let s, self.session === s else { return }
            self.hideCommandBox()
        }
        s.events.connected = { [weak self, weak s] created in
            guard let self, let s, self.session === s else { return }
            self.status = .connected
            if !self.realtimeVisual && self.pendingRealtimeTask == nil {
                if self.realtimeNotice?.clearsOnConnect == true {
                    self.realtimeVisualDetail = nil
                }
            }
            self.brainSession = created.session
            self.brainReportsVoiceLocal = created.voice_local
            self.brainPermitsLive = created.permitsLive
            self.brainReportsDecider = created.decider
            // An older brain reports its planner and checker but not `stt`:
            // its speech-to-text is named as unknown unless the voice stays here.
            let reportsJobs = created.provider != nil || created.decider != nil
            let stt = created.voice_local == true
                ? nil : created.stt ?? (reportsJobs ? Disclosure.unknownSpeechSpec : nil)
            self.brainReportsSpecs = [created.provider, created.decider, stt].compactMap { $0 }
            // The brain sends screen, text or audio to a company the user
            // has not accepted (a hand-started brain with a key in its shell,
            // or a safety checker set outside the config file the app reads):
            // close before anything is sent, and ask with that company named.
            // Queued requests wait for the answer.
            guard self.disclosureAccepted else {
                s.close()
                self.session = nil
                self.status = .off
                if self.live { self.endLive(notify: false) }
                self.needsDisclosure = true
                self.showDisclosure()
                return
            }
            self.rememberedTaskIDs.removeAll()
            if !self.firstLook { self.sendMemory() }  // before any queued request, so its plan gets it
            let queued = self.takeConsentedRequests()
            queued.forEach { self.session?.sendText($0.text, replay: $0.replay, provider: $0.provider) }
            if self.reconnectAttempt > 0 {  // back after a drop: say so
                self.reconnectAttempt = 0
                self.notify(.reconnected, state: .done)
            }
            // A reconnect keeps Live on, unless the voice now stays on this Mac.
            if self.live && !self.liveBlocked {
                s.startLive(provider: LiveProviders.forApp(self.liveProvider))
            } else if self.live {
                self.endLive(notify: false)
            }
            self.beginPendingRealtimeTaskIfReady()
        }
        s.events.disconnected = { [weak self, weak s] why in
            // A session we closed on purpose (reconnect, demo) reports late; ignore it.
            guard let self, let s, self.session === s else { return }
            let hadRealtime = self.realtimeVisual || self.realtimeVisualTaskID != nil ||
                self.pendingRealtimeTask != nil || self.realtimeBridgeBox != nil
            self.stopRealtimeVisual(reason: hadRealtime ? ECUL10n.choose("连接已断开：\(why)", "Disconnected — \(why)") : nil)
            // Only a connection that was up, or a retry, recovers by itself:
            // a session refused before it opened (Drive without Input
            // Monitoring) would only fail again.
            let lost = self.status == .connected || self.reconnectAttempt > 0
            self.status = .unreachable(why)
            self.failPending(why)
            if self.live { self.endLive(notify: false) }
            if lost { self.recover(after: why) }
        }
        s.events.liveState = { [weak self, weak s] l in
            guard let self, let s, self.session === s else { return }
            if l.on {
                guard self.live else { s.stopLive(); return }
                let name = l.provider?.split(separator: ":").last.map(String.init) ?? ECUL10n.text("实时模型")
                let rate = (l.fps ?? 1).formatted(.number.precision(.fractionLength(0...1)))
                self.liveDetail = ECUL10n.choose("\(name) · 正在共享麦克风和画面（\(rate) 帧/秒）", "\(name) · Sharing microphone and video (\(rate) fps)")
            } else if self.live {
                self.endLive(notify: false)
                self.liveDetail = l.error
                if let error = l.error, !error.isEmpty {
                    self.notify(CompanionNotice(short: ECUL10n.choose("实时协作未连接", "Live disconnected"), full: error), state: .error)
                }
            }
        }
        s.events.liveTranscript = { [weak self, weak s] part in
            guard let self, let s, self.session === s, self.live,
                  part.role == "agent", part.final == true else { return }
            self.showAnswer(part.text)
        }
        s.events.say = { [weak self] text in
            self?.demoSaid = text
            self?.showAnswer(text)
        }
        s.onLocalPause = { [weak self, weak s] in
            guard let self, let s, self.session === s else {return}
            // Do not wait for an acknowledgement from a busy or lost Hub.
            self.setLive(false)
            self.label = .paused
        }
        s.events.label = { [weak self, weak s] l in
            guard let self, let s, self.session === s else {return}
            let betweenSteps = l.label == "Listening" && l.control_active == true
            self.label = s.stopped ? .paused : (betweenSteps ? .working : BuddyState(label: l.label))
        }
        // The companion shows the brain's resting Listening only while the
        // mic is open; the stall stop (`checkMicrophoneAudio`) closes it too.
        s.microphoneOpen = { [weak self] in self.map { $0.listening || $0.live } ?? false }
        s.events.task = { [weak self, weak s] t in
            guard let self, let s, self.session === s else { return }
            self.taskUpdated(t)
        }
        s.events.commandDone = { [weak self, weak s] c, out in
            guard let self, let s, self.session === s else { return }
            if c.line.hasPrefix("type ") { self.insertFinished(ok: out.ok, dryRun: c.mode == InputMode.dryRun.rawValue) }
            self.commandDone(c, out)
        }
        s.events.error = { [weak self] e in
            if e.code == "insert" || e.code == "bad_event" { self?.insertFinished(ok: false, dryRun: false) }
            // The overlay shows the short line (ClientSession); when that
            // line could not say it all, the card has the whole reason.
            let n = CompanionNotice.error(code: e.code, message: e.message)
            if n.full != n.short { self?.showProblem(n.full) }
        }
        s.events.clock = { [weak self, weak s] c in
            guard let self, let s, self.session === s else { return }
            self.clock(c)
        }
        s.events.log = { NSLog("Wingpin: %@", $0) }
    }

    /// A model switch or a key removal while the disclosure is open must
    /// not let a previous personal request ride a different authorization.
    func takeConsentedRequests() -> [PendingText] {
        let waiting = pendingText
        pendingText.removeAll()
        var accepted: [PendingText] = []
        var rejected = false
        for request in waiting {
            if let spec = request.provider,
               provider != "MCP" || activePersonalTaskSpec != spec || !consent.covers(personalRecipients) {
                if !request.replay && draft.isEmpty { draft = request.text }
                rejected = true
            } else {
                accepted.append(request)
            }
        }
        if rejected {
            notify(CompanionNotice(short: ECUL10n.choose("任务未发送", "Task not sent"),
                    full: ECUL10n.choose("模型或授权已变更，请核对后重新发送。",
                                         "The model or consent changed. Review the task before sending again.")),
                   state: .error)
        }
        return accepted
    }

    /// `replay`: History's "Replay in Dry-run". The title may have been written
    /// by the model or the Live model, so the brain starts it as a model task
    /// (origin "model") and it never becomes a remembered task or preference.
    func ask(_ text: String, replay: Bool = false) {
        let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !t.isEmpty else { return }
        // Name a missing permission now, instead of sending a request no frame can follow.
        if let problem = checkReadiness(for: .typed) {
            notify(CompanionNotice(short: problem.short, full: problem.full), state: .error)
            return  // the draft stays, so the request can be sent again once it is fixed
        }
        let personalSpec = provider == "MCP" ? activePersonalTaskSpec : nil
        if provider == "MCP" {
            guard personalSpec != nil else {
                notify(CompanionNotice(short: ECUL10n.text("未配置自备模型"), full: ECUL10n.text("当前为外部 MCP 模式，请先在 设置 → 任务模型 配置个人 API 或自备模型。")),
                       state: .error)
                return
            }
            if !consent.covers(personalRecipients) {
                wantsPersonalDisclosure = true
                needsDisclosure = true
                let request = PendingText(text: t, replay: replay, provider: personalSpec)
                if !pendingText.contains(request) { pendingText.append(request) }
                if !replay && draft == text { draft = "" }
                showDisclosure()
                return
            }
        }
        if realtimeVisual && !replay {
            runRealtimeVisualTask(t)
            return
        }
        if let session, status == .connected, disclosureAccepted {
            session.sendText(t, replay: replay, provider: personalSpec)  // also resumes input after a stop
        } else {
            // Sent once the session is up (the brain may take a few seconds to start).
            pendingText.append(PendingText(text: t, replay: replay, provider: personalSpec))
            if status != .connecting { connect() }
        }
        if !replay && draft == text { draft = "" }
    }

    // MARK: - First-run dry run

    var demoSaid = ""
    var demoTaskID: String?

    /// Onboarding's "Use the Demo model": the scripted model, no key, no network.
    func useDemoModel() {
        provider = "Demo"
        model = BrainLaunch.provider(named: "Demo").defaultModel
    }

    /// A safe first run: a dry-run session (nothing is posted to any app) with
    /// the picked model, or the scripted Demo model when no key is set.
    func runDemo() {
        if let missing = missingKey {
            demo = .failed(missing + " Or go back and pick the Demo model.")
            return
        }
        demo = .running
        demoInstant = false
        demoSaid = ""
        demoTaskID = nil
        forcedMode = .dryRun
        pendingText = ["Find the most obvious button on screen and say what it does. Dry run: do not change anything."]
        connect()
    }

    /// The first value moment, before any key: an instant command in a dry
    /// run. The brain matches "scroll down" before any model call, so it
    /// works with no model key and makes no network call.
    var demoInstant = false
    static let instantDemoText = "scroll down"

    func runInstantDemo() {
        demo = .running
        demoInstant = true
        demoSaid = ""
        demoTaskID = nil
        forcedMode = .dryRun
        pendingText = [PendingText(text: Self.instantDemoText)]
        connect()
    }

    // MARK: - First look (agent page, before the disclosure)

    /// Offered when the app can start its own brain on this Mac and nothing is connected.
    var firstLookAvailable: Bool {
        OnboardingFlow.firstLookAllowed(autoStartBrain: autoStartBrain, brainURL: brainURL, sessionOpen: session != nil)
    }

    /// Keychain accounts read for the brain we start: none during the first look.
    var brainAccounts: [String] { firstLook ? [] : keyAccountsForBrain }

    /// The model spec the brain we start gets: the Demo model during the first look.
    var brainProviderSpec: String {
        firstLook ? BrainLaunch.spec(provider: OnboardingFlow.firstLookProvider, model: "") : providerSpec
    }

    /// A session that captures nothing: plain gray frames, no input tap, no
    /// voice and no Keychain read. `drawOnScreen`: the companion may still
    /// show where it would act (the first look); the self-test draws nothing.
    static func withoutCapture(_ base: SessionConfig, drawOnScreen: Bool) -> SessionConfig {
        var cfg = base
        cfg.captureEnabled = false
        cfg.blankFrames = true
        cfg.inputTap = false
        cfg.flyToTargets = drawOnScreen && base.flyToTargets
        cfg.speakLive = false
        cfg.speech = nil  // silent: no spoken `say`, no Keychain read for a cloud voice
        cfg.speechKey = { nil }
        cfg.onDeviceSpeech = nil
        return cfg
    }

    /// "See it work first": "scroll down" as a dry run, before any key,
    /// consent or permission. The brain matches it before any model call.
    func runFirstLook() {
        guard firstLookAvailable, !firstLook else { return }
        firstLook = true
        firstLookState = .running
        firstLookMS = nil
        firstLookTaskID = nil
        firstLookStarted = audioClock()
        forcedMode = .dryRun
        pendingText = [PendingText(text: Self.instantDemoText)]
        connect()
    }

    /// Closes the first look's session, and stops its brain while the consent
    /// is not given. After the consent the next connect restarts the brain
    /// with the chosen model and its keys (BrainProcess.ensure restarts on a
    /// new model spec or new keys).
    func endFirstLook() {
        firstLook = false
        forcedMode = nil
        pendingText.removeAll()
        session?.close()
        session = nil
        status = .off
        // No Demo brain stays behind before the consent; after it, the next
        // connect restarts the brain with the chosen model anyway.
        if !disclosureAccepted && brainIsRunning() { stopOwnBrain() }
    }

    /// Called from task updates; finishes the demo and returns to the chosen mode.
    func demoProgress(_ t: TaskUpdated) {
        if firstLook {
            if firstLookTaskID == nil { firstLookTaskID = t.task_id }
            guard t.task_id == firstLookTaskID, t.isTerminal else { return }
            firstLookMS = firstLookStarted.map { Int(((audioClock() - $0) * 1000).rounded()) }
            firstLookState = t.state == "done" ? .done(planned: 0, said: "")
                : .failed(t.notes?.last ?? ECUL10n.text("首次观察未完成即已停止。"))
            endFirstLook()
            return
        }
        guard demo == .running else { return }
        if demoTaskID == nil { demoTaskID = t.task_id }
        guard t.task_id == demoTaskID, t.isTerminal else { return }
        let key = TaskBook.run(session: brainSession, task: t.task_id)
        let planned = tasks.first { $0.run == key }?.steps.count ?? 0
        demo = t.state == "done" ? .done(planned: planned, said: demoSaid)
            : .failed(t.notes?.last ?? ECUL10n.text("演练未完成即已停止。"))
        forcedMode = nil
        connect()
    }

    /// User action only. A stopped queue is never replayed.
    var inputPaused: Bool { status == .connected && session?.stopped == true }
    func allowNewControl() {
        guard inputPaused, let session, !session.busy else { return }
        session.resumeInput()
        label = .idle
        session.overlay?.model.set(state:.idle)
    }

    func stop() { stopActivity(paused: false) }
    func pauseControl() { stopActivity(paused: true) }

    private func stopActivity(paused: Bool) {
        sharedFramePreview.clear()
        let hadRealtime = realtimeVisual || realtimeVisualTaskID != nil || pendingRealtimeTask != nil || realtimeBridgeBox != nil
        stopRealtimeVisual(reason: hadRealtime ? ECUL10n.text("已停止") : nil)
        pendingText.removeAll()  // a request still waiting for the brain is dropped too
        setLive(false)
        if paused { session?.userPause() } else { session?.userStop() }
        cancelFirstLook("Stopped before it finished.")
        if TaskBook.stopActive(in: &tasks) {
            saveHistory()
        }
        if session == nil { label = .idle }
    }

    /// Ends a first look that did not finish (Stop, a mode change).
    func cancelFirstLook(_ why: String) {
        guard firstLook else { return }
        firstLookState = .failed(why)
        endFirstLook()
    }

    // MARK: - Microphone audio arrival

    /// Starts the watchdog for one capture run and wires the mic callbacks to
    /// that run's generation, so a late callback from an earlier run is ignored.
    private func beginAudioCapture(requiresLive: Bool) {
        audioWarningShowing = false
        audioWatchLock.lock()
        audioGeneration &+= 1
        let gen = audioGeneration
        audioWatch.start(now: audioClock())
        audioWatchLock.unlock()
        mic.onLevel = { [weak self] lv in
            DispatchQueue.main.async {
                guard let self, self.audioGeneration == gen else { return }
                self.overlay.model.setMicLevel(lv)
            }
        }
        mic.onChunk = { [weak self] c in
            guard let self else { return }
            self.audioWatchLock.lock()
            let current = self.audioGeneration
            self.audioWatchLock.unlock()
            guard current == gen else { return }
            let captured = self.audioClock()
            self.noteAudio(gen, at: captured)
            if requiresLive {
                // Order Live packets with start/stop and share changes on the
                // main queue. A microphone callback never enters push-to-talk.
                DispatchQueue.main.async { [weak self] in
                    guard let self, self.audioGeneration == gen, self.live, let session = self.session,
                          session.live != nil, self.audioClock() - captured <= 0.5 else { return }
                    self.audioSeq &+= 1
                    session.sendLiveAudio(c, seq: self.audioSeq)
                }
            } else {
                self.audioSeq &+= 1
                self.session?.sendAudio(c, seq: self.audioSeq)
            }
        }
        stopAudioWatch?()
        stopAudioWatch = startAudioWatch { [weak self] in self?.checkMicrophoneAudio() }
    }

    private func endAudioCapture() {
        stopAudioWatch?()
        stopAudioWatch = nil
        audioWarningShowing = false
        audioWatchLock.lock()
        audioGeneration &+= 1
        audioWatch.stop()
        audioWatchLock.unlock()
    }

    private func noteAudio(_ gen: Int, at t: TimeInterval) {
        audioWatchLock.lock()
        let recovered = gen == audioGeneration ? audioWatch.pcm(now: t) : false
        audioWatchLock.unlock()
        guard recovered else { return }
        if Thread.isMainThread {
            clearAudioWarning()
        } else {
            DispatchQueue.main.async { [weak self] in self?.clearAudioWarning() }
        }
    }

    /// The pill may show the warning, or Idle once the overlay's 4 s error
    /// reset ran, or Listening: in any of these the mic is the news.
    /// Never over a pending confirmation (leaving Waiting answers it no) or
    /// the agent's own Thinking or Working.
    private var pillShowsMicState: Bool {
        let m = overlay.model
        return m.state == .idle || m.state == .listening || (m.state == .error && m.labelText == Self.noAudioWarning)
    }

    private func clearAudioWarning() {
        guard audioWarningShowing else { return }
        audioWarningShowing = false
        if listening || live, pillShowsMicState {
            overlay.model.set(state: .listening)
        }
    }

    /// No PCM for this long (the warning came at `MicrophoneAudioWatch`'s
    /// 2 s, then 10 s more): the capture is stopped, with a clear message.
    static let micStopAfter: TimeInterval = MicrophoneAudioWatch.defaultTimeout + 10
    static let liveMicStopped = "Microphone stopped: Live is off"
    static let talkMicStopped = "Microphone stopped: no sound"

    /// Called while capture is active: warns once no PCM arrived for the
    /// watchdog's timeout, keeps the warning on the pill while the stall goes
    /// on (the overlay clears errors after 4 s), and after `micStopAfter`
    /// without PCM stops: Live ends, push to talk stops listening. Quiet
    /// audio still delivers PCM, so it stays healthy.
    func checkMicrophoneAudio() {
        guard listening || live else { return }
        let now = audioClock()
        audioWatchLock.lock()
        let stalled = audioWatch.check(now: now)
        let stalledFor = audioWatch.stalledFor(now: now)
        audioWatchLock.unlock()
        if let stalledFor, stalledFor >= Self.micStopAfter {
            if live {
                endLive(notify: true)
                overlay.model.showError(Self.liveMicStopped)
            } else {
                stopListening()
                overlay.model.showError(Self.talkMicStopped)
            }
            return
        }
        // The first warning too waits for a free pill: over Waiting it would
        // answer the pending confirmation no. Once the pill is free, the next
        // check shows it (audioWarningShowing is set either way).
        if stalled { audioWarningShowing = true }
        if audioWarningShowing, stalledFor != nil, pillShowsMicState, overlay.model.labelText != Self.noAudioWarning {
            overlay.model.showError(Self.noAudioWarning)
        }
    }

    // MARK: - Live

    func setLiveProvider(_ value: String) {
        let next = LiveProviders.forApp(value)
        guard !live, next != liveProvider else { return }
        wantsLive = false
        liveProvider = next
        liveDetail = nil
        brainSettingsChanged()
    }

    func liveKeySaved() {
        Self.keyPresence.clear()
        liveDetail = nil
        brainSettingsChanged()
    }

    /// Opt-in microphone and screen collaboration. Dictation alone never
    /// grants permission to stream, even for an already connected session.
    func setLive(_ on: Bool) {
        if !on { wantsLive = false; endLive(notify: true); return }
        guard !live else { return }
        if inputPaused {
            wantsLive = false
            notify(CompanionNotice(short: ECUL10n.text("已停止"),
                                   full: ECUL10n.choose("请先点“允许新操作”，再开启实时协作。",
                                                        "Choose Allow new actions before starting Live.")), state: .error)
            return
        }
        if liveBlocked {
            wantsLive = false
            notify(.liveRefused(model: LocalSpeechModel.named(speechModel), whisperServer: voiceLocal), state: .error)
            return
        }
        // The Live model's company must be in what the user accepted; if it
        // is new, ask first (accepting turns Live on). No audio or frame before.
        guard consent.covers(recipients(includeLive: true)) else {
            wantsLive = true
            needsDisclosure = true
            showDisclosure()
            return
        }
        wantsLive = false
        if let problem = checkReadiness(for: .spoken) {
            notify(CompanionNotice(short: problem.short, full: problem.full), state: .error)
            return
        }
        if listening { stopListening() }
        mic.deviceID = chosenMicrophone
        beginAudioCapture(requiresLive: true)
        do { try mic.start() } catch {
            endAudioCapture()
            overlay.model.showError(ECUL10n.text("麦克风不可用"))
            return
        }
        live = true
        liveDetail = ECUL10n.text("正在连接实时模型…")
        if let session, status == .connected { session.startLive(provider: LiveProviders.forApp(liveProvider)) } else if status != .connecting { connect() }
        overlay.model.set(state: .listening)
    }

    func endLive(notify: Bool) {
        guard live else { return }
        live = false
        liveDetail = nil
        mic.stop()
        endAudioCapture()
        if notify { session?.stopLive() }
        overlay.model.setMicLevel(0)
        overlay.model.set(state: .idle)
    }

    /// Push to talk: hold ⌃Space. In Live mode the mic is already open.
    func startListening() {
        session?.stopSpeaking()  // the talk shortcut silences Wingpin at once
        guard !listening, !live else { return }
        guard disclosureAccepted else { needsDisclosure = true; showDisclosure(); return }
        // A denied microphone records silence: say so instead of showing Listening.
        if let problem = checkReadiness(for: .spoken) {
            notify(CompanionNotice(short: problem.short, full: problem.full), state: .error)
            return
        }
        if session == nil || status != .connected { connect() }
        session?.resumeInput()
        mic.deviceID = chosenMicrophone
        session?.beginTalk()
        beginAudioCapture(requiresLive: false)
        do {
            try mic.start()
            listening = true
            overlay.model.set(state: .listening)
        } catch {
            endAudioCapture()
            overlay.model.showError(ECUL10n.text("麦克风不可用"))
        }
    }

    func stopListening() {
        guard listening, !live else { return }
        mic.stop()
        endAudioCapture()
        listening = false
        session?.endAudio()
        overlay.model.set(state: .thinking)
    }

    // MARK: - Companion: microphone, answer, memory

    /// The saved microphone when it is connected; nil = system default.
    var chosenMicrophone: UInt32? {
        guard companion.microphoneUID != nil else { return nil }
        return MicrophoneChoice.resolve(uid: companion.microphoneUID, in: microphones.inputDevices())?.id
    }

    func showAnswer(_ text: String) {
        let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !t.isEmpty, forcedMode == nil else { return }  // the first-run dry run shows its own result
        answer = t
        answerNote = nil
        answerIsProblem = false
    }

    /// What went wrong, in full, in the answer card ("What happened").
    func showProblem(_ text: String) {
        let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !t.isEmpty else { return }
        answer = t
        answerNote = nil
        answerIsProblem = true
    }

    /// The companion says it in a few words (40 characters at most), the
    /// bubble next to it and the card say it in full.
    func notify(_ n: CompanionNotice, state: BuddyState) {
        overlay.model.set(state: state, text: n.short)
        overlay.model.say(n.full)
        showProblem(n.full)
    }

    /// The connection dropped: say so, and try again by itself on the
    /// policy's schedule. After the last try it says it gave up, and the
    /// next request (or Settings) tries again.
    func recover(after why: String) {
        guard disclosureAccepted else {
            reconnectAttempt = 0
            return
        }
        reconnectAttempt += 1
        guard let delay = reconnectPolicy.delay(before: reconnectAttempt) else {
            reconnectAttempt = 0
            notify(.gaveUp(reason: why, tries: reconnectPolicy.tries), state: .error)
            return
        }
        notify(.reconnecting(reason: why, attempt: reconnectAttempt, of: reconnectPolicy.tries), state: .error)
        let work = DispatchWorkItem { [weak self] in
            guard let self, self.reconnectAttempt > 0 else { return }
            self.connect()
        }
        reconnectWork = work
        scheduleReconnect(delay, work)
    }

    /// Runs a retry after its delay; replaced in tests so it runs at once.
    lazy var scheduleReconnect: (Double, DispatchWorkItem) -> Void = { delay, work in
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: work)
    }

    func copyAnswer() {
        guard let answer = displayedAnswer else { return }
        answerNote = AnswerActions.copy(answer, to: pasteboard) ? "Copied" : "Could not copy"
    }

    /// Type the answer into the focused field of the app the user was in.
    /// The brain runs it as a `type` command through the safety gate, in the
    /// current mode (Dry run only shows it). The popover closes first so
    /// focus goes back to that app.
    func insertAnswer(after delay: TimeInterval = 0.35) {
        guard let answer = displayedAnswer else { return }
        guard let session, status == .connected else {
            answerNote = "Not connected to the brain."
            return
        }
        NSApp.deactivate()
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
            guard let self, self.session === session else { return }
            self.insertPending = session.insertAnswer(answer)
            self.answerNote = self.insertPending ? "Inserting" : "Nothing to insert"
        }
    }

    /// An Insert waits for its `type` command or for the brain's error.
    var insertPending = false

    func insertFinished(ok: Bool, dryRun: Bool) {
        guard insertPending else { return }
        insertPending = false
        answerNote = !ok ? "Insert did not run" : dryRun ? "Dry run: planned, nothing typed" : "Inserted"
    }

    /// Task ids of this session already in memory (ids restart per brain session).
    var rememberedTaskIDs = Set<String>()

    func remember(task: String) {
        memory.record(task: task)
        sendMemory()
    }

    /// The planner context for the brain: the memory when on, else "".
    var memoryContext: String { companion.memoryEnabled ? memory.context() : "" }

    func sendMemory() {
        guard status == .connected else { return }
        session?.setMemory(memoryContext)
    }

    func clearMemory() {
        try? memory.clear()
        sendMemory()
        objectWillChange.send()
    }

    // MARK: - Task bookkeeping

    func saveHistory() {
        _ = historyStore.replace(with: TaskBook.retainingHistory(tasks, session: brainSession))
    }

    @MainActor
    func removeHistory(_ request: HistoryRemoval) -> HistoryRemoval.Outcome {
        guard let change = request.applying(to: tasks) else { return .changed }
        // Publish only after a successful atomic write. If the disk is full
        // or unavailable the cards stay exactly where the user left them.
        guard historyStore.replace(with: change.remaining) else { return .writeFailed }
        let prefix = TaskBook.run(session: brainSession, task: "")
        for record in change.removed {
            if let run = record.run, run.hasPrefix(prefix) { removedHistoryRuns.insert(run) }
        }
        tasks = change.remaining
        return .removed
    }

    func taskUpdated(_ t: TaskUpdated) {
        guard !removedHistoryRuns.contains(TaskBook.run(session: brainSession, task: t.task_id)) else { return }
        TaskBook.update(t, session: brainSession, mode: automaticInput ? "auto" : effectiveMode.rawValue, in: &tasks)
        // Task ids restart with each brain session; this set is cleared on connect.
        if MemoryPolicy.remembers(t, memoryOn: companion.memoryEnabled, firstRun: forcedMode != nil),
           rememberedTaskIDs.insert(t.task_id).inserted {
            remember(task: t.title)
        }
        saveHistory()
        demoProgress(t)
    }

    func commandDone(_ c: WireCommand, _ out: ExecOutcome) {
        var s = Step(id: c.cmd_id, line: c.line, text: "", status: out.ok ? .done : .failed, ok: out.ok, via: out.via)
        s.describe(command: c.line, automatic: automaticInput, route: c.mode.flatMap(InputMode.init(rawValue:)))
        if let w = confirmStarted.removeValue(forKey: c.cmd_id) { s.waitedMs = Date().timeIntervalSince(w) * 1000 }
        TaskBook.record(s, session: brainSession, in: &tasks)
    }

    func clock(_ c: ClockReport) {
        guard let (i, j) = TaskBook.stepIndex(cmd: c.cmd_id, session: brainSession, in: tasks) else { return }
        guard tasks[i].state != "stopped" else { return }
        var step = tasks[i].steps[j]
        step.see = step.see ?? c.obs
        step.send = step.send ?? c.net
        step.think = step.think ?? c.inf
        step.act = step.act ?? c.disp
        step.batchReceiptMs = step.batchReceiptMs ?? c.batch_ms
        step.app = step.app ?? c.app
        step.check = step.check ?? c.fb
        guard step != tasks[i].steps[j] else { return }
        tasks[i].steps[j] = step
        saveHistory()
    }
}

extension Step {
    /// Translate only app-owned labels. Keep model answers and task titles
    /// verbatim. Neither automatic routing nor typed payloads need raw history.
    mutating func describe(command line: String, automatic: Bool, route: InputMode?) {
        let parsed = CommandParser.parse(line)?.command
        func label() -> String {
            let action = parsed?.activityLabel ?? ECUL10n.text("桌面操作")
            if automatic, let route { return "\(route.title) · \(action)" }
            return action
        }
        let labels = Activity(zh: ECUL10n.withLanguage(.zhHans, perform: label),
                              en: ECUL10n.withLanguage(.english, perform: label))
        activity = labels
        text = labels.display
        switch parsed {
        case .type, .typeElement, .none:
            self.line = ""
        default:
            if automatic { self.line = "" }
        }
    }
}

struct HistoryStore {
    /// Never open the user's file in a rehearsal or an isolated --self-test.
    static var enabled = true
    static let transient = HistoryStore(file: nil)
    let file: URL?

    static var device: HistoryStore {
        guard enabled else { return .transient }
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Ex C-use", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true,
                                                 attributes: [.posixPermissions: 0o700])
        return HistoryStore(file: dir.appendingPathComponent("history.json"))
    }

    func load() -> [TaskRecord] {
        guard let file, let data = try? Data(contentsOf: file),
              var loaded = try? JSONDecoder().decode([TaskRecord].self, from: data) else { return [] }
        // Older releases used IDs local to the brain. Make duplicate IDs
        // unambiguous for SwiftUI navigation and single-record deletion.
        var seen = Set<String>()
        for i in loaded.indices {
            loaded[i].state = TaskRecord.historyState(loaded[i].state)
            if !seen.insert(loaded[i].id).inserted {
                loaded[i].id = UUID().uuidString
                seen.insert(loaded[i].id)
            }
        }
        TaskBook.stopActive(in: &loaded)
        return loaded
    }

    func replace(with records: [TaskRecord]) -> Bool {
        guard let file else { return true }
        do {
            let data = try JSONEncoder().encode(records)
            try data.write(to: file, options: .atomic)
            return true
        } catch {
            return false
        }
    }
}

/// Permission checks; none of these prompt.
final class PermissionsModel: ObservableObject {
    @Published var screen = CGPreflightScreenCaptureAccess()
    @Published var accessibility = AXIsProcessTrusted()
    // Microphone state lives in MicrophonePermission (ArchiveClient/Audio.swift).
    private var timer: Timer?

    func poll() {
        stopPolling()
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in self?.refresh() }
    }
    func stopPolling() {
        timer?.invalidate()
        timer = nil
    }
    func refresh() {
        screen = CGPreflightScreenCaptureAccess()
        accessibility = AXIsProcessTrusted()
    }
    /// This app's grants as `InputReadiness` reads them (no prompt).
    static var current: InputReadiness.Permissions {
        let mic: InputReadiness.Microphone = switch AVCaptureDevice.authorizationStatus(for: .audio) {
        case .authorized: .allowed
        case .denied: .denied
        case .restricted: .restricted
        default: .notAsked
        }
        return InputReadiness.Permissions(screenRecording: CGPreflightScreenCaptureAccess(),
                                          accessibility: AXIsProcessTrusted(), microphone: mic)
    }
    /// Accessibility, Screen Recording and Microphone are all allowed (no prompt).
    static var allGranted: Bool {
        AXIsProcessTrusted() && CGPreflightScreenCaptureAccess()
            && AVCaptureDevice.authorizationStatus(for: .audio) == .authorized
    }
    static func open(_ pane: String) {
        // macOS lists an app under a privacy setting only after the app has asked for it.
        switch pane {
        case "Privacy_Microphone":
            if AVCaptureDevice.authorizationStatus(for: .audio) == .notDetermined {
                AVCaptureDevice.requestAccess(for: .audio) { _ in }
                return
            }
        case "Privacy_ScreenCapture":
            if !CGPreflightScreenCaptureAccess() { _ = CGRequestScreenCaptureAccess() }
        case "Privacy_Accessibility":
            if !AXIsProcessTrusted() {
                _ = AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
            }
        default: break
        }
        if let u = URL(string: "x-apple.systempreferences:com.apple.preference.security?\(pane)") { NSWorkspace.shared.open(u) }
    }
}
