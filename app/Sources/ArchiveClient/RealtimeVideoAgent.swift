import ArchiveCore
import CoreGraphics
import CoreImage
import CoreVideo
import Foundation
import ImageIO
import UniformTypeIdentifiers

public struct RealtimeVisionStepMetric: Codable, Sendable {
    public let step: Int
    public let frame: UInt32
    public let command: String
    public let x: Double?
    public let y: Double?
    public let frameToModelMs: Double
    public let actionToReceiptMs: Double
    public let actionToPostFrameMs: Double?
    public let executorReceiptOK: Bool
    public let receiptStatus: String
}

public struct RealtimeVisionRunReport: Codable, Sendable {
    public let model: String
    public let task: String
    public let taskSucceeded: Bool
    public let executorReceiptsAllOK: Bool
    public let modelVerifiedDone: Bool
    public let actionsExecuted: Int
    public let summary: String
    public let submitToFirstActionMs: Double?
    public let submitToFirstVisibleMs: Double?
    public let taskTotalMs: Double
    public let adjacentActionGapsMs: [Double]
    public let steps: [RealtimeVisionStepMetric]
    public let notes: [String]
    public let staleRejections: Int
    public let droppedVideoFrames: Int
    public let error: String?
}

public enum RealtimeCoordinateSpace: String, Codable, Sendable {
    case pixels
    case normalized1000
}

public enum RealtimeVisionAction: Equatable, Sendable {
    case click(x: Double, y: Double, raw: String)
    case doubleClick(x: Double, y: Double, raw: String)
    case done(summary: String)
    case reobserve(reason: String)
}

public enum RealtimeVisionModel {
    /// Crops a top-left-origin `content` rectangle from a `1024x664` BGRA `CVPixelBuffer`
    /// and encodes it to JPEG so the model sees only redacted app content.
    public static func encodeCroppedJPEG(pixelBuffer: CVPixelBuffer, content: CGRect, quality: Double = 0.88) -> (data: Data, width: Int, height: Int)? {
        let totalW = CVPixelBufferGetWidth(pixelBuffer)
        let totalH = CVPixelBufferGetHeight(pixelBuffer)
        guard totalW > 0, totalH > 0 else { return nil }
        let ci = CIImage(cvPixelBuffer: pixelBuffer)
        let cropX = max(0, min(CGFloat(totalW) - 1, floor(content.minX)))
        let cropW = max(1, min(CGFloat(totalW) - cropX, floor(content.width)))
        let cropTopY = max(0, min(CGFloat(totalH) - 1, floor(content.minY)))
        let cropH = max(1, min(CGFloat(totalH) - cropTopY, floor(content.height)))
        // CIImage origin is bottom-left.
        let ciRect = CGRect(x: cropX, y: CGFloat(totalH) - cropTopY - cropH, width: cropW, height: cropH)
        let cropped = ci.cropped(to: ciRect)
        let ctx = CIContext(options: [.cacheIntermediates: false])
        guard let cg = ctx.createCGImage(cropped, from: ciRect) else { return nil }
        let out = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(out, UTType.jpeg.identifier as CFString, 1, nil) else { return nil }
        CGImageDestinationAddImage(dest, cg, [kCGImageDestinationLossyCompressionQuality: quality] as CFDictionary)
        guard CGImageDestinationFinalize(dest) else { return nil }
        return (out as Data, Int(cropW), Int(cropH))
    }

    public static func defaultCoordinateSpace(for modelSpec: String) -> RealtimeCoordinateSpace {
        let lower = modelSpec.lowercased()
        if lower.hasPrefix("ollama:") || lower.hasPrefix("gemini") || lower.contains("gemma") || lower.contains("qwen") {
            return .normalized1000
        }
        return .pixels
    }

