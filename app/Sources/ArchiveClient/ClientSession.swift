import AppKit
import Foundation
import ArchiveCore

public struct SessionConfig {
    public var brainURL = URL(string: ExCUse.defaultBrainURL)!
    /// Background (acting, pointer untouched) by default; Dry-run on request.
    public var mode: InputMode = .background
    public var driveConsent = false
    /// Opt-in policy, not an input backend. Legacy peers see background.
    public var automaticInput = false
    var canOfferAutomaticInput: Bool { automaticInput && driveConsent && mode == .background }
    /// The owner token of the brain the app started (BrainProcess), proved
    /// (never sent) in session.create so that brain honors the user's Drive
    /// consent, confirmations and Live provider, and required back from it
    /// before anything else leaves the app. nil for any other brain: there
    /// the brain's own settings decide and this client can only be stricter.
    public var ownerToken: String?
    public var targetApp: String?
    /// `screen` (default): stream the whole display. `app`: Private mode.
    public var captureMode: CaptureMode = .defaultMode
    /// Ask before sending, deleting, paying or entering credentials. Off: ask
    /// only before quitting an app or closing a window or tab.
    public var confirmations = true
    /// How long the confirmation pill waits before answering no. The brain's
    /// countdown is a backstop (it keeps the request open longer); Settings
    /// picks this shorter one. 10 matches the old hard cap.
    public var confirmCountdown: Double = 10
    /// Consecutive safe pre-delivery refusals allowed before pausing (1...30).
    public var maxConsecutiveRefusals: Int = SessionCreate.defaultMaxConsecutiveRefusals
    public var capture = CaptureOptions()
    /// Private mode with a target app: frames, element tables, AX answers and
    /// the reported frontmost app stay limited to that app.
    public var isPrivate: Bool { captureMode.guardsFrames(targetApp: targetApp) }
    public var captureEnabled = true
    /// Without an overlay (ecu-client), confirmations are answered by this policy.
    public var autoConfirm: Bool? = nil
    public var staleMs: Double = 4000
    /// The companion flies to each pointer or element action. It flies
    /// alongside the action: the action never waits for it to land.
    public var flyToTargets = true
    /// Stop a running command when the user touches the mouse or keyboard.
    /// nil = by mode: on for drive and dry-run, off for background (the user
    /// keeps working while Wingpin acts inside another app; Esc twice still
    /// stops everything).
    public var interruptOnUserInput: Bool? = nil
    /// Guide never acts, so the user's own clicks (following the pointer)
    /// never stop it.
    public var interruptsOnInput: Bool { interruptOnUserInput ?? (mode != .background && mode != .guide) }
    /// How much pointer motion counts as a takeover (Settings > Safety).
    /// Applies in Drive and Dry-run; Background keeps Standard.
    public var pointerTolerance: PointerTolerance = .standard
    public var takeoverTolerance: PointerTolerance { pointerTolerance.effective(for: mode) }
    /// Live mode: play the agent's voice (brain -> client PCM). Off for ecu-client.
    public var speakLive = false
    /// This client streams the microphone (the app). The command-line client
    /// streams none, so its overlay never shows Listening: Live sees the
    /// screen there but hears nothing (public #1182).
    public var sendsMicrophone = true
    /// Spoken `say` lines (Settings > Voice). nil = silent (ecu-client default).
    public var speech: SpeechSettings?
    /// The OpenAI key for the optional cloud voice, read only when it is picked.
    public var speechKey: () -> String? = { nil }
    /// Push to talk's last speech path (OnDeviceSpeech.swift): nil = none
    /// (ecu-client). The app passes Apple's on-device recognizer.
    public var onDeviceSpeech: OnDeviceRecognizer?
    /// The language Apple's on-device speech listens for.
    public var speechLocale: Locale = .current
    /// Install the listen-only takeover tap. Drive always installs it; only
    /// the app's `--self-test` (a dry run) turns it off, so the test never
    /// asks for Input Monitoring.
    public var inputTap = true
    /// With capture off: send a plain gray frame twice a second instead of
    /// the screen. Only the app's `--self-test` uses it, with the scripted
    /// Demo model (which never looks at the frame), so the test proves the
    /// brain and the session without recording anything.
    public var blankFrames = false
    /// The model sees its own drawings in the frames (Settings > Drawings,
    /// on by default). Full-screen capture only: Private mode frames never
    /// hold the drawing layer.
    public var drawingsVisible = true
    public init() {}
}

/// Where Guide showed something, in global points (for logs and tests).
public struct GuideMark: Equatable, Sendable {
    public var kind: String  // point | clear | a draw shape (box, circle, arrow, step, answer...)
    public var point: CGPoint?
    public var rect: CGRect?
    public var label: String?
    public init(kind: String, point: CGPoint? = nil, rect: CGRect? = nil, label: String? = nil) {
        self.kind = kind
        self.point = point
        self.rect = rect
        self.label = label
    }
}

/// What the UI (or ecu-client) hears about. All callbacks run on the main queue.
public struct SessionEvents {
    public var log: (String) -> Void = { _ in }
    public var connected: (SessionCreated) -> Void = { _ in }
    public var disconnected: (String) -> Void = { _ in }
    public var label: (LabelUpdated) -> Void = { _ in }
    public var executionStarted: () -> Void = {}
    public var inputMode: (InputMode) -> Void = { _ in }
    public var task: (TaskUpdated) -> Void = { _ in }
    public var clock: (ClockReport) -> Void = { _ in }
    public var say: (String) -> Void = { _ in }
    public var error: (ErrorEvent) -> Void = { _ in }
    public var commandDone: (WireCommand, ExecOutcome) -> Void = { _, _ in }
    public var safety: (SafetyEvent, Bool) -> Void = { _, _ in }  // (event, finished)
    public var frame: (CapturedFrame) -> Void = { _ in }
    public var previewInvalidated: () -> Void = {}
    public var liveState: (LiveState) -> Void = { _ in }
    public var liveTranscript: (LiveTranscript) -> Void = { _ in }
    public var liveActivity: (LiveActivity) -> Void = { _ in }
    public var axQuery: (AXQuery, Int, Double) -> Void = { _, _, _ in }  // (query, elements, ms)
    /// A point or ink line was shown on the overlay.
    public var guide: (GuideMark) -> Void = { _ in }
    public init() {}
}

/// The session owns writes on the main queue. A running WebRTC worker can read
/// the latest value at a refusal boundary without capturing AppState or blocking the UI.
public final class SessionRefusalLimit: @unchecked Sendable {
    private let lock = NSLock()
    private var count: Int

    init(_ count: Int) {
        self.count = SessionCreate.clampMaxConsecutiveRefusals(count)
    }

    public var value: Int { lock.withLock { count } }

    fileprivate func update(_ count: Int) {
        lock.withLock { self.count = SessionCreate.clampMaxConsecutiveRefusals(count) }
    }
}

/// The client half of PROTOCOL.md: streams frames up, runs commands down,
/// acknowledges every line, NACKs on user input, releases held input on stop.
public final class ClientSession {
    public let config: SessionConfig
    public private(set) var gameMode: Bool
    public let refusalLimit: SessionRefusalLimit
    public var maxConsecutiveRefusals: Int { refusalLimit.value }
    private var advertisedRefusalLimit: Int?
    private lazy var noticeTarget = config.targetApp.flatMap { Apps.find($0)?.localizedName ?? $0 } ?? "共享画面"
    /// Pill timeout, copied from `config` so Settings can change it on the
    /// session that is already open.
    public var confirmCountdown: Double
    /// Live voice playback, copied from `config` so turning spoken replies off
    /// in Settings silences the session that is already open.
    public var speakLive: Bool { didSet { if oldValue, !speakLive { voice.flush() } } }
    public var events = SessionEvents()
    public let clock = SessionClock()
    public let executor: Executor
    public let connection: BrainConnection
    public let overlay: OverlayController?
    public private(set) var sessionID: String?
    public private(set) var busy = false
    public private(set) var stopped = false {
        didSet { if stopped && !oldValue { events.previewInvalidated() } }
    }
    // A closed session may still have a callback already queued on main.
    // It must not stop a replacement session sharing this overlay.
    private var closed = false
    public private(set) var automaticInputEnabled = false
    lazy var takeoverAvailable: () -> Bool = { [weak self] in self?.tap?.isEnabled == true }
    public var automaticInputLimitation: String? {
        guard config.canOfferAutomaticInput else { return nil }
        if !takeoverAvailable() { return "无法检测手动接管，仅使用后台。请检查辅助功能和输入监控权限。" }
        if !automaticInputEnabled { return "当前服务未启用自动切换，仅使用后台" }
        return nil
    }
    private var offeredAutomaticInput = false
    private var addressOffer: ProcessIdentity?
    private var pendingAddress: BrowserAddressGuard.Pending?
    private var guardedAddressTask: Execution?
    private var addressRevision: UInt64 = 0

    private func revokeAddress() {
        pendingAddress = nil
        generationLock.withLock { addressRevision &+= 1 }
    }
    private var automaticForeground: Bool { automaticInputEnabled && executor.mode == .drive }
    private var interruptsOnInput: Bool { automaticForeground || config.interruptsOnInput || realtimeControlEnabled }
    private var interruptiblePlan: Bool { planning || (automaticForeground && isExecuting) }
    func activeTarget(for proposed: String? = nil) -> String {
        let target = config.targetApp == nil ? ECUL10n.text("共享画面") : noticeTarget
        guard automaticInputEnabled else { return target }
        let mode = proposed.flatMap(InputMode.init(rawValue:)) ?? executor.mode
        switch mode {
        case .drive: return ECUL10n.choose("前台 · ", "Foreground · ") + target
        case .background: return ECUL10n.choose("后台 · ", "Background · ") + target
        case .dryRun: return ECUL10n.choose("模拟 · ", "Simulation · ") + target
        case .guide: return ECUL10n.choose("引导 · ", "Guide · ") + target
        }
    }
    func visiblePlan(_ plan: ControlPlan?) -> ControlPlan? {
        guard automaticInputEnabled, let plan else { return plan }
        return visiblePlan(plan, command: CommandParser.parse(plan.action)?.command)
    }

    private func visiblePlan(_ plan: ControlPlan, command: Command?) -> ControlPlan {
        ControlPlan(action: command?.activityLabel ?? ECUL10n.text("桌面操作"),
                    intent: plan.intent == plan.action ? nil : plan.intent,
                    client: plan.client, index: plan.index, total: plan.total)
    }

    /// Materialize only public captions. Switching languages never needs to
    /// replay the command, retain its arguments or look up the target again.
    func beginControlNotice(on id: CGDirectDisplayID, activity: ControlPlan?,
                            mode: String? = nil, preparing: Bool = false) {
        guard let notice = overlay?.controlNotice else { return }
        if !automaticInputEnabled {
            notice.begin(on: id, activity: activity, target: config.targetApp == nil ? "" : noticeTarget,
                         preparing: preparing)
            return
        }
        let command = activity.flatMap { CommandParser.parse($0.action)?.command }
        func caption(_ language: ECUInterfaceLanguage) -> ControlNotice.Caption {
            ECUL10n.withLanguage(language) {
                let plan = activity.map { visiblePlan($0, command: command) } ?? ControlPlan(action: ECUL10n.text("桌面操作"))
                return ControlNotice.Caption(plan: plan, target: activeTarget(for: mode))
            }
        }
        notice.begin(on: id, preparing: preparing, chinese: caption(.zhHans), english: caption(.english))
    }
    public var onLocalPause: (() -> Void)?
    private enum Execution: Hashable {
        case task(String)
        case control
        case video(String)
    }
    // A built-in task and an external MCP client can coexist. Their lifetime
    // must not be inferred from temporary gaps on the shared serial queue.
    private var executions = Set<Execution>()
    // The frozen pause overlay has no input rights. Retain only a task ID
    // so a racing terminal update for this task can dismiss it early.
    private var pausedTask: Execution?
    private var seenTasks = SeenCommands()
    private var commandOwners: [String: Execution] = [:]
    private var inputOwner: Execution?

    // Keep confirmed positions per independent executor. A command batch can
    // also contain multiple click locations or multiple AXPress targets.
    // Ownership is local to this session; no wire or input-routing changes.
    private var pointerGroups: [(owner: Execution, targets: [CGPoint])] = []

    private func forgetTargets() {
        pointerGroups.removeAll()
        overlay?.model.setAdditionalTips([])
    }

    private func refreshPeerTips(restore: Bool) {
        guard let model = overlay?.model else { return }
        var tips = pointerGroups.flatMap(\.targets)
        let primary = tips.popLast()
        if restore, let primary { model.postedMotion(primary, at: BuddyModel.now, began: true) }
        model.setAdditionalTips(tips.filter { $0 != primary })
    }

    private func presentReceipts(_ results: [(Command, ExecOutcome)], batch: Bool = false) {
        guard config.flyToTargets, let model = overlay?.model, model.visible,
              !stopped, !takeoverPending, framesHeld == nil else { return }
        var points: [CGPoint] = []
        for (command, out) in results {
            guard out.ok, let point = out.cursor, point.x.isFinite, point.y.isFinite else { continue }
            switch command {
            case .move, .click, .double, .scroll, .pressElement, .focusElement, .typeElement: break
            case .drag:
                // Recorded drag samples, not the initial down-point, own the tip.
                points = [model.pose.tip]
                continue
            default: continue
            }
            // Multiple taps at the same point share one pointer and retain
            // their own action feedback. The final target stays primary.
            points.removeAll { $0 == point }
            points.append(point)
            model.didExecute(command, result: out, batchSize: results.count)
        }
        guard let primary = points.last else { return }
        if let owner = inputOwner, executions.contains(owner) {
            pointerGroups.removeAll { $0.owner == owner }
            pointerGroups.append((owner, points))
            refreshPeerTips(restore: batch)
        } else {
            if batch { model.postedMotion(primary, at: BuddyModel.now, began: true) }
            model.setAdditionalTips(Array(points.dropLast()))
        }
    }
    public var isExecuting: Bool { !executions.isEmpty }
    private var currentTask: Execution? {
        executions.first { if case .task = $0 { return true }; return false }
    }

    /// Task updates repeat for every planning round. A user who reopened the
    /// console to inspect a running task must be able to keep it open.
    private func beginExecution(_ next: Execution) {
        guard !stopped, !takeoverPending, !executions.contains(next) else { return }
        pausedTask = nil
        if case .task = next, let previous = currentTask { finishExecution(previous) }
        revokeAddress()
        executions.insert(next)
        if config.flyToTargets { overlay?.model.beginExecution() }
        events.executionStarted()
    }

    /// A terminal task update is itself a revocation. The following label can
    /// arrive later or be omitted entirely while another client owns control.
    private func finishExecution(_ owner: Execution) {
        guard executions.remove(owner) != nil else { return }
        if owner == guardedAddressTask { guardedAddressTask = nil }
        revokeAddress()
        let ownedPointer = pointerGroups.last?.owner == owner
        pointerGroups.removeAll { $0.owner == owner }
        let ownedInput = revokeInput(for: owner)
        if !isExecuting { overlay?.model.answerConfirm(false) }
        if !isExecuting || ownedInput {
            overlay?.model.endExecution()
            overlay?.controlNotice.stop()
            capturer?.finishFeedback()
            if isExecuting && config.flyToTargets { overlay?.model.beginExecution() }
        }
        if isExecuting { refreshPeerTips(restore: ownedInput || ownedPointer) }
        else { forgetTargets() }
        if !isExecuting && !busy { restoreBackground() }
        if ownedInput && !queue.isEmpty { pump() }
    }

