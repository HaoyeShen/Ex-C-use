import Testing
@testable import ArchiveCore

@Suite struct CompanionNoticeTests {
    @Test func shortLinesFitTheOverlayAndNeverCutAWord() {
        let long = "Task failed: ProviderError: HTTP 429 from generativelanguage.googleapis.com: RESOURCE_EXHAUSTED"
        let fit = CompanionNotice.fit(long)
        #expect(fit.count <= 40)
        #expect(fit == "Task failed: ProviderError: HTTP 429…")
        #expect(CompanionNotice.fit("Blocked for safety") == "Blocked for safety")  // short text is kept
        #expect(CompanionNotice.fit("two\nlines   and  spaces") == "two lines and spaces")
        #expect(CompanionNotice.fit(String(repeating: "x", count: 60)).count == 40)  // one long word
        #expect(CompanionNotice.fit("Stopped because the window closed, and then something else") == "Stopped because the window closed, and…")
        #expect(CompanionNotice.fit("Stopped because the window had closed, then more") == "Stopped because the window had closed…")  // no dangling comma
    }

    @Test func everyErrorSaysWhatHappenedInFortyCharacters() {
        let long = String(repeating: "detail ", count: 30)
        for code in ["timeout", "stuck", "max_turns", "unverified", "instant", "insert", "agent_acting", "acting_lock", "audio", "audio_busy",
                     "audio_empty", "capture_start", "task", "error", "something_new"] {
            let n = CompanionNotice.error(code: code, message: long)
            #expect(n.short.count <= CompanionNotice.limit, "\(code): \(n.short)")
            #expect(!n.short.isEmpty && n.full == long.trimmingCharacters(in: .whitespaces))
        }
    }

    @Test func aLongModelErrorGetsAPlainLineAndTheCardKeepsTheReason() {
        let quota = "Task failed: ProviderError: HTTP 429 from api.example.com: rate limit reached for requests"
        #expect(CompanionNotice.error(code: "task", message: quota).short == "The model is busy or out of quota")
        let key = "Task failed: ProviderError: HTTP 401 from api.example.com: invalid api key provided [redacted]"
        let n = CompanionNotice.error(code: "task", message: key)
        #expect(n.short == "The model refused the key" && n.full == key + ". Re-enter the key in Settings > Models.")
        let slow = "Task failed: ProviderError: the Codex turn took longer than 120 s, so it was stopped by Wingpin"
        #expect(CompanionNotice.error(code: "task", message: slow).short == "The model took too long")
    }

    /// A model failure says what to do next.
    @Test func aModelFailureSaysWhatToDoNext() {
        let quota = "Task failed: ProviderError: HTTP 429 from api.example.com: rate limit reached"
        #expect(CompanionNotice.error(code: "task", message: quota).full == quota + ". Wait a minute or pick another model.")
        let net = "Task failed: ConnectError: could not connect to api.example.com"
        #expect(CompanionNotice.error(code: "task", message: net).full.hasSuffix("Check your connection or proxy, then try again."))
        // The brain already leads with the step: not said twice.
        let brain = "Model call failed (gemini): Wait a minute or pick another model. (the model call failed after one retry: HTTP 429)"
        #expect(CompanionNotice.error(code: "task", message: brain).full == brain)
        // A short message gets the step too.
        #expect(CompanionNotice.error(code: "task", message: "HTTP 401").full == "HTTP 401. Re-enter the key in Settings > Models.")
        // Errors that are not about the model keep their words.
        let stopped = "Task exceeded its time limit"
        #expect(CompanionNotice.error(code: "timeout", message: stopped).full == stopped)
        #expect(CompanionNotice.error(code: "task", message: "Blocked for safety").full == "Blocked for safety")
    }

    @Test func aShortErrorIsShownAsItIs() {
        let n = CompanionNotice.error(code: "audio_empty", message: "No audio: hold the talk keys")
        #expect(n.short == "No audio: hold the talk keys" && n.full == n.short)
    }

    @Test func theConnectionNoticesFitAndExplain() {
        let r = CompanionNotice.reconnecting(reason: "The network connection was lost.", attempt: 2, of: 5)
        #expect(r.short == "连接断开，正在重连" && r.short.count <= 40)
        #expect(r.full.contains("The network connection was lost.") && r.full.contains("第 2/5 次"))
        let g = CompanionNotice.gaveUp(reason: "Could not connect to the server.", tries: 5)
        #expect(g.short == "无法连接本地服务" && g.full.contains("重试 5 次后") && g.full.contains("服务配置"))
        #expect(CompanionNotice.reconnected.short == "已恢复连接")
    }

    /// #1237: the label says which setting keeps Live off, whole, for every model.
    @Test func liveRefusedFitsTheLabelForEveryCause() {
        for model in LocalSpeechModel.all.map(Optional.some) + [nil] {
            for whisperServer in [true, false] {
                for language in [ECUInterfaceLanguage.zhHans, .english] {
                    let n = ECUL10n.withLanguage(language) {
                        CompanionNotice.liveRefused(model: model, whisperServer: whisperServer)
                    }
                    #expect(n.short.count <= CompanionNotice.limit && !n.short.hasSuffix("…"))
                    #expect(n.full.count <= 200 && !n.full.contains("--stt") && !n.full.contains("config.toml"))
                    #expect(n.full.contains(language == .english ? "Task Model" : "任务模型"))
                    if let model {
                        #expect(n.short.hasPrefix(model.name))
                        #expect(n.full.contains(language == .english ? "disable the offline model" : "停用离线模型"))
                    }
                }
            }
        }
    }

    @Test func retriesBackOffThenStop() {
        let p = ReconnectPolicy()
        #expect((1...5).compactMap { p.delay(before: $0) } == [0.5, 1, 2, 4, 8])
        #expect(p.delay(before: 6) == nil && p.delay(before: 0) == nil && p.tries == 5)
    }
}
