import ArchiveCore
import Testing
@testable import ArchiveApp

/// #1237: Live is refused while the voice stays on this Mac, and the refusal
/// names the setting that keeps it there. It used to name the "Voice stays on
/// this Mac" switch every time, also when that switch was off.
@MainActor
@Suite struct LiveRefusedTests {
    /// Live asked for and refused: nothing opened, no consent asked.
    func refused(model: String = "", voiceLocal: Bool = false, brain: Bool? = nil) -> (short: String, full: String) {
        let state = onboardingState()
        state.speechModel = model
        state.voiceLocal = voiceLocal
        state.brainReportsVoiceLocal = brain
        ECUL10n.withLanguage(.zhHans) { state.setLive(true) }
        #expect(!state.live && !state.wantsLive && !state.needsDisclosure)
        #expect(state.overlay.model.state == .error && state.answerIsProblem)
        return (state.overlay.model.labelText, state.answer ?? "")
    }

    @Test func aSpeechModelIsNamedInsteadOfTheSwitch() {
        for brain in [nil, false, true] as [Bool?] {
            let said = refused(model: "whisper:small", brain: brain)
            #expect(said.short == "Whisper Small 已启用，实时协作已关闭")
            #expect(said.full.contains("任务模型 → 高级设置") && said.full.contains("停用离线模型"))
            #expect(!said.full.contains("本地语音识别"))  // that switch is off already
            // A brain someone else started ignores the picked model: no promise about where the voice goes.
            #expect(said.full.contains("共享麦克风和画面"))
        }
    }

    @Test func theSwitchIsNamedWhenItIsOn() {
        let said = refused(voiceLocal: true, brain: true)
        #expect(said.short == "已开启本地语音识别，实时协作已关闭")
        #expect(said.full.contains("关闭“本地语音识别”") && !said.full.contains("离线模型"))
    }

    /// Changing only one of them would leave Live refused.
    @Test func bothAreNamedWhenBothAreOn() {
        let said = refused(model: "parakeet:v3", voiceLocal: true)
        #expect(said.short == "Parakeet v3 已启用，实时协作已关闭")
        #expect(said.full.contains("停用离线模型") && said.full.contains("关闭“本地语音识别”"))
    }

    /// Both settings are off and the connected brain keeps the voice here by
    /// its own choice: no setting in the app to send the user to.
    @Test func theBrainIsNamedWhenNoSettingHereKeepsTheVoice() {
        let said = refused(brain: true)
        #expect(said.short == "当前服务未允许实时协作")
        #expect(!said.full.contains("--stt") && !said.full.contains("config.toml"))
        #expect(said.full.contains("重新连接") && said.full.contains("内置服务"))
    }

    @Test func onboardingSaysASpeechModelKeepsLiveOff() {
        let state = onboardingState()
        #expect(!state.voiceKeptLocal)
        state.speechModel = "whisper:small"
        #expect(state.voiceKeptLocal && ArchiveHub.localVoiceNote.contains("实时协作关闭"))
    }
}