    /// Revoke only one owner. Untagged commands are local queue entries
    /// which belong to the current input, never a separate MCP channel.
    @discardableResult
    private func revokeInput(for owner: Execution) -> Bool {
        let ownsInput = inputOwner == owner || (!isExecuting && inputOwner == nil)
        queue.removeAll {
            guard let source = commandOwners[$0.cmd_id] else { return ownsInput }
            return source == owner
        }
        commandOwners = commandOwners.filter { $0.value != owner }
        if ownsInput { _ = cancelCurrentInput() }
        return ownsInput
    }

    private func endExecution(paused: Bool) {
        let freeze = paused && config.flyToTargets && framesHeld == nil
        pausedTask = freeze ? (currentTask ?? pausedTask) : nil
        guardedAddressTask = nil
        executions.removeAll()
        // Keep a frozen visual snapshot only. No command ownership or
        // permission to post input survives a pause.
        pointerGroups.removeAll()
        overlay?.model.answerConfirm(false)
        overlay?.model.endExecution(paused: freeze)
        overlay?.controlNotice.stop()
    }
    private var planning = false
    private var takeoverPending = false {
        didSet { if takeoverPending && !oldValue { events.previewInvalidated() } }
    }
    var acceptsTakeover: Bool {
        interruptsOnInput && !takeoverPending && !stopped &&
            (interruptiblePlan || busy || !executor.held.isEmpty)
    }
    #if canImport(ECUWebRTC)
    private var realtimeVideo: RealtimeVideoSession?
    private var realtimeStarting = false
    private var realtimeNetworkReady = false
    private var realtimeAttached = false
    private var realtimeControlReady = false
    #endif
    private var realtimeControlEnabled: Bool {
        #if canImport(ECUWebRTC)
        return realtimeVideo?.allowControl == true
        #else
        return false
        #endif
    }
    var capturer: ScreenCapturer?
    var tap: UserInputTap?
    var history: FrameHistory
    var frames: [UInt32: Mapping] = [:]
    var latest: Mapping?
    private let mappingLock = NSLock()
    private var mappingSince: UInt32 = 0

    func recordMapping(_ mapping: Mapping, seq: UInt32) {
        if latest != mapping {
            forgetTargets()
            revokeAddress()
            mappingLock.withLock { mappingSince = seq }
        }
        frames[seq] = mapping
        if frames.count > 96, let oldest = frames.keys.min() { frames[oldest] = nil }
        latest = mapping
    }
    /// Runs dry-run commands. Internal so tests can read what it recorded.
    let simulation = Executor(mode: .dryRun)
    /// Changes on every stop. A command checks it on the executor queue right
    /// before it runs, and `halt` changes it before it waits on that queue,
    /// so a command still queued when the user stops never posts input.
    private var generation: UUID {
        get { generationLock.withLock { _generation } }
        set { generationLock.withLock { _generation = newValue } }
    }
    private var _generation = UUID()
    private var terminating = false
    private func acceptsInput(_ ticket: UUID) -> Bool {
        generationLock.withLock { !terminating && _generation == ticket }
    }
    // AX queries are read-only. An unrelated task ending must not invalidate
    // an external client's pending table. Global stop and privacy still do.
    private var nativeQueryGeneration = UUID()
    private let generationLock = NSLock()

    private func canRoute(_ command: WireCommand) -> Bool {
        guard !stopped, !takeoverPending else { return false }
        if command.mode == InputMode.dryRun.rawValue { return true }
        if automaticInputEnabled {
            guard config.canOfferAutomaticInput, framesHeld == nil,
                  let raw = command.mode, let route = InputMode(rawValue: raw),
                  route == .background || (route == .drive && takeoverAvailable()) else { return false }
            if executor.mode != route && !executor.held.isEmpty { return false }
            return true
        }
        guard command.mode == config.mode.rawValue,
              config.mode != .drive || config.driveConsent else { return false }
        return true
    }

    func backend(for command: WireCommand) -> Executor? {
        guard !stopped, !takeoverPending else { return nil }
        if command.mode == InputMode.dryRun.rawValue { return simulation }
        if automaticInputEnabled {
            guard config.canOfferAutomaticInput, framesHeld == nil,
                  let raw = command.mode, let route = InputMode(rawValue: raw),
                  route == .background || (route == .drive && takeoverAvailable()) else { return nil }
            if executor.mode != route {
                guard work.sync(execute: { executor.switchRoute(to: route) }) else { return nil }
                routeChanged(route)
            }
            return executor
        }
        guard command.mode == config.mode.rawValue,
              config.mode != .drive || config.driveConsent else { return nil }
        return executor
    }

    private func routeChanged(_ route: InputMode) {
        tap?.tolerance = config.pointerTolerance.effective(for: route)
        capturer?.setSystemPointer(route == .drive)
        focusRevision &+= 1
        lastFocus = nil
        lastFocusAfter = nil
        lastState = nil
        events.inputMode(route)
    }

    private func restoreBackground() {
        guard automaticForeground, work.sync(execute: { executor.switchRoute(to: .background) }) else { return }
        routeChanged(.background)
    }

    private var controlTiming = ControlTiming()
    var queue: [WireCommand] = []
    var inFlight: WireCommand?
    var inFlightBatch: [WireCommand] = []
    /// Input this session started and has not finished: a command queued or
    /// running, or a key or mouse button still held. Stop clears all of it.
    public var inputUnfinished: Bool { inFlight != nil || !inFlightBatch.isEmpty || !queue.isEmpty || !executor.held.isEmpty }
    let work = DispatchQueue(label: "ex_c_use.exec",qos:.userInteractive)
    let axWork = DispatchQueue(label: "ex_c_use.ax")
    public private(set) var live: LiveState?
    private var supportsLiveID = false
    private var permitsLive = true
    private var liveReply = ""
    private(set) var liveRequestID: String?
    /// Whether the app's microphone is capturing right now (push to talk
    /// held, or Live on). The app owns the microphone, so it answers; nil
    /// counts Live alone. Read on the main thread, where brain events land.
    public var microphoneOpen: (() -> Bool)?
    lazy var voice = VoicePlayer()
    var lastState: ClientState?
    var lastFocus: (role: String, title: String, context: String)?
    var lastFocusAfter: String?  // the last command run when `lastFocus` was read
    var lastRanCmd: String?  // cmd_id of the last command this client finished
    var seenCmds = SeenCommands()  // each cmd_id runs once per session
    var readingFocus = false
    private var focusRevision: UInt64 = 0
    var stateTimer: Timer?
    /// The brain answered session.created and, for the brain the app
    /// started, proved it holds the owner token. Until then nothing leaves
    /// this client but session.create, and nothing the brain sends runs.
    var brainVerified = false
    /// The owner proof the brain must send back (nil: no owner token, any brain).
    var expectedBrainProof: String?
    /// Events, frames, audio and state may go to the brain, and its events
    /// run. With an owner token only once the brain proved it; a brain the
    /// user chose (no token) as before, though capture still waits for
    /// session.created.
    var mayTalk: Bool { brainVerified || config.ownerToken == nil }

    /// Speaks `say` lines; nil = silent. Replaceable (tests use a fake).
    public var speaker: SpeechEngine?

    /// For a drawing at a point: the window under it (the drawing follows it)
    /// and the password fields of the app to check (frames only). Tests
    /// replace it so they never read the real screen.
    public var drawLookup: (_ at: CGPoint, _ pid: pid_t?, _ window: Bool) -> (window: (id: UInt32, origin: CGPoint, pid: pid_t)?, fields: [CGRect]) = { p, pid, window in
        let win = window ? DrawOverlayController.window(at: p) : nil
        let owner = pid ?? win?.pid
        return (win, owner.map { SecureFields.rects(pid: $0) } ?? [])
    }

    public convenience init(config: SessionConfig, overlay: OverlayController? = nil) {
        self.init(config: config, overlay: overlay, recording: nil)
    }

    // Exercise the complete native session with recorded events in offline tests.
    init(config: SessionConfig, overlay: OverlayController? = nil, recording: RecordingPoster?) {
        self.config = config
        confirmCountdown = config.confirmCountdown
        refusalLimit = SessionRefusalLimit(config.maxConsecutiveRefusals)
        speakLive = config.speakLive
        self.overlay = overlay
        executor = Executor(mode: config.mode, targetApp: config.targetApp, poster: recording, clock: clock)
        executor.restrictClicksToTarget = config.captureMode.restrictsClicks(targetApp: config.targetApp)
        gameMode = config.capture.gameMode
        executor.responsive = config.capture.gameMode
        executor.requireCaptureBinding=config.isPrivate && config.captureEnabled
        (executor.poster as? CGEventPoster)?.gameMode = config.capture.gameMode
        simulation.targetApp = config.targetApp  // element commands check the target even in dry-run
        connection = BrainConnection(url: config.brainURL)
        history = FrameHistory(staleMs: config.staleMs)
        let browser: () -> URL? = { [weak self] in
            guard let self, let target = self.config.targetApp else { return nil }
            let bound = self.capturer?.bound
            guard !self.config.isPrivate || bound != nil,
                  let bundle = AXSearch.app(target: target, bound: bound)?.bundleURL?.standardizedFileURL else { return nil }
            // Only an app registered for both web schemes, never an arbitrary URL handler.
            for scheme in ["https", "http"] {
                guard let sample = URL(string: "\(scheme)://example.com"),
                      NSWorkspace.shared.urlsForApplications(toOpen: sample).contains(where: { $0.standardizedFileURL == bundle })
                else { return nil }
            }
            return bundle
        }
        executor.targetBrowser = browser
        // Private Drive types only while the app capture is bound to is in front.
        executor.boundTarget = { [weak self] in
            guard let self, self.config.isPrivate else { return nil }
            return self.capturer?.bound
        }
        simulation.boundTarget = { [weak self] in
            guard let self, self.config.isPrivate else { return nil }
            return self.capturer?.bound
        }
        simulation.requireCaptureBinding = config.isPrivate && config.captureEnabled
        simulation.targetBrowser = browser
        if let s = config.speech { setSpeech(s, key: config.speechKey) }
    }

    /// Apply between gestures on the input queue. Never restart the shared
    /// session, interrupt a drag or re-enable a paused controller.
    public func setGameMode(_ enabled: Bool) {
        guard gameMode != enabled else { return }
        gameMode = enabled
        work.async { [executor] in
            executor.responsive = enabled
            (executor.poster as? CGEventPoster)?.gameMode = enabled
        }
        capturer?.setGameMode(enabled)
    }

    /// Update the consecutive safe-refusal pause limit live without reconnecting.
    public func setMaxConsecutiveRefusals(_ count: Int) {
        refusalLimit.update(count)
        syncRefusalLimit()
    }

    /// Coalesce changes made during the handshake or a user pause. An external
    /// brain without a verified owner proof must never receive session.settings.
    private func syncRefusalLimit() {
        guard brainVerified, expectedBrainProof != nil, !stopped, let sessionID else { return }
        let count = refusalLimit.value
        guard advertisedRefusalLimit != count else { return }
        advertisedRefusalLimit = count
        connection.send(Envelope(type: EventType.sessionSettings, session: sessionID, ts: clock.now(),
                                 data: ["max_consecutive_refusals": .number(Double(count))]))
    }

    /// Swap the voice (Settings > Voice changed): stops the old one first.
    public func setSpeech(_ settings: SpeechSettings?, key: () -> String?) {
        speaker?.stop()
        speaker = settings.flatMap { Speech.make($0, openAIKey: key) }
        if let cloud = speaker as? OpenAISpeech {
            cloud.onError = { [weak self] m in DispatchQueue.main.async { self?.events.log(m) } }
        }
    }

    /// Silence now (talk shortcut, Esc). Queued lines are dropped too.
    public func stopSpeaking() { speaker?.stop() }

    /// One Esc: stop talking and wipe the drawings (the brain hears it).
    /// Esc twice still stops everything.
    func escapePressed() {
        guard !closed else { return }
        stopSpeaking()
        overlay?.model.clearInk()
        overlay?.drawing.store.clear(byUser: true)
    }

    /// What this client tells the brain it can do.
    var capabilities: [String] {
        var c = ExCUse.capabilities
        if addressOffer != nil { c.append(BrowserAddressGuard.capability) }
        if config.canOfferAutomaticInput && takeoverAvailable() { c.append(SessionCreate.automaticCapability) }
        if overlay != nil {
            c.append("draw")
            if config.drawingsVisible && config.captureMode == .screen && !config.isPrivate { c.append("draw.visible") }
        }
        return c
    }

    // MARK: - Lifecycle

    public func start() {
        guard !closed else { return }
        KeyboardLayout.shared.warmUp()
        if gameMode && config.mode == .background { ProcessMouse.warmUp() }
        if overlay != nil { _ = noticeTarget }
        connection.onOpen = { [weak self] in self?.opened() }
        connection.onEvent = { [weak self] in self?.handle($0) }
        connection.onMedia = { [weak self] m in
            guard let self, self.mayTalk, m.kind == .voice, self.speakLive, self.live != nil, !self.stopped else { return }
            self.voice.play(m.payload)
        }
        connection.onClose = { [weak self] why in
            guard let self, !self.closed else { return }
            self.events.disconnected(why)
            self.close()
        }
        // Connect only after the takeover tap is installed in drive mode.
        if config.inputTap || config.mode == .drive || config.canOfferAutomaticInput {
            let t = UserInputTap(clock: clock)
            t.tolerance = config.takeoverTolerance
            t.agentBusy = { [weak self] in self?.acceptsTakeover ?? false }
            t.onDecision = { [weak self] decision, input in
                DispatchQueue.main.async {
                    guard let self else { return }
                    if self.realtimeControlEnabled { self.events.log("realtime manual takeover: \(input.kind.rawValue)") }
                    self.userInput(decision)
                }
            }
            t.onPointerDown = { [weak self] p in
                DispatchQueue.main.async {
                    guard let self, !self.closed else { return }
                    self.overlay?.model.manualClick(at: p)
                }
            }
            t.onEscape = { [weak self] in
                DispatchQueue.main.async { self?.escapePressed() }
            }
            if !t.start() {
                if config.mode == .drive {
                    events.disconnected("Drive requires Input Monitoring")
                    return
                }
                events.log("input tap unavailable; user takeover detection is off")
            }
            tap = t
        } else {
            events.log("input tap off for this session")
        }
        connection.connect()
        overlay?.controlNotice.onStop = { [weak self] in self?.userStop() }
        overlay?.model.onStop = { [weak self] in self?.userStop() }
        overlay?.model.onLog = { [weak self] line in self?.events.log(line) }
        overlay?.model.onConfirm = { [weak self] id, ok in
            self?.send(EventType.confirmReply, ConfirmReply(confirmID: id, approved: ok))
        }
        overlay?.drawing.store.onEvent = { [weak self] e in
            guard let self, !self.stopped else { return }
            self.send(EventType.drawEvent, e)
        }
        installCrashRelease()
    }

    public func close() {
        guard !closed else { return }
        closed = true
        stopped = true
        if live != nil { voice.stop() }
        live = nil
        liveRequestID = nil
        liveReply = ""
        halt(nack: nil, endAll: true)
        connection.onEvent = nil
        connection.onOpen = nil
        connection.onClose = nil
        appObservers.forEach { NSWorkspace.shared.notificationCenter.removeObserver($0) }
        appObservers.removeAll()
        capturing = true  // no more retries
        capturer?.stop()
        // Electron apps and browsers asked for their accessibility tree go
        // back as they were: here, not on a capture restart inside the session.
        if capturer != nil { SecureFieldMask.restoreManualAccessibility() }
        tap?.stop()
        stateTimer?.invalidate()
        blankTimer?.invalidate()
        captureRetryTimer?.invalidate()
        captureRetryTimer = nil
        connection.close()
    }

