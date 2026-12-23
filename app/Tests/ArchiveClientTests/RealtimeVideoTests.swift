import ArchiveCore
import CoreImage
import CoreVideo
import Testing
@testable import ArchiveClient

@Suite struct RealtimeVideoTests {
    private let context = CIContext(options: [.useSoftwareRenderer: true])
    private let mapping = Mapping(shotW: 1024, shotH: 648,
                                  display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 1024, heightPt: 648, scale: 1))

    @Test func testOnlyRedactedWindowPixelsEnterVideo() throws {
        let image = CIImage(color: .white).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        let (safe, windowCount) = try #require(ScreenCapturer.sharedAppImage(
            image, fields: [CGRect(x: 120, y: 120, width: 50, height: 52)],
            windows: [(x: 80, y: 70, w: 400, h: 420)], mapping: mapping))
        let renderer = try #require(ScreenVideoRenderer())
        let frame = try #require(renderer.render(safe, mapping: mapping, sequence: 1, capturedAt: 0,
                                                  context: context, markSequence: true))
        #expect(windowCount == 1)
        #expect(frame.content == CGRect(x: 0, y: 0, width: 1024, height: 648))
        #expect(try pixel(frame, x: 100, y: 100) == 255)
        #expect(try pixel(frame, x: 140, y: 140) == 0)
        #expect(try pixel(frame, x: 540, y: 100) == 0)
        #expect(try pixel(frame, x: 32, y: 656) == 255)
        #expect(try pixel(frame, x: 56, y: 656) == 0)
        #expect(try pixel(frame, x: 80, y: 656) == 255)
    }

    @Test func testVTPixelTransfer420fRedactsAndMarksSequence() throws {
        var source: CVPixelBuffer?
        let attrs = [kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary] as CFDictionary
        try #require(CVPixelBufferCreate(nil, 1024, 648, kCVPixelFormatType_32BGRA, attrs, &source) == kCVReturnSuccess)
        let pb = try #require(source)
        try #require(CVPixelBufferLockBaseAddress(pb, []) == kCVReturnSuccess)
        memset(CVPixelBufferGetBaseAddress(pb), 255, CVPixelBufferGetBytesPerRow(pb) * 648)
        CVPixelBufferUnlockBaseAddress(pb, [])

        let renderer = try #require(ScreenVideoRenderer())
        let fields = [CGRect(x: 120, y: 120, width: 50, height: 52)]
        let windows = [(x: 80.0, y: 70.0, w: 400.0, h: 420.0)]
        let rects = CaptureSource.maskRects(windows: windows, mapping: mapping)
        let frame = try #require(renderer.renderPixelBuffer(
            pb, mapping: mapping, sequence: 1, capturedAt: 0, fields: fields, windowRects: rects, markSequence: true))
        #expect(CVPixelBufferGetPixelFormatType(frame.pixels) == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
        #expect(frame.content == CGRect(x: 0, y: 0, width: 1024, height: 648))

        func luma(_ x: Int, _ y: Int) throws -> UInt8 {
            try #require(CVPixelBufferLockBaseAddress(frame.pixels, .readOnly) == kCVReturnSuccess)
            defer { CVPixelBufferUnlockBaseAddress(frame.pixels, .readOnly) }
            return try #require(CVPixelBufferGetBaseAddressOfPlane(frame.pixels, 0))
                .load(fromByteOffset: y * CVPixelBufferGetBytesPerRowOfPlane(frame.pixels, 0) + x, as: UInt8.self)
        }
        #expect(try luma(100, 100) > 240)
        #expect(try luma(140, 140) == 0)
        #expect(try luma(540, 100) == 0)
        #expect(try luma(32, 656) == 255)
        #expect(try luma(56, 656) == 0)
        #expect(try luma(80, 656) == 255)
        // Multi-window falls back cleanly (returns nil).
        let two = CaptureSource.maskRects(windows: [(x: 0, y: 0, w: 100, h: 100), (x: 200, y: 200, w: 100, h: 100)], mapping: mapping)
        #expect(renderer.renderPixelBuffer(pb, mapping: mapping, sequence: 2, capturedAt: 0, fields: [], windowRects: two, markSequence: true) == nil)

        // Portrait aspect ratio letterbox + edge password field stay strictly redacted with zero bleed.
        var portrait: CVPixelBuffer?
        try #require(CVPixelBufferCreate(nil, 400, 800, kCVPixelFormatType_32BGRA, attrs, &portrait) == kCVReturnSuccess)
        let ppb = try #require(portrait)
        try #require(CVPixelBufferLockBaseAddress(ppb, []) == kCVReturnSuccess)
        memset(CVPixelBufferGetBaseAddress(ppb), 255, CVPixelBufferGetBytesPerRow(ppb) * 800)
        CVPixelBufferUnlockBaseAddress(ppb, [])
        let pMap = Mapping(shotW: 400, shotH: 800, display: DisplayGeometry(id: 1, x: 0, y: 0, widthPt: 400, heightPt: 800, scale: 1))
        let pFrame = try #require(renderer.renderPixelBuffer(
            ppb, mapping: pMap, sequence: 3, capturedAt: 0,
            fields: [CGRect(x: 0, y: 0, width: 80, height: 80)],
            windowRects: CaptureSource.maskRects(windows: [(x: 0, y: 0, w: 400, h: 800)], mapping: pMap),
            markSequence: true))
        try #require(CVPixelBufferLockBaseAddress(pFrame.pixels, .readOnly) == kCVReturnSuccess)
        defer { CVPixelBufferUnlockBaseAddress(pFrame.pixels, .readOnly) }
        let py = try #require(CVPixelBufferGetBaseAddressOfPlane(pFrame.pixels, 0))
        let pStride = CVPixelBufferGetBytesPerRowOfPlane(pFrame.pixels, 0)
        #expect(pFrame.content.minX > 300 && pFrame.content.maxX < 724)
        #expect(py.load(fromByteOffset: 100 * pStride + 100, as: UInt8.self) == 0)
        #expect(py.load(fromByteOffset: 10 * pStride + Int(pFrame.content.minX) + 4, as: UInt8.self) == 0)
        #expect(py.load(fromByteOffset: 400 * pStride + 512, as: UInt8.self) > 240)
    }

    @Test func testRevocationDropsPendingAndFutureFrames() throws {
        let renderer = try #require(ScreenVideoRenderer())
        let image = CIImage(color: .white).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        let first = try #require(renderer.render(image, mapping: mapping, sequence: 1, capturedAt: 0,
                                                  context: context, markSequence: false))
        let second = try #require(renderer.render(image, mapping: mapping, sequence: 2, capturedAt: 0,
                                                   context: context, markSequence: false))
        let running = DispatchSemaphore(value: 0)
        let revoked = DispatchSemaphore(value: 0)
        let unexpected = DispatchSemaphore(value: 0)
        let unblock = DispatchSemaphore(value: 0)
        let feed = ScreenVideoFeed(marksSequence: false, onFrame: {
            if $0.sequence == 1 {
                running.signal()
                _ = unblock.wait(timeout: .now() + 2)
            } else {
                unexpected.signal()
            }
        }, onEnd: {
            #expect($0 == .privacy)
            revoked.signal()
        })
        feed.submit(first)
        #expect(running.wait(timeout: .now() + 2) == .success)
        feed.submit(second)
        feed.end(.privacy)
        #expect(!feed.active)
        feed.submit(second)
        unblock.signal()
        #expect(revoked.wait(timeout: .now() + 1) == .success)
        #expect(unexpected.wait(timeout: .now() + 0.15) == .timedOut)
    }

    @Test func testQuietAppGetsFreshVideoAndUnknownPrivacyEndsIt() throws {
        let (capture, _) = try DisplayMoveTests().capturer()
        let captured = DispatchSemaphore(value: 0)
        let revoked = DispatchSemaphore(value: 0)
        let pixels = try SecureFieldMaskTests.white()
        let start = capture.clock.now()
        capture.snapshot = { _, done in
            #expect(capture.clock.now() > start)
            done(pixels)
        }
        let feed = ScreenVideoFeed(marksSequence: false, onFrame: { frame in
            #expect(frame.capturedAt > start)
            captured.signal()
        }, onEnd: { reason in
            #expect(reason == .privacy)
            revoked.signal()
        })
        capture.setVideoFeed(feed)
        try #require(captured.wait(timeout: .now() + 2) == .success)
        capture.queue.sync {
            capture.secureFields = { _ in .hold(.focusedUnknown) }
        }
        #expect(revoked.wait(timeout: .now() + 2) == .success)
        #expect(!feed.active)
        capture.stop()
    }

    private func pixel(_ frame: ScreenVideoFrame, x: Int, y: Int) throws -> UInt8 {
        let pixels = frame.pixels
        try #require(CVPixelBufferLockBaseAddress(pixels, .readOnly) == kCVReturnSuccess)
        defer { CVPixelBufferUnlockBaseAddress(pixels, .readOnly) }
        return try #require(CVPixelBufferGetBaseAddress(pixels)).load(
            fromByteOffset: y * CVPixelBufferGetBytesPerRow(pixels) + x * 4, as: UInt8.self)
    }

    @Test func testVisionParserCropAndMultistepCanvas() throws {
        #expect(RealtimeVisionModel.parseResponse("click 140 300", width: 760, height: 440) ==
                .click(x: 140, y: 300, raw: "click 140 300"))
        #expect(RealtimeVisionModel.parseResponse("click (140,300)", width: 760, height: 440) ==
                .click(x: 140, y: 300, raw: "click (140,300)"))
        #expect(RealtimeVisionModel.parseResponse("double 620 300", width: 760, height: 440) ==
                .doubleClick(x: 620, y: 300, raw: "double 620 300"))
        #expect(RealtimeVisionModel.parseResponse("DONE \"COMPLETED 3/3\"", width: 760, height: 440) ==
                .done(summary: "COMPLETED 3/3"))
        if case .reobserve = RealtimeVisionModel.parseResponse("click 760 440", width: 760, height: 440) {
        } else {
            Issue.record("out-of-bounds click should trigger reobserve")
        }
        #expect(RealtimeVisionModel.parseResponse("click 500 500", width: 1000, height: 600, coordinateSpace: .normalized1000) ==
                .click(x: 500, y: 300, raw: "click 500 500"))

        let canvas = MultistepVirtualCanvas()
        let rendered0 = try #require(canvas.renderFrame())
        let renderer = try #require(ScreenVideoRenderer())
        let videoFrame = try #require(renderer.render(rendered0.ciImage, mapping: canvas.mapping,
                                                        sequence: 1, capturedAt: 0, context: context, markSequence: true))
        let cropped = try #require(RealtimeVisionModel.encodeCroppedJPEG(pixelBuffer: videoFrame.pixels, content: videoFrame.content))
        #expect(cropped.width == Int(videoFrame.content.width))
        #expect(cropped.height == Int(videoFrame.content.height))
        #expect(cropped.data.starts(with: [0xFF, 0xD8]))

        // Out-of-order click should not advance stage.
        let wrong = canvas.apply(line: "click 380 300")
        #expect(!wrong.ok && !wrong.advanced && canvas.stage == 0)

        for step in 1...3 {
            let center = MultistepVirtualCanvas.buttons[step - 1].center
            let res = canvas.apply(line: "click \(Int(center.x)) \(Int(center.y))")
            #expect(res.ok && res.advanced && canvas.stage == step)
        }
    }
}

