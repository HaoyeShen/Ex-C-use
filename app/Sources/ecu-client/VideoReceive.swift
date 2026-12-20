#if canImport(ECUWebRTC)
import ArchiveClient
import Foundation

enum VideoReceive {
    static func run() {
        guard let receiver = LocalVideoReceiver() else { fail("无法启动本机视频接收端") }
        receiver.onListening = { url in
            print(url.absoluteString)
            fflush(stdout)
        }
        receiver.onMessage = { bytes in
            print(String(decoding: bytes, as: UTF8.self))
            fflush(stdout)
        }
        receiver.onDecodedSequence = { seq in
            print("{\"type\":\"decoded\",\"frame\":\(seq)}")
            fflush(stdout)
        }
        let firstFrame = DispatchSemaphore(value: 1)
        receiver.onVideo = { _ in
            if firstFrame.wait(timeout: .now()) == .success {
                FileHandle.standardError.write(Data("收到首帧 H.264 视频\n".utf8))
            }
        }
        receiver.onEnded = { exit(0) }
        receiver.start()
        // Optional commands come from the local caller on stdin. This
        // executable has no screen, keyboard, or Accessibility access.
        DispatchQueue.global(qos: .userInitiated).async {
            while let line = readLine() {
                let data = Data(line.utf8)
                if !receiver.send(data) {
                    FileHandle.standardError.write(Data("控制消息未发出（未就绪或已关闭）\n".utf8))
                }
            }
        }
        withExtendedLifetime(receiver) { dispatchMain() }
    }
}

enum VideoAgentCommand {
    static func run(_ args: Args) {
        let model = args.options["model"] ?? "ollama:gemma4:12b"
        let task = args.options["task"] ?? "请依次点击界面中的 Step 1、Step 2、Step 3，并在看到 DONE 3/3 - COMPLETED 后回复 DONE。"
        let minActions = Int(args.options["min-actions"] ?? "3") ?? 3
        let maxSteps = Int(args.options["max-steps"] ?? "10") ?? 10
        let coordSpace = args.options["coords"].flatMap(RealtimeCoordinateSpace.init(rawValue:))
        let reportPath = args.options["report-json"]

        guard let receiver = LocalVideoReceiver() else { fail("无法启动本机视觉控制接收端") }
        let agent = RealtimeVideoAgent(receiver: receiver)
        let listenSem = DispatchSemaphore(value: 0)
        receiver.onListening = { url in
            print(url.absoluteString)
            fflush(stdout)
            listenSem.signal()
        }
        receiver.start()
        defer { receiver.stop() }
        guard listenSem.wait(timeout: .now() + 5) == .success else { fail("本机接收端监听超时") }

        let report = agent.run(modelSpec: model, task: task, maxSteps: maxSteps,
                             expectMinActions: minActions, coordinateSpace: coordSpace)
        writeReport(report, path: reportPath)
        exit(report.taskSucceeded ? 0 : 1)
    }
}

enum VideoLoopbackE2ECommand {
    struct BatchReport: Codable {
        let model: String
        let withHub: Bool
        let samples: Int
        let succeeded: Int
        let reports: [RealtimeVisionRunReport]
    }

    static func run(_ args: Args) {
        let model = args.options["model"] ?? "fake:multistep"
        let task = args.options["task"] ?? "请依次点击界面中的 Step 1、Step 2、Step 3，并在看到 DONE 3/3 - COMPLETED 后回复 DONE。"
        let minActions = Int(args.options["min-actions"] ?? "3") ?? 3
        let maxSteps = Int(args.options["max-steps"] ?? "10") ?? 10
        let samples = max(1, Int(args.options["samples"] ?? "1") ?? 1)
        let noHub = args.flags.contains("no-hub")
        let defaultHub = FileManager.default.currentDirectoryPath + "/cpp/build/ecu-hub"
        let hubPath: String? = noHub ? nil : (args.options["hub"] ?? (FileManager.default.isExecutableFile(atPath: defaultHub) ? defaultHub : nil))
        let coordSpace = args.options["coords"].flatMap(RealtimeCoordinateSpace.init(rawValue:))
        let delayMs = Int(args.options["delay-ms"] ?? "0") ?? 0
        let dropEvery = Int(args.options["drop-every"] ?? "0") ?? 0
        let bitrateKbps = Int32(args.options["bitrate-kbps"] ?? "0") ?? 0
        let resizeStage = args.options["resize-stage"].flatMap(Int.init)
        let reportPath = args.options["report-json"]

        if !noHub && hubPath == nil {
            fail("未找到 ecu-hub 可执行文件（请传入 --hub PATH 或使用 --no-hub）")
        }

        var reports: [RealtimeVisionRunReport] = []
        var succeeded = 0
        for idx in 1...samples {
            do {
                let r = try RealtimeLoopbackHarness.runMultistep(
                    modelSpec: model,
                    task: task,
                    hubPath: hubPath,
                    expectMinActions: minActions,
                    maxSteps: maxSteps,
                    coordinateSpace: coordSpace,
                    simulatedModelDelayMs: delayMs,
                    dropFrameEveryN: dropEvery,
                    bitrateCapBps: bitrateKbps > 0 ? bitrateKbps * 1000 : nil,
                    simulateResizeAtStage: resizeStage
                )
                reports.append(r)
                if r.taskSucceeded { succeeded += 1 }
                let firstVis = r.submitToFirstVisibleMs.map { String(format: "%.2f", $0) } ?? "-"
                FileHandle.standardError.write(Data(
                    String(format: "[%d/%d] ok=%@ receipts=%@ done=%@ steps=%d firstVisible=%@ms total=%.1fms err=%@\n",
                           idx, samples,
                           r.taskSucceeded ? "true" : "false",
                           r.executorReceiptsAllOK ? "true" : "false",
                           r.modelVerifiedDone ? "true" : "false",
                           r.actionsExecuted, firstVis, r.taskTotalMs, r.error ?? "-").utf8
                ))
            } catch {
                fail("回环执行异常：\(error.localizedDescription)")
            }
        }
        let batch = BatchReport(model: model, withHub: hubPath != nil, samples: samples, succeeded: succeeded, reports: reports)
        writeReport(batch, path: reportPath)
        exit(succeeded == samples ? 0 : 1)
    }
}

enum GPTLiveProbeCommand {
    static func run(_ args: Args) {
        let env = ProcessInfo.processInfo.environment
        guard let key = env["OPENAI_API_KEY"], !key.isEmpty else {
            fail("缺少 OPENAI_API_KEY 环境变量（仅从环境变量读取，不记录日志）")
        }
        let duration = Double(args.options["duration"] ?? "5.0") ?? 5.0
        let reportPath = args.options["report-json"]
        let report = GPTLiveProbe.run(apiKey: key, durationSeconds: duration)
        writeReport(report, path: reportPath)
        exit(report.signaledReady ? 0 : 1)
    }
}

private func writeReport<T: Encodable>(_ value: T, path: String?) {
    let enc = JSONEncoder()
    enc.outputFormatting = [.prettyPrinted, .sortedKeys]
    guard let data = try? enc.encode(value) else { return }
    if let path {
        try? data.write(to: URL(fileURLWithPath: path))
    }
    print(String(decoding: data, as: UTF8.self))
    fflush(stdout)
}
#endif