    /// Parses one single-line command returned by a vision model against a cropped `width x height` image.
    public static func parseResponse(_ text: String, width: Int, height: Int,
                                     coordinateSpace: RealtimeCoordinateSpace = .pixels) -> RealtimeVisionAction {
        let lines = text
            .replacingOccurrences(of: "```", with: "")
            .split(whereSeparator: \.isNewline)
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
        for raw in lines {
            let lower = raw.lowercased()
            if lower.hasPrefix("done") {
                let tail = String(raw.dropFirst(4)).trimmingCharacters(in: CharacterSet(charactersIn: " :\"'"))
                return .done(summary: tail.isEmpty ? "任务已完成" : tail)
            }
            let parts = raw.split(whereSeparator: { $0.isWhitespace || $0 == "," }).map(String.init)
            if parts.count >= 3, (parts[0].lowercased() == "click" || parts[0].lowercased() == "double") {
                let xStr = parts[1].trimmingCharacters(in: CharacterSet(charactersIn: ",()[]"))
                let yStr = parts[2].trimmingCharacters(in: CharacterSet(charactersIn: ",()[]"))
                if let rx = Double(xStr), let ry = Double(yStr), rx.isFinite, ry.isFinite {
                    let mappedX: Double
                    let mappedY: Double
                    switch coordinateSpace {
                    case .pixels:
                        guard rx >= 0, rx < Double(width), ry >= 0, ry < Double(height) else {
                            return .reobserve(reason: "坐标越界：\(raw)")
                        }
                        mappedX = rx
                        mappedY = ry
                    case .normalized1000:
                        guard rx >= 0, rx <= 1000, ry >= 0, ry <= 1000 else {
                            return .reobserve(reason: "归一化坐标越界：\(raw)")
                        }
                        mappedX = min(max(0, rx / 1000.0 * Double(width)), max(0, Double(width) - 0.5))
                        mappedY = min(max(0, ry / 1000.0 * Double(height)), max(0, Double(height) - 0.5))
                    }
                    if parts[0].lowercased() == "double" {
                        return .doubleClick(x: mappedX, y: mappedY, raw: raw)
                    }
                    return .click(x: mappedX, y: mappedY, raw: raw)
                }
                return .reobserve(reason: "无法解析坐标：\(raw)")
            }
        }
        return .reobserve(reason: "无法解析模型输出：\(text.prefix(120))")
    }