    func opened() {
        guard !closed else { return }
        let displays = Displays.all().map(Displays.info)
        addressOffer = takeoverAvailable() ? BrowserAddressGuard.candidate(config) : nil
        let offered = capabilities
        offeredAutomaticInput = offered.contains(SessionCreate.automaticCapability)
        let create = SessionCreate(displays: displays, mode: config.mode, inputBackend: executor.inputBackend, targetApp: config.targetApp,
                                   capture: config.captureMode, confirmations: config.confirmations, capabilities: offered,
                                   maxConsecutiveRefusals: maxConsecutiveRefusals)
        var data = (try? JSONValue.from(create)) ?? [:]
        if case .object(var o) = data {
            o["drive_consent"] = .bool(config.driveConsent)
            if let token = config.ownerToken {
                // Prove the token without sending it, and ask the brain to prove it too.
                let nonce = BrainLaunch.newOwnerToken()
                o["owner_nonce"] = .string(nonce)
                o["owner_proof"] = .string(BrainLaunch.ownerProof(token: token, role: .app, nonce: nonce))
                expectedBrainProof = BrainLaunch.ownerProof(token: token, role: .brain, nonce: nonce)
            }
            data = .object(o)
        }
        advertisedRefusalLimit = create.max_consecutive_refusals
        connection.send(Envelope(type: EventType.sessionCreate, ts: clock.now(), data: data))
        events.log("connected to brain, mode \(config.mode.rawValue)")
        // A listener that never answers session.created gets nothing either;
        // the session ends instead of waiting forever.
        DispatchQueue.main.asyncAfter(deadline: .now() + createdTimeout) { [weak self] in
            guard let self, !self.brainVerified, !self.stopped else { return }
            self.events.log("no session.created in time; closing")
            self.events.disconnected(Self.noAnswer)
            self.close()
        }
    }

    /// How long the brain has to answer session.create.
    var createdTimeout: Double = 10
    public static let noAnswer = "The brain did not answer in time, so nothing was sent to it."

