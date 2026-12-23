import Foundation
import Testing
@testable import ArchiveCore

struct ProviderModelCatalogTests {
    typealias Catalog = ProviderModelCatalog

    @Test func routesOnlyUseTheSelectedAccount() throws {
        let routes = [
            ("OpenAI", "OPENAI_API_KEY", "api.openai.com", "/v1/models", "Authorization"),
            ("OpenRouter", "OPENROUTER_API_KEY", "openrouter.ai", "/api/v1/models/user", "Authorization"),
            ("Gemini", "GEMINI_API_KEY", "generativelanguage.googleapis.com", "/v1beta/models", "x-goog-api-key"),
            ("Anthropic", "ANTHROPIC_API_KEY", "api.anthropic.com", "/v1/models", "x-api-key"),
            ("DeepSeek", "DEEPSEEK_API_KEY", "api.deepseek.com", "/models", "Authorization")
        ]
        for (name, account, host, path, header) in routes {
            let source = try Catalog.Source(provider: name)
            let req = try source.request(key: " fixture-key\n")
            #expect(source.account == account && !source.custom)
            #expect(req.httpMethod == "GET" && req.httpBody == nil && !req.httpShouldHandleCookies)
            #expect(req.url?.host == host && req.url?.path == path && req.url?.scheme == "https")
            #expect(req.url?.absoluteString.contains("fixture-key") == false)
            #expect(req.value(forHTTPHeaderField: header) == (header == "Authorization" ? "Bearer fixture-key" : "fixture-key"))
            if name == "Anthropic" { #expect(req.value(forHTTPHeaderField: "anthropic-version") == "2023-06-01") }
            #expect(throws: Catalog.Failure.noCredential) { try source.request(key: " \n") }
            #expect(throws: Catalog.Failure.noCredential) { try source.request(key: "unsafe\nHeader: abc") }
        }
        #expect(Set(routes.map(\.0)) == Set(BrainLaunch.providers.filter { $0.keyAccount != nil }.map(\.name)))
        for name in ["MCP", "Demo", "Local", "Codex API Key", "Unknown"] {
            #expect(throws: Catalog.Failure.unsupported) { try Catalog.Source(provider: name) }
        }
    }

    @Test func configurationSnapshotsAreAccountSpecificAndNeverOpenAnInvalidOverride() throws {
        let sources = Catalog.sources(environment: [
            "OPENAI_BASE_URL": "https://proxy.invalid/v1", "GEMINI_BASE_URL": "http://remote.invalid/key"
        ], configText: nil)
        let selected = try #require(sources["OPENAI_API_KEY"])
        #expect(selected.endpoint.absoluteString == "https://proxy.invalid/v1/models")
        #expect(selected.custom && sources["GEMINI_API_KEY"] == nil)
        #expect(sources["ANTHROPIC_API_KEY"]?.custom == false)
        #expect(sources["OPENROUTER_API_KEY"]?.endpoint.host == "openrouter.ai")
        #expect(Catalog.sources(environment: [:], configText: nil).count == 5)
        #expect(Catalog.sources(environment: ["EX_C_USE_BASE_URL": "not a URL"], configText: nil).isEmpty)
    }

    @Test func invalidOverridesNeverFallBackToTheDefaultService() throws {
        for base in ["http://remote.invalid/v1", "https://user@remote.invalid/v1", "https://host.invalid/v1?token=leak",
                     "https://host.invalid/#fragment", "https://server.invalid/v1/../auth", "file:///dev/null",
                     "https://host.invalid:99999", "/", "  ", "not a URL"] {
            #expect(throws: Catalog.Failure.address) {
                try Catalog.Source.configured(provider: "OpenAI", environment: ["OPENAI_BASE_URL": base], configText: nil)
            }
        }
        let endpoint = try Catalog.Source.configured(provider: "OpenAI",
            environment: ["EX_C_USE_BASE_URL": "http://127.0.0.1:9000/v1/", "OPENAI_BASE_URL": "https://unselected.invalid"],
            configText: nil)
        #expect(endpoint.custom && endpoint.endpoint.absoluteString == "http://127.0.0.1:9000/v1/models")
        let anth = try Catalog.Source(provider: "Anthropic", baseURL: "https://fixture.invalid/")
        #expect(anth.endpoint.path == "/v1/models")
    }