    public static func requestDecision(modelSpec: String,
                                       task: String,
                                       historyNotes: [String],
                                       jpegData: Data,
                                       width: Int,
                                       height: Int,
                                       coordinateSpace: RealtimeCoordinateSpace? = nil,
                                       apiKeyProvider: ((String) -> String?)? = nil,
                                       timeoutSeconds: TimeInterval = 45) -> Result<String, NSError> {
        let parts = modelSpec.split(separator: ":", maxSplits: 1).map(String.init)
        let vendor = (parts.first ?? "fake").lowercased()
        let model = parts.count > 1 ? parts[1] : ""

        let env = ProcessInfo.processInfo.environment
        let endpoint: URL
        var headers: [String: String] = ["Content-Type": "application/json"]
        var bodyObj: [String: Any] = [
            "model": model.isEmpty ? "gpt-4o" : model,
            "stream": false,
        ]
        if vendor == "ollama" {
            let base = (env["OLLAMA_HOST"] ?? "http://127.0.0.1:11434/v1").trimmingCharacters(in: CharacterSet(charactersIn: "/"))
            let chatURL = base.hasSuffix("/v1") ? "\(base)/chat/completions" : "\(base)/v1/chat/completions"
            guard let u = URL(string: chatURL) else {
                return .failure(NSError(domain: "RealtimeVision", code: 2, userInfo: [NSLocalizedDescriptionKey: "Ollama 地址无效"]))
            }
            endpoint = u
            bodyObj["model"] = model.isEmpty ? "gemma4:12b" : model
            bodyObj["think"] = false
            bodyObj["reasoning_effort"] = "none"
            bodyObj["temperature"] = 0.1
            bodyObj["max_tokens"] = 128
        } else if vendor == "openai" || vendor == "openai-compatible" || vendor == "openrouter" || vendor == "deepseek" {
            let defaultBase: String
            let keyEnv: String
            switch vendor {
            case "openrouter": defaultBase = "https://openrouter.ai/api/v1"; keyEnv = "OPENROUTER_API_KEY"
            case "deepseek": defaultBase = "https://api.deepseek.com/v1"; keyEnv = "DEEPSEEK_API_KEY"
            default: defaultBase = "https://api.openai.com/v1"; keyEnv = "OPENAI_API_KEY"
            }
            let base = (env["EX_C_USE_BASE_URL"] ?? env["OPENAI_BASE_URL"] ?? defaultBase)
                .trimmingCharacters(in: CharacterSet(charactersIn: "/"))
            guard let u = URL(string: "\(base)/chat/completions") else {
                return .failure(NSError(domain: "RealtimeVision", code: 3, userInfo: [NSLocalizedDescriptionKey: "模型服务地址无效"]))
            }
            endpoint = u
            if let key = env[keyEnv], !key.isEmpty {
                headers["Authorization"] = "Bearer \(key)"
            } else if let key = apiKeyProvider?(keyEnv), !key.isEmpty {
                headers["Authorization"] = "Bearer \(key)"
            } else if vendor != "openai-compatible" {
                return .failure(NSError(domain: "RealtimeVision", code: 4, userInfo: [NSLocalizedDescriptionKey: "缺少 \(keyEnv) 凭据"]))
            }
            let lowerModel = (bodyObj["model"] as? String ?? "").lowercased()
            let stem = lowerModel.split(separator: "/").last.map(String.init) ?? lowerModel
            let strictNew = stem.hasPrefix("gpt-5") || stem.hasPrefix("gpt-6") ||
                stem.hasPrefix("o1") || stem.hasPrefix("o3") || stem.hasPrefix("o4")
            if vendor == "openai" || strictNew {
                bodyObj["max_completion_tokens"] = strictNew ? 1536 : 128
            } else {
                bodyObj["max_tokens"] = 128
            }
            if !strictNew {
                bodyObj["temperature"] = 0.1
            }
        } else {
            return .failure(NSError(domain: "RealtimeVision", code: 5, userInfo: [NSLocalizedDescriptionKey: "不支持实时视觉模型提供方：\(vendor)"]))
        }

        let coordMode = coordinateSpace ?? defaultCoordinateSpace(for: modelSpec)
        let coordRule: String
        let sizeDesc: String
        switch coordMode {
        case .pixels:
            coordRule = "像素点击指令（必须落在 \(width)x\(height) 内，左上角原点 (0, 0)，瞄准当前需要激活操作的按钮或目标中心）"
            sizeDesc = "图片尺寸：\(width)x\(height) 像素。"
        case .normalized1000:
            coordRule = "0~1000 归一化比例坐标指令（左上角 (0, 0)，右下角 (1000, 1000)，X 为横向 0..1000、Y 为纵向 0..1000，瞄准当前需要点击的按钮正中心）"
            sizeDesc = "坐标系：0..1000 归一化比例坐标（图像宽 \(width)x 高 \(height)）。"
        }

        let sysPrompt = """
        你是 Ex C-use（ECU）实时桌面操作视觉控制器。
        当前画面为单一授权共享窗口，图像分辨率宽 \(width) 像素、高 \(height) 像素，左上角原点 (0, 0)。
        要求：
        1. 严格依据「当前最新画面」判断进度，切勿猜想或重复已完成步骤。
        2. 若画面已清晰显示用户要求的所有步骤均已完成，仅回复一行：DONE "已完成说明"
        3. 若尚需继续，仅回复**一行**\(coordRule)：
           click X Y
           或 double X Y
        4. 不要输出任何解释文字、代码块或多余标点。
        """
        var userText = "任务目标：\(task)\n\(sizeDesc)"
        if !historyNotes.isEmpty {
            userText += "\n历史执行反馈（请结合最新截图核实效果）：\n" + historyNotes.suffix(6).joined(separator: "\n")
        }
        let b64 = jpegData.base64EncodedString()
        bodyObj["messages"] = [
            ["role": "system", "content": sysPrompt],
            ["role": "user", "content": [
                ["type": "image_url", "image_url": ["url": "data:image/jpeg;base64,\(b64)", "detail": "high"]],
                ["type": "text", "text": userText],
            ]],
        ]

        let cfg = URLSessionConfiguration.ephemeral
        cfg.timeoutIntervalForRequest = timeoutSeconds
        cfg.timeoutIntervalForResource = timeoutSeconds
        let session = URLSession(configuration: cfg)
        defer { session.invalidateAndCancel() }

        for attempt in 0..<3 {
            var req = URLRequest(url: endpoint)
            req.httpMethod = "POST"
            for (k, v) in headers { req.setValue(v, forHTTPHeaderField: k) }
            req.httpBody = try? JSONSerialization.data(withJSONObject: bodyObj)

            let sem = DispatchSemaphore(value: 0)
            var outData: Data?
            var outStatus = 0
            var outErr: NSError?
            session.dataTask(with: req) { data, resp, err in
                outData = data
                outStatus = (resp as? HTTPURLResponse)?.statusCode ?? 0
                outErr = err as NSError?
                sem.signal()
            }.resume()
            if sem.wait(timeout: .now() + timeoutSeconds) == .timedOut {
                return .failure(NSError(domain: "RealtimeVision", code: 408, userInfo: [NSLocalizedDescriptionKey: "模型请求超时"]))
            }
            if let outErr { return .failure(outErr) }
            let rawText = outData.map { String(decoding: $0, as: UTF8.self) } ?? ""
            if outStatus == 400 && attempt < 2 {
                var retried = false
                if rawText.contains("max_completion_tokens"), bodyObj["max_tokens"] != nil {
                    bodyObj.removeValue(forKey: "max_tokens")
                    bodyObj["max_completion_tokens"] = 512
                    retried = true
                }
                if rawText.contains("temperature"), bodyObj["temperature"] != nil {
                    bodyObj.removeValue(forKey: "temperature")
                    retried = true
                }
                if retried { continue }
            }
            guard (200..<300).contains(outStatus), let outData,
                  let json = try? JSONSerialization.jsonObject(with: outData) as? [String: Any],
                  let choices = json["choices"] as? [[String: Any]],
                  let msg = choices.first?["message"] as? [String: Any],
                  let content = msg["content"] as? String else {
                return .failure(NSError(domain: "RealtimeVision", code: outStatus,
                                        userInfo: [NSLocalizedDescriptionKey: "HTTP \(outStatus): \(rawText.prefix(220))"]))
            }
            return .success(content.trimmingCharacters(in: .whitespacesAndNewlines))
        }
        return .failure(NSError(domain: "RealtimeVision", code: 500, userInfo: [NSLocalizedDescriptionKey: "重试后仍失败"]))
    }
}