    /// session.created arrived. The brain the app started must prove it holds
    /// the owner token first; anything else listening on its port gets no
    /// frame, no state and no input.
    func created(_ c: SessionCreated) -> Bool {
        if let token = config.ownerToken {
            guard !token.isEmpty, let expected = expectedBrainProof,
                  let proof = c.owner_proof, BrainLaunch.proofsMatch(proof, expected) else {
                events.log("brain did not prove it is the one this app started; closing")
                overlay?.model.showError("检测到其他程序冒充本地服务")
                events.disconnected(Self.unverifiedBrain)
                close()
                return false
            }
        }
        brainVerified = true
        supportsLiveID = c.live_allowed != nil
        permitsLive = c.permitsLive
        automaticInputEnabled = offeredAutomaticInput && c.automatic_input == true &&
            config.canOfferAutomaticInput && takeoverAvailable()
        if config.captureEnabled {
            startCapture()
        } else if config.blankFrames {
            startBlankFrames()
        }
        stateTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.publishState() }
        return true
    }

    public static let unverifiedBrain = "Another program is answering on the brain's port and could not prove it is the brain Wingpin started. Nothing was sent to it."

    /// A capturer for this session. A restart (Private mode retry) continues
    /// the numbering: the brain refuses a frame whose seq is not above the
    /// last one it has.
    private var captureGeneration: UInt64 = 0
    func newCapturer() -> ScreenCapturer {
        captureGeneration &+= 1
        let epoch = captureGeneration
        let c = ScreenCapturer(options: configCapture(), clock: clock) { [weak self] f in
            DispatchQueue.main.async {
                guard let self, self.captureGeneration == epoch, !self.closed,
                      self.capturer?.stopped != true else { return }
                self.noteScreenFrame()
                self.sendFrame(f)
            }
        }
        c.seq = max(c.seq, lastFrameSeq)
        return c
    }

    func startCapture() {
        let c = newCapturer()
        c.onLog = { [weak self] m in DispatchQueue.main.async { self?.events.log(m) } }
        c.onPreviewInvalidated = { [weak self, weak c] in
            DispatchQueue.main.async {
                guard let self, let c, self.capturer === c else { return }
                self.events.previewInvalidated()
            }
        }
        c.onHold = { [weak self, weak c] why, since in
            DispatchQueue.main.async {
                guard let self, let c, self.capturer === c else { return }
                self.heldFrames(why, since: since)
            }
        }
        c.onError = { [weak self, weak c] e in
            DispatchQueue.main.async {
                guard let c, self?.capturer === c else { return }
                self?.events.previewInvalidated()
                self?.events.log(e)
                if e.contains("target app exited") {
                    self?.capturing = false
                    self?.overlay?.controlNotice.stop()
                }
                if e == ScreenCapturer.needsAccessibility {
                    self?.overlay?.model.showError("请先开启辅助功能权限以共享屏幕")
                    self?.events.error(ErrorEvent(code: "accessibility", message: e))
                }
            }
        }
        events.previewInvalidated()
        capturer = c
        capturing = true
        Task {
            do { try await c.start() } catch {
                await MainActor.run {
                    self.captureStartFailed(c, error: error, permitted: ScreenCapturer.hasPermission)
                }
            }
        }
        watchTargetApp()
    }

    private var lastCaptureFailure: String?

    /// The socket can be healthy even when capture never produced a frame.
    /// Keep system error text and private app names out of the overlay.
    func captureStartFailed(_ source: ScreenCapturer, error: Error, permitted: Bool) {
        guard capturer === source, !source.stopped else { return }
        events.previewInvalidated()
        stopRealtimeVideo()
        capturing = false
        let cause = error as NSError
        let message: String
        if !permitted {
            message = "Check Screen Recording permission"
        } else if cause.domain == "Wingpin", cause.code == 2 {
            message = source.options.targetApp == nil ? "Choose an app to share" : "Show the shared app's window"
        } else {
            message = "Screen capture failed. Try reconnecting."
        }
        events.log("capture failed: \(cause.domain) (\(cause.code))")
        // Launching any app can trigger a retry in Private mode.
        guard lastCaptureFailure != message else { return }
        lastCaptureFailure = message
        overlay?.model.showError(message)
        events.error(ErrorEvent(code: "capture_start", message: message))
    }

    /// False when target-app capture refused (app not on screen yet) or the
    /// bound process exited.
    var capturing = false
    var appObservers: [NSObjectProtocol] = []
    private var captureRetryTimer: Timer?

    /// Private mode: when the target app launches, activates, or opens a window
    /// after the session started, try capture again. Each start() binds to the
    /// exact process instance (pid + start time) from scratch.
    func watchTargetApp() {
        guard config.isPrivate else { return }
        let attemptRetry: () -> Void = { [weak self] in
            guard let self, self.connection.isOpen, !self.capturing, !self.stopped else { return }
            self.capturer?.stop()
            self.events.log("capture: retrying target app")
            self.startCapture()
        }
        if appObservers.isEmpty {
            let ws = NSWorkspace.shared.notificationCenter
            let retry: (Notification) -> Void = { _ in
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { attemptRetry() }
            }
            appObservers = [
                ws.addObserver(forName: NSWorkspace.didLaunchApplicationNotification, object: nil, queue: .main, using: retry),
                ws.addObserver(forName: NSWorkspace.didActivateApplicationNotification, object: nil, queue: .main, using: retry),
                ws.addObserver(forName: NSWorkspace.activeSpaceDidChangeNotification, object: nil, queue: .main, using: retry),
            ]
        }
        if captureRetryTimer == nil {
            captureRetryTimer = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: true) { _ in
                attemptRetry()
            }
        }
    }

    func configCapture() -> CaptureOptions {
        var o = config.capture
        o.gameMode = gameMode
        if o.targetApp == nil { o.targetApp = config.targetApp }
        o.mode = config.captureMode
        o.showSystemPointer = executor.mode == .drive
        // Screen mode: the display the user is working on (the pointer's).
        if o.mode == .screen, let d = Displays.containing(Displays.pointer) { o.displayID = d.id }
        return o
    }

    // MARK: - Outgoing

    func send<T: Encodable>(_ type: String, _ payload: T) {
        guard mayTalk, let data = try? JSONValue.from(payload) else { return }
        connection.send(Envelope(type: type, session: sessionID, ts: clock.now(), data: data))
    }

    public func resumeInput() {
        pausedTask = nil
        overlay?.model.dismissPause()
        stopped = false
        syncRefusalLimit()
        tap?.resetKillSwitch()
    }

    /// `replay: true` (History's replay) asks the brain to start it as a
    /// model task: the title may be model text, so it is never remembered.
    public func sendText(_ text: String, replay: Bool = false, provider: String? = nil) {
        cancelSpeech()
        resumeInput()
        send(EventType.inputTextAppend, InputTextAppend(text: text, replay: replay ? true : nil, provider: provider))
    }

    public func sendAudio(_ chunk: Data, seq: UInt32) {
        guard mayTalk else { return }
        talk.keep(chunk)
        connection.send(media: MediaFrame(kind: .pcm16, ts: clock.now(), seq: seq, payload: chunk))
    }

    public func sendLiveAudio(_ chunk: Data, seq: UInt32) {
        guard mayTalk, let live, !stopped else { return }
        let kind: MediaFrame.Kind = live.audio_kind == MediaFrame.Kind.livePCM16.rawValue ? .livePCM16 : .pcm16
        connection.send(media: MediaFrame(kind: kind, ts: clock.now(), seq: seq, payload: chunk))
    }

    /// This push to talk's audio, kept on this Mac only for the on-device
    /// fallback; replaced by the next push to talk. The microphone's thread
    /// appends while the main thread starts, ends and takes it: one lock.
    final class TalkAudio: @unchecked Sendable {
        private let lock = NSLock()
        private var pcm = Data()
        private var keeping = false

        func begin(keeping on: Bool) { lock.withLock { pcm = Data(); keeping = on } }
        func end() { lock.withLock { keeping = false } }
        func keep(_ chunk: Data) {
            lock.withLock {
                if keeping, pcm.count + chunk.count <= SpeechFallback.maxBytes { pcm.append(chunk) }
            }
        }
        /// The recording, emptied: used once.
        func take() -> Data { lock.withLock { defer { pcm = Data() }; return pcm } }
        var copy: Data { lock.withLock { pcm } }
    }

    let talk = TalkAudio()
    private var fallbackSpeech: Task<Void, Never>?

    private func cancelSpeech() {
        fallbackSpeech?.cancel()
        fallbackSpeech = nil
        talk.begin(keeping: false)
    }
    /// The kept recording (tests).
    var talkPCM: Data { talk.copy }
    var saidOnDeviceNotice = false

    /// The brain could not transcribe this recording (`speech_fallback`):
    /// Apple's on-device speech tries the copy kept on this Mac. The text goes
    /// to the brain like a typed request; when nothing on this Mac can
    /// transcribe it, the brain's message (which says what to set up) shows.
    func transcribeOnDevice(_ pcm: Data, after e: ErrorEvent) async {
        guard !Task.isCancelled else { return }
        let recognizer = config.onDeviceSpeech
        let locale = config.speechLocale
        let choice = await SpeechFallback.choose(brainAsked: e.speech_fallback == true, recognizer: recognizer,
                                                 locale: locale, hasAudio: !pcm.isEmpty)
        var text: String?
        if !Task.isCancelled, choice == .appleOnDevice, let recognizer {
            text = try? await recognizer.transcribe(pcm, locale: locale)
        }
        let heard = text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        await MainActor.run {
            guard !Task.isCancelled, !self.stopped else { return }
            self.finishOnDevice(heard, after: e)
        }
    }

    func finishOnDevice(_ text: String, after e: ErrorEvent) {
        guard !text.isEmpty else {
            overlay?.model.showError(CompanionNotice.error(code: e.code, message: e.message).short)
            events.error(e)
            return
        }
        events.log("push to talk: transcribed with Apple's on-device speech (\(e.message))")
        if saidOnDeviceNotice {
            overlay?.model.transcript(text)
        } else {
            saidOnDeviceNotice = true
            overlay?.model.say(SpeechFallback.notice)
        }
        resumeInput()
        send(EventType.inputTextAppend, InputTextAppend(text: text, spoken: true))
    }

    /// Push to talk pressed (not Live, which streams continuously).
    public func beginTalk() {
        cancelSpeech()
        talk.begin(keeping: config.onDeviceSpeech != nil)
    }

    /// Push to talk released. Carries the pointer at that moment, so a spoken
    /// "click" (an instant command) lands where the user points. Typed text
    /// carries none: the pointer is then on the popover, not on the app.
    public func endAudio() {
        talk.end()
        let p = Displays.pointer
        send(EventType.inputAudioEnd, ["pointer": ClientState.Point(x: Double(p.x).rounded(), y: Double(p.y).rounded())])
    }

    public func taskAction(_ type: String, id: String) { send(type, ["task_id": id]) }

    /// Planner context from the local memory ("" clears it on the brain).
    public func setMemory(_ text: String) {
        send(EventType.memorySet, ["text": text.prefixScalars(WireLimits.memoryChars)])  // the brain refuses longer
    }

    /// Ask the brain to type `text` into the focused field. It runs as a
    /// `type` command through the safety gate in the session's mode, and
    /// comes back down as a normal command. False when there is nothing to type.
    @discardableResult
    public func insertAnswer(_ text: String) -> Bool {
        guard let t = AnswerText.forInsert(text) else { return false }
        resumeInput()
        insertPending = true
        send(EventType.answerInsert, ["text": t])
        return true
    }

    /// Set while an Insert waits for its `type` line (the brain refuses an
    /// Insert while anything else runs, so the next `type` is the Insert's).
    var insertPending = false

    /// Tests replace this; the app asks macOS which app is frontmost.
    var targetFrontmostCheck: (() -> Bool)?

    func targetFrontmost() -> Bool {
        if let check = targetFrontmostCheck { return check() }
        guard let t = config.targetApp, let pid = Apps.find(t)?.processIdentifier else { return false }
        return Apps.frontmost?.processIdentifier == pid
    }

    /// Private mode: Insert types only into the shared app. Background mode
    /// already types into that app's process alone; Drive types into the
    /// frontmost app, so there the shared app must be frontmost. Nil = allowed.
    static func insertRefusal(mode: InputMode, targetApp: String?, targetFrontmost: Bool) -> String? {
        guard let app = targetApp, !app.isEmpty, mode == .drive, !targetFrontmost else { return nil }
        return "off_target_app: Private mode inserts only into \(app); switch to it and try again"
    }

    /// Start the always-on live session (voice + screen). Audio then goes to
    /// the live model continuously via `sendLiveAudio`; no `endAudio` needed.
    public func startLive(provider: String? = nil) {
        // A voice connection is not permission to reset the input kill switch.
        guard !closed, !stopped, permitsLive else { return }
        live = nil
        liveReply = ""
        liveRequestID = supportsLiveID ? UUID().uuidString : nil
        send(EventType.liveStart, LiveStart(provider: provider, speak: speakLive, liveID: liveRequestID))
    }

    public func stopLive() {
        liveRequestID = nil
        liveReply = ""
        live = nil  // Reject delayed microphone and playback packets before the reply.
        send(EventType.liveStop, [String: String]())
        voice.flush()
    }

    func answerAX(_ q: AXQuery) {
        if q.kind == "native_windows" || q.kind == "native_controls" {
            answerNativeAX(q)
            return
        }
        // A session with a target app answers about that target only (in
        // Private mode, the process the capture is bound to); the query's own
        // `app` is ignored.
        let target = config.targetApp ?? q.app
        let bound = config.isPrivate ? capturer?.bound : nil
        let mapping = latest
        let t0 = Date()
        axWork.async { [weak self] in
            let app = AXSearch.app(target: target, bound: bound)
            let (name, els) = AXSearch.elements(of: app, mapping: mapping)
            let wins = AXSearch.windowRects(of: app, mapping: mapping)
            DispatchQueue.main.async {
                guard let self else { return }
                self.send(EventType.axResult, AXResult(queryID: q.query_id, app: name, elements: els, windows: wins,
                                                          frame: mapping.map { [$0.shotW, $0.shotH] }))
                self.events.axQuery(q, els.count, Date().timeIntervalSince(t0) * 1000)
            }
        }
    }

    /// Native queries are snapshots of one already-shared frame. They do not
    /// expand a Private session to another app. The AX read runs off the main
    /// thread and is discarded if the capture, window or privacy state changes.
    func answerNativeAX(_ q: AXQuery) {
        func error(_ message: String) {
            send(EventType.axResult, AXResult(queryID:q.query_id, app:nil, elements:[], nativeError:message))
        }
        guard !stopped else { return error("stopped") }
        guard config.captureEnabled, let mapping = latest, lastFrameSeq > 0 else { return error("capture_unavailable") }
        guard framesHeld == nil else { return error("capture_held") }
        let seq = q.frame_seq ?? lastFrameSeq
        guard frames[seq] == mapping else { return error("stale_frame") }
        let bound = config.isPrivate ? capturer?.bound : nil
        if config.isPrivate && bound == nil { return error("target_app_unavailable") }
        if q.kind == "native_controls" {
            guard q.window_id != nil else { return error("window_id_required") }
            guard AXPermission.trusted else { return error("accessibility_permission_required") }
        }
        let ticket = nativeQueryGeneration
        let privacy = nativePrivacyEpoch
        let privateMode = config.isPrivate
        axWork.async { [weak self] in
            guard let self else { return }
            let visible = NativeWindows.snapshot(mapping:mapping, privateMode:privateMode, bound:bound)
            var chosen: NativeWindowScope?
            var entries: [ElementEntry<AXNode>] = []
            var truncated = false
            var failure: String?
            if q.kind == "native_controls" {
                if let scope = visible.first(where: { $0.info.id == q.window_id }),
                   let app = NSRunningApplication(processIdentifier: scope.identity.pid) {
                    do {
                        (entries, truncated) = try ElementReader.checkedTable(of: app, mapping: mapping,
                            window: scope.frame, visible: scope.visible)
                    } catch let reason as AXSearch.TableFailure {
                        failure = reason.rawValue
                    } catch {
                        failure = AXSearch.TableFailure.incomplete.rawValue
                    }
                    if let current = NativeWindows.revalidate(scope, privateMode:privateMode, bound:bound) {
                        if failure == nil { chosen = current }
                        // A different window may have covered some controls
                        // while AX was answering the request.
                        entries = ElementOrdering.numbered(entries.filter { entry in
                            guard let p = entry.snapshot.center else { return false }
                            return current.visible.contains { $0.contains(CGPoint(x:p.x,y:p.y)) }
                        }).0
                    } else {
                        chosen = nil
                        failure = "window_changed"
                    }
                } else {
                    failure = "window_not_visible"
                }
            }
            DispatchQueue.main.async {
                guard self.connection.isOpen else { return }
                guard !self.stopped else { return error("stopped") }
                guard self.nativeQueryGeneration == ticket else { return error("stale_frame") }
                guard self.nativePrivacyEpoch == privacy, self.framesHeld == nil else { return error("capture_held") }
                guard self.latest == mapping, self.frames[seq] == mapping,
                      self.frames[self.lastFrameSeq] == mapping else { return error("stale_frame") }
                if privateMode && self.capturer?.bound != bound { return error("target_app_changed") }
                if let failure {
                    if failure == AXSearch.TableFailure.protected.rawValue || failure == AXSearch.TableFailure.incomplete.rawValue {
                        // Revoke older native references without altering frame masking,
                        // numbering a partial list, or invalidating ordinary Guide tables.
                        self.nativePrivacyEpoch &+= 1
                    }
                    return error(failure)
                }
                if q.kind == "native_windows" {
                    self.send(EventType.axResult, AXResult(queryID:q.query_id, app:nil, elements:[],
                        frame:[mapping.shotW,mapping.shotH], nativeWindows:visible.map(\.info)))
                    return
                }
                guard let scope = chosen else { return error("window_not_visible") }
                let id = self.tables.add(entries)
                self.nativeScopes[id] = (scope, privacy)
                self.nativeScopes = self.nativeScopes.filter { self.tables.order.contains($0.key) }
                let table = AXElements(table:id, frameSeq:self.lastFrameSeq, frame:[mapping.shotW,mapping.shotH],
                                       elements:entries.map(\.info), truncated:truncated ? true:nil)
                self.send(EventType.axResult, AXResult(queryID:q.query_id, app:scope.info.app, elements:[],
                    frame:[mapping.shotW,mapping.shotH], selectedWindow:scope.info, nativeTable:table))
            }
        }
    }

    var blankTimer: Timer?

    /// Gray frames shaped like the main display (no pixels from the screen).
    /// With no active display (screen locked and asleep, or a headless
    /// machine) they take a fixed 1440 x 900 point shape instead.
    func startBlankFrames() {
        let display = Displays.all().first
            ?? DisplayGeometry(id: CGMainDisplayID(), x: 0, y: 0, widthPt: 1440, heightPt: 900, scale: 2)
        let map = Displays.mapping(for: display)
        guard let jpeg = Self.grayJPEG(width: map.shotW, height: map.shotH) else { return }
        var seq: UInt32 = 0
        let tick = { [weak self] in
            guard let self, !self.stopped else { return }
            seq &+= 1
            self.sendFrame(CapturedFrame(jpeg: jpeg, seq: seq, ts: self.clock.now(), width: map.shotW, height: map.shotH,
                                         display: display))
        }
        tick()
        blankTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { _ in tick() }
    }

    static func grayJPEG(width: Int, height: Int) -> Data? {
        guard width > 0, height > 0,
              let ctx = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
                                  space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return nil }
        ctx.setFillColor(CGColor(gray: 0.85, alpha: 1))
        ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
        guard let img = ctx.makeImage() else { return nil }
        return NSBitmapImageRep(cgImage: img).representation(using: .jpeg, properties: [.compressionFactor: 0.7])
    }

    /// Dashboard display is read-only and never starts a capture or requests
    /// a refresh. Synthetic no-capture sessions are ineligible.
    public var permitsPreview: Bool {
        config.captureEnabled && !config.blankFrames && !closed && !stopped && !takeoverPending &&
            framesHeld == nil && connection.isOpen && mayTalk && capturing &&
            capturer?.stopped == false
    }

    func sendFrame(_ f: CapturedFrame) {
        guard connection.isOpen, mayTalk else { return }
        lastCaptureFailure = nil
        captureRetryTimer?.invalidate()
        captureRetryTimer = nil
        lastFrameSeq = max(lastFrameSeq, f.seq)
        // A frame goes out: whatever held frames before (even a capture that
        // was restarted while holding) is over.
        if framesHeld != nil { heldFrames(nil, since: 0) }
        connection.send(media: MediaFrame(kind: .jpeg, ts: f.ts, seq: f.seq, payload: f.jpeg))
        send(EventType.mediaFrameMeta, f.meta)
        history.record(seq: f.seq, ts: f.ts, changedRect: f.changedRect)
        recordMapping(f.mapping, seq: f.seq)
        if config.isPrivate { overlay?.controlNotice.follow(f.display.id) }
        events.frame(f)
        #if canImport(ECUWebRTC)
        attachRealtimeVideoIfReady()
        #endif
        refreshElements(seq: f.seq, mapping: f.mapping)
    }

    // MARK: element tables (ax.elements)

    var tables = ElementTableStore<AXNode>()
    private var nativeScopes: [String: (window: NativeWindowScope, privacy: UInt64)] = [:]
    var lastTable: (id: String, entries: [ElementEntry<AXNode>], size: [Int])?
    var readingElements = false
    var pendingElements: (seq: UInt32, mapping: Mapping)?
    public private(set) var elementReads: [Double] = []  // ms per table read, for logs and benches

    /// After each frame, read the target app's element table for it and send
    /// it when it changed (else a short `unchanged` note, so the brain knows
    /// the table it has still holds for this frame). Only with a target app:
    /// the table holds that app's elements and nothing else (in Private mode,
    /// of the process instance the capture is bound to). One read at a time;
    /// the newest frame waiting goes next.
    func refreshElements(seq: UInt32, mapping: Mapping) {
        guard config.targetApp != nil, !stopped else { return }
        let bound = capturer?.bound
        if config.isPrivate && bound == nil { return }
        if readingElements {
            pendingElements = (seq, mapping)
            return
        }
        readingElements = true
        let target = config.targetApp
        axWork.async { [weak self] in
            let t0 = Date()
            let app = AXSearch.app(target: target, bound: bound)
            let (entries, truncated) = ElementReader.table(of: app, mapping: mapping)
            let ms = Date().timeIntervalSince(t0) * 1000
            DispatchQueue.main.async {
                guard let self else { return }
                self.readingElements = false
                self.elementReads.append(ms)
                if self.elementReads.count > 200 { self.elementReads.removeFirst(100) }
                self.publishTable(seq: seq, mapping: mapping, entries: entries, truncated: truncated)
                if let next = self.pendingElements {
                    self.pendingElements = nil
                    self.refreshElements(seq: next.seq, mapping: next.mapping)
                }
            }
        }
    }

    func publishTable(seq: UInt32, mapping: Mapping, entries: [ElementEntry<AXNode>], truncated: Bool) {
        guard connection.isOpen else { return }
        let size = [mapping.shotW, mapping.shotH]
        if let last = lastTable, tables.order.contains(last.id), last.size == size, ElementOrdering.sameTable(last.entries, entries) {
            send(EventType.axElements, AXElements(table: last.id, frameSeq: seq, frame: size, elements: nil, unchanged: true))
            return
        }
        let id = tables.add(entries)
        nativeScopes = nativeScopes.filter { tables.order.contains($0.key) }
        lastTable = (id, entries, size)
        send(EventType.axElements, AXElements(table: id, frameSeq: seq, frame: size, elements: entries.map(\.info),
                                              truncated: truncated ? true : nil))
    }

    /// The label the overlay shows for the brain's `label`. "Listening" is
    /// the brain's resting label: it sends it between tasks whether or not
    /// anything is heard. It shows only while this client's microphone is
    /// capturing, and as idle otherwise (public #1242). A client that
    /// streams no microphone never shows it (public #1182).
    static func shownLabel(_ label: String, microphoneOpen: Bool) -> String {
        !microphoneOpen && label == AgentLabel.listening.rawValue ? AgentLabel.idle.rawValue : label
    }

    /// This client's microphone is capturing now: the app's answer
    /// (`microphoneOpen`) when it gives one, else whether Live is on.
    var microphoneCapturing: Bool {
        config.sendsMicrophone && (microphoneOpen?() ?? (live != nil))
    }

    /// The frontmost app name the brain may see (it goes into the planner's
    /// context): in Private mode only the target's own name, never another
    /// app's; on the whole screen, whichever app is in front.
    static func reportedFrontmost(name: String?, pid: pid_t?, hasTarget: Bool, targetPID: pid_t?) -> String? {
        guard hasTarget else { return name }
        guard let pid, let targetPID, pid == targetPID else { return nil }
        return name
    }

    /// The front app's bundle id for client.state, only while a key line
    /// would go to that same app (`keysPID`: `Executor.targetPID(at: nil)`).
    /// In Background mode keys go to the app last acted on, which need not be
    /// in front: a Return for a chat window behind must not borrow the
    /// exemption of the editor in front. Unknown or over 255 characters: nil.
    static func reportedBundle(_ bundle: String?, frontPID: pid_t?, keysPID: pid_t?) -> String? {
        guard let bundle, bundle.count <= 255, let frontPID, let keysPID, frontPID == keysPID else { return nil }
        return bundle
    }

    /// Frames held for a while (SecureFieldMask): the brain pauses until they
    /// flow again, and the user sees why.
    var framesHeld: (why: SecureFieldMask.Hold, since: Double)?
    /// Changes on both entering and leaving a privacy hold, so work queued
    /// before the hold cannot publish or act after it has been lifted.
    private var nativePrivacyEpoch: UInt64 {
        get { nativePrivacyLock.withLock { _nativePrivacyEpoch } }
        set { nativePrivacyLock.withLock { _nativePrivacyEpoch = newValue } }
    }
    private let nativePrivacyLock = NSLock()
    private var _nativePrivacyEpoch: UInt64 = 0
    /// The last frame seq sent this session, across capture restarts.
    var lastFrameSeq: UInt32 = 0

    /// When ScreenCaptureKit last delivered a real frame (never the gray
    /// self-test frames). Proof that Screen Recording works even when
    /// `CGPreflightScreenCaptureAccess()` says it does not.
    public private(set) var lastScreenFrameAt: Date?

    /// Called on the main queue for every captured screen frame.
    public func noteScreenFrame(at date: Date = Date()) {
        lastScreenFrameAt = date
    }

    func heldFrames(_ why: SecureFieldMask.Hold?, since: Double) {
        revokeAddress()
        nativePrivacyEpoch &+= 1
        focusRevision &+= 1
        lastFocus = nil
        lastFocusAfter = nil
        framesHeld = why.map { ($0, since) }
        if let why {
            events.previewInvalidated()
            pausedTask = nil
            forgetTargets()
            stopRealtimeVideo()
            events.log("frames held for \(Int(clock.now() - since)) s: \(why.rawValue)")
            overlay?.model.showError(why.overlayText)
        } else {
            events.log("frames flow again")
        }
        lastState = nil  // report the change now
        publishState(force: true)
    }

    func publishState(force: Bool = false) {
        guard mayTalk else { return }
        let front = Apps.frontmost
        let p = Displays.pointer
        guard !busy || force else { return }
        let targetPID = config.targetApp.flatMap { t in capturer?.bound?.pid ?? ScreenCapturer.targetProcess(t)?.processIdentifier }
        let frontName = Self.reportedFrontmost(name: front?.localizedName, pid: front?.processIdentifier,
                                               hasTarget: config.isPrivate, targetPID: targetPID)
        // What Space or Return would press, for the brain's safety gate: read
        // only from the app AX may read (the target, else the frontmost app),
        // off the main thread so an app that hangs cannot stall the client;
        // the next report carries it.
        // Each read carries the last command that had run when it started
        // (`after_cmd`): the brain discards a read that a later focus-moving
        // command may have made stale, however late the read arrives.
        if AXPermission.trusted, !readingFocus {
            readingFocus = true
            let app = AXSearch.app(target: config.targetApp, bound: capturer?.bound)
            let after = lastRanCmd
            let revision = focusRevision
            DispatchQueue.global(qos: .utility).async { [weak self] in
                let f = AXSearch.focus(of: app)
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.readingFocus = false
                    guard self.focusRevision == revision, self.framesHeld == nil, !self.stopped else { return }
                    self.lastFocus = f
                    self.lastFocusAfter = after
                }
            }
        }
        let focus = lastFocus
        var s = ClientState(held: executor.held.names, frontmostApp: frontName, pointerX: p.x.rounded(), pointerY: p.y.rounded(),
                            axFocus: focus.map { ($0.role, $0.title) }, focusContext: focus?.context,
                            focusAfterCmd: lastFocusAfter)
        // Its bundle id under the same rule, and only while keys go to it:
        // the safety gate lets Return in a text area run only in a short list
        // of editor apps it names.
        s.frontmost_bundle = Self.reportedBundle(
            Self.reportedFrontmost(name: front?.bundleIdentifier, pid: front?.processIdentifier,
                                   hasTarget: config.isPrivate, targetPID: targetPID),
            frontPID: front?.processIdentifier, keysPID: executor.targetPID(at: nil))
        s.frames_held = framesHeld?.why.rawValue
        s.frames_held_since = framesHeld?.since
        // Only on change, and the pointer only coarsely, to keep traffic low.
        var coarse = s
        coarse.pointer = .init(x: (p.x / 50).rounded() * 50, y: (p.y / 50).rounded() * 50)
        guard coarse != lastState else { return }
        lastState = coarse
        var data = (try? JSONValue.from(s)) ?? [:]
        if case .object(var o) = data {
            o["drive_consent"] = .bool(config.driveConsent)
            data = .object(o)
        }
        connection.send(Envelope(type: EventType.clientState, session: sessionID, ts: clock.now(), data: data))
    }

    // MARK: - Incoming

    func handle(_ env: Envelope) {
        // Before the brain is verified only session.created counts: no
        // command, AX query or confirmation from it runs.
        guard !closed, mayTalk || env.type == EventType.sessionCreated else { return }
        switch env.type {
        case EventType.sessionCreated:
            guard !brainVerified else { return }  // one per session
            if let c = try? env.payload(SessionCreated.self), created(c) {
                sessionID = c.session
                syncRefusalLimit()
                seenCmds.reset()  // a new session numbers its commands from 1 again
                seenTasks.reset()
                events.connected(c)
            }
        #if canImport(ECUWebRTC)
        case "video.control.result":
            handleRealtimeResult(env.data)
        #endif
        case EventType.refreshFrame:
            // Resume only on request, with the original capture filter and masks.
            guard !stopped, config.captureEnabled, gameMode else { return }
            capturer?.requestFeedbackFrame(after: clock.now(), fallback: true)
        case EventType.labelUpdated:
            if let l = try? env.payload(LabelUpdated.self) {
                // The first response can take seconds. A confirmation
                // is waiting for the user to click or type.
                let showPause = l.label == "Paused" && !takeoverPending &&
                    (overlay?.model.acceptsPauseLabel == true || planning || isExecuting)
                planning = l.label == "Thinking" || l.label == "Working"
                if l.label == "Paused" || l.label == "Listening" || l.label == "Idle" {
                    takeoverPending = false
                    if l.label == "Paused" {
                        halt(nack: nil, endAll: true, paused: showPause)
                    } else if l.label == "Listening", l.control_active == true, !stopped {
                        beginExecution(.control)
                        overlay?.controlNotice.waiting()
                        if revokeInput(for: .control) { pump() }
                    } else if executions.contains(.control) {
                        finishExecution(.control)
                    } else if !isExecuting {
                        overlay?.controlNotice.stop()
                        capturer?.finishFeedback()
                        halt(nack: nil)
                    }
                } else if l.label == "Thinking", overlay?.controlNotice.display != nil {
                    overlay?.controlNotice.setPhase("规划中")
                }
                // A stop or takeover may also be acknowledged by Paused.
                // Never resurrect the cursor that a terminal event just hid.
                if l.label != "Paused" {
                    overlay?.model.setLabel(Self.shownLabel(l.label, microphoneOpen: microphoneCapturing), detail: l.detail)
                }
                events.label(l)
            }
        case EventType.commands:
            guard !takeoverPending else { return }  // old commands may still be in flight
            if let c = try? env.payload(CommandsEvent.self) {
                // A command delivered again never runs twice; the brain
                // already has (or will get) the first run's result.
                let fresh = c.cmds.filter { cmd in
                    if seenCmds.take(cmd.cmd_id) { return true }
                    events.log("cmd \(cmd.cmd_id): delivered again, not run")
                    return false
                }
                guard !fresh.isEmpty else { return }
                func rejectAddress() {
                    revokeAddress()
                    let rejected = fresh.map { commandResult($0, BrowserAddressGuard.stale) }
                    send(EventType.commandResults, CommandResults(results: rejected))
                }
                if c.cmds.contains(where: \.needsAddressGuard) {
                    if addressOffer != nil, case .task(let id)? = currentTask, c.turn == "task:" + id,
                       c.control_active == false, c.cmds.allSatisfy({ $0.video_epoch == nil }) {
                        guardedAddressTask = currentTask
                    }
                    guard !busy, inFlight == nil, inFlightBatch.isEmpty, queue.isEmpty,
                          addressOffer != nil, !stopped, !insertPending, executions.count == 1,
                          case .task(let id)? = currentTask, BrowserAddressGuard.matches(c, task: id)
                    else { rejectAddress(); return }
                } else if addressOffer != nil {
                    revokeAddress()
                }
                let owner: Execution?
                if let turn = c.turn, turn.hasPrefix("task:") {
                    let id = String(turn.dropFirst(5))
                    guard !id.isEmpty, executions.contains(.task(id)), c.control_active != true,
                          fresh.allSatisfy({ $0.video_epoch == nil }) else {
                        let rejected = fresh.map {
                            CommandResult(cmdID: $0.cmd_id, ok: false, at: clock.now(), error: "stale_task", observed: nil)
                        }
                        send(EventType.commandResults, CommandResults(results: rejected))
                        return
                    }
                    owner = .task(id)
                } else if fresh.contains(where: { $0.video_epoch != nil }) {
                    guard let epoch = fresh.first?.video_epoch, executions.contains(.video(epoch)),
                          fresh.allSatisfy({ $0.video_epoch == epoch }) else {
                        let rejected = fresh.map {
                            CommandResult(cmdID: $0.cmd_id, ok: false, at: clock.now(), error: "video_revoked")
                        }
                        send(EventType.commandResults, CommandResults(results: rejected))
                        return
                    }
                    owner = .video(epoch)
                } else if c.control_active == true || (c.control_active == nil && currentTask == nil) {
                    owner = .control
                    beginExecution(.control)
                } else {
                    owner = currentTask  // older hubs did not tag the task in turn
                }
                if let protected = guardedAddressTask, owner == protected,
                   fresh.contains(where: BrowserAddressGuard.unguardedRetry) {
                    rejectAddress()
                    return
                }
                for var cmd in fresh {
                    if cmd.frame_seq == nil { cmd.frame_seq = c.frame_seq }
                    commandOwners[cmd.cmd_id] = owner
                    queue.append(cmd)
                }
                pump()
            }
        case EventType.safetyStarted, EventType.safetyFinished:
            if let s = try? env.payload(SafetyEvent.self) {
                if env.type == EventType.safetyStarted {
                    if s.activity != nil, s.control_active == true || (s.control_active == nil && !isExecuting) {
                        beginExecution(.control)
                    }
                    if let plan = s.activity, !takeoverPending, !stopped,
                       config.mode == .background || config.mode == .drive {
                        let map = s.frame_seq.flatMap { frames[$0] } ?? latest
                        capturer?.prepareFeedback()
                        beginControlNotice(on: map?.display.id ?? CGMainDisplayID(),
                                           activity: plan, mode: s.mode, preparing: true)
                    }
                    preview(s)
                } else if s.withdrawn == true || s.outcome == "block" {
                    overlay?.controlNotice.blocked()
                }
                events.safety(s, env.type == EventType.safetyFinished)
                // Blocked, or allowed and then not sent after all (stale target,
                // repeat guard): no click comes, so the Drop goes back now.
                if s.outcome == "block" || s.withdrawn == true { overlay?.model.cancelPreview() }
                if s.outcome == "block" { overlay?.model.showError(s.reason ?? "因安全策略已拦截") }  // showError fits it in 40
            }
        case EventType.confirmRequest:
            guard !takeoverPending else { return }
            if let r = try? env.payload(ConfirmRequest.self) { confirm(r) }
        case EventType.inkDraw:
            if let i = try? env.payload(InkDraw.self) { ink(i) }
        case EventType.say:
            if let s = try? env.payload(SayEvent.self) { say(s.text) }
        case EventType.taskUpdated:
            if let t = try? env.payload(TaskUpdated.self) {
                let owner = Execution.task(t.task_id)
                if t.state == "active" {
                    guard executions.contains(owner) || seenTasks.take(t.task_id) else { return }
                    beginExecution(owner)
                } else {
                    _ = seenTasks.take(t.task_id)
                    // A local pause itself produces a stopped acknowledgement.
                    // Only a real completion or failure preempts that pause.
                    if pausedTask == owner, t.state == "done" || t.state == "failed" {
                        pausedTask = nil
                        overlay?.model.dismissPause()
                    }
                    finishExecution(owner)
                }
                events.task(t)
            }
        case EventType.axQuery:
            if let q = try? env.payload(AXQuery.self) { answerAX(q) }
        case EventType.liveState:
            if var l = try? env.payload(LiveState.self) {
                // A cancelled connection can still have a state update in the socket buffer.
                if let id = l.live_id, id != liveRequestID { return }
                if !l.on { liveRequestID = nil }
                liveReply = ""
                if let error = l.error { l.error = LiveState.localizedError(error) }
                live = l.on ? l : nil
                if !l.on { voice.flush() }
                overlay?.model.set(state: l.on && config.sendsMicrophone ? .listening : .idle)
                if let e = l.error { overlay?.model.showError(e) }
                events.liveState(l)
            }
        case EventType.liveTranscript:
            if live != nil, let t = try? env.payload(LiveTranscript.self) {
                if t.role == "user" {
                    overlay?.model.transcript(t.text)
                } else if t.final == true {
                    // The final event carries the entire reply, not another delta.
                    liveReply = ""
                    overlay?.model.say(t.text)
                } else {
                    liveReply += t.text
                    if liveReply.utf8.count > 8192 { liveReply = String(liveReply.suffix(1024)) }
                    overlay?.model.say(liveReply)
                }
                events.liveTranscript(t)
            }
        case EventType.liveActivity:
            if live != nil, let a = try? env.payload(LiveActivity.self) {
                if a.interrupted == true { liveReply = ""; voice.flush() }
                if a.who == "user", a.active, !busy { overlay?.model.set(state: .listening) }
                events.liveActivity(a)
            }
        case EventType.clockReport:
            if let c = try? env.payload(ClockReport.self) { events.clock(c) }
        case EventType.error:
            if let e = try? env.payload(ErrorEvent.self) {
                if e.code == "audio", e.speech_fallback == true, config.onDeviceSpeech != nil {
                    let pcm = talk.take()
                    if !pcm.isEmpty {
                        fallbackSpeech?.cancel()
                        fallbackSpeech = Task { await self.transcribeOnDevice(pcm, after: e) }
                        return
                    }
                }
                if e.code == "insert" || e.code == "bad_event" { insertPending = false }  // that Insert will not come down
                // A plain line that fits; the app puts the whole reason in the answer card.
                overlay?.model.showError(CompanionNotice.error(code: e.code, message: e.message).short)
                events.error(e)
            }
        default:
            events.log("unhandled event \(env.type)")
        }
    }

    /// The gate is deciding a line that acts at a point: fly the Drop there
    /// now, so the user sees where it will act before the decision lands.
    /// Feedback only: nothing is posted until the line itself arrives, and
    /// the preview lands with no click ripple. A block, a declined or timed
    /// out confirmation, a withdrawn line or Stop takes it back
    /// (`BuddyModel.cancelPreview`).
    func preview(_ s: SafetyEvent) {
        guard !takeoverPending, !stopped, config.flyToTargets, let o = overlay else { return }
        let mapping: Mapping?
        if let seq = s.frame_seq {
            guard seq >= mappingLock.withLock({ mappingSince }) else { return }
            mapping = frames[seq]
        } else {
            mapping = latest
        }
        if let p = Self.previewPoint(s, mapping: mapping) { o.model.preview(to: p) }
    }

    /// The global point a `computer.safety.started` target names, or nil.
    static func previewPoint(_ s: SafetyEvent, mapping: Mapping?) -> CGPoint? {
        guard let t = s.target, let m = mapping, t.x.isFinite, t.y.isFinite else { return nil }
        let g = m.toGlobal(t.x, t.y)
        return CGPoint(x: g.x, y: g.y)
    }

    /// The pill waits the shorter of the brain's countdown and Settings.
    /// A missing or nonsense value falls back to the 10 s cap.
    static func confirmWait(requested: Double, limit: Double) -> Double {
        let cap = limit.isFinite && limit > 0 ? limit : 10
        let asked = requested.isFinite && requested > 0 ? requested : cap
        return min(asked, cap)
    }

    func confirm(_ r: ConfirmRequest) {
        if let o = overlay {
            o.controlNotice.setPhase("等待确认")
            o.model.requestConfirm(id: r.confirm_id, summary: r.summary,
                                   countdown: Self.confirmWait(requested: r.countdown_s, limit: confirmCountdown))
        } else {
            let ok = config.autoConfirm ?? false
            events.log("confirmation \(ok ? "approved" : "denied") by --confirm policy")
            send(EventType.confirmReply, ConfirmReply(confirmID: r.confirm_id, approved: ok))
        }
    }

    func ink(_ i: InkDraw) {
        guard let o = overlay, let m = latest else { return }
        let x = i.params["x"]?.double ?? 0, y = i.params["y"]?.double ?? 0
        let w = i.params["w"]?.double ?? i.params["r"].map { ($0.double ?? 10) * 2 } ?? 40
        let h = i.params["h"]?.double ?? w
        let a = m.toGlobal(x, y), b = m.toGlobal(x + w, y + h)
        let color = Theme.Palette.canopy
        o.model.draw(.init(shape: i.shape, rect: CGRect(x: a.x, y: a.y, width: b.x - a.x, height: b.y - a.y), color: color,
                           until: BuddyModel.now + Double(i.ttl_ms ?? 1200) / 1000, text: i.params["text"]?.string,
                           clip: inkClip(m)))
    }

    /// A `say` line: the bubble, and the voice unless Live is talking itself.
    func say(_ text: String) {
        overlay?.model.say(text)
        if live == nil, !stopped { speaker?.speak(text) }
        events.say(text)
    }

    /// Where ink may land: the target app's windows (the process the capture
    /// is bound to), else the frame's area. Global points.
    func inkClip(_ m: Mapping?) -> [CGRect]? {
        if config.targetApp != nil {
            guard let pid = capturer?.bound?.pid else { return m.map { [Self.area($0)] } ?? [] }
            return ScreenCapturer.windowBounds(pid: pid).map { CGRect(x: $0.x, y: $0.y, width: $0.w, height: $0.h) }
        }
        return m.map { [Self.area($0)] }
    }

    static func area(_ m: Mapping) -> CGRect {
        CGRect(x: m.display.x, y: m.display.y, width: m.display.widthPt, height: m.display.heightPt)
    }

    /// Point and draw lines: what they show, in global points (pure, testable).
    /// `area`: the element's frame for `#N` lines; `bounds`: its display.
    static func mark(for c: Command, mapping m: Mapping?, area: CGRect? = nil, at center: CGPoint? = nil,
                     bounds: CGRect? = nil) -> GuideMark? {
        func g(_ x: Int, _ y: Int) -> CGPoint? { m.map { let p = $0.toGlobal(Double(x), Double(y)); return CGPoint(x: p.x, y: p.y) } }
        switch c {
        case .pointAt(let x, let y, let label):
            guard let p = g(x, y) else { return nil }
            return GuideMark(kind: "point", point: p, rect: CGRect(origin: p, size: .zero), label: label)
        case .pointElement(_, let label):
            guard let p = center else { return nil }
            return GuideMark(kind: "point", point: p, rect: area ?? CGRect(origin: p, size: .zero), label: label)
        case .draw(let d):
            guard let place = DrawGeometry.place(d, mapping: m, element: d.element != nil ? area : nil, bounds: bounds) else {
                return d.shape == .answer || d.shape == .erase ? GuideMark(kind: d.shape.rawValue, label: d.text ?? d.id) : nil
            }
            let point = d.shape == .arrow || d.shape == .line ? place.points.last : place.anchor
            return GuideMark(kind: d.shape.rawValue, point: point, rect: place.rect, label: d.text)
        case .clearInk:
            return GuideMark(kind: "clear")
        default:
            return nil
        }
    }

    /// Show a point or `clear`. The overlay flies, the real pointer never moves.
    /// Draw lines go through `runDraw`, which can refuse them.
    func show(_ c: Command, mapping: Mapping?, outcome out: ExecOutcome) {
        guard let mark = Self.mark(for: c, mapping: mapping, area: out.area, at: out.cursor) else { return }
        events.guide(mark)
        guard let o = overlay else { return }
        let store = o.drawing.store
        let now = BuddyModel.now
        switch mark.kind {
        case "clear":
            o.model.clearInk()
            store.clear(byUser: false)
        case "point":
            guard let p = mark.point else { return }
            o.model.point(to: p)
            var below = p.y + 34  // under the companion, which lands on the point
            if let r = mark.rect, r.width > 2, r.height > 2 {  // an element: outline it too
                try? store.add(DrawItem(spec: DrawSpec(shape: .box), place: DrawPlacement(rect: r.insetBy(dx: -4, dy: -4)), start: now))
                below = max(below, r.maxY + 8)
            }
            if let label = mark.label, !label.isEmpty {
                try? store.add(DrawItem(spec: DrawSpec(shape: .label, text: label),
                                        place: DrawPlacement(rect: CGRect(origin: p, size: .zero), anchor: CGPoint(x: p.x, y: below)),
                                        start: now))
            }
        default:
            break
        }
    }

    /// A draw line: place it, check it (drawing paused, password fields,
    /// limits), show it, then acknowledge. A refusal is an ordinary error
    /// (draw_secure_field, draw_limit, draw_paused); the brain only tells the
    /// model, the run goes on.
    func runDraw(_ cmd: WireCommand, _ spec: DrawSpec, mapping: Mapping?, element: (node: AXNode, frame: CGRect)?, ticket: UUID) {
        func done(_ out: ExecOutcome) { if generation == ticket { finish(cmd, out) } }
        guard let o = overlay else {
            done(ExecOutcome(ok: true, via: "overlay", postedAt: clock.now()))
            return
        }
        let store = o.drawing.store
        if spec.shape == .erase {
            if let name = spec.id {
                store.erase(name: name)
            } else if let place = DrawGeometry.place(spec, mapping: mapping) {
                store.erase(touching: place.rect)
            }
            events.guide(GuideMark(kind: "erase", label: spec.id))
            done(ExecOutcome(ok: true, via: "overlay", postedAt: clock.now()))
            return
        }
        let pointer = Displays.pointer
        let displays = Displays.all()
        var guess = pointer
        if let e = element {
            guess = CGPoint(x: e.frame.midX, y: e.frame.midY)
        } else if let m = mapping, spec.nums.count >= 2 {
            let g = m.toGlobal(Double(spec.nums[0]), Double(spec.nums[1]))
            guess = CGPoint(x: g.x, y: g.y)
        }
        let bounds = OverlayGeometry.display(for: guess, in: displays).map(OverlayGeometry.frame(of:))
        let placed = DrawGeometry.place(spec, mapping: mapping, element: element?.frame, bounds: bounds)
            ?? (spec.shape == .answer ? DrawPlacement(rect: CGRect(origin: pointer, size: .zero), anchor: pointer) : nil)
        guard let place = placed else {
            done(ExecOutcome(ok: false, error: "no_frame_mapping", via: "none"))
            return
        }
        if store.paused {
            done(ExecOutcome(ok: false, error: "draw_paused: the user turned drawing off", via: "none"))
            return
        }
        let target = config.targetApp
        let free = spec.shape == .answer && spec.nums.isEmpty && element == nil
        let center = CGPoint(x: place.rect.midX, y: place.rect.midY)
        axWork.async { [weak self] in
            // The window it sits on (it follows that window), and that app's
            // password fields: frames only, never values, never sent.
            guard let self else { return }
            let pid = target.flatMap { Apps.find($0)?.processIdentifier } ?? element?.node.pid
            let found = free ? (window: nil, fields: []) : self.drawLookup(center, pid, element == nil)
            let win = found.window
            let covers = SecureFields.covers(place, shape: spec.shape, fields: found.fields)
            DispatchQueue.main.async {
                guard self.generation == ticket else { return }
                if covers {
                    done(ExecOutcome(ok: false, error: "draw_secure_field: never drawn over a password field", via: "none"))
                    return
                }
                var start = BuddyModel.now
                var drawTime = 0.45
                if spec.shape.isInk || spec.shape == .stroke {
                    let speed = Double(spec.speed ?? (spec.shape == .marker ? 900 : spec.shape == .stroke ? 1400 : 700))
                    drawTime = Polyline.duration(place.points, speed: speed)
                    if spec.shape.isInk { start += o.model.trace(place.points, duration: drawTime) }
                }
                let item = DrawItem(spec: spec, place: place, start: start, drawTime: drawTime, window: win?.id,
                                    onElement: element != nil)
                do {
                    try store.add(item, element: element?.node)
                } catch DrawError.limit(let why) {
                    done(ExecOutcome(ok: false, error: why, via: "none"))
                    return
                } catch {
                    done(ExecOutcome(ok: false, error: "draw_limit", via: "none"))
                    return
                }
                if let w = win { o.drawing.anchor(window: w.id, origin: w.origin) }
                self.events.guide(GuideMark(kind: spec.shape.rawValue,
                                            point: spec.shape == .arrow || spec.shape == .line ? place.points.last : place.anchor,
                                            rect: place.rect, label: spec.text))
                done(ExecOutcome(ok: true, via: "overlay", postedAt: self.clock.now(), cursor: place.anchor))
            }
        }
    }

    // MARK: - Commands

    /// Run queued commands one at a time (or as a concurrent AXPress / fast batch); acknowledge each.
    func pump() {
        guard inFlight == nil, inFlightBatch.isEmpty, let first = queue.first,
              generationLock.withLock({ !terminating }) else { return }
        let nextOwner = commandOwners[first.cmd_id] ?? currentTask
        // A different client must not inherit keys or a drag held by its peer.
        if nextOwner != inputOwner, inputOwner != nil, !executor.held.isEmpty || !simulation.held.isEmpty {
            inFlight = queue.removeFirst()
            finish(first, ExecOutcome(ok: false, error: "input_busy: 请先在原任务中松开按键或鼠标。", via: "none"))
            return
        }
        inputOwner = nextOwner
        if stopped {
            let cmd = queue.removeFirst()
            inFlight = cmd
            busy = true
            finish(cmd, ExecOutcome(ok: false, error: "local_pause: 已手动停止。请在菜单栏的 Wingpin 控制台点「允许新操作」。", via: "none"))
            return
        }
        if !isExecuting, config.flyToTargets { overlay?.model.beginTransient() }
        if !takeoverPending, let batch = takeConcurrentPressBatch() {
            inFlightBatch = batch.map(\.cmd)
            busy = true
            runConcurrentPressBatch(batch)
            return
        }
        if !takeoverPending, let batch = takeFastCoordinateBatch() {
            inFlightBatch = batch
            busy = true
            runFastCoordinateBatch(batch)
            return
        }
        let cmd = queue.removeFirst()
        inFlight = cmd
        busy = true
        if let cue = cmd.cue {
            let now = clock.now()
            guard config.isPrivate, let delay = controlTiming.delay(for: cue, now: now) else {
                finish(cmd, ExecOutcome(ok: false, error:"stale_timeline", via:"none"))
                return
            }
            if delay > 0 {
                let ticket = generation
                DispatchQueue.main.asyncAfter(deadline:.now()+delay) { [weak self] in
                    guard let self, self.generation == ticket, self.inFlight?.cmd_id == cmd.cmd_id else { return }
                    guard self.clock.now() - now - delay < 0.12 else {
                        self.finish(cmd, ExecOutcome(ok:false,error:"stale_timeline",via:"none"))
                        return
                    }
                    self.runReady(cmd)
                }
                return
            }
        }
        runReady(cmd)
    }

    /// Keep at most one undisplayed drag sample on main. Every OS event is
    /// still posted, and the initial move precedes the mouse-down notification.
    private final class PendingDrag: @unchecked Sendable {
        private let lock = NSLock()
        private var pending: MotionTrail.Sample?

        func offer(_ sample: MotionTrail.Sample) -> Bool {
            lock.withLock {
                let enqueue = pending == nil
                pending = sample
                return enqueue
            }
        }

        func take() -> MotionTrail.Sample? {
            lock.withLock {
                defer { pending = nil }
                return pending
            }
        }
    }

    /// Installed only for this command (or batch) on the serial input queue.
    /// A rejected press cannot put the pointer into the dragging state.
    private func observeButtons(_ backend: Executor, ticket: UUID, firstID: String) {
        guard config.flyToTargets, overlay != nil, backend === executor,
              backend.mode == .background || backend.mode == .drive else { return }
        backend.onButtonChange = { [weak self] pressed in
            DispatchQueue.main.async { [weak self] in
                guard let self, self.generation == ticket, !self.stopped, !self.takeoverPending,
                      (self.inFlight ?? self.inFlightBatch.first)?.cmd_id == firstID else { return }
                self.overlay?.model.setDragging(pressed)
            }
        }
    }

    private func runGuardedAddress(_ cmd: WireCommand) {
        // Consume the previous fill even if this attempt fails preflight.
        let previous = pendingAddress
        revokeAddress()
        guard let request = BrowserAddressGuard.Request(cmd),
              brainVerified, expectedBrainProof != nil, sessionID != nil, !stopped, !takeoverPending,
              executions.count == 1, case .task(let task)? = currentTask, commandOwners[cmd.cmd_id] == .task(task),
              !insertPending, framesHeld == nil, capturing, takeoverAvailable(), !realtimeControlEnabled,
              let process = addressOffer, capturer?.bound == process, capturer?.stopped == false,
              let mapping = frames[request.seq], mapping == latest, request.seq >= mappingLock.withLock({ mappingSince }),
              executor.mode == .background, executor.held.isEmpty, backend(for: cmd) === executor else {
            finish(cmd, BrowserAddressGuard.stale)
            return
        }
        let ticket = generation
        let revision = generationLock.withLock { addressRevision }
        let privacy = nativePrivacyEpoch
        beginControlNotice(on: mapping.display.id, activity: nil)
        capturer?.prepareFeedback()
        work.async { [weak self] in
            guard let self, self.acceptsInput(ticket) else { return }
            let cancelled = { [weak self] in
                guard let self, self.generation == ticket, self.nativePrivacyEpoch == privacy,
                      self.generationLock.withLock({ self.addressRevision == revision }),
                      self.takeoverAvailable(), AXPermission.trusted else { return true }
                return false
            }
            self.executor.cancelled = cancelled
            defer { self.executor.cancelled = nil }
            let (receipt, pending) = self.executor.guardedAddress(request, task: task, process: process,
                                                                  previous: previous) {
                BrowserAddressGuard.probe(process, mapping: mapping)
            }
            DispatchQueue.main.async {
                guard self.generation == ticket, self.inFlight?.cmd_id == cmd.cmd_id else { return }
                if receipt.ok && cancelled() {
                    self.finish(cmd, ExecOutcome(ok: false, error: "interrupted", via: receipt.via,
                                                 postedAt: receipt.postedAt))
                } else {
                    self.pendingAddress = pending
                    self.finish(cmd, receipt)
                }
            }
        }
    }

    private func runReady(_ cmd:WireCommand) {
        if cmd.needsAddressGuard {
            runGuardedAddress(cmd)
            return
        }
        // An Insert's `type` line, checked before any backend is picked.
        if insertPending, case .type? = CommandParser.parse(cmd.line)?.command {
            insertPending = false
            let mode = cmd.mode.flatMap(InputMode.init(rawValue:)) ?? config.mode
            if let refusal = Self.insertRefusal(mode: mode, targetApp: config.targetApp, targetFrontmost: targetFrontmost()) {
                finish(cmd, ExecOutcome(ok: false, error: refusal, via: "none"))
                return
            }
        }
        let ticket = generation
        #if canImport(ECUWebRTC)
        let video = cmd.video_epoch == nil ? nil : realtimeVideo
        if let epoch = cmd.video_epoch {
            guard video?.epoch == epoch, video?.isActive == true, video?.feed.active == true,
                  realtimeControlReady, takeoverAvailable(), framesHeld == nil, cmd.mode == "background" else {
                finish(cmd, ExecOutcome(ok: false, error: "video_revoked", via: "none"))
                return
            }
        }
        #else
        if cmd.video_epoch != nil {
            finish(cmd, ExecOutcome(ok: false, error: "video_unavailable", via: "none"))
            return
        }
        #endif
        let frameMapping = cmd.frame_seq.flatMap { frames[$0] }
        let mapping = frameMapping ?? latest
        let parseMapping = cmd.frame_seq == nil ? latest : frameMapping
        let parsed = CommandParser.parse(cmd.line, width: parseMapping?.shotW, height: parseMapping?.shotH)
        guard let p = parsed, let command = p.command else {
            var reason = "unparsed"
            if case .rejected(let r)? = parsed?.result { reason = r }
            finish(cmd, ExecOutcome(ok: false, error: "bad_command: \(reason)", via: "none"))
            return
        }
        guard let backend = backend(for: cmd) else {
            let why = config.automaticInput ? "mode_unavailable: 当前模式不可用，请先确认权限、共享状态及按键是否已松开。" : "mode_unavailable"
            finish(cmd, ExecOutcome(ok: false, error: why, via: "none"))
            return
        }
        func announceInput() {
            guard backend === executor, ControlNotice.shouldShow(command, mode: backend.mode) else { return }
            beginControlNotice(on: mapping?.display.id ?? CGMainDisplayID(), activity: cmd.activity)
            capturer?.prepareFeedback()
        }
        if command.element != nil {
            announceInput()
            runElement(cmd, command, backend: backend, ticket: ticket)
            return
        }
        if case .copyRegion = command {
            // No screen point to act on, so no stale check: the picture is the
            // frame region the model chose, cut by the brain.
            announceInput()
            finish(cmd, backend.copyPicture(cmd.image.flatMap { Data(base64Encoded: $0.png) }))
            return
        }
        // inspect posts no input, and the brain cuts its zoom from the turn's
        // own frame: a screen that changed since is not a reason to fail it
        // (public #938).
        let readsItsFrame: Bool = { if case .inspect = command { return true } else { return false } }()
        // Absolute input belongs to the screenshot's coordinate space.
        // Never reinterpret an evicted frame against the latest crop or
        // send an old point after the shared window moved.
        let absoluteInput = command.point != nil && !readsItsFrame && !command.isShow
        let mappingEpoch = mappingLock.withLock { mappingSince }
        if absoluteInput, let seq = cmd.frame_seq, frameMapping == nil || seq < mappingEpoch {
            finish(cmd, ExecOutcome(ok: false, error: "stale_target", via: "none"))
            return
        }
        if !readsItsFrame, let pt = command.point, history.isStale(seq: cmd.frame_seq, now: clock.now(), point: pt) {
            finish(cmd, ExecOutcome(ok: false, error: "stale_target", via: "none"))
            return
        }
        // Never block the serial input queue (and therefore Stop) on a wait.
        if case .wait(let ms) = command {
            DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(ms)) { [weak self] in
                guard let self, self.acceptsInput(ticket) else { return }
                self.finish(cmd, ExecOutcome(ok: true, via: "noop", postedAt: self.clock.now()))
            }
            return
        }
        if command.isShow {
            // Point and ink: the executor checks the mode (and posts nothing),
            // then the overlay shows it; the ack does not wait for the flight.
            let out = backend.execute(command, mapping: mapping)
            if out.ok, case .draw(let d) = command {
                runDraw(cmd, d, mapping: mapping, element: nil, ticket: ticket)
                return
            }
            if out.ok { show(command, mapping: mapping, outcome: out) }
            finish(cmd, out)
            return
        }
        announceInput()
        // The action runs immediately, independent of the pointer animation.
        let streamed:Bool
        switch command {
        case .move,.drag: streamed = backend === executor && config.mode != .dryRun
        default: streamed = false
        }
        if !streamed, let pt = command.point, let m = mapping, let o = overlay, config.flyToTargets {
            let g = m.toGlobal(Double(pt.x), Double(pt.y))
            o.model.fly(to: CGPoint(x: g.x, y: g.y), rippleOnLanding: false, action:true)
        }
        work.async { [weak self] in
            // Stopped while this waited on the queue: post nothing.
            guard let self, self.acceptsInput(ticket) else { return }
            if absoluteInput, self.mappingLock.withLock({ self.mappingSince != mappingEpoch }) {
                DispatchQueue.main.async {
                    guard self.generation == ticket else { return }
                    self.finish(cmd, ExecOutcome(ok: false, error: "stale_target", via: "none"))
                }
                return
            }
            let cancelled = { [weak self] in
                guard let self, self.acceptsInput(ticket) else { return true }
                #if canImport(ECUWebRTC)
                if let video { return !video.isActive || !video.feed.active }
                #endif
                return false
            }
            backend.cancelled = cancelled
            // Bind motion to the action ticket captured on the main queue.
            // Reading the generation only when a late sample arrives would
            // accidentally give that sample the next task's authority.
            if streamed && self.config.flyToTargets && self.overlay != nil {
                let drag: PendingDrag?
                if case .drag = command { drag = PendingDrag() } else { drag = nil }
                backend.onMotion = { [weak self] point, began in
                    let sample = MotionTrail.Sample(point: point, time: BuddyModel.now)
                    let buffer = began ? nil : drag
                    if let buffer, !buffer.offer(sample) { return }
                    DispatchQueue.main.async { [weak self] in
                        guard let self, self.generation == ticket, self.inFlight?.cmd_id == cmd.cmd_id,
                              !self.stopped, !self.takeoverPending else { return }
                        let latest = buffer?.take() ?? sample
                        self.overlay?.model.postedMotion(latest.point, at: latest.time, began: began)
                    }
                }
            }
            // Ordinary clicks already have an acknowledged ripple. Don't post
            // two extra UI updates for a press and release in the same click.
            switch command {
            case .drag, .holdMouse: self.observeButtons(backend, ticket: ticket, firstID: cmd.cmd_id)
            default:
                if backend.held.button != nil { self.observeButtons(backend, ticket: ticket, firstID: cmd.cmd_id) }
            }
            defer { backend.onButtonChange = nil; backend.onMotion = nil; backend.cancelled = nil }
            guard !cancelled() else {
                DispatchQueue.main.async {
                    guard self.generation == ticket else { return }
                    self.finish(cmd, ExecOutcome(ok: false, error: "video_revoked", via: "none"))
                }
                return
            }
            var measured = backend.execute(command, mapping: mapping, dragHz: cmd.drag_hz ?? 0,
                                           videoClick: cmd.video_epoch != nil && cmd.frame_seq != nil && cmd.cue == nil)
            if cmd.cue != nil && measured.ok {
                switch command {
                case .move,.press,.hold,.release: measured.submittedAt=self.clock.now()
                default: break
                }
            }
            let out=measured
            DispatchQueue.main.async {
                guard self.generation == ticket else { return }
                self.presentReceipts([(command, out)])
                self.finish(cmd, out)
            }
        }
    }

    /// What the brain gets for one command: `error` and `observed` only,
    /// never `localNote`.
    /// `press #N` and friends: resolve N in the table the brain named, then
    /// re-read and act on the executor's queue (never on the main thread).
    func runElement(_ cmd: WireCommand, _ command: Command, backend: Executor, ticket: UUID) {
        guard let ref = cmd.element, ref.n == command.element, let entry = tables.lookup(table: ref.table, n: ref.n) else {
            // An unknown or dropped table: the brain replans on a newer one.
            finish(cmd, ExecOutcome(ok: false, error: "stale_target", via: "none"))
            return
        }
        let scoped = nativeScopes[ref.table]
        if let scoped, (scoped.privacy != nativePrivacyEpoch || framesHeld != nil) {
            finish(cmd, ExecOutcome(ok:false,error:"stale_target: capture changed",via:"none"))
            return
        }
        let mapping = latest
        if let o = overlay, let c = entry.snapshot.center, config.flyToTargets, !command.isShow {
            o.model.fly(to: CGPoint(x: c.x, y: c.y), rippleOnLanding: false, action:true)
        }
        work.async { [weak self] in
            // Stopped while this waited on the queue: post nothing.
            guard let self, self.acceptsInput(ticket) else { return }
            if let scoped, scoped.privacy != self.nativePrivacyEpoch {
                DispatchQueue.main.async {
                    guard self.generation == ticket else { return }
                    self.finish(cmd, ExecOutcome(ok:false,error:"stale_target: capture changed",via:"none"))
                }
                return
            }
            backend.cancelled = { [weak self] in self?.generation != ticket }
            if backend.held.button != nil { self.observeButtons(backend, ticket: ticket, firstID: cmd.cmd_id) }
            defer { backend.onButtonChange = nil; backend.cancelled = nil }
            let out = backend.executeElement(command, node: entry.ref, expected: entry.snapshot, mapping: mapping,
                                             axOnly: cmd.ax_only == true, nativeScope: scoped?.window,
                                             nativeAllowed: { [weak self] in
                                                 guard let self else { return false }
                                                 return self.generation == ticket && (scoped == nil || scoped?.privacy == self.nativePrivacyEpoch)
                                             })
            DispatchQueue.main.async {
                guard self.generation == ticket else { return }
                if out.ok, case .draw(let d) = command, let area = out.area {
                    self.runDraw(cmd, d, mapping: mapping, element: (entry.ref, area), ticket: ticket)
                    return
                }
                self.presentReceipts([(command, out)])
                if out.ok, command.isShow { self.show(command, mapping: mapping, outcome: out) }
                self.finish(cmd, out)
            }
        }
    }

    func commandResult(_ cmd: WireCommand, _ out: ExecOutcome) -> CommandResult {
        var obs = out.observedJSON
        if automaticInputEnabled, case .object(var o) = obs {
            // Keep route guards in sync even when a hold/release pair is
            // shorter than the periodic client.state interval.
            o["held"] = .array(executor.held.names.map(JSONValue.string))
            if cmd.mode == InputMode.background.rawValue, !config.isPrivate, executor.held.isEmpty,
               !out.ok, out.error == Executor.appOnlyChordRefused, out.via == "none", out.planned.isEmpty,
               case .press? = CommandParser.parse(cmd.line)?.command {
                o["route_refused"] = .bool(true)
            }
            obs = .object(o)
        }
        if case .object(var o) = obs, !out.planned.isEmpty, config.mode == .dryRun {
            o["planned"] = .array(out.planned.prefix(12).map { .string($0.describe) })
            obs = .object(o)
        }
        return CommandResult(cmdID: cmd.cmd_id, ok: out.ok, at: out.postedAt ?? clock.now(), error: out.error, observed: obs)
    }

    func finish(_ cmd: WireCommand, _ out: ExecOutcome) {
        guard inFlight?.cmd_id == cmd.cmd_id else { return }  // NACKed meanwhile
        commandOwners[cmd.cmd_id] = nil
        inFlight = nil
        busy = !queue.isEmpty
        lastRanCmd = cmd.cmd_id
        if let cue=cmd.cue {
            // submittedAt is measured on the serial input queue, before the
            // main run loop processes any presentation work.
            controlTiming.acknowledge(cue,at:out.submittedAt ?? out.postedAt)
        }
        #if canImport(ECUWebRTC)
        if out.ok, let epoch = cmd.video_epoch {
            realtimeVideo?.noteExecutedCommand(epoch: epoch, buttonPresentation: out.needsButtonPresentation,
                                               axPressAt: out.via == "ax-press" ? out.postedAt : nil)
        }
        #endif
        var result = commandResult(cmd, out)
        if cmd.feedback_frame == true, out.ok {
            // A click may span multiple frames. Require pixels captured
            // after mouse-up, not the transient pressed state.
            let finished=clock.now()
            // The system may still be compositing a button highlight as an
            // AX action returns. Never impose that guard on a moving pointer.
            let advance: Double
            switch CommandParser.parse(cmd.line)?.command {
            case .drag?, .move?: advance = 0
            default: advance = out.via == "ax-press" && finished - (out.postedAt ?? finished) < 0.015 ? 0.010 : 0.006
            }
            let earliest = finished + (gameMode ? advance : 0)
            result.feedback_after=earliest
            capturer?.requestFeedbackFrame(after:earliest)
        }
        // Store the command before the hub can acknowledge its receipt.
        if !out.ok { events.log("cmd \(cmd.cmd_id) (\(out.via)): \(out.error ?? "failed")") }
        events.commandDone(cmd.forLocalCallback, out)
        send(EventType.commandResults, CommandResults(results: [result]))
        // The local note may name another app: log and show it, never send it.
        // While the model may see Wingpin the pill can land in a frame, so
        // it then shows the error without the name.
        if let note = out.localNote {
            events.log("cmd \(cmd.cmd_id): \(note)")
            if let o = overlay { o.model.showError(o.visibleToCapture ? "已被其他应用遮挡" : note) }
        }
        if cmd.activity != nil, overlay?.controlNotice.display != nil {
            overlay?.controlNotice.setPhase(out.ok ? "已发送" : "未执行")
        }
        if !queue.isEmpty {
            DispatchQueue.main.async { [weak self] in self?.pump() }
        }
    }

    private typealias ScopedElementTarget = (cmd: WireCommand, entry: ElementEntry<AXNode>, scope: (window: NativeWindowScope, privacy: UInt64)?)

    private func takeConcurrentPressBatch() -> [ScopedElementTarget]? {
        guard queue.count >= 2 else { return nil }
        guard canRoute(queue[0]) else { return nil }
        let firstMode = queue[0].mode
        guard firstMode != InputMode.guide.rawValue else { return nil }
        var seen: Set<String> = []
        var picked: [ScopedElementTarget] = []
        for cmd in queue {
            guard !cmd.needsAddressGuard, commandOwners[cmd.cmd_id] == commandOwners[queue[0].cmd_id], cmd.cue == nil, cmd.video_epoch == nil, cmd.mode == firstMode,
                  canRoute(cmd),
                  let ref = cmd.element,
                  let parsed = CommandParser.parse(cmd.line)?.command,
                  case .pressElement(let n) = parsed, ref.n == n,
                  let entry = tables.lookup(table: ref.table, n: ref.n),
                  !entry.ref.isText, !entry.ref.isSecure, entry.ref.actions.contains(kAXPressAction) else { break }
            let scoped = nativeScopes[ref.table]
            if let scoped, (scoped.privacy != nativePrivacyEpoch || framesHeld != nil) { break }
            let dedupe = "\(ref.table)#\(ref.n)"
            guard seen.insert(dedupe).inserted else { break }
            picked.append((cmd, entry, scoped))
            if cmd.feedback_frame == true { break }
        }
        guard picked.count >= 2 else { return nil }
        queue.removeFirst(picked.count)
        return picked
    }

    private func runConcurrentPressBatch(_ items: [ScopedElementTarget]) {
        guard let first = items.first, let backend = backend(for: first.cmd) else {
            finishBatch(items.map { ($0.cmd, Command?.none, ExecOutcome(ok: false, error: "mode_unavailable", via: "none")) })
            return
        }
        let ticket = generation
        let mapping = latest
        if let notice = items.last?.cmd.activity ?? first.cmd.activity, backend === executor {
            beginControlNotice(on: mapping?.display.id ?? CGMainDisplayID(), activity: notice)
            capturer?.prepareFeedback()
        }
        let axItems = items.map { (node: $0.entry.ref, expected: $0.entry.snapshot, nativeScope: $0.scope?.window) }
        let scopes = items.map(\.scope)
        axWork.async { [weak self] in
            guard let self, self.acceptsInput(ticket) else { return }
            let outcomes = backend.executeConcurrentPress(axItems, mapping: mapping) { [weak self] in
                guard let self, self.generation == ticket else { return false }
                return scopes.allSatisfy { $0 == nil || $0?.privacy == self.nativePrivacyEpoch }
            }
            DispatchQueue.main.async {
                guard self.generation == ticket else { return }
                let done = zip(items, outcomes).map { ($0.0.cmd, Command.pressElement(n: $0.0.cmd.element?.n ?? 0) as Command?, $0.1) }
                self.finishBatch(done)
            }
        }
    }

    private func takeFastCoordinateBatch() -> [WireCommand]? {
        guard queue.count >= 2 else { return nil }
        guard canRoute(queue[0]) else { return nil }
        let firstMode = queue[0].mode
        guard firstMode != InputMode.guide.rawValue else { return nil }
        var picked: [WireCommand] = []
        for cmd in queue {
            guard !cmd.needsAddressGuard, commandOwners[cmd.cmd_id] == commandOwners[queue[0].cmd_id], cmd.cue == nil, cmd.element == nil, cmd.video_epoch == nil,
                  cmd.mode == firstMode, canRoute(cmd) else { break }
            let frameMapping = cmd.frame_seq.flatMap { frames[$0] }
            let parseMapping = cmd.frame_seq == nil ? latest : frameMapping
            guard let command = CommandParser.parse(cmd.line, width: parseMapping?.shotW, height: parseMapping?.shotH)?.command else { break }
            let isFast: Bool
            switch command {
            case .click, .double, .press, .hold, .release, .scroll: isFast = true
            default: isFast = false
            }
            guard isFast else { break }
            picked.append(cmd)
            if cmd.feedback_frame == true { break }
        }
        guard picked.count >= 2 else { return nil }
        queue.removeFirst(picked.count)
        return picked
    }

    private func runFastCoordinateBatch(_ batch: [WireCommand]) {
        guard let first = batch.first, let backend = backend(for: first) else {
            finishBatch(batch.map { ($0, nil, ExecOutcome(ok: false, error: "mode_unavailable", via: "none")) })
            return
        }
        let ticket = generation
        let mappingEpoch = mappingLock.withLock { mappingSince }
        let now = clock.now()
        let historySnapshot = history
        let framesSnapshot = frames
        let latestSnapshot = latest

        var prepared: [(cmd: WireCommand, command: Command?, mapping: Mapping?, staleError: String?)] = []
        for cmd in batch {
            let fm = cmd.frame_seq.flatMap { framesSnapshot[$0] }
            let m = fm ?? latestSnapshot
            let pm = cmd.frame_seq == nil ? latestSnapshot : fm
            let parsedCmd = CommandParser.parse(cmd.line, width: pm?.shotW, height: pm?.shotH)?.command
            var err: String?
            if let parsedCmd {
                let abs = parsedCmd.point != nil && !parsedCmd.isShow
                if abs, let seq = cmd.frame_seq, fm == nil || seq < mappingEpoch {
                    err = "stale_target"
                } else if let pt = parsedCmd.point, historySnapshot.isStale(seq: cmd.frame_seq, now: now, point: pt) {
                    err = "stale_target"
                }
            } else {
                err = "bad_command: unparsed"
            }
            prepared.append((cmd, parsedCmd, m, err))
        }
        if let notice = batch.last?.activity ?? first.activity, backend === executor {
            beginControlNotice(on: latestSnapshot?.display.id ?? CGMainDisplayID(), activity: notice)
            capturer?.prepareFeedback()
        }
        work.async { [weak self] in
            guard let self, self.acceptsInput(ticket) else { return }
            // Main owns stopped and takeoverPending. All stop paths revoke
            // the locked ticket before draining this worker.
            let cancelled: () -> Bool = { [weak self] in self?.acceptsInput(ticket) != true }
            backend.cancelled = cancelled
            if backend.held.button != nil { self.observeButtons(backend, ticket: ticket, firstID: first.cmd_id) }
            defer { backend.onButtonChange = nil; backend.cancelled = nil }
            var results: [(WireCommand, Command?, ExecOutcome)] = []
            results.reserveCapacity(prepared.count)
            for item in prepared {
                if cancelled() {
                    results.append((item.cmd, item.command, ExecOutcome(ok: false, error: "cancelled", via: "none")))
                    continue
                }
                if let err = item.staleError {
                    results.append((item.cmd, item.command, ExecOutcome(ok: false, error: err, via: "none")))
                    continue
                }
                guard let command = item.command else {
                    results.append((item.cmd, nil, ExecOutcome(ok: false, error: "bad_command", via: "none")))
                    continue
                }
                if command.point != nil, self.mappingLock.withLock({ self.mappingSince != mappingEpoch }) {
                    results.append((item.cmd, command, ExecOutcome(ok: false, error: "stale_target", via: "none")))
                    continue
                }
                let out = backend.execute(command, mapping: item.mapping, dragHz: item.cmd.drag_hz ?? 0)
                results.append((item.cmd, command, out))
            }
            DispatchQueue.main.async {
                guard self.generation == ticket else { return }
                self.finishBatch(results)
            }
        }
    }

    private func finishBatch(_ items: [(cmd: WireCommand, command: Command?, out: ExecOutcome)]) {
        guard !inFlightBatch.isEmpty,
              inFlightBatch.map(\.cmd_id) == items.map(\.cmd.cmd_id) else { return }
        for cmd in inFlightBatch { commandOwners[cmd.cmd_id] = nil }
        inFlightBatch.removeAll()
        busy = !queue.isEmpty
        if let last = items.last { lastRanCmd = last.cmd.cmd_id }

        var wireResults: [CommandResult] = []
        wireResults.reserveCapacity(items.count)
        let lastFeedbackIndex = items.lastIndex { $0.cmd.feedback_frame == true && $0.out.ok }
        // Present before external callbacks: a callback can synchronously end
        // the run, and a finished task must not be brought back by its results.
        if config.flyToTargets, overlay != nil {
            presentReceipts(items.compactMap { item in item.command.map { ($0, item.out) } }, batch: true)
        }
        var lastLocalNote: (String, String)?

        for (index, item) in items.enumerated() {
            var result = commandResult(item.cmd, item.out)
            if index == lastFeedbackIndex {
                let finished = clock.now()
                let advance = (item.out.via == "ax-press" && finished - (item.out.postedAt ?? finished) < 0.015) ? 0.010 : 0.006
                let earliest = finished + (gameMode ? advance : 0)
                result.feedback_after = earliest
                capturer?.requestFeedbackFrame(after: earliest)
            }
            if let note = item.out.localNote { lastLocalNote = (item.cmd.cmd_id, note) }
            if !item.out.ok { events.log("cmd \(item.cmd.cmd_id) (\(item.out.via)): \(item.out.error ?? "failed")") }
            events.commandDone(item.cmd, item.out)
            wireResults.append(result)
        }
        send(EventType.commandResults, CommandResults(results: wireResults))
        if let (cid, note) = lastLocalNote {
            events.log("cmd \(cid): \(note)")
            if let o = overlay { o.model.showError(o.visibleToCapture ? "已被其他应用遮挡" : note) }
        }
        if items.contains(where: { $0.cmd.activity != nil }), overlay?.controlNotice.display != nil {
            let allOK = items.allSatisfy { $0.out.ok }
            overlay?.controlNotice.setPhase(allOK ? "已发送" : "部分未执行")
        }
        if !queue.isEmpty {
            DispatchQueue.main.async { [weak self] in self?.pump() }
        }
    }

    // MARK: - Stop paths

    func userInput(_ d: InputArbiter.Decision) {
        guard !closed else { return }
        switch d {
        case .ignore: return
        case .interrupt: halt(nack: .userInput)
        case .killAll:
            halt(nack: .escape)
            stopped = true
            onLocalPause?()
        }
    }

    public func userStop() { stopInput(paused: false) }

    public func userPause() { stopInput(paused: true) }

    private func stopInput(paused: Bool) {
        guard !closed else { return }
        stopped = true
        halt(nack: .escape, paused: paused)
        onLocalPause?()
    }

    /// Invalidate worker tickets *before* joining the input queue. A cue,
    /// delayed wait, pending drag sample or old receipt can no longer run.
    private func cancelCurrentInput() -> [String] {
        generation = UUID()
        revokeAddress()
        overlay?.model.setDragging(false)
        controlTiming = ControlTiming()
        insertPending = false
        inFlight = nil
        inFlightBatch.removeAll()
        inputOwner = nil
        busy = !queue.isEmpty
        let released = work.sync {
            simulation.releaseAll()
            return executor.releaseAll()
        }
        if automaticInputEnabled, !released.isEmpty, mayTalk {
            lastState = nil
            // A stop can release input before the next periodic state. A
            // partial update must not clear an existing frame privacy hold.
            let state: JSONValue = ["held": .array(executor.held.names.map(JSONValue.string))]
            send(EventType.clientState, state)
        }
        return released
    }

    /// Cancel pending work, release held input, tell the brain.
    func halt(nack scope: NackScope?, endAll: Bool = false, paused: Bool = false) {
        let interruptPlan = scope == .userInput && interruptsOnInput && interruptiblePlan && !takeoverPending
        let ids = ([inFlight].compactMap { $0 } + inFlightBatch + queue).map(\.cmd_id)
        queue.removeAll()
        commandOwners.removeAll()
        let released = cancelCurrentInput()
        if scope != nil || endAll {
            nativeQueryGeneration = UUID()
            endExecution(paused: paused)
            stopRealtimeVideo()
            cancelSpeech()
            capturer?.finishFeedback()
        }
        planning = false
        overlay?.model.cancelPreview()  // nothing previewed runs after a stop
        if scope == .escape {
            voice.flush()
            escapePressed()
        }
        if !isExecuting { restoreBackground() }
        guard let scope else { return }
        if interruptPlan || !ids.isEmpty || scope == .escape || !released.isEmpty {
            if scope == .userInput { takeoverPending = true }
            send(EventType.inputNack, InputNack(scope: scope, cmdIDs: ids, released: released))
            events.log("nack \(scope.rawValue) cmds=\(ids) released=\(released)")
        }
    }

    /// A raw signal handler may interrupt the thread inside a Swift lock or
    /// the event poster. Use a dispatch source, never Swift in a signal handler.
    func installCrashRelease() {
        Self.currentLock.withLock { Self.current = self }
        _ = Self.exitSignals
    }

    private static let currentLock = NSLock()
    nonisolated(unsafe) private static weak var current: ClientSession?

    private static let exitSignals: [DispatchSourceSignal] = {
        atexit { ClientSession.releaseOnExit() }
        let dispatch = DispatchQueue(label: "ex_c_use.termination", qos: .userInteractive)
        return [SIGINT, SIGTERM, SIGHUP].map { sig in
            let source = DispatchSource.makeSignalSource(signal: sig, queue: dispatch)
            signal(sig, SIG_IGN)
            source.setEventHandler {
                signal(sig, SIG_DFL)
                ClientSession.releaseOnExit()
                // A dispatch worker can inherit a masked signal. Restore the
                // normal termination status, with a bounded fallback.
                var set = sigset_t()
                sigemptyset(&set)
                sigaddset(&set, sig)
                pthread_sigmask(SIG_UNBLOCK, &set, nil)
                raise(sig)
                _exit(128 + sig)
            }
            source.resume()
            return source
        }
    }()

    private static func releaseOnExit() {
        guard let session = currentLock.withLock({ current }) else { return }
        session.releaseForTermination()
    }

    /// CLI clients may have no main loop. Invalidate the worker immediately,
    /// serialize release behind any in-flight event, and bound the join even if
    /// an OS call has wedged or normal exit began on the executor queue itself.
    func releaseForTermination(timeout: DispatchTimeInterval = .milliseconds(750)) {
        generationLock.withLock {
            terminating = true
            _generation = UUID()
        }
        let released = DispatchSemaphore(value: 0)
        work.async {
            self.simulation.releaseAll()
            self.executor.releaseAll()
            released.signal()
        }
        _ = released.wait(timeout: .now() + timeout)
    }
}


