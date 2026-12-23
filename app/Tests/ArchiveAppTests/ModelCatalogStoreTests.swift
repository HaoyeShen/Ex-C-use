import AppKit
import SwiftUI
import Testing
@testable import ArchiveCore
@testable import ArchiveApp

@MainActor
struct ModelCatalogStoreTests {
    typealias Catalog = ProviderModelCatalog

    private actor Fixture {
        var calls = 0
        private var release: CheckedContinuation<Void, Never>?
        private var ready: CheckedContinuation<Void, Never>?
        func request(_ source: Catalog.Source) async throws -> [Catalog.Item] {
            calls += 1
            let sequence = calls
            if sequence == 1 {
                ready?.resume()
                ready = nil
                // Deliberately disregard cancellation, as an old response can
                // already be en route to the main actor when a key is replaced.
                await withCheckedContinuation { release = $0 }
            }
            if sequence == 3 { throw Catalog.Failure.timeout }
            if sequence == 4 { throw Catalog.Failure.unauthorized }
            return [Catalog.Item(id: "model-\(sequence)", liveSpec: nil, acceptsImages: nil, forPlanning: true)]
        }
        func waitForRequest() async {
            if calls == 0 { await withCheckedContinuation { ready = $0 } }
        }
        func finish() { release?.resume(); release = nil }
    }

    @Test func cachedListsCannotCrossKeyReplacement() async throws {
        let source = try Catalog.Source(provider: "OpenAI")
        let fixture = Fixture()
        let model = ModelCatalogStore(load: { try await fixture.request($0) })
        let first = try #require(model.refresh(source))
        await fixture.waitForRequest()
        #expect(model.refresh(source) == nil)
        let manual = model.refresh(source, manual: true)
        #expect(manual == first)
        #expect(await fixture.calls == 1)
        model.invalidate(account: source.account)
        #expect(first.isCancelled && model.entries.isEmpty)
        let next = try #require(model.refresh(source))
        await next.value
        await fixture.finish()
        await first.value
        #expect(model.entries[source]?.items.map(\.id) == ["model-2"])
        #expect(model.entries[source]?.loaded == true)
        await model.refresh(source, manual: true)?.value
        #expect(model.entries[source]?.failure == .timeout)
        #expect(model.entries[source]?.items.map(\.id) == ["model-2"])
        await model.refresh(source, manual: true)?.value
        #expect(model.entries[source]?.failure == .unauthorized)
        #expect(model.entries[source]?.items.isEmpty == true)
    }

    @Test func catalogSelectionDoesNotMutateTheSavedProviderOrModel() async throws {
        let state = ConsoleSample().model
        let choice = (state.provider, state.model, state.personalProvider, state.personalModel, state.liveProvider)
        let source = try Catalog.Source(provider: "OpenAI", baseURL: "https://service.invalid/v1")
        let model = ModelCatalogStore(load: { _ in
            [Catalog.Item(id: "gpt-6-luna", liveSpec: nil, acceptsImages: true, forPlanning: true),
             Catalog.Item(id: "gpt-realtime", liveSpec: "openai-realtime:gpt-realtime", acceptsImages: nil, forPlanning: false)]
        })
        #expect(model.refresh(source) == nil)
        await model.refresh(source, manual: true)?.value
        let entry = try #require(model.entries[source])
        #expect(entry.visible(live: true).compactMap(\.liveSpec) == ["openai-realtime:gpt-realtime"])
        #expect(entry.visible(live: false).map(\.id) == ["gpt-6-luna"])
        #expect(CatalogResults.matches(entry.items, query: " LUNA ").map(\.id) == ["gpt-6-luna"])
        #expect(CatalogResults.matches(entry.items, query: "NONEXISTENT").isEmpty)
        #expect(CatalogResults.matches(entry.items, query: "").count == 2)
        var draft = "custom-model"
        let view = CatalogResults(options: entry.items, selected: draft, choose: { draft = $0.id }, close: {})
        view.choose(entry.items[0])
        #expect(draft == "gpt-6-luna")
        #expect(state.provider == choice.0 && state.model == choice.1)
        #expect(state.personalProvider == choice.2 && state.personalModel == choice.3)
        #expect(state.liveProvider == choice.4)
    }

    @Test func activityLabelsSwitchAfterRecordingWithoutRetainingTypedPayload() throws {
        for (automatic, line) in [(true, "type \"sensitive-fixture\""), (false, "type #5 \"sensitive-fixture\"")] {
            var step = Step(id: "test", line: line, text: "", status: .done)
            ECUL10n.withLanguage(.zhHans) { step.describe(command: line, automatic: automatic, route: .drive) }
            let data = try JSONEncoder().encode(step)
            #expect(!String(decoding: data, as: UTF8.self).contains("sensitive-fixture"))
            let restored = try JSONDecoder().decode(Step.self, from: data)
            #expect(restored.line.isEmpty)
            #expect(ECUL10n.withLanguage(.english) { restored.displayText } == (automatic ? "Foreground · Type text" : "Type text"))
            #expect(ECUL10n.withLanguage(.zhHans) { restored.displayText } == (automatic ? "前台 · 输入文字" : "输入文字"))
        }
        let old = Step(id: "earlier", line: "press return", text: "Pressed return", status: .done)
        #expect(ECUL10n.withLanguage(.zhHans) { old.displayText } == "按下 return")
        let literal = Step(id: "generated", line: "", text: "文字 / text", status: .active)
        #expect(ECUL10n.withLanguage(.english) { literal.displayText } == "文字 / text")
    }

    @Test func currentGateAlertSurvivesLanguageChangesAndCannotDismissOtherMessages() {
        let state = ConsoleSample().model
        let p = BrainLaunch.provider(named: "MCP")
        state.answer = RealtimeNotice.missingApp.text
        state.answerIsProblem = true
        state.realtimeAnswer = .missingApp
        state.realtimeNotice = .missingApp
        for language in [ECUInterfaceLanguage.english, .zhHans, .english] {
            ECUL10n.withLanguage(language) {
                #expect(state.displayedAnswer == state.realtimeVisualDetail)
                #expect(state.displayedAnswer?.contains(language == .english ? "one shared app" : "单个共享应用") == true)
                #expect(p.keyHint.contains(language == .english ? "connected client" : "已接入客户端"))
                #expect(RealtimeNotice.connecting.clearsOnConnect)
                #expect(!RealtimeNotice.missingApp.clearsOnConnect)
            }
        }
        state.answer = "实时视觉控制 用户输入 Live vision"
        state.dismissRealtimeVisualNotice()
        #expect(state.answer == "实时视觉控制 用户输入 Live vision")
        #expect(state.answerIsProblem)
    }
}
