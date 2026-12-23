#if canImport(ECUWebRTC)
import Testing
import ArchiveCore
import CoreImage
import CoreVideo
import Foundation
@testable import ArchiveClient

/// No screen, target application, model or real input. The only simulated
/// endpoint is the executor, which acknowledges requests on a local channel.
private final class PairFixture: @unchecked Sendable {
    enum Failure: Error { case setup, transport }
    enum CancelPoint { case duringAnalysis, awaitingReceipt, awaitingFrame, beforeNextDecision }
    let epoch = UUID().uuidString
    let clock = SessionClock()
    let mapping = Mapping(shotW: 1024, shotH: 648,
                          display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 1024, heightPt: 648, scale: 1))
    let image = CIImage(color: .gray).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
    let context = CIContext(options: [.cacheIntermediates: false])
    let renderer = ScreenVideoRenderer()
    let receiver = LocalVideoReceiver()
    var sender: RealtimeVideoSession?
    var agent: RealtimeVideoAgent?
    let lock = NSCondition()
    var url: URL?
    var seenMetadata = Set<UInt32>()
    var seenPixels = Set<UInt32>()
    var requests = [UInt32]()
    // Only the synchronous agent.run callbacks access these fields.
    var selected = [UInt32]()
    var refreshed = 0
    var progressCount = 0
    var failed = false

    func push(_ sequence: UInt32) -> Bool {
        guard let sender, let frame = renderer?.render(image, mapping: mapping, sequence: UInt64(sequence),
                                                        capturedAt: clock.now(), context: context,
                                                        markSequence: true) else { return false }
        sender.feed.submit(frame)
        return true
    }

    func waitForPair(_ number: UInt32) -> Bool {
        let deadline = Date().addingTimeInterval(3)
        lock.lock()
        defer { lock.unlock() }
        while !seenMetadata.contains(number) || !seenPixels.contains(number) {
            if !lock.wait(until: deadline) { return false }
        }
        return true
    }

    func run(status: String, extraFrame: Bool, cancel: CancelPoint? = nil, count: Int = 1) throws -> RealtimeVisionRunReport {
        guard let receiver else { throw Failure.setup }
        let agent = RealtimeVideoAgent(receiver: receiver)
        self.agent = agent
        let listening = DispatchSemaphore(value: 0), ready = DispatchSemaphore(value: 0)
        receiver.onListening = { [weak self] address in
            self?.url = address
            listening.signal()
        }
        let message = receiver.onMessage, pixels = receiver.onMatchedVideo
        receiver.onMessage = { [weak self] data in
            message?(data)
            guard let self, let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  json["session_epoch"] as? String == self.epoch, json["type"] as? String == "frame",
                  let seq = json["frame"] as? UInt32 else { return }
            self.lock.withLock { self.seenMetadata.insert(seq); self.lock.broadcast() }
        }
        receiver.onMatchedVideo = { [weak self] seq, frame in
            pixels?(seq, frame)
            guard let self else { return }
            self.lock.withLock { self.seenPixels.insert(seq); self.lock.broadcast() }
        }
        receiver.start()
        defer { receiver.stop() }
        guard listening.wait(timeout: .now() + 5) == .success, let url else { throw Failure.transport }
        sender = RealtimeVideoSession(epoch: epoch, receiver: .local(url), clock: clock,
                                      allowControl: true, onEvent: { [weak self] event in
            guard let self else { return }
            switch event {
            case .ready: ready.signal()
            case .action(let request, _):
                self.lock.withLock { self.requests.append(UInt32(request.frame)) }
                if cancel == .awaitingReceipt { self.agent?.cancel(); return }
                let ok = status == "executed"
                if ok { self.sender?.noteExecutedCommand(epoch: self.epoch) }
                guard self.sender?.complete(request.id, ok: ok, status: status) != nil else { return }
                if cancel == .awaitingFrame { self.agent?.cancel(); return }
                if status != "interrupted" { _ = self.push(UInt32(request.id * 2)) }
            default: break
            }
        })
        guard let sender else { throw Failure.setup }
        sender.start()
        defer { sender.stop(.user) }
        guard ready.wait(timeout: .now() + 10) == .success, sender.controlReady(),
              push(1), waitForPair(1) else { throw Failure.transport }

        agent.onProgress = { [weak self] _ in
            guard let self else { return }
            self.progressCount += 1
            if cancel == .duringAnalysis && self.progressCount == 2 { self.agent?.cancel(); return }
            guard self.selected.count > self.refreshed else { return }
            self.refreshed += 1
            if cancel == .beforeNextDecision { self.agent?.cancel(); return }
            if extraFrame {
                // A second complete pair becomes available between recording
                // action-to-first-frame latency and starting the next decision.
                let newer = UInt32(self.refreshed * 2 + 1)
                if !self.push(newer) || !self.waitForPair(newer) { self.failed = true }
            }
        }
        return agent.run(modelSpec: "scripted", task: "fixture", maxSteps: count + 1,
                         expectMinActions: status == "stale_frame" ? 0 : count, scriptedDecision: { obs, round in
            self.selected.append(obs.frame)
            if round > count { return .done(summary: "done") }
            return .click(x: 20, y: 20, raw: "click")
        })
    }
}

