import ArchiveClient
import ArchiveCore
import SwiftUI

typealias P = Theme.Palette
typealias T = Theme.Typography

/// The Drop as a brand mark.
struct DropMark: View {
    var size: CGFloat = 16
    var body: some View {
        BuddyView(state:.idle).scaleEffect(size/28)
            .frame(width: size, height: size)
            .accessibilityHidden(true)
    }
}

struct Keycap: View {
    let text: String
    var lit = false
    var body: some View {
        Text(text)
            .font(T.mono)
            .foregroundStyle(P.ink2)
            .padding(.horizontal, 6)
            .frame(height: 20)
            .background(RoundedRectangle(cornerRadius: 5).fill(P.surface))
            .overlay(RoundedRectangle(cornerRadius: 5).stroke(lit ? P.canopy : P.hairlineStrong, lineWidth: lit ? 1.5 : 0.5))
    }
}

/// One sliding background. The labels remain in place on every switch.
struct ModeSegments: View {
    @Binding var mode: ControlChoice
    var driveAllowed: Bool
    var body: some View {
        let modes = ControlChoice.choices
        let english = ECUL10n.isEnglish
        let idx = modes.firstIndex(of:mode) ?? 0
        // Reserve real space for "Background" and "Foreground". The selection
        // highlight and the hit rectangles must share the exact same geometry.
        let weights: [CGFloat] = modes.map { item in
            guard english else { return 1 }
            switch item {
            case .automatic: return 0.74
            case .fixed(.background), .fixed(.drive): return 1.24
            case .fixed(.guide): return 0.80
            default: return 0.98
            }
        }
        GeometryReader { geo in
            let unit = geo.size.width / weights.reduce(0, +)
            ZStack(alignment: .leading) {
                Slant(cut:6).fill(paint(0x83DDFF))
                    .frame(width:weights[idx] * unit, height:geo.size.height)
                    .offset(x:weights.prefix(idx).reduce(0,+) * unit)
                    .animation(Theme.Motion.snappy,value:idx)
                    .allowsHitTesting(false)
                HStack(spacing:0) {
                    ForEach(modes.indices, id:\.self) { i in
                        let m = modes[i]
                        let disabled = m == .fixed(.drive) && !driveAllowed
                        let locked = disabled || (m == .automatic && !driveAllowed)
                        let active = mode == m
                        Button { mode=m } label: {
                            let layout = english ? AnyLayout(VStackLayout(spacing: 3))
                                                 : AnyLayout(HStackLayout(spacing: 4))
                            layout {
                                Image(systemName:locked ? "lock.fill":m.icon)
                                    .font(.system(size: english ? 12 : 11, weight:.semibold))
                                    .accessibilityHidden(true)
                                Text(m.title)
                                    .font(.system(size:english ? 11 : 13,weight:active ? .bold:.medium))
                                    .lineLimit(1).minimumScaleFactor(0.9)
                            }
                            .foregroundStyle(active ? ink:(disabled ? P.ink3:P.ink))
                            .frame(width: weights[i] * unit, height: geo.size.height)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(PressStyle()).disabled(disabled)
                        .help(disabled ? ECUL10n.text("在设置中允许前台控制后可用"):m.note)
                        .accessibilityLabel(m.title)
                        .accessibilityAddTraits(active ? .isSelected:[])
                    }
                }
            }
        }
        .frame(height: english ? 44 : 32)
        .padding(3)
        .background(P.canopySoft,in:RoundedRectangle(cornerRadius:9))
    }
}

extension ControlChoice {
    var title: String { self == .automatic ? ECUL10n.text("自动") : initialMode.title }
    var icon: String { self == .automatic ? "arrow.triangle.2.circlepath" : initialMode.archiveIcon }
    var note: String {
        self == .automatic ? ECUL10n.text("由模型逐步选择后台或前台，优先使用后台") : initialMode.note
    }
}

extension InputMode {
    var title:String {
        switch self {
        case .dryRun:return ECUL10n.text("模拟")
        case .background:return ECUL10n.text("后台")
        case .drive:return ECUL10n.text("前台")
        case .guide:return ECUL10n.text("引导")
        }
    }
    var archiveIcon:String {
        switch self {
        case .dryRun:return "play"
        case .background:return "square.on.square"
        case .drive:return "cursorarrow"
        case .guide:return "scope"
        }
    }
    var note:String {
        switch self {
        case .dryRun:return ECUL10n.text("只预演，不点击")
        case .background:return ECUL10n.text("在应用内操作，你可以继续使用自己的鼠标")
        case .drive:return ECUL10n.text("使用系统鼠标和键盘，移动鼠标可接管")
        case .guide:return ECUL10n.text("标出位置，由你点击")
        }
    }
}

/// 16 pt status glyph for a step or task.
struct StepGlyph: View {
    let status: Step.Status
    var time: Double = 0
    var body: some View {
        ZStack {
            switch status {
            case .done:
                Circle().fill(P.canopySoft)
                Image(systemName: "checkmark").font(.system(size: 7.5, weight: .bold)).foregroundStyle(P.canopy)
            case .active:
                Circle().fill(P.canopySoft)
                Circle().fill(P.canopy).frame(width: 6, height: 6)
                    .opacity(Theme.Motion.reduce ? 1 : 0.5 + 0.5 * cos(time * 4))
            case .waiting:
                Circle().stroke(P.hold, lineWidth: 2).padding(2)
            case .todo:
                Circle().stroke(P.ink3, lineWidth: 1).padding(1.5)
            case .failed:
                Circle().fill(P.cutaway.opacity(0.14))
                Image(systemName: "xmark").font(.system(size: 7, weight: .bold)).foregroundStyle(P.cutaway)
            }
        }
        .frame(width: 16, height: 16)
        .accessibilityHidden(true)
    }
}

struct SectionHeader: View {
    let text: String
    var trailing: AnyView? = nil
    var body: some View {
        HStack {
            Text(text).font(T.caption).foregroundStyle(P.ink3)
            Spacer()
            trailing
        }
    }
}

struct PrimaryButton: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 12.5, weight: .semibold))
            .foregroundStyle(.white)
            .padding(.horizontal, 12)
            .frame(height: 28)
            .background(RoundedRectangle(cornerRadius: Theme.Radius.button)
                .fill(configuration.isPressed ? P.canopyDeep : P.canopy))
            .modifier(ConsolePressFeedback(isPressed: configuration.isPressed, radius: Theme.Radius.button, tint: .white))
    }
}