extension ClientSession {
    public static var realtimeVideoAvailable: Bool {
        #if canImport(ECUWebRTC)
        true
        #else
        false
        #endif
    }

    /// Call on the main queue after the authenticated local session connects.
    @discardableResult
    public func startRealtimeVideo(receiver: RealtimeVideoReceiver, allowControl: Bool = false) -> Bool {
        #if canImport(ECUWebRTC)
        guard realtimeVideo == nil, brainVerified, let token = config.ownerToken, !token.isEmpty,
              BrainLaunch.localEndpoint(config.brainURL.absoluteString) != nil, config.isPrivate,
              config.captureEnabled, config.mode == .background, !config.automaticInput,
              config.capture.targetApp == nil || config.capture.targetApp == config.targetApp,
              !stopped, !takeoverPending, framesHeld == nil, capturer != nil else { return false }
        if allowControl {
            guard takeoverAvailable(), overlay != nil, config.autoConfirm != true else { return false }
        }
        let epoch = UUID().uuidString
        let capture = configCapture()
        guard let video = RealtimeVideoSession(epoch: epoch, receiver: receiver, clock: clock,
                                               allowControl: allowControl, maxBitrate: capture.videoBitrate,
                                               videoWidth: capture.videoWidth, videoHeight: capture.videoHeight,
                                               onEvent: { [weak self] event in
            DispatchQueue.main.async { self?.handleRealtime(event, epoch: epoch) }
        }) else { return false }
        realtimeVideo = video
        attachRealtimeVideoIfReady()
        return true
        #else
        return false
        #endif
    }

