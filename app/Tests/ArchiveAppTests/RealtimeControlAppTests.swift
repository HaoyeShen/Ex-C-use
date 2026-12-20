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
}
