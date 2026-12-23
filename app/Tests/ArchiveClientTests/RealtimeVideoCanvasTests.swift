#if canImport(ECUWebRTC)
import ArchiveCore
import CoreImage
import CoreVideo
import ECUWebRTC
import Foundation
import Testing
@testable import ArchiveClient

@Suite(.serialized) struct RealtimeVideoCanvasTests {
    @Test func canvasMustBeAnExactPresetAndCannotBeRebound() throws {
        #expect(RealtimeVideoCanvas(signal: nil)?.dimensions == [1024, 664])
        for bad: Any in [NSNull(), "1024x664", [1024], [1920, 664], [1024, 664, 0],
                         [1024.25, 664], [3840, 2160], [-1, 936]] {
            #expect(RealtimeVideoCanvas(signal: bad) == nil)
        }
        for quality in CaptureQuality.allCases {
            let width = quality.videoWidth, height = quality.videoHeight
            let value = try #require(RealtimeVideoCanvas(signal: [width, height]))
            #expect(value.dimensions == [width, height])
            let peer = try #require(ECURTCPeer(loopbackOnly: true, publisher: false, audio: false, label: "ecu-control"))
            defer { peer.close() }
            #expect(!peer.expectVideo(width: width, height: height - 2))
            #expect(peer.expectVideo(width: width, height: height))
            #expect(!peer.expectVideo(width: 1024, height: 664))
        }
    }

    @Test func frameBoundsMustMatchTheCanvasAndKeepTheWatermarkOut() throws {
        let canvas = try #require(RealtimeVideoCanvas(signal: nil))
        let image = CIImage(color: .white).cropped(to: CGRect(x: 0, y: 0, width: 512, height: 648))
        let mapping = Mapping(shotW: 512, shotH: 648,
                              display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 512, heightPt: 648, scale: 1))
        let renderer = try #require(ScreenVideoRenderer())
        let marked = try #require(renderer.render(image, mapping: mapping, sequence: 7, capturedAt: 0,
                                                   context: CIContext(), markSequence: true))
        #expect(canvas.accepts(marked, marked: true))
        #expect(!canvas.accepts(marked, marked: false))
        for rect in [marked.content.offsetBy(dx: 2, dy: 0), CGRect(x: 0, y: 0, width: 1024, height: 664)] {
            let invalid = ScreenVideoFrame(pixels: marked.pixels, sequence: 8, jpegSequence: nil, capturedAt: 1,
                                           content: rect, mapping: mapping)
            #expect(!canvas.accepts(invalid, marked: true))
        }
    }

    /// Exercise the real local signaling, encoder, decoder, 32-bit watermark
    /// and ordered channel. The source is a synthetic Core Image rectangle.
    @Test(arguments: [CaptureQuality.hd, .ultra])
    func fullResolutionH264DeliversItsOwnWatermarkAndRejectsCanvasChanges(_ quality: CaptureQuality) throws {
        let receiver = try #require(LocalVideoReceiver())
        receiver.allowZeroCopy = false
        defer { receiver.stop() }
        let clock = SessionClock(), epoch = UUID().uuidString
        let width = quality.videoWidth, height = quality.videoHeight
        let listening = DispatchSemaphore(value: 0), opened = DispatchSemaphore(value: 0)
        let paired = DispatchSemaphore(value: 0), revoked = DispatchSemaphore(value: 0)
        let state = CanvasFixture()
        receiver.onListening = { url in
            state.lock.withLock { state.url = url }
            listening.signal()
        }
        receiver.onMessage = { data in
            guard let message = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  message["session_epoch"] as? String == epoch, message["type"] as? String == "frame",
                  let id = message["frame"] as? UInt32 else { return }
            state.lock.withLock {
                state.metadata.insert(id)
                if state.images.contains(id) { paired.signal() }
            }
        }
        receiver.onMatchedVideo = { id, image in
            guard CVPixelBufferGetWidth(image) == width, CVPixelBufferGetHeight(image) == height else { return }
            state.lock.withLock {
                state.images.insert(id)
                if state.metadata.contains(id) { paired.signal() }
            }
        }
        receiver.start()
        try #require(listening.wait(timeout: .now() + 5) == .success)
        let url = try #require(state.lock.withLock { state.url })
        let sender = try #require(RealtimeVideoSession(
            epoch: epoch, receiver: .local(url), clock: clock, allowControl: true,
            maxBitrate: quality.videoBitrate, videoWidth: width, videoHeight: height,
            onEvent: { event in
                switch event {
                case .ready: opened.signal()
                case .ended(.target): revoked.signal()
                default: break
                }
            }))
        sender.start()
        defer { sender.stop(.user) }
        try #require(opened.wait(timeout: .now() + 12) == .success)
        try #require(sender.controlReady())
        let renderer = try #require(ScreenVideoRenderer(width: width, height: height))
        let mapping = Mapping(shotW: 1024, shotH: 648,
                              display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 1024, heightPt: 648, scale: 1))
        let image = CIImage(color: .gray).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        let context = CIContext(options: [.cacheIntermediates: false])
        let base: UInt64 = 0x8000_0100
        for i in 1...24 {
            let frame = try #require(renderer.render(image, mapping: mapping, sequence: base + UInt64(i),
                                                     capturedAt: clock.now(), context: context, markSequence: true))
            sender.feed.submit(frame)
            if paired.wait(timeout: .now() + 0.04) == .success { break }
        }
        let matched = try #require(state.lock.withLock { state.metadata.intersection(state.images).first })
        #expect(UInt64(matched) > base && UInt64(matched) <= base + 24)
        let wrong = try #require(ScreenVideoRenderer())
        let bad = try #require(wrong.render(image, mapping: mapping, sequence: base + 25, capturedAt: clock.now(),
                                            context: context, markSequence: true))
        sender.feed.submit(bad)
        #expect(revoked.wait(timeout: .now() + 2) == .success)
        #expect(!sender.feed.active && !sender.isActive)
    }
}

private final class CanvasFixture: @unchecked Sendable {
    let lock = NSLock()
    var url: URL?
    var metadata: Set<UInt32> = []
    var images: Set<UInt32> = []
}
#endif
