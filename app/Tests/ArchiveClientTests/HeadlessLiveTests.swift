import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

/// Public #1182: the command-line client starts Live but never opens the
/// microphone, yet its overlay showed Listening. Offline: brain events are
/// handed to the session directly, no socket, no microphone.
@MainActor @Suite struct HeadlessLiveTests {
    func session(sendsMicrophone: Bool) -> ClientSession {
        var cfg = SessionConfig()
        cfg.sendsMicrophone = sendsMicrophone
        return ClientSession(config: cfg, overlay: OverlayController())
    }

    func liveOn(_ s: ClientSession) {
        s.handle(Envelope(type: EventType.liveState, ts: 0, data: ["on": true, "provider": "fake:x"]))
    }

    func label(_ s: ClientSession, _ l: String) {
        s.handle(Envelope(type: EventType.labelUpdated, ts: 0, data: ["label": .string(l)]))
    }

    @Test func lateLiveRepliesDoNotStartOrCancelAnotherStream() throws {
        var config = SessionConfig()
        config.captureEnabled = false
        let s = ClientSession(config: config)
        defer { s.close() }
        s.handle(Envelope(type: EventType.sessionCreated, ts: 0,
                          data: ["session":"test", "voice_local":true, "live_allowed":true]))
        s.startLive(provider: "fake:a")
        let first = try #require(s.liveRequestID)
        s.stopLive()
        func report(_ id: String, _ on: Bool) {
            s.handle(Envelope(type: EventType.liveState, ts: 0, data: ["live_id":.string(id), "on":.bool(on)]))
        }
        report(first, true)
        #expect(s.live == nil)
        s.startLive(provider: "fake:b")
        let second = try #require(s.liveRequestID)
        #expect(first != second)
        report(second, true)
        report(first, false)
        #expect(s.live?.live_id == second)
        s.stopLive()
        #expect(s.live == nil)
        s.userStop()
        s.startLive(provider: "fake:c")
        #expect(s.stopped && s.liveRequestID == nil)
    }

    @Test func liveDeltasAccumulateButFinalAndStopDoNotReplay() {
        let s = session(sendsMicrophone: false)
        liveOn(s)
        func reply(_ text: String, final: Bool = false) {
            s.handle(Envelope(type: EventType.liveTranscript, ts: 0,
                              data: ["role":"agent", "text":.string(text), "final":.bool(final)]))
        }
        reply("第一")
        reply("步")
        #expect(s.overlay?.model.bubble?.text == "第一步")
        reply("第一步完成", final: true)
        #expect(s.overlay?.model.bubble?.text == "第一步完成")
        reply("第二步")
        #expect(s.overlay?.model.bubble?.text == "第二步")
        s.stopLive()
        reply("迟到消息", final: true)
        #expect(s.overlay?.model.bubble?.text != "迟到消息")
    }

    @Test func aClientWithoutAMicrophoneNeverShowsListening() {
        let s = session(sendsMicrophone: false)
        liveOn(s)
        #expect(s.live != nil)  // Live is on
        #expect(s.overlay?.model.state == .idle)
        label(s, "Listening")
        #expect(s.overlay?.model.state == .idle)
        label(s, "Working")  // every other label is shown as before
        #expect(s.overlay?.model.state == .working)
    }

    @Test func theAppWithItsMicrophoneStillShowsListening() {
        let s = session(sendsMicrophone: true)
        liveOn(s)
        #expect(s.overlay?.model.state == .listening)
        label(s, "Thinking")
        label(s, "Listening")
        #expect(s.overlay?.model.state == .listening)
    }

    @Test func onlyListeningIsReplaced() {
        #expect(ClientSession.shownLabel("Listening", microphoneOpen: false) == "Idle")
        #expect(ClientSession.shownLabel("Listening", microphoneOpen: true) == "Listening")
        for other in ["Thinking", "Working", "Paused", "Waiting for you", "Idle"] {
            #expect(ClientSession.shownLabel(other, microphoneOpen: false) == other)
            #expect(ClientSession.shownLabel(other, microphoneOpen: true) == other)
        }
        #expect(SessionConfig().sendsMicrophone)  // the app's default
    }

    /// Even if the app says its mic is open, a client that streams none
    /// never shows Listening.
    @Test func noMicrophoneWinsOverTheAppsAnswer() {
        let s = session(sendsMicrophone: false)
        s.microphoneOpen = { true }
        liveOn(s)
        label(s, "Listening")
        #expect(s.overlay?.model.state == .idle)
    }
}