struct SecondaryButton: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 12.5, weight: .medium))
            .foregroundStyle(P.ink)
            .padding(.horizontal, 12)
            .frame(height: 28)
            .background(RoundedRectangle(cornerRadius: Theme.Radius.button).fill(P.surface))
            .overlay(RoundedRectangle(cornerRadius: Theme.Radius.button).stroke(P.hairlineStrong, lineWidth: 0.5))
            .modifier(ConsolePressFeedback(isPressed: configuration.isPressed, radius: Theme.Radius.button))
    }
}

struct LinkButton: ButtonStyle {
    var color: Color = P.ink2
    func makeBody(configuration: Configuration) -> some View {
        configuration.label.font(T.callout).foregroundStyle(color)
            .modifier(ConsolePressFeedback(isPressed: configuration.isPressed, radius: 6))
    }
}

/// Switch tinted Canopy in every window state (the system switch greys out
/// in inactive windows, which reads as "off").
struct CanopySwitch: ToggleStyle {
    func makeBody(configuration: Configuration) -> some View {
        HStack {
            configuration.label
            Spacer()
            Button { configuration.isOn.toggle() } label: {
                ZStack(alignment: configuration.isOn ? .trailing : .leading) {
                    Capsule().fill(configuration.isOn ? P.canopy : P.ink.opacity(0.12)).frame(width: 32, height: 19)
                    Circle().fill(.white).shadow(color: .black.opacity(0.2), radius: 1, y: 0.5).frame(width: 17, height: 17).padding(1)
                }
                .animation(Theme.Motion.snappy, value: configuration.isOn)
            }
            .buttonStyle(.plain)
        }
        .accessibilityRepresentation {
            Toggle(isOn: configuration.$isOn) { configuration.label }
                .toggleStyle(.switch)
        }
    }
}

struct FormHeader: View {
    let text: String
    init(_ text: String) { self.text = text }
    var body: some View { Text(text).font(T.caption).foregroundStyle(P.ink3) }
}

func formatDuration(_ s: Double) -> String {
    if s < 10 { return String(format: "%.1f s", s) }
    if s < 60 { return String(format: "%.0f s", s) }
    if s < 3600 { return String(format: "%.0f min", s / 60) }
    return String(format: "%.0f h", s / 3600)
}
