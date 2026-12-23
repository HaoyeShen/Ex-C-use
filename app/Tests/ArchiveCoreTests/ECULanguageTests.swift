import Foundation
import Testing
@testable import ArchiveCore

struct ECULanguageTests {
    @Test func resolvesLanguageIndependentlyOfRegionAndInputSource() {
        for tag in ["zh", "zh_CN", "zh-Hans-CN", "zh-Hant-TW", "ZH-hk", "yue-Hant", "cmn-Hans"] {
            #expect(ECUInterfaceLanguage.system.resolved(preferredLanguages: [tag, "en-US"]) == .zhHans)
        }
        for tags in [["en-CN", "zh-Hans"], ["fr-FR"], [], [" ", "en-US"]] {
            #expect(ECUInterfaceLanguage.system.resolved(preferredLanguages: tags) == .english)
        }
        #expect(ECUInterfaceLanguage.english.resolved(preferredLanguages: ["zh-Hans"]) == .english)
        #expect(ECUInterfaceLanguage.zhHans.resolved(preferredLanguages: ["en-US"]) == .zhHans)
        #expect(ECUInterfaceLanguage(stored: nil) == .system)
        #expect(ECUInterfaceLanguage(stored: "unsupported") == .system)
        for option in ECUInterfaceLanguage.allCases {
            #expect(ECUInterfaceLanguage(stored: option.rawValue) == option)
        }
    }

    @Test func scopedLanguageIsReversibleAndDoesNotTranslateArbitraryText() {
        let original = ECUL10n.language
        ECUL10n.withLanguage(.english) {
            #expect(ECUL10n.isEnglish)
            #expect(ECUInterfaceLanguage.allCases.map(\.title) == ["System Default", "简体中文", "English"])
            #expect(ECUL10n.text("界面语言") == "Language")
            #expect(ECUL10n.text("安全测试 任务记录") == "安全测试 任务记录")
            #expect(ECUL10n.text("session.settings") == "session.settings")
            #expect(CaptureQuality.ultra.localizedTitle == "Original 4K")
            #expect(CaptureQuality.ultra.rawValue == "ultra")
            #expect(AgentCLI.gemini.buttonTitle == "Use Gemini CLI")
            #expect(ECUL10n.choose("前台", "Foreground") == "Foreground")
            ECUL10n.withLanguage(.zhHans) {
                #expect(!ECUL10n.isEnglish)
                #expect(ECUInterfaceLanguage.system.title == "跟随系统")
                #expect(ECUL10n.text("界面语言") == "界面语言")
                #expect(CaptureQuality.ultra.localizedTitle == CaptureQuality.ultra.titleCN)
                #expect(AgentCLI.gemini.buttonTitle == "使用 Gemini CLI")
            }
            #expect(ECUL10n.isEnglish)
        }
        #expect(ECUL10n.language == original)
    }

    @Test func shortcutMessagesSwitchWithoutChangingBlockingPolicy() throws {
        let copy = try #require(Shortcut("cmd+c"))
        let escape = try #require(Shortcut("escape"))
        for language in [ECUInterfaceLanguage.english, .zhHans] {
            try ECUL10n.withLanguage(language) {
                let first = try #require(ShortcutRules.conflict(copy))
                let stop = try #require(ShortcutRules.conflict(escape))
                let soft = try #require(ShortcutRules.conflict(.defaultTalk))
                #expect(first.blocking && stop.blocking && !soft.blocking)
                #expect(first.message.contains(language == .english ? "Copy" : "复制"))
                #expect(stop.message.contains(language == .english ? "twice" : "两次"))
                #expect(soft.message.contains(language == .english ? "input source" : "输入法"))
                for known in ShortcutRules.known where known.name != "Spotlight" {
                    if language == .english { #expect(ECUL10n.text(known.name) != known.name) }
                }
            }
        }
    }
}
