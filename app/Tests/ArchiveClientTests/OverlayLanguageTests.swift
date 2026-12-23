import Foundation
import SwiftUI
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

@MainActor @Suite struct OverlayLanguageTests {
    @Test func statusIsLocalizedWithoutChangingWireLabels() {
        let model = BuddyModel()
        model.setLabel("Listening")
        ECUL10n.withLanguage(.zhHans) {
            #expect(BuddyState.working.word == "执行中")
            #expect(OverlayCopy.label(model.state, model.labelText) == "聆听中")
            #expect(OverlayCopy.label(.error, "No microphone audio") == "麦克风没有声音")
            #expect(ControlBanner.title == "WPin 正在控制您的电脑")
        }
        ECUL10n.withLanguage(.english) {
            #expect(BuddyState.working.word == "Working")
            #expect(OverlayCopy.label(model.state, model.labelText) == "Listening")
            #expect(OverlayCopy.label(.paused, "已暂停") == "Paused")
            #expect(OverlayCopy.label(.done, "已完成") == "Done")
            #expect(OverlayCopy.label(.error, "麦克风不可用") == "Microphone unavailable")
            #expect(OverlayCopy.label(.error, "自定义消息，麦克风不可用") == "自定义消息，麦克风不可用")
            #expect(ControlBanner.title == "WPin is controlling your Mac")
            #expect(ECUL10n.text("关闭回答（Esc）") == "Close answer (Esc)")
        }
        #expect(model.labelText == "Listening")
        #expect(BuddyState(label: "Working") == .working)
    }

    @Test func confirmationOnlyTranslatesTheStructuredSafetyEnvelope() {
        let line = #"type "等待确认（删除快捷键）""#
        let raw = "前台 · \(line)（输入内容涉及敏感或高风险操作关键词）"
        ECUL10n.withLanguage(.zhHans) {
            #expect(OverlayCopy.confirmation(raw) == raw)
        }
        ECUL10n.withLanguage(.english) {
            #expect(OverlayCopy.confirmation(raw) == "Foreground · \(line) (Input may trigger a high-risk action)")
            #expect(OverlayCopy.confirmation("press cmd+q（即将退出应用或关闭窗口/标签页）") ==
                    "press cmd+q (Quit app or close window/tab)")
            #expect(OverlayCopy.confirmation("自定义正文（删除快捷键）") == "自定义正文（删除快捷键）")
            #expect(OverlayCopy.confirmation("press cmd+q（自定义说明）") == "press cmd+q（自定义说明）")
        }
    }

    @Test func bothLanguagesRenderInTheSameControlHitArea() throws {
        for expanded in [false, true] {
            var images = Set<Data>()
            for language in [ECUInterfaceLanguage.zhHans, .english] {
                try ECUL10n.withLanguage(language) {
                    let banner = ControlBanner(phase: 0.5, expanded: expanded)
                    let renderer = ImageRenderer(content: banner)
                    renderer.scale = 2
                    let image = try #require(renderer.cgImage)
                    #expect(image.width == Int(2 * ControlBanner.width(expanded)))
                    images.insert(try #require(image.dataProvider?.data as Data?))
                }
            }
            #expect(images.count == 2)
        }
    }

    @Test func localizedControlPlansDoNotDiscloseTypedText() throws {
        var config = SessionConfig()
        config.mode = .background
        config.driveConsent = true
        config.automaticInput = true
        config.captureEnabled = false
        config.inputTap = false
        let overlay = OverlayController()
        let session = ClientSession(config: config, overlay: overlay, recording: RecordingPoster())
        session.takeoverAvailable = { true }
        session.opened()
        defer { session.close() }
        session.handle(Envelope(type: EventType.sessionCreated, ts: 0,
                                data: ["session": "synthetic", "automatic_input": true]))
        let line = #"type "复制回答""#
        let notice = overlay.controlNotice
        session.beginControlNotice(on: 2, activity: ControlPlan(action: line, intent: line), mode: "drive")
        notice.toggle()
        ECUL10n.withLanguage(.zhHans) {
            #expect(notice.plan.action == "输入文字" && notice.plan.intent == nil)
            #expect(notice.destination == "前台 · 共享画面")
        }
        try ECUL10n.withLanguage(.english) {
            #expect(notice.display == 2 && notice.expanded && notice.hasInput)
            #expect(notice.plan.action == "Type text" && notice.plan.intent == nil)
            #expect(notice.destination == "Foreground · Shared view")
            #expect(session.activeTarget(for: "drive") == "Foreground · Shared view")
            let display = try #require(session.visiblePlan(ControlPlan(action: line, intent: line)))
            #expect(display.action == "Type text" && display.intent == nil)
            let custom = try #require(session.visiblePlan(ControlPlan(action: line, intent: "复制回答")))
            #expect(custom.intent == "复制回答")
        }
        notice.stop()
        ECUL10n.withLanguage(.english) {
            #expect(!notice.hasInput && notice.display == nil && notice.destination.isEmpty)
            #expect(notice.plan.intent == nil)
        }
    }
}
