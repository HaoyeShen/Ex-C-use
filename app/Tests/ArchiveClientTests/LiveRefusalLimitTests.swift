import Foundation
import Testing
@testable import ArchiveClient
import ArchiveCore

/// Real client handshake and live setting envelopes, with no socket, device or model.
@Suite @MainActor struct LiveRefusalLimitTests {
    private func client(owner: String? = nil) -> ClientSession {
        var cfg = SessionConfig()
        cfg.inputTap = false
        cfg.mode = .dryRun
        cfg.captureEnabled = false
        cfg.ownerToken = owner
        return ClientSession(config: cfg)
    }

    private func created(_ proof: String? = nil) -> Envelope {
        var data: [String: JSONValue] = ["session": "fixture", "brain": "fixture", "provider": "test"]
        if let proof { data["owner_proof"] = .string(proof) }
        return Envelope(type: EventType.sessionCreated, ts: 0, data: .object(data))
    }

    @Test func changesCoalesceAcrossProofAndResumeWithoutReconnecting() throws {
        let owner = BrainLaunch.newOwnerToken()
        let session = client(owner: owner)
        defer { session.close() }
        var sent: [Envelope] = []
        session.connection.sentTap = { sent.append($0) }
        session.setMaxConsecutiveRefusals(12)
        session.opened()
        let create = try #require(sent.first)
        #expect(create.data["max_consecutive_refusals"]?.double == 12)
        let nonce = try #require(create.data["owner_nonce"]?.string)
        session.setMaxConsecutiveRefusals(4)
        session.setMaxConsecutiveRefusals(3)
        #expect(sent.map(\.type) == [EventType.sessionCreate])
        var observedOnConnect: Double?
        session.events.connected = { _ in
            observedOnConnect = sent.last?.data["max_consecutive_refusals"]?.double
        }
        session.handle(created(BrainLaunch.ownerProof(token: owner, role: .brain, nonce: nonce)))
        #expect(observedOnConnect == 3)
        session.setMaxConsecutiveRefusals(3)
        session.setMaxConsecutiveRefusals(31)
        session.setMaxConsecutiveRefusals(0)
        session.userStop()
        session.setMaxConsecutiveRefusals(2)
        #expect(sent.filter { $0.type == EventType.sessionSettings }.count == 3)
        session.resumeInput()
        let settings = sent.filter { $0.type == EventType.sessionSettings }
        #expect(settings.allSatisfy { $0.session == "fixture" })
        #expect(settings.compactMap { $0.data["max_consecutive_refusals"]?.double } == [3, 30, 8, 2])
        #expect(sent.filter { $0.type == EventType.sessionCreate }.count == 1)
    }

    @Test func unownedAndUnverifiedClientsCannotSendSettings() {
        for owner in [nil, BrainLaunch.newOwnerToken()] {
            let session = client(owner: owner)
            defer { session.close() }
            var settings = 0
            session.connection.sentTap = { if $0.type == EventType.sessionSettings { settings += 1 } }
            session.opened()
            session.setMaxConsecutiveRefusals(7)
            session.handle(created())
            session.setMaxConsecutiveRefusals(3)
            #expect(session.brainVerified == (owner == nil))
            #expect(settings == 0)
        }
    }

    @Test func noOwnerSessionBeforeTheClientSendsItsChallenge() {
        let session = client(owner: BrainLaunch.newOwnerToken())
        defer { session.close() }
        session.handle(created())
        #expect(!session.brainVerified && session.sessionID == nil && session.stopped)
    }

    @Test func inFlightStreakReadsTheSameLiveValueAndResetsOnlyOnSuccess() {
        let session = client()
        defer { session.close() }
        var streak = RealtimeStaleCounter(limit: session.refusalLimit)
        #expect(streak.record(ok: false, status: "stale_frame") == .retry)
        session.setMaxConsecutiveRefusals(2)
        #expect(streak.record(ok: true, status: "executed") == .delivered)
        #expect(streak.total == 1 && streak.consecutive == 0)
        #expect(streak.record(ok: false, status: "stale_or_blocked") == .retry)
        session.setMaxConsecutiveRefusals(4)
        #expect(streak.record(ok: false, status: "stale_frame") == .retry)
        session.setMaxConsecutiveRefusals(3)
        #expect(streak.record(ok: false, status: "stale_frame") == .limit(3))
        #expect(streak.total == 4 && streak.consecutive == 3)
    }

    @Test func interruptedOrAmbiguousReceiptsNeverEnterTheRetryLoop() {
        let session = client()
        defer { session.close() }
        session.setMaxConsecutiveRefusals(30)
        for status in ["interrupted", "not_verified", "duplicate", "stale_session", ""] {
            var streak = RealtimeStaleCounter(limit: session.refusalLimit)
            #expect(streak.record(ok: false, status: status) == .unconfirmed)
            #expect(streak.record(ok: true, status: status) == .unconfirmed)
            #expect(streak.total == 0 && streak.consecutive == 0)
        }
    }
}
