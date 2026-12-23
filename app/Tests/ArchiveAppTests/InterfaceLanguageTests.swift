import AppKit
import SwiftUI
import ArchiveCore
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
