import ArchiveCore
import CoreGraphics
import CoreVideo
import Foundation
import Testing
@testable import ArchiveClient

@Suite struct RealtimeFeedbackTests {
    @Test func feedbackSchedulesOneMaskedFrameWithoutWaitingForIdle() throws {
        let (capture, _) = try DisplayMoveTests().capturer()
        defer { capture.stop() }
        let first = DispatchSemaphore(value: 0)
        let marker = capture.clock.now()
        let pixels = try SecureFieldMaskTests.white()
        let calls = Counter()
        capture.snapshot = { _, reply in
            calls.bump()
            reply(pixels)
        }
        let feed = ScreenVideoFeed(marksSequence: true, onFrame: { frame in
            #expect(frame.capturedAt > marker)
            first.signal()
        }, onEnd: { _ in })
        capture.setVideoFeed(feed)
        for _ in 0..<6 { capture.requestVideoFeedback(after: marker, for: feed) }
        // Check the time when the fresh capture was requested, not how quickly
        // the GPU warms up on this machine.
        try #require(first.wait(timeout: .now() + 2) == .success)
        #expect(calls.count == 1)
        #expect(calls.firstUptime - calls.origin < 0.125)
    }

    @Test func feedbackRejectsRevokedAndReplacedFeed() throws {
        let (capture, _) = try DisplayMoveTests().capturer()
        defer { capture.stop() }
        let calls = Counter()
        capture.snapshot = { _, done in calls.bump(); done(nil) }
        let feed = ScreenVideoFeed(marksSequence: true, onFrame: { _ in Issue.record("撤销后仍发帧") }, onEnd: { _ in })
        capture.setVideoFeed(feed)
        capture.requestVideoFeedback(after: capture.clock.now(), for: feed)
        feed.end(.user)
        let other = ScreenVideoFeed(marksSequence: true, onFrame: { _ in Issue.record("使用了另一会话的反馈采集") }, onEnd: { _ in })
        capture.setVideoFeed(other)
        capture.requestVideoFeedback(after: capture.clock.now(), for: feed)
        Thread.sleep(forTimeInterval: 0.06)
        capture.queue.sync {}
        #expect(calls.count == 0)
    }

    @Test func feedbackStopsOnUnknownFocusedField() throws {
        let (capture, _) = try DisplayMoveTests().capturer()
        defer { capture.stop() }
        let revoked = DispatchSemaphore(value: 0)
        let pixels = try SecureFieldMaskTests.white()
        capture.snapshot = { _, done in done(pixels) }
        capture.secureFields = { _ in .hold(.focusedUnknown) }
        let feed = ScreenVideoFeed(marksSequence: true, onFrame: { _ in Issue.record("未能确认隐私状态时不应发帧") },
                                   onEnd: { if $0 == .privacy { revoked.signal() } })
        capture.setVideoFeed(feed)
        capture.requestVideoFeedback(after: capture.clock.now(), for: feed)
        #expect(revoked.wait(timeout: .now() + 1) == .success)
        #expect(!feed.active)
    }

    @Test func finishingAnOlderRenderNeverDisplacesNewerPixels() throws {
        let pb = try SecureFieldMaskTests.white()
        let mapping = Mapping(shotW: 160, shotH: 120, display: DisplayMoveTests.first)
        func frame(_ n: UInt64, _ t: Double) -> ScreenVideoFrame {
            ScreenVideoFrame(pixels: pb, sequence: n, jpegSequence: nil, capturedAt: t,
                             content: CGRect(x: 0, y: 0, width: 160, height: 120), mapping: mapping)
        }
        let started = DispatchSemaphore(value: 0)
        let release = DispatchSemaphore(value: 0)
        let delivered = DispatchSemaphore(value: 0)
        let feed = ScreenVideoFeed(marksSequence: true, onFrame: { frame in
            if frame.sequence == 1 {
                started.signal()
                _ = release.wait(timeout: .now() + 3)
            } else {
                #expect(frame.sequence == 4)
                delivered.signal()
            }
        }, onEnd: { _ in })
        defer { feed.end(.user) }
        feed.submit(frame(1, 1))
        try #require(started.wait(timeout: .now() + 1) == .success)
        feed.submit(frame(4, 4))
        feed.submit(frame(3, 3))
        feed.submit(frame(4, 5))
        feed.submit(frame(5, 2))
        feed.submit(frame(6, .nan))
        release.signal()
        try #require(delivered.wait(timeout: .now() + 1) == .success)
    }

    private final class Counter: @unchecked Sendable {
        private let lock = NSLock()
        let origin = ProcessInfo.processInfo.systemUptime
        private var times = [Double]()
        var firstUptime: Double { lock.withLock { times.first ?? .infinity } }
        var count: Int { lock.withLock { times.count } }
        func bump() { lock.withLock { times.append(ProcessInfo.processInfo.systemUptime) } }
    }

    #if canImport(ECUWebRTC)
    @Test func onlyCompleteVerifiedCommandsUseTheExecutionTimestamp() {
        var fence = RealtimeExecutionBoundary(expected: 2)
        #expect(fence.boundary(ok: true, resultAt: 6) == 6)
        fence.finished(at: 2)
        #expect(fence.boundary(ok: true, resultAt: 6) == 6)
        fence.finished(at: 4)
        #expect(fence.boundary(ok: false, resultAt: 6) == 6)
        #expect(fence.boundary(ok: true, resultAt: 3) == 3)
        #expect(fence.boundary(ok: true, resultAt: 6) == 4)
        fence.finished(at: 5)
        #expect(fence.boundary(ok: true, resultAt: 6) == 6)
        for stamp in [Double.nan, .infinity, -1, 1] {
            var invalid = RealtimeExecutionBoundary(expected: 2)
            invalid.finished(at: 2)
            invalid.finished(at: stamp)
            #expect(invalid.boundary(ok: true, resultAt: 6) == 6)
        }
    }