#if canImport(ECUWebRTC)
public final class RealtimeVideoAgent: @unchecked Sendable {
    public struct MatchedObservation: @unchecked Sendable {
        public let frame: UInt32
        public let content: CGRect
        public let pixels: CVPixelBuffer
        public let decodedAtNs: UInt64
    }

    private let receiver: LocalVideoReceiver
    private let lock = NSLock()
    private var epoch: String?
    private var controlReady = false
    private var metadata: [UInt32: CGRect] = [:]
    private var matchedPixels: [UInt32: (pixels: CVPixelBuffer, decodedAtNs: UInt64)] = [:]
    private var results: [Int: (ok: Bool, status: String, receivedAtNs: UInt64)] = [:]
    private let stateSignal = DispatchSemaphore(value: 0)
    private var ended = false
    private var cancelled = false

    public var onVisibleMilestone: (() -> UInt64?)?
    public var onDroppedFramesCount: (() -> Int)?
    public var onProgress: (@Sendable (String) -> Void)?

    public func cancel() {
        lock.withLock {
            cancelled = true
            ended = true
        }
        stateSignal.signal()
    }

    public init(receiver: LocalVideoReceiver) {
        self.receiver = receiver
        receiver.onMessage = { [weak self] data in self?.handleMessage(data) }
        receiver.onMatchedVideo = { [weak self] seq, pb in self?.handleMatchedPixels(seq, pb) }
        receiver.onEnded = { [weak self] in
            guard let self else { return }
            self.lock.withLock { self.ended = true }
            self.stateSignal.signal()
        }
    }

