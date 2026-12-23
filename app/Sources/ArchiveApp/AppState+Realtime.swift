import ArchiveClient
import ArchiveCore
import Foundation

/// Presentation text is derived from a typed status. Changing the interface
/// language must never gate a task, refresh a key or dismiss an unrelated error.
enum RealtimeNotice: Equatable {
    case missingApp, message(String), unsupported(String), missingKey(String, String)
    case ready(String), verified(Int), unverified(String), transient(String), progress(String)
    case connecting, notReady

    var clearsOnConnect: Bool {
        switch self {
        case .transient, .connecting, .notReady: return true
        default: return false
        }
    }

    var text: String {
        switch self {
        case .missingApp:
            return ECUL10n.text("实时视觉控制仅支持「单个共享应用」，请先在隐私共享中指定应用。")
        case .message(let key): return ECUL10n.text(key)
        case .unsupported(let provider):
            return ECUL10n.choose("当前模型（\(provider)）暂不支持直连实时视觉控制，请选择 OpenAI、Ollama 或兼容视觉模型。", "\(provider) cannot use live vision directly. Choose OpenAI, Ollama, or a compatible vision model.")
        case .missingKey(let name, let account):
            return ECUL10n.choose("\(name) 尚未保存密钥，请先在「设置 > 模型」保存 \(account)。", "No key saved for \(name). Add \(account) in Settings → Models first.")
        case .ready(let app):
            return ECUL10n.choose("已就绪：输入任务即启动「\(app)」的实时闭环控制", "Ready. Enter a task to start live control of \(app).")
        case .verified(let count):
            return ECUL10n.choose("已就绪：上次 \(count) 步闭环成功", "Ready. Verified \(count) steps in the last task.")
        case .unverified(let reason):
            return ECUL10n.choose("闭环未完成：\(reason)", "Could not verify completion. \(reason)")
        case .transient(let text), .progress(let text): return text
        case .connecting: return ECUL10n.text("正在连接本机服务…")
        case .notReady: return ECUL10n.text("连接未就绪")
        }
    }
}

extension AppState {
    var supportsRealtimeVisual: Bool {
        RealtimeVisualBridge.isAvailable
    }

    static func supportsRealtimeVisionSpec(_ spec: String) -> Bool {
        let vendor = spec.split(separator: ":", maxSplits: 1).first.map(String.init)?.lowercased() ?? ""
        return ["ollama", "openai", "openrouter", "deepseek", "openai-compatible"].contains(vendor)
    }

    func choiceRequiresReset(_ choice: ControlChoice) -> Bool {
        choice != .fixed(.background)
    }

    func realtimeVisualGateProblem() -> String? { realtimeGateNotice()?.text }

    func realtimeGateNotice() -> RealtimeNotice? {
        guard supportsRealtimeVisual else {
            return .message("当前版本未启用 WebRTC 实时视频控制。")
        }
        guard !firstLook, demo != .running else {
            return .message("演示期间不可启用实时视觉控制。")
        }
        guard captureMode == .app, let appName = sharedApp, !appName.isEmpty else {
            return .missingApp
        }
        guard effectiveMode == .background, !automaticInput else {
            return .message("实时视觉控制仅支持「后台」模式。")
        }
        guard !inputPaused else {
            return .message("控制已暂停，请先点击「允许新操作」。")
        }
        guard BrainLaunch.localEndpoint(brainURL) != nil else {
            return .message("实时视觉控制只支持本机已验证 Hub 服务。")
        }
        let spec = providerSpec
        guard Self.supportsRealtimeVisionSpec(spec) else {
            return .unsupported(provider)
        }
        let p = BrainLaunch.provider(named: provider)
        if let account = p.keyAccount, !keyIsSaved(account) {
            return .missingKey(p.name, account)
        }
        return nil
    }

    func setRealtimeVisual(_ on: Bool) {
        if !on {
            stopRealtimeVisual(reason: nil)
            return
        }
        guard disclosureAccepted else {
            realtimeVisual = false
            needsDisclosure = true
            showDisclosure()
            return
        }
        if let problem = realtimeGateNotice() {
            realtimeVisual = false
            answer = problem.text
            answerIsProblem = true
            realtimeAnswer = problem
            realtimeNotice = problem
            return
        }
        if let perm = checkReadiness(for: .typed) {
            realtimeVisual = false
            notify(CompanionNotice(short: perm.short, full: perm.full), state: .error)
            return
        }
        realtimeVisual = true
        realtimeNotice = .ready(sharedApp ?? "")
        if session == nil || status != .connected { connect() }
    }

    func stopRealtimeVisual(reason: String? = nil) {
        pendingRealtimeTask = nil
        if let bridge = realtimeBridgeBox as? RealtimeVisualBridge {
            bridge.cancel()
        }
        realtimeBridgeBox = nil
        realtimeVisual = false
        realtimeVisualDetail = reason
        if let tid = realtimeVisualTaskID {
            realtimeVisualTaskID = nil
            for i in tasks.indices where tasks[i].id == tid && tasks[i].state == "active" {
                tasks[i].state = "stopped"
                tasks[i].ended = Date()
            }
            HistoryStore.save(tasks, session: brainSession)
        }
        session?.stopRealtimeVideo()
    }