    @Test func aWindowButtonFiltersTransientFramesWithoutStallingOtherActions() {
        var normal = RealtimeExecutionBoundary(expected: 1)
        normal.finished(at: 2)
        #expect(normal.boundary(ok: true, resultAt: 2.004) == 2)
        var lastButton = RealtimeExecutionBoundary(expected: 1)
        lastButton.finished(at: 2, buttonPresentation: true)
        #expect(lastButton.boundary(ok: true, resultAt: 2.004) == 2 + 1.0/60)
        #expect(lastButton.boundary(ok: false, resultAt: 2.02) == 2.02)
        var batch = RealtimeExecutionBoundary(expected: 2)
        batch.finished(at: 2, buttonPresentation: true)
        #expect(batch.boundary(ok: true, resultAt: 2.002) == 2.002)
        batch.finished(at: 2.007)
        #expect(batch.boundary(ok: true, resultAt: 2.008) == 2 + 1.0/60)
        var slow = RealtimeExecutionBoundary(expected: 2)
        slow.finished(at: 2, buttonPresentation: true)
        slow.finished(at: 2.04)
        #expect(slow.boundary(ok: true, resultAt: 2.05) == 2.04)
    }

    @Test func fastAXPressSkipsOnlyTheUnpaintedPartOfTheFrame() {
        var fast = RealtimeExecutionBoundary(expected: 1)
        fast.finished(at: 2.002, axPressAt: 2)
        #expect(fast.boundary(ok: true, resultAt: 2.003) == 2.014)
        #expect(fast.boundary(ok: false, resultAt: 2.003) == 2.003)
        var slow = RealtimeExecutionBoundary(expected: 1)
        slow.finished(at: 2.103, axPressAt: 2)
        #expect(slow.boundary(ok: true, resultAt: 2.11) == 2.103)
        for invalid in [Double.nan, .infinity, -1, 2.04] {
            var test = RealtimeExecutionBoundary(expected: 1)
            test.finished(at: 2, axPressAt: invalid)
            #expect(test.boundary(ok: true, resultAt: 2.004) == 2)
        }
        var batch = RealtimeExecutionBoundary(expected: 2)
        batch.finished(at: 2, buttonPresentation: true)
        batch.finished(at: 2.001, axPressAt: 2.001)
        #expect(batch.boundary(ok: true, resultAt: 2.002) == 2 + 1.0/60)
    }

    @Test func latePreActionFrameCannotAdvanceObservation() throws {
        var frames = RealtimeFramePairs()
        let pixels = try SecureFieldMaskTests.white()
        let rect = CGRect(x: 0, y: 0, width: 160, height: 120)
        #expect(frames.receiveMetadata(9, content: rect, capturedAt: 3.0) == false)
        #expect(frames.receivePixels(9, pixels: pixels, decodedAtNs: 99) == true)
        #expect(frames.latest(after: 8, capturedAfter: 3.1) == nil)
        #expect(frames.latest(after: 8, capturedAfter: 3.0) == nil)
        #expect(frames.receivePixels(11, pixels: pixels, decodedAtNs: 100) == false)
        #expect(frames.receiveMetadata(11, content: rect, capturedAt: 3.2) == true)
        #expect(frames.latest(after: 8, capturedAfter: 3.1)?.frame == 11)
        #expect(frames.receiveMetadata(10, content: rect, capturedAt: 3.3) == false)
        #expect(frames.receivePixels(10, pixels: pixels, decodedAtNs: 101) == false)
        #expect(frames.receiveMetadata(12, content: rect, capturedAt: 3.0) == false)
        #expect(frames.latest(after: 11, capturedAfter: nil) == nil)
        #expect(frames.latest(after: 0, capturedAfter: .nan) == nil)
    }

    @Test func noGuessingForInvalidClockOrOutOfBoundsContent() throws {
        #expect(RealtimeFramePairs.time(nil) == nil)
        #expect(RealtimeFramePairs.time(true) == nil)
        #expect(RealtimeFramePairs.time("3.0") == nil)
        #expect(RealtimeFramePairs.time(-1.0) == nil)
        #expect(RealtimeFramePairs.time(Double.infinity) == nil)
        #expect(RealtimeFramePairs.time(Double.nan) == nil)
        #expect(RealtimeFramePairs.time(2.5) == 2.5)
        var frames = RealtimeFramePairs()
        let pixels = try SecureFieldMaskTests.white()
        let rect = CGRect(x: 1, y: 1, width: 160, height: 120)
        #expect(frames.receiveMetadata(7, content: rect, capturedAt: 1) == false)
        #expect(frames.receivePixels(7, pixels: pixels, decodedAtNs: 5) == false)
        #expect(frames.latest(after: 0, capturedAfter: nil) == nil)
    }

    @Test func oldImagesAreEvictedAndOnlyMatchingIDsCanPair() throws {
        var frames = RealtimeFramePairs()
        let pixels = try SecureFieldMaskTests.white()
        let rect = CGRect(x: 0, y: 0, width: 128, height: 96)
        for sequence: UInt32 in 1...20 {
            #expect(frames.receivePixels(sequence, pixels: pixels, decodedAtNs: UInt64(sequence)) == false)
        }
        #expect(frames.receiveMetadata(1, content: rect, capturedAt: 0.1) == false)
        #expect(frames.latest(after: 0, capturedAfter: nil) == nil)
        #expect(frames.receiveMetadata(20, content: rect, capturedAt: 0.2) == true)
        #expect(frames.latest(after: 0, capturedAfter: nil)?.decodedAtNs == 20)
    }
    #endif
}