    public func stopRealtimeVideo() {
        #if canImport(ECUWebRTC)
        guard let video = realtimeVideo else { return }
        realtimeVideo = nil
        realtimeStarting = false
        realtimeNetworkReady = false
        realtimeAttached = false
        realtimeControlReady = false
        video.stop(.user)
        if video.allowControl { finishExecution(.video(video.epoch)) }
        capturer?.setVideoFeed(nil)
        if video.allowControl { send("video.control.end", ["session_epoch": video.epoch]) }
        events.log("realtime video stopped")
        #endif
    }

    #if canImport(ECUWebRTC)
    private func attachRealtimeVideoIfReady() {
        guard let video = realtimeVideo, !stopped, !takeoverPending, framesHeld == nil,
              lastFrameSeq > 0, let capturer else { return }
        // Signal only after the first verified single-app image exists.
        if !realtimeStarting {
            realtimeStarting = true
            video.start()
        }
        guard video.isActive, realtimeNetworkReady, !realtimeAttached else { return }
        realtimeAttached = true
        if video.allowControl {
            send("video.control.begin", ["session_epoch": video.epoch])
            DispatchQueue.main.asyncAfter(deadline: .now() + 3) { [weak self, weak video] in
                guard let self, let video, self.realtimeVideo === video, !self.realtimeControlReady else { return }
                self.stopRealtimeVideo()
            }
        } else {
            capturer.setVideoFeed(video.feed)
            events.log("realtime video ready")
        }
    }