    @Test func allPagesAreMergedWithoutFollowingReturnedURLs() async throws {
        for (name, field) in [("OpenAI", "after"), ("Anthropic", "after_id"), ("Gemini", "pageToken")] {
            let source = try Catalog.Source(provider: name)
            let gemini = name == "Gemini"
            var requests = [URLRequest]()
            let list = try await Catalog.collect(source: source, key: "synthetic") { request in
                requests.append(request)
                let body: String
                if gemini {
                    body = requests.count == 1
                        ? #"{"models":[{"name":"models/b","supportedGenerationMethods":["generateContent"]}],"nextPageToken":"p+/=2"}"#
                        : #"{"models":[{"name":"models/a","supportedGenerationMethods":["bidiGenerateContent"]},{"name":"models/b"}]}"#
                } else {
                    body = requests.count == 1
                        ? #"{"data":[{"id":"b"}],"last_id":"b","has_more":true,"next":"https://other.invalid/"}"#
                        : #"{"data":[{"id":"a"},{"id":"b"}],"has_more":false}"#
                }
                return (Data(body.utf8), 200)
            }
            #expect(list.map(\.id) == ["a", "b"])
            #expect(requests.count == 2)
            #expect(requests.allSatisfy { $0.url?.host == source.endpoint.host })
            let pageURL = try #require(requests.last?.url)
            let parts = try #require(URLComponents(url: pageURL, resolvingAgainstBaseURL: false))
            #expect(parts.queryItems?.first { $0.name == field }?.value == (gemini ? "p+/=2" : "b"))
            if gemini {
                #expect(parts.percentEncodedQuery?.contains("%2B") == true)
                #expect(list.first?.liveSpec == "gemini-live:a" && list.first?.forPlanning == false)
            }
        }
    }

    @Test func modelNamesAreDataAndNeverInstructionsOrCredentials() async throws {
        let source = try Catalog.Source(provider: "OpenRouter")
        let data = Data(#"{"data":[{"id":"vendor/model:free","architecture":{"input_modalities":["image","text"]}},{"id":"b"},{"id":"C.1"},{"id":"bad name"},{"id":"x\npress enter"},{"id":"a/../b"},{"id":"--mode"},{"id":"b"}]}"#.utf8)
        let models = try await Catalog.collect(source: source, key: "synthetic") { _ in (data, 200) }
        #expect(models.map(\.id) == ["vendor/model:free", "C.1", "b"])
        #expect(models.first?.acceptsImages == true)
        let open = try Catalog.Source(provider: "OpenAI")
        let kinds = try await Catalog.collect(source: open, key: "synthetic") { _ in
            (Data(#"{"data":[{"id":"gpt-6-luna"},{"id":"gpt-realtime-2.1"},{"id":"gpt-realtime-transcribe"}]}"#.utf8), 200)
        }
        #expect(kinds.compactMap(\.liveSpec) == ["openai-realtime:gpt-realtime-2.1"])
        #expect(!kinds.filter(\.forPlanning).map(\.id).contains("gpt-realtime-2.1"))
        for bad in [#"{"error":"failed"}"#, #"{"data":[{"id":"synthetic"}]}"#,
                    #"{"data":[{"id":"safe"}],"has_more":true}"#, "broken"] {
            await #expect(throws: Catalog.Failure.invalidData) {
                try await Catalog.collect(source: source, key: "synthetic") { _ in (Data(bad.utf8), 200) }
            }
        }
    }

    @Test func errorsAreBoundedAndRedacted() async throws {
        let source = try Catalog.Source(provider: "OpenAI")
        for (code, error) in [(302, Catalog.Failure.redirected), (401, .unauthorized), (403, .unauthorized),
                              (429, .rateLimited), (500, .unavailable)] {
            await #expect(throws: error) {
                try await Catalog.collect(source: source, key: "synthetic") { _ in
                    (Data("private-server-response".utf8), code)
                }
            }
            #expect(!error.message.contains("private-server-response"))
        }
        var count = 0
        await #expect(throws: Catalog.Failure.invalidData) {
            try await Catalog.collect(source: source, key: "synthetic") { _ in
                count += 1
                return (Data(#"{"data":[{"id":"a"}],"has_more":true,"last_id":"a"}"#.utf8), 200)
            }
        }
        #expect(count == 2)
    }
}
