import ArchiveCore
import Combine
import Foundation

/// Overlay panels have independent hosting views. Refresh their text without
/// rebuilding a panel, resetting its countdown or moving the pointer.
final class OverlayLanguage: ObservableObject {
    @MainActor static let shared = OverlayLanguage()
    let objectWillChange = NotificationCenter.default.publisher(for: ECUL10n.didChange)
        .receive(on: RunLoop.main).map { _ in () }
}

enum OverlayCopy {
    /// The hub formats a confirmation as an optional route, the original
    /// command and a safety reason in parentheses. Preserve the command and
    /// any quoted data verbatim. Unknown formats must remain fully visible.
    static func confirmation(_ summary: String) -> String {
        guard ECUL10n.isEnglish, summary.hasSuffix("）"), let split = summary.lastIndex(of: "（") else {
            return summary
        }
        let reason = String(summary[summary.index(after: split)...].dropLast())
        let explanation: String
        let focus = "当前焦点控件可能执行不可逆操作："
        switch reason {
        case "即将退出应用或关闭窗口/标签页": explanation = "Quit app or close window/tab"
        case "删除快捷键": explanation = "Delete shortcut"
        case "发送/提交快捷键": explanation = "Send or submit"
        case "输入行超过安全检查长度上限": explanation = "Input exceeds the safety check limit"
        case "输入内容包含换行符，可能触发提交或发送": explanation = "Newline may submit or send"
        case "输入内容涉及敏感或高风险操作关键词": explanation = "Input may trigger a high-risk action"
        case let text where text.hasPrefix(focus):
            explanation = "May trigger an irreversible action on " + text.dropFirst(focus.count)
        default: return summary
        }
        var command = String(summary[..<split])
        var prefix = ""
        for (source, target) in [("前台 · ", "Foreground · "), ("后台 · ", "Background · "), ("模拟 · ", "Simulation · ")] {
            if command.hasPrefix(source) {
                command.removeFirst(source.count)
                prefix = target
                break
            }
        }
        guard CommandParser.parse(command)?.command != nil else { return summary }
        return "\(prefix)\(command) (\(explanation))"
    }

    /// Narrow allowlist for internal error pills. Never translate model output,
    /// transcripts, app names or arbitrary technical descriptions by substring.
    private static let warnings = [
        "麦克风不可用": "Microphone unavailable",
        "实时语音未开启，暂无可对话服务": "Live voice is off",
        "检测到其他程序冒充本地服务": "Could not verify the local service",
        "请先开启辅助功能权限以共享屏幕": "Enable Accessibility before sharing",
        "共享已暂停。无法遮盖当前密码框，请手动完成输入并移开焦点。": "Paused. Finish password entry manually",
        "共享已暂停。无法确认当前输入框是否安全，请点击普通文本框。": "Paused. Select a non-password field",
        "共享已暂停。无法确认网页焦点是否在密码框内，请点击普通文本框。": "Paused. Check the focused web field",
        "共享已暂停。页面内容过多，未能完成密码框检查，请点击普通文本框。": "Paused. Page too large to check safely",
        "共享已暂停。网页未向辅助功能提供内容，无法检查密码框，请切换页面。": "Paused. Web page is not accessible",
        "因安全策略已拦截": "Blocked by safety policy",
        "已被其他应用遮挡": "Covered by another app",
        "连接断开，正在重连": "Disconnected. Reconnecting…",
        "已恢复连接": "Reconnected",
        "无法连接本地服务": "Cannot connect to local service",
        "用户已取消": "Cancelled",
        "确认超时": "Approval timed out",
        "拒绝执行从网络管道直接运行脚本的命令": "Blocked a piped network script",
        "拒绝执行删除根目录或主目录的危险命令": "Blocked root or home deletion",
        "拒绝执行 fork 炸弹命令": "Blocked a fork bomb",
        "拒绝执行格式化或抹除磁盘命令": "Blocked a disk erase",
        "拒绝执行直接写入块设备的危险命令": "Blocked direct device write",
        "拒绝执行递归放开根目录权限的命令": "Blocked unsafe root permissions",
        "拒绝输入绕过安全确认的参数": "Blocked a safety bypass",
    ]

    private static let legacyWarnings = [
        "No microphone audio": "麦克风没有声音",
        "Microphone stopped: Live is off": "麦克风已停止，实时语音已关闭",
        "Microphone stopped: no sound": "麦克风已停止，未收到声音",
        "Took too long, so I stopped": "操作超时，已停止",
        "Stuck on the same step, so I stopped": "操作反复停在同一步，已停止",
        "Ran out of steps before finishing": "已达到步骤上限，任务未完成",
        "Done, but I could not confirm it": "操作已完成，结果未核实",
        "That command did not run": "指令未执行",
        "Insert did not run": "未能插入内容",
        "Another agent is acting": "另一个智能体正在操作",
        "Cannot create the acting lock": "无法锁定操作权限",
        "I could not hear that": "未听清语音",
        "Screen capture stopped": "画面采集已停止",
        "That did not work": "操作失败",
        "The model refused the key": "模型服务拒绝了密钥",
        "The model is busy or out of quota": "模型繁忙或额度不足",
        "The model took too long": "模型响应超时",
        "Could not reach the model": "无法连接模型",
        "Voice stays on this Mac: Live is off": "语音仅在本机处理，实时语音已关闭",
        "The brain keeps voice local: Live is off": "本地语音处理已启用，实时语音已关闭",
    ]

    static func label(_ state: BuddyState, _ source: String) -> String {
        if state == .error {
            let translated = ECUL10n.isEnglish ? warnings[source] : legacyWarnings[source]
            if let translated { return CompanionNotice.fit(translated) }
        }
        if state == .paused || state == .done || source == state.protocolLabel { return state.word }
        return source
    }
}
