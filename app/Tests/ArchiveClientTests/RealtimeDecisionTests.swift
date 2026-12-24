import Foundation
import Testing
@testable import ArchiveClient

/// Only handles an in-memory URL. Never goes through a DNS resolver or a provider.
private final class DecisionFixtureProtocol: URLProtocol, @unchecked Sendable {
    static let started = DispatchSemaphore(value: 0)
    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }
    override func startLoading() {
        guard let url = request.url, url.host == "ecu.invalid" else {
            client?.urlProtocol(self, didFailWithError: URLError(.unsupportedURL))
            return
        }
        if url.path == "/pending" {
            Self.started.signal()
            return
        }
        let response = HTTPURLResponse(url: url, statusCode: 200, httpVersion: nil,
                                       headerFields: ["Set-Cookie": "fixture=discard; Path=/"])!
        let echo = request.value(forHTTPHeaderField: "Cookie") ?? url.path
        client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
        client?.urlProtocol(self, didLoad: Data(echo.utf8))
        client?.urlProtocolDidFinishLoading(self)
    }
    override func stopLoading() {}
}

@Suite struct RealtimeDecisionTests {
    @Test func useCurrentImageAndReturnOnlyOneAction() {
        let px = RealtimeVisionModel.instruction(width: 1024, height: 576, space: .pixels)
        let normalized = RealtimeVisionModel.instruction(width: 1024, height: 576, space: .normalized1000)
        #expect(px.contains("X<1024") && px.contains("Y<576"))
        #expect(normalized.contains("0..1000") && !normalized.contains("X<1024"))
        for instruction in [px, normalized] {
            #expect(instruction.contains("最新图") && instruction.contains("立即"))
            #expect(instruction.contains("observe") && instruction.contains("勿猜测或重发"))
            #expect(instruction.contains("全部目标") && instruction.contains("DONE"))
            #expect(instruction.contains("未达成") && instruction.contains("不点禁用项"))
            #expect(instruction.contains("明确未执行") && instruction.contains("重新定位"))
            #expect(instruction.contains("不替用户确认") && instruction.contains("无需再点击"))
        }
    }

    @Test func customEndpointsAreScopedToTheirOwnProviderAndValidatedBeforeKeyLookup() {
        #expect(RealtimeVisionModel.chatEndpoint(base: "https://vision.invalid/v1/")?.absoluteString ==
                "https://vision.invalid/v1/chat/completions")
        for base in ["http://remote.invalid", "https://name:pass@vision.invalid", "https://vision.invalid?api-key=a",
                     "https://vision.invalid:99999", "https://vision.invalid/#fragment", "https://vision.invalid/../v1"] {
            #expect(RealtimeVisionModel.chatEndpoint(base: base) == nil)
        }
        let channel = connection()
        defer { channel.close() }
        var keyRead = false
        let env = ["OPENAI_BASE_URL": "https://ecu.invalid", "OPENROUTER_BASE_URL": "http://remote.invalid",
                   "DEEPSEEK_BASE_URL": "http://remote.invalid"]
        for vendor in ["openrouter", "deepseek", "openai-compatible"] {
            let response = RealtimeVisionModel.requestDecision(
                connection: channel, modelSpec: vendor + ":fixture", task: "fixture", historyNotes: [],
                jpegData: Data([0]), width: 10, height: 10,
                apiKeyProvider: { _ in keyRead = true; return nil },
                timeoutSeconds: 1, environment: vendor == "openai-compatible" ? [:] : env)
            guard case .failure(let e) = response else { Issue.record("无效地址却已接受"); continue }
            #expect(e.code == 3 && !keyRead)
        }
    }

    @Test func neverPickOneCommandFromAnAmbiguousReply() {
        for reply in ["observe", "observe\nclick 10 10", "click 1 2\nDONE", "click 1 2 3",
                      "click 1 2\nclick 3 4", "double 10 22 later", "doner", "DONEx", ""] {
            if case .reobserve = RealtimeVisionModel.parseResponse(reply, width: 30, height: 30) {
                continue
            }
            Issue.record("歧义响应必须重新观察")
        }
        #expect(RealtimeVisionModel.parseResponse("DONE \"3/3\"", width: 30, height: 30) == .done(summary: "3/3"))
    }

    @Test func rejectIncompleteOrRefusedCoordinates() throws {
        let message = ["content": "click 42 8"]
        func content(_ choices: [[String: Any]]) throws -> String? {
            let data = try JSONSerialization.data(withJSONObject: ["choices": choices])
            return RealtimeVisionModel.completeDecision(from: data)
        }
        #expect(try content([["message": message, "finish_reason": "stop"]]) == "click 42 8")
        #expect(try content([["message": message]]) == "click 42 8")
        for stop in ["length", "content_filter", "tool_calls", ""] {
            #expect(try content([["message": message, "finish_reason": stop]]) == nil)
        }
        #expect(try content([["message": message, "finish_reason": NSNull()]]) == nil)
        #expect(try content([["message": message], ["message": message]]) == nil)
        #expect(try content([["message": ["content": "click 42 8", "refusal": "no"]]]) == nil)
        #expect(try content([["message": ["content": "  "]]]) == nil)
    }

    private func connection() -> RealtimeVisionModel.Connection {
        let config = URLSessionConfiguration.ephemeral
        config.protocolClasses = [DecisionFixtureProtocol.self]
        return RealtimeVisionModel.Connection(timeout: 3, configuration: config)
    }

    @Test func independentRequestsAndTaskLifetime() throws {
        let channel = connection()
        for n in 0..<3 {
            let req = URLRequest(url: URL(string: "https://ecu.invalid/\(n)")!)
            let (data, status) = try channel.receive(req, timeout: 2)
            #expect(status == 200 && data == Data("/\(n)".utf8))
        }
        channel.close()
        channel.close()
        let req = URLRequest(url: URL(string: "https://ecu.invalid/ended")!)
        do {
            _ = try channel.receive(req, timeout: 2)
            Issue.record("任务结束后不能发出新请求")
        } catch {
            #expect((error as NSError).code == NSURLErrorCancelled)
        }
    }

    @Test func stopInterruptsAnOutstandingRequest() {
        let channel = connection()
        defer { channel.close() }
        let finished = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            defer { finished.signal() }
            let req = URLRequest(url: URL(string: "https://ecu.invalid/pending")!)
            do {
                _ = try channel.receive(req, timeout: 3)
                Issue.record("已撤回的请求不得产生决策")
            } catch {
                #expect((error as NSError).code == NSURLErrorCancelled)
            }
        }
        #expect(DecisionFixtureProtocol.started.wait(timeout: .now() + 2) == .success)
        channel.close()
        #expect(finished.wait(timeout: .now() + 1) == .success)
    }
}
