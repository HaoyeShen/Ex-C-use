import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

/// 仅显式启用时使用一次性钥匙串服务和 OpenRouter。只送合成空白画面，无真实输入。
/// EX_C_USE_E2E_KEYS=1 app/scripts/test.sh --filter KeysEndToEndTests
@Suite(.serialized) struct KeysEndToEndTests {
    static let env = ProcessInfo.processInfo.environment
    static var enabled: Bool {
        env["EX_C_USE_E2E_KEYS"] == "1" && !(env["OPENROUTER_API_KEY"] ?? "").isEmpty
    }
    @MainActor
    func dryRun(brain: BrainProcess, port: Int, text: String) async throws {
        var cfg = SessionConfig()
        cfg.brainURL = try #require(URL(string: "ws://127.0.0.1:\(port)/v1/session"))
        let owner = try #require(brain.ownerToken(for: cfg.brainURL))
        cfg.ownerToken = owner
        cfg.mode = .dryRun
        cfg.captureEnabled = false
        cfg.blankFrames = true
        cfg.inputTap = false
        let recording = RecordingPoster()
        let session = ClientSession(config: cfg, recording: recording)
        defer { session.close() }
        var end: String?
        session.events.task = { task in if task.state != "active" { end = task.state } }
        session.connection.onOpen = { [weak session] in session?.opened() }
        session.connection.onEvent = { [weak session] event in session?.handle(event) }
        session.connection.connect()
        for _ in 0..<500 where session.sessionID == nil { try await Task.sleep(for: .milliseconds(10)) }
        try #require(session.sessionID != nil)
        session.sendText(text)
        for _ in 0..<600 where end == nil { try await Task.sleep(for: .milliseconds(100)) }
        #expect(end == "done")
        #expect(recording.log.isEmpty && session.executor.postedCount == 0)
    }

    @MainActor
    @Test(.enabled(if: KeysEndToEndTests.enabled)) func demoThenRealProviderThroughTheKeychain() async throws {
        let key = try #require(Self.env["OPENROUTER_API_KEY"])
        let saved = KeychainStore.service
        KeychainStore.service = "local.ex-c-use.test.\(UUID().uuidString)"
        defer {
            KeychainStore.delete(account: "OPENROUTER_API_KEY")
            KeychainStore.service = saved
        }
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = BrainProcessTests().freePort()
        let live = LiveProviders.appDefault

        // 1. Keyless demo, as a new user's first dry run.
        let demo = BrainProcessTests().ensure(b, port: port, spec: BrainLaunch.spec(provider: "Demo", model: ""),
                                              keys: { KeychainStore.keys(for: BrainLaunch.brainKeyAccounts(provider: "Demo", liveProvider: live)) })
        #expect(demo == .started, "log: \(b.logTail())")
        try await dryRun(brain: b, port: port, text: "模拟一次空白画面任务")

        // 2. The user pastes a key (Onboarding/Settings: KeychainStore.save, then brainSettingsChanged).
        #expect(KeychainStore.save(key, account: "OPENROUTER_API_KEY"))
        let spec = BrainLaunch.spec(provider: "OpenRouter", model: "")
        let real = BrainProcessTests().ensure(b, port: port, spec: spec,
                                              keys: { KeychainStore.keys(for: BrainLaunch.brainKeyAccounts(provider: "OpenRouter", liveProvider: live)) })
        #expect(real == .started && b.spec == spec, "log: \(b.logTail())")
        let received = b.process?.environment?["OPENROUTER_API_KEY"] == key
        try #require(received)
        try await dryRun(brain: b, port: port, text: "这是模拟空白画面。请直接用 done 结束任务。")
        let clean = !b.logTail(bytes: 200_000).contains(key) && !(b.lastCommand?.arguments.contains(key) ?? true)
        #expect(clean)
    }
}