#if canImport(ECUWebRTC)
import ECUWebRTC

extension RealtimeVideoTests {
    @Test func testNativeWebRTCH264DecodeAndBidirectionalChannel() throws {
        let publisher = try #require(ECURTCPeer(loopbackOnly: true, publisher: true, audio: false, label: "ecu-control"))
        let receiver = try #require(ECURTCPeer(loopbackOnly: true, publisher: false, audio: false, label: "ecu-control"))
        defer { publisher.close(); receiver.close() }
        let pubReady = DispatchSemaphore(value: 0)
        let recvReady = DispatchSemaphore(value: 0)
        let accepted = DispatchSemaphore(value: 0)
        publisher.onReady = { pubReady.signal() }
        receiver.onReady = { recvReady.signal() }
        publisher.makeOffer { offer, error in
            guard let offer else { Issue.record("offer: \(String(describing: error))"); return }
            #expect(offer.contains("H264/90000"))
            #expect(offer.contains("m=application "))
            #expect(!offer.contains("m=audio "))
            receiver.makeAnswer(offer) { answer, error in
                guard let answer else { Issue.record("answer: \(String(describing: error))"); return }
                publisher.applyAnswer(answer) { error in #expect(error == nil); accepted.signal() }
            }
        }
        for signal in [accepted, pubReady, recvReady] { try #require(signal.wait(timeout: .now() + 10) == .success) }
        let outbound = DispatchSemaphore(value: 0)
        let inbound = DispatchSemaphore(value: 0)
        let decoded = DispatchSemaphore(value: 0)
        publisher.onMessage = { data in
            #expect(String(decoding: data, as: UTF8.self) == #"{"type":"action"}"#)
            inbound.signal()
        }
        receiver.onMessage = { data in
            #expect(String(decoding: data, as: UTF8.self) == #"{"type":"frame","frame":2654435769}"#)
            outbound.signal()
        }
        let sequence: UInt32 = 2_654_435_769
        receiver.onFrameSequence = { seq, _ in
            #expect(seq == sequence)
            receiver.onFrameSequence = nil
            decoded.signal()
        }
        #expect(publisher.sendMessage(Data(#"{"type":"frame","frame":2654435769}"#.utf8)))
        #expect(receiver.sendMessage(Data(#"{"type":"action"}"#.utf8)))

        let renderer = try #require(ScreenVideoRenderer())
        let image = CIImage(color: .gray).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        let frame = try #require(renderer.render(image, mapping: mapping, sequence: UInt64(sequence),
                                                  capturedAt: 0, context: context, markSequence: true))
        for _ in 0..<8 {
            #expect(publisher.publish(frame.pixels, atNanoseconds: Int64(DispatchTime.now().uptimeNanoseconds)))
            Thread.sleep(forTimeInterval: 0.04)
        }
        for signal in [outbound, inbound, decoded] { #expect(signal.wait(timeout: .now() + 5) == .success) }
        publisher.close()
        #expect(!publisher.publish(frame.pixels, atNanoseconds: Int64(DispatchTime.now().uptimeNanoseconds)))
        #expect(!publisher.sendMessage(Data("{}".utf8)))
    }

    @Test func testGPTLiveOfferHasVideoAndReceiveOnlyAudio() throws {
        let ready = DispatchSemaphore(value: 0)
        let peer = try #require(ECURTCPeer(loopbackOnly: true, publisher: true, audio: true, label: "oai-events"))
        defer { peer.close() }
        peer.makeOffer { answer, error in
            #expect(error == nil)
            if let answer {
                let sections = answer.components(separatedBy: "\r\nm=")
                let audio = sections.first { $0.hasPrefix("audio ") }
                let video = sections.first { $0.hasPrefix("video ") }
                #expect(audio?.contains("a=recvonly") == true)
                #expect(video?.contains("a=sendonly") == true)
                #expect(video?.contains("H264/90000") == true)
                #expect(sections.contains { $0.hasPrefix("application ") })
            } else {
                Issue.record("missing offer")
            }
            ready.signal()
        }
        #expect(ready.wait(timeout: .now() + 9) == .success)
    }

    @Test func testGPTLiveSignalingAndVideoAgainstMockProvider() throws {
        let clock = SessionClock()
        let serverReady = DispatchSemaphore(value: 0)
        let ready = DispatchSemaphore(value: 0)
        let receivedVideo = DispatchSemaphore(value: 0)
        let notice = DispatchSemaphore(value: 0)
        let server = try #require(ECURTCPeer(loopbackOnly: true, publisher: false, audio: false, label: "oai-events"))
        defer { server.close() }
        let fixture = HTTPFixture()
        defer { MockLiveSignaling.handler = nil }
        MockLiveSignaling.handler = { request, reply in
            #expect(request.url?.absoluteString == "https://api.openai.com/v1/live/sessions")
            #expect(request.value(forHTTPHeaderField: "Authorization") == "Bearer fixture-only")
            #expect(request.httpMethod == "POST")
            guard let body = fixture.body(request), let json = (try? JSONSerialization.jsonObject(with: body)) as? [String: Any],
                  let session = json["session"] as? [String: Any], session["model"] as? String == "gpt-live-1.2",
                  let transport = json["transport"] as? [String: Any], transport["type"] as? String == "webrtc",
                  let sdp = transport["sdp"] as? String else {
                Issue.record("invalid provider request")
                reply(nil)
                return
            }
            server.makeAnswer(sdp) { answer, _ in reply(answer) }
        }
        server.onReady = { serverReady.signal() }
        server.onFrame = { _, _ in receivedVideo.signal() }
        server.onMessage = { bytes in
            let object = (try? JSONSerialization.jsonObject(with: bytes)) as? [String: Any]
            #expect(object?["type"] as? String == "session.thinking.append")
            notice.signal()
        }
        let video = try #require(RealtimeVideoSession(epoch: UUID().uuidString, receiver: .gptLive(apiKey: "fixture-only"),
                                                      clock: clock, allowControl: false,
                                                      protocols: [MockLiveSignaling.self], onEvent: { event in
            if case .ready = event { ready.signal() }
            if case .action = event { Issue.record("cloud provider got an input route") }
        }))
        defer { video.stop(.user) }
        video.start()
        try #require(serverReady.wait(timeout: .now() + 12) == .success)
        #expect(!video.isActive)
        #expect(server.sendMessage(Data(#"{"type":"session.started"}"#.utf8)))
        try #require(ready.wait(timeout: .now() + 4) == .success)
        #expect(video.isActive)
        let renderer = try #require(ScreenVideoRenderer())
        let image = CIImage(color: .white).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        for sequence in 1...6 {
            let frame = try #require(renderer.render(image, mapping: mapping, sequence: UInt64(sequence),
                                                      capturedAt: clock.now(), context: context, markSequence: false))
            video.feed.submit(frame)
            Thread.sleep(forTimeInterval: 0.04)
        }
        #expect(notice.wait(timeout: .now() + 3) == .success)
        #expect(receivedVideo.wait(timeout: .now() + 3) == .success)
    }

    @Test func testVideoBitrateCapAndHysteresis() {
        let cap = RealtimeVideoSession.bitrateCap
        #expect(cap(30_000, nil, 2_719_000) == 900_000)
        #expect(cap(8_000, 2_000_000, 900_000) == 900_000)
        #expect(cap(0, 1_500_000, 2_719_000) == 1_200_000)
        #expect(cap(0, 1_600_000, 1_200_000) == 1_200_000)
        #expect(cap(0, nil, 900_000) == 2_719_000)
    }

    @Test func testHTTPVideoFrameToActionAndRevocation() throws {
        let receiver = try #require(LocalVideoReceiver())
        let clock = SessionClock()
        let listening = DispatchSemaphore(value: 0)
        let streaming = DispatchSemaphore(value: 0)
        let acted = DispatchSemaphore(value: 0)
        let stopped = DispatchSemaphore(value: 0)
        let rowsReady = DispatchSemaphore(value: 0)
        let state = VideoFixtureState()
        let epoch = UUID().uuidString
        let benchmark = ProcessInfo.processInfo.environment["ECU_RTC_RUN_BENCHMARK"] == "1"
        let frameCount = benchmark ? 96 : 14

        receiver.onListening = { address in
            state.lock.withLock { state.address = address }
            listening.signal()
        }
        receiver.onMessage = { data in
            guard let msg = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                  msg["session_epoch"] as? String == epoch else { return }
            if let frame = msg["frame"] as? UInt32, msg["type"] as? String == "frame" {
                _ = state.lock.withLock { state.metadata.insert(frame) }
            }
            if msg["type"] as? String == "result", let id = msg["id"] as? Int {
                state.lock.withLock { state.results[id] = (msg["ok"] as? Bool, msg["status"] as? String) }
                rowsReady.signal()
            }
        }
        receiver.onDecodedSequence = { frame in
            state.lock.withLock { state.decoded[frame] = clock.now() }
        }
        receiver.start()
        defer { receiver.stop() }
        try #require(listening.wait(timeout: .now() + 4) == .success)
        let address = try #require(state.lock.withLock { state.address })
        let publisher = try #require(RealtimeVideoSession(epoch: epoch, receiver: .local(address), clock: clock,
                                                          allowControl: true, onEvent: { event in
            switch event {
            case .ready: streaming.signal()
            case .action(let request, let reference):
                let line = request.steps.first?.line(map: reference.convert)
                #expect(line == "move 112 96")
                state.lock.withLock { state.receipt = (request.id, clock.now()) }
                acted.signal()
            case .ended(let reason):
                #expect(reason == .privacy)
                stopped.signal()
            }
        }))
        publisher.start()
        try #require(streaming.wait(timeout: .now() + 12) == .success)
        try #require(publisher.controlReady())
        let image = CIImage(color: .gray).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        let renderer = try #require(ScreenVideoRenderer())

        func latestMatchedFrame() throws -> UInt32 {
            try #require(state.lock.withLock { state.metadata.intersection(state.decoded.keys).max() })
        }
        func action(_ id: Int, frame: UInt32) throws {
            let verb = ["kind": "move", "points": [["x": 112, "y": 96]]] as [String: Any]
            let event = ["type": "action", "session_epoch": epoch, "id": id, "frame": frame, "steps": [verb]] as [String: Any]
            #expect(receiver.send(try JSONSerialization.data(withJSONObject: event)))
        }
        func transact(_ id: Int, frame: UInt32) throws {
            let sent = clock.now()
            try action(id, frame: frame)
            try #require(acted.wait(timeout: .now() + 3) == .success)
            let receipt = try #require(state.lock.withLock { state.receipt })
            #expect(receipt.0 == id)
            publisher.complete(id, ok: true, status: "executed")
            try #require(rowsReady.wait(timeout: .now() + 3) == .success)
            let returned = clock.now()
            #expect(state.lock.withLock { state.results[id]?.0 } == true)
            if benchmark {
                print("ECU_RTC_CONTROL,\(id),\(frame),\((receipt.1 - sent) * 1_000),\((returned - sent) * 1_000)")
            }
        }

        var id = 0
        for frame in 1...frameCount {
            let start = clock.now()
            let rendered = try #require(renderer.render(image, mapping: mapping, sequence: UInt64(frame),
                                                        capturedAt: start, context: context, markSequence: true))
            state.lock.withLock { state.submitted[UInt32(frame)] = start }
            publisher.feed.submit(rendered)
            if benchmark && frame >= 16 && frame.isMultiple(of: 4) {
                id += 1
                try transact(id, frame: latestMatchedFrame())
            }
            Thread.sleep(forTimeInterval: max(0.001, 1.0 / 30 - (clock.now() - start)))
        }

        let frame = try latestMatchedFrame()
        id += 1
        try action(id, frame: frame + 1_000)
        try #require(rowsReady.wait(timeout: .now() + 3) == .success)
        #expect(state.lock.withLock { state.results[id]?.1 } == "stale_frame")
        id += 1
        try transact(id, frame: frame)
        try action(id, frame: frame)
        try #require(rowsReady.wait(timeout: .now() + 3) == .success)
        #expect(state.lock.withLock { state.results[id]?.1 } == "duplicate")

        publisher.feed.end(.privacy)
        #expect(!publisher.isActive)
        #expect(!publisher.feed.active)
        #expect(stopped.wait(timeout: .now() + 2) == .success)

        if benchmark {
            let samples = state.lock.withLock {
                state.decoded.keys.sorted().compactMap { seq -> (UInt32, Double)? in
                    guard seq > 10, state.metadata.contains(seq),
                          let start = state.submitted[seq], let end = state.decoded[seq] else { return nil }
                    return (seq, (end - start) * 1_000)
                }
            }
            print("ECU_RTC_SUMMARY,\(frameCount),\(samples.count)")
            for (seq, elapsed) in samples {
                print("ECU_RTC_FRAME,\(seq),\(elapsed)")
            }
        }
    }

    @Test func testLocalVideoReceiverScope() {
        for url in ["http://127.0.0.1:45000/offer", "http://[::1]:45000/offer"] {
            #expect(RealtimeVideoSession.localEndpoint(URL(string: url)!))
        }
        for url in ["http://localhost:45000", "http://127.0.0.2:45000", "http://127.0.0.1",
                    "https://127.0.0.1:45000", "http://user@127.0.0.1:45000", "http://127.0.0.1:45000/#x"] {
            #expect(!RealtimeVideoSession.localEndpoint(URL(string: url)!))
        }
    }

    @Test func testMultistepClosedLoopScriptedAndNegative() throws {
        // Positive 3-step WebRTC H.264 closed loop: verify executor receipts AND post-action model DONE.
        let report = try RealtimeLoopbackHarness.runMultistep(modelSpec: "fake:multistep", hubPath: nil, expectMinActions: 3, maxSteps: 6)
        #expect(report.executorReceiptsAllOK)
        #expect(report.modelVerifiedDone)
        #expect(report.taskSucceeded)
        #expect(report.actionsExecuted == 3)
        #expect(report.adjacentActionGapsMs.count == 2)
        #expect((report.submitToFirstVisibleMs ?? -1) > 0)

        // Negative: clicking outside target fails executor receipt and must never falsely report DONE.
        let neg = try RealtimeLoopbackHarness.runMultistep(
            modelSpec: "fake:wrong",
            hubPath: nil,
            expectMinActions: 1,
            maxSteps: 3,
            scriptedDecision: { _, _ in .click(x: 10, y: 10, raw: "click 10 10") }
        )
        #expect(!neg.executorReceiptsAllOK)
        #expect(!neg.modelVerifiedDone)
        #expect(!neg.taskSucceeded)
        #expect(neg.submitToFirstVisibleMs == nil)
    }

    @Test func testStaleFrameRecoveryOnResizeWithFrameDropsAndBitrateCap() throws {
        // Real-world jitter & bandwidth pressure: 900 kbps bitrate cap, 25% dropped H.264 frames,
        // 150 ms inference delay while 30fps rolls, plus mid-inference resize triggering stale rejection -> recovery.
        let report = try RealtimeLoopbackHarness.runMultistep(
            modelSpec: "fake:multistep",
            hubPath: nil,
            expectMinActions: 3,
            maxSteps: 10,
            simulatedModelDelayMs: 150,
            dropFrameEveryN: 4,
            bitrateCapBps: 900_000,
            simulateResizeAtStage: 1
        )
        #expect(report.staleRejections >= 1)
        #expect(report.droppedVideoFrames > 0)
        #expect(report.executorReceiptsAllOK)
        #expect(report.modelVerifiedDone)
        #expect(report.taskSucceeded)
        #expect(report.actionsExecuted == 3)
    }

    @Test func testClientSessionRealtimeVideoAttachAndPrivacyRevocation() throws {
        let receiver = try #require(LocalVideoReceiver())
        let listen = DispatchSemaphore(value: 0)
        var url: URL?
        receiver.onListening = { u in url = u; listen.signal() }
        receiver.start()
        defer { receiver.stop() }
        try #require(listen.wait(timeout: .now() + 4) == .success)

        var cfg = SessionConfig()
        cfg.brainURL = URL(string: "ws://127.0.0.1:18765/v1/session")!
        cfg.ownerToken = BrainLaunch.newOwnerToken()
        cfg.mode = .background
        cfg.captureMode = .app
        cfg.targetApp = "FixtureTarget"
        cfg.captureEnabled = true
        cfg.inputTap = false

        let session = ClientSession(config: cfg, overlay: OverlayController())
        defer { session.close() }
        // Before verification or capturer attachment, startRealtimeVideo must refuse.
        #expect(!session.startRealtimeVideo(receiver: .local(try #require(url)), allowControl: true))

        // Simulate verified local session with a bound ScreenCapturer and takeover monitor.
        session.brainVerified = true
        session.takeoverAvailable = { true }
        session.capturer = ScreenCapturer(options: session.configCapture(), clock: session.clock) { _ in }
        #expect(session.startRealtimeVideo(receiver: .local(try #require(url)), allowControl: true))
        // Duplicate start while active must refuse.
        #expect(!session.startRealtimeVideo(receiver: .local(try #require(url)), allowControl: true))

        // Privacy hold (e.g., focused password field without bounds) must immediately revoke realtime video.
        session.heldFrames(.noBounds, since: session.clock.now())
        // After hold clears and frames resume, stale old channel stays closed and a new one can start.
        session.heldFrames(nil, since: 0)
        #expect(session.startRealtimeVideo(receiver: .local(try #require(url)), allowControl: true))
    }

    @Test func testCaptureQualityPresetsAndScaledVideoRendererWatermark() throws {
        var opts = CaptureOptions()
        opts.apply(.ultra)
        #expect(opts.maxEdge == 3840 && opts.videoWidth == 1920 && opts.videoHeight == 1248 && opts.videoBitrate == 8_000_000)
        let renderer = try #require(ScreenVideoRenderer(width: opts.videoWidth, height: opts.videoHeight))
        let image = CIImage(color: .white).cropped(to: CGRect(x: 0, y: 0, width: 1024, height: 648))
        let frame = try #require(renderer.render(image, mapping: mapping, sequence: 7, capturedAt: 0,
                                                  context: context, markSequence: true))
        #expect(frame.sequence == 7)
        #expect(CVPixelBufferGetWidth(frame.pixels) == 1920 && CVPixelBufferGetHeight(frame.pixels) == 1248)
        #expect(try pixel(frame, x: 32, y: 1248 - 8) == 255)
        #expect(try pixel(frame, x: 56, y: 1248 - 8) == 0)
    }
}
private final class VideoFixtureState: @unchecked Sendable {
    let lock = NSLock()
    var address: URL?
    var metadata: Set<UInt32> = []
    var decoded: [UInt32: Double] = [:]
    var submitted: [UInt32: Double] = [:]
    var results: [Int: (Bool?, String?)] = [:]
    var receipt: (Int, Double)?
}
private struct HTTPFixture {
    func body(_ request: URLRequest) -> Data? {
        if let body = request.httpBody { return body }
        guard let stream = request.httpBodyStream else { return nil }
        stream.open()
        defer { stream.close() }
        var body = Data()
        var buffer = [UInt8](repeating: 0, count: 4_096)
        while stream.hasBytesAvailable {
            let count = stream.read(&buffer, maxLength: buffer.count)
            if count < 0 { return nil }
            if count == 0 { break }
            body.append(contentsOf: buffer.prefix(count))
        }
        return body
    }
}

private final class MockLiveSignaling: URLProtocol, @unchecked Sendable {
    nonisolated(unsafe) static var handler: ((URLRequest, @escaping (String?) -> Void) -> Void)?
    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        Self.handler?(request) { [weak self] answer in
            guard let self else { return }
            guard let address = self.request.url,
                  let answer, let body = try? JSONSerialization.data(withJSONObject: [
                      "session": ["id": "live_fixture"], "transport": ["type": "webrtc", "sdp": answer],
                  ]),
                  let response = HTTPURLResponse(url: address, statusCode: 201, httpVersion: "HTTP/1.1",
                                                 headerFields: ["Content-Type": "application/json"]) else {
                self.client?.urlProtocol(self, didFailWithError: URLError(.cannotParseResponse))
                return
            }
            self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            self.client?.urlProtocol(self, didLoad: body)
            self.client?.urlProtocolDidFinishLoading(self)
        }
    }

    override func stopLoading() {}
}
#endif
