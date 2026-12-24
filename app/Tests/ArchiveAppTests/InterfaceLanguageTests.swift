import AppKit
import SwiftUI
import ArchiveCore
@testable import ArchiveClient
import Testing
@testable import ArchiveApp

@MainActor
struct InterfaceLanguageTests {
    @Test func livePreferenceAndSystemNotificationsPreserveSettings() async throws {
        let store = PreviewPreferences()
        store.set("ja", forKey: "voiceLanguage")
        store.set("fixture-provider", forKey: "provider")
        let state = AppState(store: store, rehearsal: true)
        let center = NotificationCenter()
        var languages = ["zh-Hant-HK"]
        var rendered: [ECUInterfaceLanguage] = []
        state.observeInterfaceLanguage(center: center, preferred: { languages }, apply: { rendered.append($0) })
        #expect(state.interfaceLanguage == .system && rendered == [.zhHans])
        #expect(store.object(forKey: "interfaceLanguage") == nil)

        func send(_ name: Notification.Name) async {
            center.post(name: name, object: nil)
            await withCheckedContinuation { continuation in
                DispatchQueue.main.async { continuation.resume() }
            }
        }
        languages = ["en-US"]
        await send(NSLocale.currentLocaleDidChangeNotification)
        #expect(rendered == [.zhHans, .english])
        #expect(store.object(forKey: "interfaceLanguage") == nil)
        state.interfaceLanguage = .zhHans
        #expect(rendered == [.zhHans, .english, .zhHans])
        await send(NSApplication.didBecomeActiveNotification)
        #expect(rendered.count == 3)
        #expect(store.string(forKey: "interfaceLanguage") == "zh-Hans")
        let restored = AppState(store: store, rehearsal: true)
        #expect(restored.interfaceLanguage == .zhHans)

        state.interfaceLanguage = .system
        #expect(rendered.last == .english)
        languages = ["zh-CN"]
        await send(NSApplication.didBecomeActiveNotification)
        await send(NSLocale.currentLocaleDidChangeNotification)
        #expect(rendered == [.zhHans, .english, .zhHans, .english, .zhHans])
        #expect(state.languageRevision == 5)
        #expect(store.string(forKey: "interfaceLanguage") == "system")
        #expect(store.string(forKey: "voiceLanguage") == "ja")
        #expect(store.string(forKey: "provider") == "fixture-provider")
    }

    // Inspect what is actually sent to the custom surface, including the
    // checkmark and symbol. A menu without titles is not a usable picker.
    @Test func globeMenuShowsAndSelectsEachLanguage() throws {
        _ = NSApplication.shared
        let state = ConsoleSample().model
        let hub = ArchiveHub(state: state, links: HarnessInventory(snapshot: []))
        let choices = ECUInterfaceLanguage.allCases
        for language in [ECUInterfaceLanguage.zhHans, .english] {
            let titles = [language == .english ? "System Default" : "跟随系统", "简体中文", "English"]
            for index in [1, 2, 0] {
                let rows = ECUL10n.withLanguage(language) { hub.languageMenuItems }
                try #require(rows.map(\.title) == titles)
                #expect(rows.map(\.selected) == choices.map { $0 == state.interfaceLanguage })
                for row in rows {
                    if let name = row.symbol {
                        #expect(NSImage(systemSymbolName: name, accessibilityDescription: nil) != nil)
                    } else {
                        #expect(row.monogram?.isEmpty == false)
                    }
                }
                #expect(rows[index].enabled)
                let invoke = try #require(rows[index].invoke)
                invoke()
                #expect(state.interfaceLanguage == choices[index])
                #expect(state.defaults.string(forKey: "interfaceLanguage") == choices[index].rawValue)
            }
        }
    }

