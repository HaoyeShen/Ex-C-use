import ArchiveCore
import CoreImage
import CoreVideo
import Foundation
import ImageIO
import Testing
@testable import ArchiveClient

/// An in-memory HTTP fixture. Any request outside this synthetic destination
/// fails in the protocol class. Never use process credentials or a live provider.
private final class VisionHTTPFixture: URLProtocol, @unchecked Sendable {
    struct Attempt: Equatable, Sendable {
        let model: String
        let effort: String?
        let detail: String?
        let modern: Bool
        let hasTemperature: Bool
    }
    final class Trace: @unchecked Sendable {
        private let lock = NSLock()
        private var seen: [Attempt] = []
        func append(_ attempt: Attempt) -> Int {
            lock.withLock { seen.append(attempt); return seen.count }
        }
        var attempts: [Attempt] { lock.withLock { seen } }
    }
    static let trace = Trace()
    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        do {
            guard let url = request.url, url.host == "vision.invalid", url.scheme == "https",
                  url.path == "/v1/chat/completions", request.httpMethod == "POST" else {
                throw URLError(.unsupportedURL)
            }
            var data = request.httpBody ?? Data()
            if data.isEmpty, let stream = request.httpBodyStream {
                stream.open()
                defer { stream.close() }
                var bytes = [UInt8](repeating: 0, count: 4096)
                while data.count < 64 * 1024 {
                    let n = stream.read(&bytes, maxLength: 4096)
                    guard n > 0 else { break }
                    data.append(contentsOf: bytes.prefix(n))
                }
            }
            guard let body = try JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let model = body["model"] as? String, let messages = body["messages"] as? [[String: Any]],
                  let parts = messages.last?["content"] as? [[String: Any]],
                  let image = parts.first?["image_url"] as? [String: String] else { throw URLError(.badURL) }
            let attempt = Attempt(model: model, effort: body["reasoning_effort"] as? String,
                                  detail: image["detail"], modern: body["max_completion_tokens"] != nil,
                                  hasTemperature: body["temperature"] != nil)
            let index = Self.trace.append(attempt)
            let failure: String? = index == 1 ? "unsupported parameter 'reasoning_effort'" :
                index == 2 ? "unsupported image_url.detail" : nil
            let response = HTTPURLResponse(url: url, statusCode: failure == nil ? 200 : 400,
                                           httpVersion: nil, headerFields: nil)!
            let payload = failure.map { #"{"error":{"message":"\#($0)"}}"# }
                ?? #"{"choices":[{"message":{"content":"click 9 12"},"finish_reason":"stop"}]}"#
            client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            client?.urlProtocol(self, didLoad: Data(payload.utf8))
            client?.urlProtocolDidFinishLoading(self)
        } catch {
            client?.urlProtocol(self, didFailWithError: error)
        }
    }
    override func stopLoading() {}
}

struct VisionFeedbackTests {
    @Test func requestTuningIsExactAndScopedToOneConnection() throws {
        func channel() -> RealtimeVisionModel.Connection {
            let cfg = URLSessionConfiguration.ephemeral
            cfg.protocolClasses = [VisionHTTPFixture.self]
            return .init(timeout: 2, configuration: cfg)
        }
        let first = channel(), second = channel()
        defer { first.close(); second.close() }
        func ask(_ conn: RealtimeVisionModel.Connection, reconsider: Bool = false,
                 spec: String = "openai:gpt-6-luna") throws {
            let reply = try RealtimeVisionModel.requestDecision(
                connection: conn, modelSpec: spec, task: "fixture", historyNotes: [],
                jpegData: Data("SYNTHETIC".utf8), width: 80, height: 80, apiKeyProvider: { _ in "fixture" },
                timeoutSeconds: 2, reconsidering: reconsider,
                environment: ["EX_C_USE_BASE_URL": "https://vision.invalid/v1"]).get()
            #expect(reply == "click 9 12")
        }
        try ask(first)
        try ask(first)
        try ask(second, reconsider: true)
        try ask(second)
        try ask(second, spec: "openai-compatible:gpt-6-luna")
        let requests = VisionHTTPFixture.trace.attempts
        #expect(requests.map(\.effort) == ["none", nil, nil, nil, nil, "none", nil])
        #expect(requests.map(\.detail) == ["high", "high", nil, nil, "high", "high", "high"])
        #expect(requests.allSatisfy { $0.modern && !$0.hasTemperature && $0.model == "gpt-6-luna" })
    }

    @Test func fallbackDoesNotResetAnInFlightPostActionFence() {
        let covers = ScreenCapturer.coversFeedbackRefresh(pending:now:fallback:)
        #expect(covers(0.010, 0.008, true))
        #expect(covers(0.010, 0.031, true))
        #expect(!covers(0.010, 0.031, false))
        #expect(!covers(0.010, 0.061, true))
        #expect(!covers(0.100, 0.010, true))
        #expect(!covers(nil, 0.010, true))
        #expect(!covers(.nan, 0.010, true))
    }

    @Test func exactCropNeverEncodesAdjacentPixels() throws {
        // The top-left content rectangle is solid green on red. Flipping the
        // Y origin or sending the whole video canvas will fail this check.
        var pb: CVPixelBuffer?
        let attrs = [kCVPixelBufferIOSurfacePropertiesKey: [:] as [String: Any]] as CFDictionary
        try #require(CVPixelBufferCreate(nil, 128, 96, kCVPixelFormatType_32BGRA, attrs, &pb) == kCVReturnSuccess)
        let pixels = try #require(pb)
        let crop = CGRect(x: 16, y: 8, width: 80, height: 32)
        let red = CIImage(color: .red).cropped(to: CGRect(x: 0, y: 0, width: 128, height: 96))
        let green = CIImage(color: .green).cropped(to: CGRect(x: 16, y: 56, width: 80, height: 32))
        let context = CIContext()
        context.render(green.composited(over: red), to: pixels)
        let encoded = try #require(RealtimeVisionModel.encodeCroppedJPEG(pixelBuffer: pixels, content: crop))
        let image = try #require(CIImage(data: encoded.data))
        #expect(image.extent == CGRect(x: 0, y: 0, width: 80, height: 32))
        var bytes = [UInt8](repeating: 0, count: 80 * 32 * 4)
        context.render(image, toBitmap: &bytes, rowBytes: 320, bounds: image.extent,
                       format: .RGBA8, colorSpace: CGColorSpace(name: CGColorSpace.sRGB))
        #expect(stride(from: 0, to: bytes.count, by: 4).allSatisfy {
            bytes[$0] < 30 && bytes[$0 + 1] > 220 && bytes[$0 + 2] < 30
        })
        let invalid: [CGRect] = [.zero, .null, .infinite, crop.offsetBy(dx: -17, dy: 0),
                                 crop.offsetBy(dx: 0.5, dy: 0), crop.offsetBy(dx: 33, dy: 0),
                                 crop.offsetBy(dx: 0, dy: 57), CGRect(x: CGFloat.nan, y: 0, width: 12, height: 8),
                                 CGRect(x: 42, y: 0, width: -12, height: 8)]
        for rect in invalid {
            #expect(RealtimeVisionModel.encodeCroppedJPEG(pixelBuffer: pixels, content: rect) == nil)
        }
        #expect(RealtimeVisionModel.encodeCroppedJPEG(pixelBuffer: pixels, content: crop, quality: .nan) == nil)
    }
}