    private func handleRealtimeResult(_ data: JSONValue) {
        guard let video = realtimeVideo, video.epoch == data["session_epoch"]?.string, video.isActive,
              let idValue = data["id"]?.double, let id = Int(exactly: idValue), let ok = data["ok"]?.bool, let status = data["status"]?.string else { return }
        if id == 0 {
            guard !realtimeControlReady, ok, status == "ready", let capturer, takeoverAvailable(),
                  video.controlReady() else { stopRealtimeVideo(); return }
            realtimeControlReady = true
            capturer.setVideoFeed(video.feed)
            events.log("realtime video and background control ready")
        } else {
            if let boundary = video.complete(id, ok: ok, status: status),
               ok || status == "stale_frame" || status == "stale_or_blocked" {
                capturer?.requestVideoFeedback(after: boundary, for: video.feed)
            }
        }
    }

    enum RealtimeAdmission: Equatable {
        case interrupted
        case reobserve
        case send(UInt32)
    }

    /// A revoked session cannot recover by requesting another screenshot.
    /// Only a live, authorized session can refresh a stale mapping or age.
    func realtimeAdmission(_ reference: RealtimeVideoSession.Reference, authorized: Bool,
                           now: Double, maxAge: Double) -> RealtimeAdmission {
        guard authorized, !closed, !stopped, !takeoverPending, framesHeld == nil else {
            return .interrupted
        }
        let actionSeq = reference.jpegSequence ?? lastFrameSeq
        let age = now - reference.capturedAt
        guard lastFrameSeq > 0, actionSeq > 0,
              frames[actionSeq] == reference.mapping, frames[lastFrameSeq] == reference.mapping,
              age.isFinite, age >= 0, age <= maxAge else { return .reobserve }
        return .send(actionSeq)
    }

