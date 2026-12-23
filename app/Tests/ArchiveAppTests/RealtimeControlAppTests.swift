import Foundation
import Testing
@testable import ArchiveApp
@testable import ArchiveClient
@testable import ArchiveCore

@Suite struct RealtimeControlAppTests {
    @Test func testSupportsRealtimeVisionSpecFiltering() {
        #expect(AppState.supportsRealtimeVisionSpec("ollama:gemma4:12b"))
        #expect(AppState.supportsRealtimeVisionSpec("openai:gpt-6.2-sol"))
        #expect(AppState.supportsRealtimeVisionSpec("openrouter:anthropic/claude"))
        #expect(AppState.supportsRealtimeVisionSpec("deepseek:deepseek-chat"))
        #expect(!AppState.supportsRealtimeVisionSpec("fake:demo"))
        #expect(!AppState.supportsRealtimeVisionSpec("archive-external:external"))
        #expect(!AppState.supportsRealtimeVisionSpec("codex:default"))
    }

    @MainActor @Test func testDesktopEntryGatesScreenCaptureNonBackgroundAndMissingDisclosure() {
        let suite = "local.ex-c-use.realtime-app-tests"
        let store = UserDefaults(suiteName: suite)!
        store.removePersistentDomain(forName: suite)
        defer { store.removePersistentDomain(forName: suite) }

        let s = AppState(store: store)
        s.keyIsSaved = { _ in true }
        s.provider = "OpenAI"
        s.model = "gpt-6.2-sol"
        s.captureMode = .app
        s.privateApp = "ControlFixture"
        s.mode = .background
        s.consent = Disclosure.Consent(accepted: Set(s.recipients(includeLive: true)))
        s.readPermissions = { .init(screenRecording: true, accessibility: true, microphone: .allowed) }
        s.recordReadiness = { _ in }

        guard s.supportsRealtimeVisual else {
            // Non-WebRTC build safely reports disabled capability.
            #expect(s.realtimeVisualGateProblem()?.contains("WebRTC") == true)
            return
        }

        // Single-app + background + key saved -> gate passes cleanly.
        #expect(s.realtimeVisualGateProblem() == nil)

        // Whole-screen capture must be refused.
        s.captureMode = .screen
        #expect(s.realtimeVisualGateProblem()?.contains("单个共享应用") == true)
        s.setRealtimeVisual(true)
        #expect(!s.realtimeVisual)
        #expect(s.answerIsProblem)

        // Auto/foreground/dry-run modes must be refused.
        s.captureMode = .app
        s.mode = .dryRun
        #expect(s.realtimeVisualGateProblem()?.contains("后台") == true)

        // MCP provider must be refused.
        s.mode = .background
        s.provider = "MCP"
        #expect(s.realtimeVisualGateProblem()?.contains("不支持直连实时视觉控制") == true)

        // Valid config enables and stop() cleanly resets.
        s.provider = "OpenAI"
        s.model = "gpt-6.2-sol"
        s.setRealtimeVisual(true)
        #expect(s.realtimeVisual)
        s.stop()
        #expect(!s.realtimeVisual)
    }

    @MainActor @Test func testMCPAndPersonalAPICoexistenceAndRealtimeDismiss() {
        let suite = "local.ex-c-use.coexistence-tests"
        let store = UserDefaults(suiteName: suite)!
        store.removePersistentDomain(forName: suite)
        defer { store.removePersistentDomain(forName: suite) }

        let s = AppState(store: store, rehearsal: true)
        s.keyIsSaved = { $0 == "OPENAI_API_KEY" }
        s.provider = "OpenAI"
        s.model = "gpt-6.2-sol"
        #expect(s.personalProvider == "OpenAI" && s.personalModel == "gpt-6.2-sol")

        // Switching primary provider to MCP keeps configured personal API ready.
        s.provider = "MCP"
        #expect(s.activePersonalTaskSpec == "openai:gpt-6.2-sol")
        #expect(s.keyAccountsForBrain.contains("OPENAI_API_KEY"))

        // Gate warning for single-app realtime visual control can be dismissed or hidden completely.
        s.captureMode = .screen
        s.mode = .background
        s.consent = Disclosure.Consent(accepted: Set(s.recipients(includeLive: true)))
        if s.supportsRealtimeVisual {
            s.setRealtimeVisual(true)
            #expect(s.realtimeVisualDetail?.contains("单个共享应用") == true)
            s.dismissRealtimeVisualNotice()
            #expect(s.realtimeVisualDetail == nil && s.answer == nil)
            s.disableRealtimeVisualOption()
            #expect(!s.showRealtimeVisualOption)
        }
    }

    @MainActor @Test func testDisconnectDoesNotLeakRealtimeBannerAndRestartClosesSessionFirst() async throws {
        let state = onboardingState()
        state.provider = "OpenAI"
        state.model = "gpt-6.2-sol"
        state.captureMode = .app
        state.privateApp = "ControlFixture"
        state.mode = .background
        state.consent = Disclosure.Consent(accepted: Set(state.recipients(includeLive: true)))
        state.readPermissions = { .init(screenRecording: true, accessibility: true, microphone: .allowed) }
        state.recordReadiness = { _ in }
        state.autoStartBrain = true
        state.brainURL = "ws://127.0.0.1:18765/v1/session"

        let oldSession = ClientSession(config: SessionConfig())
        let oldTask = URLSession.shared.webSocketTask(with: oldSession.connection.url)
        oldSession.connection.task = oldTask
        state.session = oldSession
        state.wire(oldSession)
        state.status = .connected
        state.realtimeVisual = false
        state.realtimeVisualDetail = nil

        // When realtime visual is off, a disconnect must not show a realtime disconnect banner.
        var restarts = 0
        state.ensureBrain = { _, done in
            restarts += 1
            done(.failed("stop"))
        }
        oldSession.events.disconnected("未能完成该操作。Socket未连接")
        #expect(state.realtimeVisualDetail == nil)
        #expect(!state.realtimeVisual)

        // Reconnecting clears any stale disconnect or stop banner left over from an earlier session.
        let fresh = ClientSession(config: SessionConfig())
        state.session = fresh
        state.wire(fresh)
        state.realtimeVisualDetail = "连接已断开：未能完成该操作。Socket未连接"
        fresh.events.connected(SessionCreated(session: "s2"))
        #expect(state.realtimeVisualDetail == nil)
        state.realtimeVisualDetail = "已停止"
        fresh.events.connected(SessionCreated(session: "s3"))
        #expect(state.realtimeVisualDetail == nil)

        // Settings restart closes the active session before stopping the brain so late ENOTCONN callbacks stay silent.
        let restartTask = URLSession.shared.webSocketTask(with: fresh.connection.url)
        fresh.connection.task = restartTask
        var lateDisconnects = 0
        fresh.events.disconnected = { _ in lateDisconnects += 1 }
        state.brainIsRunning = { true }
        restarts = 0
        state.brainSettingsChanged()
        #expect(state.session == nil)
        #expect(state.status == .connecting)
        #expect(state.brainNote == "正在重启本机服务")
        fresh.connection.closed("未能完成该操作。Socket未连接", from: restartTask)
        try await Task.sleep(nanoseconds: 80_000_000)
        #expect(lateDisconnects == 0)
        #expect(state.realtimeVisualDetail == nil)
        #expect(restarts == 1)
    }
}