    @Test func glassChoiceDoesNotReapplySelectionOrWriteThroughStaleCallbacks() throws {
        var value = "A"
        var changes = 0
        let choice = WingpinChoice("Fixture", selection: Binding(get: { value }, set: { value = $0; changes += 1 }),
                                   choices: ["A", "B", "A", "C"], title: { $0 })
        let rows = choice.items
        #expect(rows.map(\.title) == ["A", "B", "C"])
        rows[0].invoke?()
        #expect(changes == 0)
        rows[1].invoke?()
        rows[2].invoke?()
        #expect(changes == 1 && value == "B")
        #expect(choice.items.map(\.selected) == [false, true, false])
    }

    @Test func choosingCaptureQualityPreservesSharedTargetModelAndLanguage() throws {
        let state = ConsoleSample().model
        state.captureMode = .app
        state.privateApp = "Synthetic"
        state.model = "test-model"
        state.interfaceLanguage = .zhHans
        state.captureQuality = .balanced
        let hub = ArchiveHub(state: state, links: HarnessInventory(snapshot: []))
        let choices = hub.qualityChoice.items
        #expect(choices.count == CaptureQuality.allCases.count)
        #expect(choices.filter(\.selected).count == 1)
        choices.last?.invoke?()
        #expect(state.captureQuality == .ultra)
        #expect(state.interfaceLanguage == .zhHans)
        #expect(state.model == "test-model")
        #expect(state.captureMode == .app && state.privateApp == "Synthetic")
    }

    @Test func segmentedPickerChangesOnlyTheIsolatedPreference() async throws {
        _ = NSApplication.shared
        let state = ConsoleSample().model
        var rendered: [ECUInterfaceLanguage] = []
        state.observeInterfaceLanguage(center: NotificationCenter(), preferred: { ["zh-Hans"] },
                                       apply: { rendered.append($0) })
        let window = AppWindows.make("controls", state: state, links: HarnessInventory(snapshot: []))
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.close() }
        let host = try #require(window.contentView as? NSHostingView<ArchiveHub>)
        func picker(in view: NSView) -> NSSegmentedControl? {
            if let picker = view as? NSSegmentedControl, picker.segmentCount == 3 { return picker }
            for child in view.subviews {
                if let match = picker(in: child) { return match }
            }
            return nil
        }
        for _ in 0..<80 where picker(in: host) == nil {
            host.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(10))
        }
        for index in [2, 1, 2, 0] {
            let picker = try #require(picker(in: host))
            let labels = (0..<picker.segmentCount).compactMap { picker.label(forSegment: $0) }
            #expect(labels == ECUInterfaceLanguage.allCases.map(\.title))
            picker.selectedSegment = index
            try #require(picker.sendAction(picker.action, to: picker.target))
            try await Task.sleep(for: .milliseconds(30))
            let language = ECUInterfaceLanguage.allCases[index]
            #expect(state.interfaceLanguage == language)
            #expect(state.defaults.string(forKey: "interfaceLanguage") == language.rawValue)
            #expect(host.rootView.navigation.section == .controls)
            #expect(host.frame.size == ArchiveHub.size)
        }
        #expect(rendered == [.zhHans, .english, .zhHans, .english, .zhHans])
    }

    @Test func navigationIDsAndConsentSurviveSwitching() {
        let state = ConsoleSample().model
        let scope = state.captureMode
        let consent = state.driveConsent
        let provider = state.provider
        let route = ArchiveNavigation("onboarding")
        route.show(.model)
        let path = route.path
        for language in [ECUInterfaceLanguage.english, .zhHans, .system] {
            state.interfaceLanguage = language
            ECUL10n.withLanguage(language) {
                #expect(route.path == path)
                #expect(route.backTitle == (ECUL10n.isEnglish ? "Sharing" : "共享权限"))
                #expect(ArchivePage.controls.title == (ECUL10n.isEnglish ? "Controls" : "操作体验"))
                #expect(ArchivePage.controls.id == "操作体验")
            }
        }
        #expect(state.captureMode == scope && state.driveConsent == consent)
        #expect(state.provider == provider)
        #expect(!state.onboarded)
    }
}