@Suite(.serialized)
struct RealtimeReobserveTests {
    @MainActor @Test func onlyAuthorizedStaleMappingsCanRefresh() {
        var config = SessionConfig()
        config.captureEnabled = false
        config.inputTap = false
        let recorder = RecordingPoster()
        let session = ClientSession(config: config, recording: recorder)
        let map = Mapping(shotW: 1024, shotH: 648,
                          display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 1024, heightPt: 648, scale: 1))
        let moved = Mapping(shotW: 1024, shotH: 648,
                            display: DisplayGeometry(id: 1, x: 5, y: 0, widthPt: 1024, heightPt: 648, scale: 1))
        let reference = RealtimeVideoSession.Reference(sequence: 3, jpegSequence: 7, capturedAt: 2,
                                                      content: CGRect(x: 0, y: 0, width: 1024, height: 648),
                                                      mapping: map)
        func gate(_ now: Double = 3, authorized: Bool = true) -> ClientSession.RealtimeAdmission {
            session.realtimeAdmission(reference, authorized: authorized, now: now, maxAge: 2)
        }
        session.lastFrameSeq = 8
        session.frames = [7: map, 8: map]
        #expect(gate() == .send(7))
        #expect(gate(4.01) == .reobserve)
        #expect(gate(1.9) == .reobserve)
        session.frames[8] = moved
        #expect(gate() == .reobserve)
        #expect(gate(authorized: false) == .interrupted)
        session.frames[7] = nil
        #expect(gate() == .reobserve)
        session.framesHeld = (.noAccess, 3)
        #expect(gate() == .interrupted)
        session.framesHeld = nil
        session.userStop()
        #expect(gate() == .interrupted)
        #expect(recorder.log.isEmpty)
    }

    @Test(arguments: ["executed", "stale_frame"])
    func latestPairedFrameWinsWithoutReplayingTheOldAction(_ status: String) throws {
        let fixture = PairFixture()
        let report = try fixture.run(status: status, extraFrame: true)
        #expect(!fixture.failed)
        #expect(fixture.selected == [1, 3])
        #expect(fixture.lock.withLock { fixture.requests } == [1])
        #expect(report.modelVerifiedDone && report.taskSucceeded)
        #expect(report.staleRejections == (status == "stale_frame" ? 1 : 0))
    }

    @Test func staticTargetDoesNotNeedAnotherSample() throws {
        let fixture = PairFixture()
        let report = try fixture.run(status: "executed", extraFrame: false)
        #expect(report.taskSucceeded)
        #expect(fixture.selected == [1, 2])
    }

    // Exercise more than twice the renderer pool capacity inside one
    // synchronous run. A retained source surface used to stall action eight.
    @Test func longSessionRecyclesBoundedPixelBuffers() throws {
        let fixture = PairFixture()
        let report = try fixture.run(status: "executed", extraFrame: false, count: 16)
        #expect(report.taskSucceeded && report.actionsExecuted == 16)
        #expect(report.steps.allSatisfy { $0.actionToPostFrameMs != nil })
        #expect(fixture.selected.count == 17 && fixture.selected.last == 32)
    }

    @Test func permissionLossAndLocalStopNeverAllowAnotherDecision() throws {
        let blocked = PairFixture()
        let rejection = try blocked.run(status: "interrupted", extraFrame: false)
        #expect(!rejection.taskSucceeded && !rejection.executorReceiptsAllOK)
        #expect(rejection.staleRejections == 0 && blocked.selected == [1])
        for point in [PairFixture.CancelPoint.duringAnalysis, .awaitingReceipt, .awaitingFrame, .beforeNextDecision] {
            let cancelled = PairFixture()
            let stop = try cancelled.run(status: "executed", extraFrame: false, cancel: point)
            #expect(!stop.taskSucceeded && stop.error == "cancelled")
            #expect(cancelled.selected.count == (point == .duringAnalysis ? 0 : 1))
        }
    }
}
#endif