    private func handleMessage(_ data: Data) {
        guard let json = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let type = json["type"] as? String else { return }
        let nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        var shouldSignal = false
        lock.withLock {
            switch type {
            case "ready":
                if json["control"] as? Bool == true, let ep = json["session_epoch"] as? String {
                    self.epoch = ep
                    self.controlReady = true
                    shouldSignal = true
                }
            case "frame":
                if let fNum = json["frame"] as? NSNumber,
                   let arr = json["content"] as? [Double], arr.count == 4 {
                    let f = fNum.uint32Value
                    self.metadata[f] = CGRect(x: arr[0], y: arr[1], width: arr[2], height: arr[3])
                    if self.metadata.count > 128, let oldest = self.metadata.keys.min() {
                        self.metadata[oldest] = nil
                    }
                    if self.matchedPixels[f] != nil { shouldSignal = true }
                }
            case "result":
                if let id = json["id"] as? Int, let ok = json["ok"] as? Bool {
                    let st = (json["status"] as? String) ?? ""
                    self.results[id] = (ok, st, nowNs)
                    shouldSignal = true
                }
            default:
                break
            }
        }
        if shouldSignal { stateSignal.signal() }
    }

    private func handleMatchedPixels(_ seq: UInt32, _ pb: CVPixelBuffer) {
        let nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        let hasMeta = lock.withLock { () -> Bool in
            matchedPixels[seq] = (pb, nowNs)
            if matchedPixels.count > 64, let oldest = matchedPixels.keys.min() {
                matchedPixels[oldest] = nil
            }
            return metadata[seq] != nil
        }
        if hasMeta { stateSignal.signal() }
    }