    private func handleRealtime(_ event: RealtimeVideoSession.Event, epoch: String) {
        guard let video = realtimeVideo, video.epoch == epoch else { return }
        switch event {
        case .ready:
            realtimeNetworkReady = true
            attachRealtimeVideoIfReady()
        case .ended(let reason):
            events.log("realtime video ended: \(reason.rawValue)")
            // Revocation closes the feed before coming to the main queue.
            // Cancel an already scheduled cue and release held input here.
            if video.allowControl { halt(nack: .userInput) } else { stopRealtimeVideo() }
        case .action(let request, let reference):
            let authorized = video.isActive && video.feed.active && video.allowControl
                && realtimeControlReady && capturer != nil && takeoverAvailable()
            let actionSeq: UInt32
            switch realtimeAdmission(reference, authorized: authorized, now: clock.now(),
                                     maxAge: video.referenceMaxAge) {
            case .interrupted:
                video.complete(request.id, ok: false, status: "interrupted")
                halt(nack: .userInput)
                return
            case .reobserve:
                // The hub never saw this action. Request a new source sample
                // only after the matching rejection was sent, never replay it.
                if let boundary = video.complete(request.id, ok: false, status: "stale_frame") {
                    capturer?.requestVideoFeedback(after: boundary, for: video.feed)
                }
                return
            case .send(let sequence):
                actionSeq = sequence
            }
            let lines = request.steps.compactMap { $0.line(map: reference.convert) }
            guard lines.count == request.steps.count else {
                video.complete(request.id, ok: false, status: "invalid_action")
                return
            }
            var payload: [String: JSONValue] = ["session_epoch": .string(video.epoch), "id": .number(Double(request.id)),
                                      "expected_seq": .number(Double(actionSeq)),
                                      "lines": .array(lines.map(JSONValue.string))]
            let offsets = request.steps.compactMap(\.frameOffset)
            if !offsets.isEmpty {
                guard offsets.count == lines.count, offsets.first == 0, offsets == offsets.sorted(),
                      offsets.allSatisfy({ (0...60).contains($0) }) else {
                    video.complete(request.id, ok: false, status: "invalid_schedule")
                    return
                }
                payload["timeline"] = .array(offsets.map { .number(Double($0)) })
            }
            beginExecution(.video(epoch))
            send("video.control.action", payload)
        }
    }
    #endif
}
