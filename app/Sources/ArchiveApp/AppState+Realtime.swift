import ArchiveClient
import ArchiveCore
import Foundation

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

    func realtimeVisualGateProblem() -> String? {
        guard supportsRealtimeVisual else {
            return "当前版本未启用 WebRTC 实时视频控制。"
        }
        guard !firstLook, demo != .running else {
            return "演示期间不可启用实时视觉控制。"
        }
        guard captureMode == .app, let appName = sharedApp, !appName.isEmpty else {
            return "实时视觉控制仅支持「单个共享应用」，请先在隐私共享中指定应用。"
        }
        guard effectiveMode == .background, !automaticInput else {
            return "实时视觉控制仅支持「后台」模式。"
        }
        guard !inputPaused else {
            return "控制已暂停，请先点击「允许新操作」。"
        }
        guard BrainLaunch.localEndpoint(brainURL) != nil else {
            return "实时视觉控制只支持本机已验证 Hub 服务。"
        }
        let spec = providerSpec
        guard Self.supportsRealtimeVisionSpec(spec) else {
            return "当前模型（\(provider)）暂不支持直连实时视觉控制，请选择 OpenAI、Ollama 或兼容视觉模型。"
        }
        let p = BrainLaunch.provider(named: provider)
        if let account = p.keyAccount, !keyIsSaved(account) {
            return "\(p.name) 尚未保存密钥，请先在「设置 > 模型」保存 \(account)。"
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
        if let problem = realtimeVisualGateProblem() {
            realtimeVisual = false
            answer = problem
            answerIsProblem = true
            realtimeVisualDetail = problem
            return
        }
        if let perm = checkReadiness(for: .typed) {
            realtimeVisual = false
            notify(CompanionNotice(short: perm.short, full: perm.full), state: .error)
            return
        }
        realtimeVisual = true
        realtimeVisualDetail = "已就绪：针对「\(sharedApp ?? "")」输入任务即启动 30 fps 实时闭环控制"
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
        if answerIsProblem, let answer, answer.contains("实时视觉控制") {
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
        if let problem = realtimeVisualGateProblem() {
            stopRealtimeVisual(reason: nil)
            showProblem(problem)
            return
        }
        draft = ""
        if session == nil || status != .connected {
            pendingRealtimeTask = text
            realtimeVisualDetail = "正在连接本机服务…"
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
            realtimeVisualDetail = "连接未就绪"
            return
        }
        if let old = realtimeBridgeBox as? RealtimeVisualBridge {
            old.cancel()
            session.stopRealtimeVideo()
        }
        guard let bridge = RealtimeVisualBridge(), let url = bridge.startListening(timeout: 4.0) else {
            showProblem("无法启动本机实时视觉接收通道。")
            return
        }
        guard session.startRealtimeVideo(receiver: .local(url), allowControl: true) else {
            bridge.cancel()
            showProblem("无法开启单应用实时视频控制：请确认仅共享单个应用、处于后台模式，且已授予「屏幕录制 / 辅助功能 / 输入监控」权限。")
            return
        }
        realtimeBridgeBox = bridge
        let recordID = UUID().uuidString
        realtimeVisualTaskID = recordID
        tasks.insert(TaskRecord(id: recordID, run: "realtime/\(recordID)",
                                title: "实时视觉 · \(text)", state: "active",
                                started: Date(), ended: nil, mode: "background"), at: 0)
        HistoryStore.save(tasks, session: brainSession)
        realtimeVisualDetail = "正在通过实时画面分析与执行…"

        let spec = providerSpec
        let disclosedAccount = BrainLaunch.provider(named: provider).keyAccount
        let readKey = brainKeys
        let stateBox = RealtimeWeakAppState(self)
        bridge.runTask(
            modelSpec: spec,
            task: text,
            maxSteps: 12,
            expectMinActions: 1,
            apiKeyProvider: { account in
                guard account == disclosedAccount else { return nil }
                return readKey([account])[account]
            },
            onProgress: { msg in
                DispatchQueue.main.async {
                    guard let s = stateBox.value, s.realtimeVisualTaskID == recordID else { return }
                    s.realtimeVisualDetail = msg
                }
            },
            completion: { report in
                DispatchQueue.main.async {
                    guard let s = stateBox.value else { return }
                    let isCurrent = (s.realtimeVisualTaskID == recordID)
                    s.session?.stopRealtimeVideo()
                    if isCurrent {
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
                        s.answerNote = String(format: "实时闭环完成 · %d 步 · %.1f s", report.actionsExecuted, report.taskTotalMs / 1000)
                        s.answer = report.summary
                        s.realtimeVisualDetail = s.realtimeVisual ? "已就绪：上次 \(report.actionsExecuted) 步闭环成功" : nil
                    } else if report.error != "cancelled" {
                        s.showProblem(report.error ?? report.summary)
                        s.realtimeVisualDetail = "闭环未完成：\(report.error ?? report.summary)"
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