    func dismissRealtimeVisualNotice() {
        realtimeVisualDetail = nil
        if answerIsProblem, realtimeAnswer != nil {
            self.answer = nil
            answerIsProblem = false
        }
        if overlay.model.state == .error { overlay.model.set(state: .idle) }
    }

    func disableRealtimeVisualOption() {
        stopRealtimeVisual(reason: nil)
        dismissRealtimeVisualNotice()
        showRealtimeVisualOption = false
    }

    func runRealtimeVisualTask(_ text: String) {
        guard disclosureAccepted else {
            needsDisclosure = true
            showDisclosure()
            return
        }
        if let problem = realtimeGateNotice() {
            stopRealtimeVisual(reason: nil)
            showProblem(problem.text)
            realtimeAnswer = problem
            return
        }
        draft = ""
        if session == nil || status != .connected {
            pendingRealtimeTask = text
            realtimeNotice = .connecting
            if status != .connecting { connect() }
            return
        }
        executeRealtimeVisualTask(text)
    }

    func beginPendingRealtimeTaskIfReady() {
        guard realtimeVisual, let task = pendingRealtimeTask else { return }
        pendingRealtimeTask = nil
        executeRealtimeVisualTask(task)
    }

    private func executeRealtimeVisualTask(_ text: String) {
        guard let session, status == .connected else {
            realtimeNotice = .notReady
            return
        }
        if let old = realtimeBridgeBox as? RealtimeVisualBridge {
            old.cancel()
            session.stopRealtimeVideo()
        }
        guard let bridge = RealtimeVisualBridge(), let url = bridge.startListening(timeout: 4.0) else {
            showProblem(ECUL10n.text("无法启动本机实时视觉接收通道。"))
            return
        }
        guard session.startRealtimeVideo(receiver: .local(url), allowControl: true) else {
            bridge.cancel()
            showProblem(ECUL10n.text("无法开启单应用实时视频控制：请确认仅共享单个应用、处于后台模式，且已授予「屏幕录制 / 辅助功能 / 输入监控」权限。"))
            return
        }
        realtimeBridgeBox = bridge
        let recordID = UUID().uuidString
        realtimeVisualTaskID = recordID
        tasks.insert(TaskRecord(id: recordID, run: "realtime/\(recordID)",
                                title: ECUL10n.choose("实时视觉 · \(text)", "Live vision · \(text)"), state: "active",
                                started: Date(), ended: nil, mode: "background"), at: 0)
        HistoryStore.save(tasks, session: brainSession)
        realtimeNotice = .message("正在通过实时画面分析与执行…")

        let spec = providerSpec
        let disclosedAccount = BrainLaunch.provider(named: provider).keyAccount
        let readKey = brainKeys
        let stateBox = RealtimeWeakAppState(self)
        bridge.runTask(
            modelSpec: spec,
            task: text,
            maxSteps: 12,
            expectMinActions: 1,
            liveRefusalLimit: session.refusalLimit,
            apiKeyProvider: { account in
                guard account == disclosedAccount else { return nil }
                return readKey([account])[account]
            },
            onProgress: { msg in
                DispatchQueue.main.async {
                    guard let s = stateBox.value, s.realtimeVisualTaskID == recordID else { return }
                    s.realtimeNotice = .progress(msg)
                }
            },
            completion: { report in
                DispatchQueue.main.async {
                    guard let s = stateBox.value else { return }
                    let isCurrent = (s.realtimeVisualTaskID == recordID)
                    // A late completion cannot tear down a replacement task's video channel.
                    if isCurrent {
                        s.session?.stopRealtimeVideo()
                        s.realtimeBridgeBox = nil
                        s.realtimeVisualTaskID = nil
                    }
                    if let idx = s.tasks.firstIndex(where: { $0.id == recordID }) {
                        s.tasks[idx].state = report.taskSucceeded ? "done" : (report.error == "cancelled" ? "stopped" : "failed")
                        s.tasks[idx].ended = Date()
                        s.tasks[idx].notes = report.notes
                    }
                    HistoryStore.save(s.tasks, session: s.brainSession)
                    guard isCurrent else { return }
                    if report.taskSucceeded {
                        s.answerIsProblem = false
                        s.answerNote = String(format: ECUL10n.text("实时闭环完成 · %d 步 · %.1f s"), report.actionsExecuted, report.taskTotalMs / 1000)
                        s.answer = report.summary
                        s.realtimeNotice = s.realtimeVisual ? .verified(report.actionsExecuted) : nil
                    } else if report.error != "cancelled" {
                        s.showProblem(report.error ?? report.summary)
                        s.realtimeNotice = .unverified(report.error ?? report.summary)
                    }
                }
            }
        )
    }
}

private final class RealtimeWeakAppState: @unchecked Sendable {
    weak var value: AppState?
    init(_ value: AppState) { self.value = value }
}