    private func waitControlReady(timeout: TimeInterval) -> String? {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if let ep = lock.withLock({ controlReady ? epoch : nil }) { return ep }
            if lock.withLock({ ended }) { return nil }
            _ = stateSignal.wait(timeout: .now() + 0.05)
        }
        return nil
    }

    private func waitObservation(afterFrame: UInt32, timeout: TimeInterval) -> MatchedObservation? {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if let obs = lock.withLock({ () -> MatchedObservation? in
                let matched = Set(metadata.keys).intersection(matchedPixels.keys).filter { $0 > afterFrame }
                guard let best = matched.max(), let rect = metadata[best], let px = matchedPixels[best] else { return nil }
                return MatchedObservation(frame: best, content: rect, pixels: px.pixels, decodedAtNs: px.decodedAtNs)
            }) {
                return obs
            }
            if lock.withLock({ ended }) { return nil }
            _ = stateSignal.wait(timeout: .now() + 0.04)
        }
        return nil
    }

    private func waitResult(id: Int, timeout: TimeInterval) -> (ok: Bool, status: String, receivedAtNs: UInt64)? {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if let res = lock.withLock({ results[id] }) { return res }
            if lock.withLock({ ended }) { return nil }
            _ = stateSignal.wait(timeout: .now() + 0.03)
        }
        return nil
    }

    private func currentMaxMatchedFrame() -> UInt32 {
        lock.withLock {
            Set(metadata.keys).intersection(matchedPixels.keys).max() ?? 0
        }
    }

    public func run(modelSpec: String,
                    task: String,
                    maxSteps: Int = 8,
                    expectMinActions: Int = 1,
                    coordinateSpace: RealtimeCoordinateSpace? = nil,
                    apiKeyProvider: ((String) -> String?)? = nil,
                    scriptedDecision: ((MatchedObservation, Int) -> RealtimeVisionAction)? = nil) -> RealtimeVisionRunReport {
        let activeCoordSpace = coordinateSpace ?? RealtimeVisionModel.defaultCoordinateSpace(for: modelSpec)
        let submitNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        guard let epoch = waitControlReady(timeout: 20) else {
            let wasCancelled = lock.withLock { cancelled }
            return RealtimeVisionRunReport(model: modelSpec, task: task, taskSucceeded: false,
                                           executorReceiptsAllOK: false, modelVerifiedDone: false,
                                           actionsExecuted: 0, summary: wasCancelled ? "已停止" : "实时控制通道未就绪",
                                           submitToFirstActionMs: nil, submitToFirstVisibleMs: nil,
                                           taskTotalMs: Double(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - submitNs) / 1e6,
                                           adjacentActionGapsMs: [], steps: [], notes: [],
                                           staleRejections: 0, droppedVideoFrames: onDroppedFramesCount?() ?? 0,
                                           error: wasCancelled ? "cancelled" : "not_ready")
        }

        onProgress?("实时通道已连接，等待共享画面首帧")
        var stepMetrics: [RealtimeVisionStepMetric] = []
        var historyNotes: [String] = []
        var actionTimesNs: [UInt64] = []
        var afterFrame: UInt32 = 0
        var nextActionID = 1
        var verifiedDone = false
        var allReceiptsOK = true
        var doneSummary = ""
        var errMsg: String?
        var nextObs: MatchedObservation?
        var staleCount = 0

        for round in 1...max(1, maxSteps) {
            if lock.withLock({ cancelled }) {
                errMsg = "cancelled"
                break
            }
            let obs: MatchedObservation
            if let carried = nextObs {
                obs = carried
                nextObs = nil
            } else {
                guard let waited = waitObservation(afterFrame: afterFrame, timeout: 10) else {
                    errMsg = lock.withLock({ cancelled }) ? "cancelled" : "等待解码与元数据匹配的画面超时"
                    break
                }
                obs = waited
            }
            guard let cropped = RealtimeVisionModel.encodeCroppedJPEG(pixelBuffer: obs.pixels, content: obs.content) else {
                errMsg = "裁剪编码解码帧失败"
                break
            }

            onProgress?("第 \(round) 轮 · 正在分析帧 #\(obs.frame)")
            let inferStartNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
            let decision: RealtimeVisionAction
            var rawModelOutput = ""
            if let scriptedDecision {
                decision = scriptedDecision(obs, round)
                rawModelOutput = "scripted:\(decision)"
            } else {
                switch RealtimeVisionModel.requestDecision(modelSpec: modelSpec, task: task, historyNotes: historyNotes,
                                                           jpegData: cropped.data, width: cropped.width, height: cropped.height,
                                                           coordinateSpace: activeCoordSpace, apiKeyProvider: apiKeyProvider) {
                case .success(let text):
                    rawModelOutput = text
                    decision = RealtimeVisionModel.parseResponse(text, width: cropped.width, height: cropped.height,
                                                                 coordinateSpace: activeCoordSpace)
                case .failure(let err):
                    errMsg = err.localizedDescription
                    rawModelOutput = errMsg ?? ""
                    decision = .reobserve(reason: err.localizedDescription)
                }
            }
            let inferEndNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
            let modelMs = Double(inferEndNs - inferStartNs) / 1e6
            if errMsg != nil {
                historyNotes.append("第 \(round) 轮（帧 \(obs.frame), \(cropped.width)x\(cropped.height)）错误：\(rawModelOutput)")
                break
            }

            switch decision {
            case .done(let summary):
                if stepMetrics.count >= expectMinActions {
                    verifiedDone = true
                    doneSummary = summary
                    historyNotes.append("第 \(round) 轮（帧 \(obs.frame), \(cropped.width)x\(cropped.height)）模型确认完成：\(rawModelOutput)")
                } else {
                    historyNotes.append("第 \(round) 轮（帧 \(obs.frame), \(cropped.width)x\(cropped.height)）过早回复 \(rawModelOutput)，尚不足 \(expectMinActions) 步有效操作，请查看最新画面继续。")
                    afterFrame = obs.frame
                    continue
                }
            case .reobserve(let reason):
                historyNotes.append("第 \(round) 轮（帧 \(obs.frame), \(cropped.width)x\(cropped.height)）模型输出「\(rawModelOutput)」未触发点击（\(reason)）")
                afterFrame = obs.frame
                continue
            case .click(let rx, let ry, let raw), .doubleClick(let rx, let ry, let raw):
                let isDouble = { if case .doubleClick = decision { return true }; return false }()
                let px = obs.content.minX + rx
                let py = obs.content.minY + ry
                let actionID = nextActionID
                nextActionID += 1
                let reqObj: [String: Any] = [
                    "type": "action",
                    "session_epoch": epoch,
                    "id": actionID,
                    "frame": obs.frame,
                    "steps": [[
                        "kind": isDouble ? "double" : "click",
                        "points": [["x": px, "y": py]],
                    ]],
                ]
                guard let reqData = try? JSONSerialization.data(withJSONObject: reqObj) else {
                    errMsg = "序列化控制消息失败"
                    break
                }
                let actionSentNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
                guard receiver.send(reqData) else {
                    errMsg = "DataChannel 发送控制消息失败"
                    allReceiptsOK = false
                    break
                }
                guard let reply = waitResult(id: actionID, timeout: 12) else {
                    errMsg = "等待动作 \(actionID) 回执超时"
                    allReceiptsOK = false
                    break
                }
                let receiptMs = Double(reply.receivedAtNs - actionSentNs) / 1e6
                let boundaryFrame = max(obs.frame, currentMaxMatchedFrame())
                // Wait strictly for a post-receipt H.264 frame so subsequent observation reflects the acted state.
                let postObs = waitObservation(afterFrame: boundaryFrame, timeout: 4.0)
                let postMs = postObs.map { Double($0.decodedAtNs - actionSentNs) / 1e6 }

                let isStale = !reply.ok && (reply.status == "stale_frame" || reply.status == "stale_or_blocked")
                if isStale {
                    staleCount += 1
                    historyNotes.append("第 \(round) 轮（帧 \(obs.frame)）画面已过期（\(reply.status)），重新观察最新画面")
                    onProgress?("第 \(round) 轮 · 画面已变动，重新观察最新帧")
                    afterFrame = postObs?.frame ?? boundaryFrame
                    nextObs = postObs
                    if staleCount > 4 {
                        allReceiptsOK = false
                        errMsg = "连续过时帧拒绝超过上限：\(reply.status)"
                    }
                    continue
                }

                if !reply.ok { allReceiptsOK = false }
                actionTimesNs.append(actionSentNs)
                stepMetrics.append(RealtimeVisionStepMetric(
                    step: stepMetrics.count + 1,
                    frame: obs.frame,
                    command: raw,
                    x: px,
                    y: py,
                    frameToModelMs: modelMs,
                    actionToReceiptMs: receiptMs,
                    actionToPostFrameMs: postMs,
                    executorReceiptOK: reply.ok,
                    receiptStatus: reply.status
                ))
                historyNotes.append("执行第 \(stepMetrics.count) 步（基于帧 \(obs.frame)）\(raw) -> 回执 \(reply.ok ? "ok" : "fail"):\(reply.status)")
                onProgress?("已执行第 \(stepMetrics.count) 步（\(raw)），正在核对新画面")
                afterFrame = postObs?.frame ?? boundaryFrame
                nextObs = postObs
                if !reply.ok {
                    errMsg = "动作 \(actionID) 被拒绝或未确认：\(reply.status)"
                }
            }

            if verifiedDone || errMsg != nil { break }
        }

        let endNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
        let firstActionMs = actionTimesNs.first.map { Double($0 - submitNs) / 1e6 }
        let firstVisibleMs = onVisibleMilestone?().map { Double($0 - submitNs) / 1e6 }
        var gaps: [Double] = []
        if actionTimesNs.count >= 2 {
            for idx in 1..<actionTimesNs.count {
                gaps.append(Double(actionTimesNs[idx] - actionTimesNs[idx - 1]) / 1e6)
            }
        }
        let succeeded = allReceiptsOK && verifiedDone && stepMetrics.count >= expectMinActions && errMsg == nil
        return RealtimeVisionRunReport(
            model: modelSpec,
            task: task,
            taskSucceeded: succeeded,
            executorReceiptsAllOK: allReceiptsOK,
            modelVerifiedDone: verifiedDone,
            actionsExecuted: stepMetrics.count,
            summary: doneSummary.isEmpty ? (errMsg ?? "未确认完成") : doneSummary,
            submitToFirstActionMs: firstActionMs,
            submitToFirstVisibleMs: firstVisibleMs,
            taskTotalMs: Double(endNs - submitNs) / 1e6,
            adjacentActionGapsMs: gaps,
            steps: stepMetrics,
            notes: historyNotes,
            staleRejections: staleCount,
            droppedVideoFrames: onDroppedFramesCount?() ?? 0,
            error: errMsg
        )
    }
}
#endif

/// Build-independent facade used by the desktop UI (`ArchiveApp`) to drive
/// WebRTC single-app visual control without directly linking `ECUWebRTC`.
public final class RealtimeVisualBridge: @unchecked Sendable {
    public static var isAvailable: Bool {
        #if canImport(ECUWebRTC)
        true
        #else
        false
        #endif
    }

    private let lock = NSLock()
    #if canImport(ECUWebRTC)
    private let receiver: LocalVideoReceiver
    private let agent: RealtimeVideoAgent
    #endif
    private var started = false
    private var listeningURL: URL?

    public init?() {
        #if canImport(ECUWebRTC)
        guard let receiver = LocalVideoReceiver() else { return nil }
        self.receiver = receiver
        self.agent = RealtimeVideoAgent(receiver: receiver)
        #else
        return nil
        #endif
    }

    public func startListening(timeout: TimeInterval = 5.0) -> URL? {
        #if canImport(ECUWebRTC)
        if let existing = lock.withLock({ started ? listeningURL : nil }) { return existing }
        let sem = DispatchSemaphore(value: 0)
        receiver.onListening = { [weak self] url in
            self?.lock.withLock { self?.listeningURL = url }
            sem.signal()
        }
        lock.withLock { started = true }
        receiver.start()
        _ = sem.wait(timeout: .now() + timeout)
        return lock.withLock { listeningURL }
        #else
        return nil
        #endif
    }

    public func runTask(modelSpec: String,
                        task: String,
                        maxSteps: Int = 10,
                        expectMinActions: Int = 1,
                        coordinateSpace: RealtimeCoordinateSpace? = nil,
                        apiKeyProvider: (@Sendable (String) -> String?)? = nil,
                        onProgress: (@Sendable (String) -> Void)? = nil,
                        completion: @escaping @Sendable (RealtimeVisionRunReport) -> Void) {
        #if canImport(ECUWebRTC)
        agent.onProgress = onProgress
        DispatchQueue.global(qos: .userInitiated).async { [self] in
            let report = agent.run(modelSpec: modelSpec, task: task, maxSteps: maxSteps,
                                   expectMinActions: expectMinActions,
                                   coordinateSpace: coordinateSpace,
                                   apiKeyProvider: apiKeyProvider)
            receiver.stop()
            completion(report)
        }
        #endif
    }

    public func cancel() {
        #if canImport(ECUWebRTC)
        agent.cancel()
        receiver.stop()
        #endif
    }
}
