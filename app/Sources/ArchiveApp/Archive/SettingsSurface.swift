import SwiftUI
import ArchiveCore
import ArchiveClient

/// Incoming content travels only a few points. The old page fades in place so
/// popping a history item never pushes the search field across the window.
struct SettingsPageMotion {
    enum Direction { case forward, back, replace }

    let direction: Direction
    let reduced: Bool
    var offset: CGFloat {
        guard !reduced else { return 0 }
        switch direction {
        case .forward: return 22
        case .back: return -18
        case .replace: return 0
        }
    }
    var scale: CGFloat { offset == 0 ? 1 : 0.986 }
    var duration: Double { reduced ? 0.10 : direction == .replace ? 0.13 : 0.21 }
    var animation: Animation {
        .timingCurve(0.20, 0.76, 0.25, 1.0, duration: duration)
    }
    var transition: AnyTransition {
        let reveal: AnyTransition = offset == 0 ? .opacity : AnyTransition.offset(x: offset, y: 0)
            .combined(with: .scale(scale: scale, anchor: .center))
            .combined(with: .opacity)
        // SwiftUI uses the outgoing page’s original transition on removal.
        // Give the initial page and direct opens the same short exit as a push.
        let handoff = reduced ? 0.043 : 0.064
        let enter = Animation.timingCurve(0.22, 0.69, 0.29, 1, duration: duration - handoff)
            .delay(handoff)
        return .asymmetric(insertion: reveal.animation(enter),
                           removal: AnyTransition.opacity.animation(.easeInOut(duration: handoff + 0.008)))
    }
}

enum SettingsPalette {
    static let ink = Theme.dynamic(0x132E4A, 0xF2F8FF)
    static let hint = Theme.dynamic(0x334F6C, 0xD6E8FC)
    static let divider = Theme.dynamic(0x234C72, 0xCCEEFF).opacity(0.16)
    static let selection = Theme.dynamic(0x2163B3, 0x88D9FF).opacity(0.14)
    static let accent = Theme.dynamic(0x07549A, 0x93DFFF)
    static let danger = Theme.dynamic(0xAF2643, 0xFF9EB2)
    static let positive = Theme.dynamic(0x057886, 0x68E8E1)
}

/// The window is opaque. These gradients and frosted rows only mix local
/// colors, so unrelated apps under the settings panel never show through.
struct SettingsSurface {
    let dark: Bool
    static let light = SettingsSurface(dark: false)
    static let night = SettingsSurface(dark: true)
    var text: Int { dark ? 0xF2F8FF : 0x132E4D }

    private func glow(_ x: CGFloat, _ y: CGFloat, _ radius: CGFloat, _ light: Int, _ night: Int,
                      opacity: Double = 1) -> RadialGradient {
        RadialGradient(colors: [paint(dark ? night : light).opacity(opacity), .clear],
                       center: UnitPoint(x: x, y: y), startRadius: 1, endRadius: radius)
    }

    var background: some View {
        ZStack {
            paint(dark ? 0x10162B : 0xE8F4FF)
            glow(-0.09, 0.37, 245, 0x4AE3E1, 0x007D8B, opacity: 0.81)
            glow(1.02, 0.57, 230, 0xA09BFF, 0x50449D)
            glow(0.79, 1.12, 264, 0xFFAED9, 0x863E72)
            glow(0.01, 0.99, 206, 0x6AAEFC, 0x144CA3, opacity: 0.80)
        }
    }
}

/// The backdrop deliberately has no route or navigation identity. It stays
/// fixed while a page moves, including when detail content is scrolled.
struct SettingsBackdrop: View {
    @Environment(\.colorScheme) private var scheme
    var body: some View {
        (scheme == .dark ? SettingsSurface.night : .light).background
            .ignoresSafeArea()
            .accessibilityHidden(true)
            .allowsHitTesting(false)
    }
}

private enum SettingsDirectionKey: EnvironmentKey {
    static let defaultValue: SettingsPageMotion.Direction = .replace
}

extension EnvironmentValues {
    var settingsDirection: SettingsPageMotion.Direction {
        get { self[SettingsDirectionKey.self] }
        set { self[SettingsDirectionKey.self] = newValue }
    }
}

/// Only interactive controls use the native lens. The gradient underneath
/// always covers the window and never exposes the user's other windows.
private struct InteractiveSettingsGlass: ViewModifier {
    let radius: CGFloat
    @Environment(\.accessibilityReduceMotion) private var reduced
    @Environment(\.accessibilityReduceTransparency) private var solid
    @Environment(\.colorSchemeContrast) private var contrast
    @Environment(\.isEnabled) private var enabled

    @ViewBuilder func body(content: Content) -> some View {
        #if compiler(>=6.2)
        if #available(macOS 26, *), enabled, !reduced, !solid, contrast != .increased {
            content.glassEffect(.clear.interactive(), in: .rect(cornerRadius: radius))
        } else { content }
        #else
        content
        #endif
    }
}

/// A short moving reflection just inside the curved glass. Nothing ticks,
/// samples the desktop, or redraws once the one-shot interpolation finishes.
private struct GlassReflection: View, Animatable {
    var progress: CGFloat
    let radius: CGFloat
    let reverse: Bool
    let dark: Bool
    var animatableData: CGFloat {
        get { progress }
        set { progress = newValue }
    }

    @ViewBuilder var body: some View {
        if progress > 0 && progress < 1 {
            let t = reverse ? 1 - progress : progress
            let x = t * 1.76 - 0.38
            let shape = RoundedRectangle(cornerRadius: radius, style: .continuous)
            let start = UnitPoint(x: x - 0.30, y: 0.3)
            let end = UnitPoint(x: x + 0.30, y: 0.7)
            shape.fill(LinearGradient(colors: [
                .clear, .white.opacity(dark ? 0.065 : 0.13),
                .white.opacity(dark ? 0.12 : 0.24),
                Color.cyan.opacity(dark ? 0.034 : 0.065), .clear
            ], startPoint: start, endPoint: end))
            .overlay {
                shape.strokeBorder(LinearGradient(colors: [
                    .clear, .white.opacity(0.13), .white.opacity(0.88),
                    Color.cyan.opacity(0.28), .clear
                ], startPoint: start, endPoint: end), lineWidth: 1.45)
            }
            .opacity(min(1, Double(min(progress, 1 - progress)) * 5))
            .accessibilityHidden(true)
            .allowsHitTesting(false)
        }
    }
}

/// Identical rim and light direction on the home buttons and detail panels.
/// A thin local tint behind dense content keeps small labels legible without
/// sampling windows behind Wingpin, even during a navigation transition.
struct SettingsGlass: View {
    var radius: CGFloat = 17
    var row = false
    var over = false
    var down = false
    @Environment(\.settingsDirection) private var direction
    @SwiftUI.State private var reflection: CGFloat = 0
    @Environment(\.colorScheme) private var scheme
    @Environment(\.colorSchemeContrast) private var contrast
    @Environment(\.accessibilityReduceMotion) private var reduce
    @Environment(\.accessibilityReduceTransparency) private var solid

    var body: some View {
        let dark = scheme == .dark
        let fluid = !reduce && !solid && contrast != .increased
        let curvature = fluid && row ? (down ? radius + 6 : over ? radius + 2 : radius) : radius
        let shape = RoundedRectangle(cornerRadius: curvature, style: .continuous)
        let high = contrast == .increased
        let opaque = solid || high
        let focus = paint(dark ? 0x86EDFF : 0x0F66C1)
        let shade = dark ? Color.black : paint(0x234990)
        let colors: [Color] = opaque ? [paint(dark ? 0x1C2944 : 0xF2F8FF)] :
            dark ? [.white.opacity(0.21), .white.opacity(0.10), .white.opacity(0.055)] :
            [.white.opacity(0.84), .white.opacity(0.59), .white.opacity(0.40)]
        let rim: [Color] = high ? [SettingsPalette.ink] : dark ?
            [.white.opacity(0.50), .white.opacity(0.09), .white.opacity(0.19)] :
            [.white, .white.opacity(0.5), .white.opacity(0.85)]
        let lift = over && !reduce
        shape.fill(LinearGradient(colors: colors, startPoint: .topLeading, endPoint: .bottomTrailing))
            .background {
                if !row && !opaque {
                    shape.fill(dark ? paint(0x07152D).opacity(0.32) : Color.white.opacity(0.20))
                }
            }
            .overlay(shape.fill(focus.opacity(over && !opaque ? 0.08 : 0)))
            .overlay {
                if !opaque {
                    shape.inset(by: 1.3)
                        .strokeBorder(LinearGradient(colors: [
                            .white.opacity(dark ? 0.16 : 0.43), .clear, shade.opacity(0.12)
                        ], startPoint: .top, endPoint: .bottom), lineWidth: 1.5)
                }
            }
            .overlay(shape.strokeBorder(LinearGradient(colors: over ? [focus] : rim,
                startPoint: .topLeading, endPoint: .bottomTrailing), lineWidth: high ? 2 : over ? 1.4 : 1))
            .overlay {
                if fluid {
                    GlassReflection(progress: reflection, radius: curvature,
                                    reverse: direction == .back, dark: dark)
                }
            }
            .scaleEffect(x: fluid && down ? 0.991 : 1, y: fluid && down ? 0.935 : lift ? 1.012 : 1)
            .animation(fluid ? .spring(duration: down ? 0.14 : 0.31, bounce: down ? 0.04 : 0.32) : nil,
                       value: down)
            .onAppear {
                if fluid && direction != .replace {
                    withAnimation(.timingCurve(0.22, 0.55, 0.32, 1, duration: 0.44).delay(0.045)) {
                        reflection = 1
                    }
                }
            }
            .onChange(of: over) { _, inside in
                guard fluid, inside else { return }
                withAnimation(.easeOut(duration: 0.39)) {
                    reflection = reflection == 1 ? 0 : 1
                }
            }
            .shadow(color: shade.opacity(!row || down ? 0 : dark ? 0.22 : 0.13),
                    radius: lift ? 8 : 4, y: lift ? 4 : 2)
            .allowsHitTesting(false)
            .accessibilityHidden(true)
    }
}

struct SettingsRowStyle: ButtonStyle {
    let surface: SettingsSurface
    let hovered: Bool
    @Environment(\.isEnabled) private var enabled
    @Environment(\.accessibilityReduceMotion) private var reduce

    func makeBody(configuration: Configuration) -> some View {
        let down = enabled && configuration.isPressed
        let over = enabled && hovered && !down
        let focus = paint(surface.dark ? 0x86EDFF : 0x0F66C1)
        configuration.label
            .foregroundStyle(paint(surface.text))
            .background { SettingsGlass(radius: 23, row: true, over: over, down: down) }
            .modifier(InteractiveSettingsGlass(radius: 23))
            .offset(y: reduce ? 0 : down ? 1 : over ? -1 : 0)
            .opacity(enabled ? 1 : 0.46)
            .animation(reduce ? nil : .easeOut(duration: 0.12), value: over)
            .modifier(ConsolePressFeedback(isPressed: down, radius: 23, tint: focus))
            .contentShape(RoundedRectangle(cornerRadius: 23, style: .continuous))
    }
}

/// Only the surround is custom. AppKit still owns editing, including
/// secure input, text selection and the current input method.
struct SettingsInputSurface: ViewModifier {
    @FocusState private var editing: Bool
    @Environment(\.colorScheme) private var scheme
    @Environment(\.accessibilityReduceTransparency) private var solid
    @Environment(\.colorSchemeContrast) private var contrast

    func body(content: Content) -> some View {
        let dark = scheme == .dark
        let opaque = solid || contrast == .increased
        let shape = RoundedRectangle(cornerRadius: 9, style: .continuous)
        let fill = dark ? paint(0x0C1D38) : Color.white
        content
            .textFieldStyle(.plain)
            .focused($editing)
            .padding(.horizontal, 8)
            .frame(height: 28)
            .background {
                shape.fill(fill.opacity(opaque ? 1 : dark ? 0.48 : 0.66))
                    .overlay(shape.strokeBorder(
                        editing ? SettingsPalette.accent :
                            SettingsPalette.ink.opacity(contrast == .increased ? 0.80 : 0.17),
                        lineWidth: editing ? 1.7 : 1))
                    .allowsHitTesting(false)
            }
    }
}

/// The same highlight and press response for menu, back and action buttons.
/// Decoration stays inside the original focus and hit area.
struct SettingsButtonSurface: ViewModifier {
    var main = false
    var danger = false
    var radius: CGFloat = 10
    var toolbar = false
    @SwiftUI.State private var hovered = false
    @Environment(\.colorScheme) private var scheme
    @Environment(\.isEnabled) private var enabled
    @Environment(\.accessibilityReduceMotion) private var reduce
    @Environment(\.colorSchemeContrast) private var contrast

    func body(content: Content) -> some View {
        let dark = scheme == .dark
        let over = enabled && hovered
        let shape = RoundedRectangle(cornerRadius: radius, style: toolbar ? .circular : .continuous)
        let ink = danger ? SettingsPalette.danger : toolbar ? SettingsPalette.ink : SettingsPalette.accent
        let base = danger ? (dark ? 0x56283F : 0xFFDFE7) : (dark ? 0x153650 : 0xDDEDFF)
        let shades: [Color] = main ?
            [paint(over ? 0x137CE4 : 0x1072D8), paint(0x095CB6)] :
            toolbar ? [.white.opacity(dark ? 0.16 : 0.79), .white.opacity(dark ? 0.06 : 0.41)] :
            [paint(dark ? 0x25354C : 0xFDFEFF), paint(base)]
        content
            .foregroundStyle(main ? .white : ink)
            .background {
                shape.fill(LinearGradient(colors: shades, startPoint: .top, endPoint: .bottom))
                    .overlay(shape.fill(ink.opacity(over && !main ? 0.09 : 0)))
                    .overlay(shape.strokeBorder((main ? Color.white : ink)
                        .opacity(contrast == .increased ? 0.9 : over ? 0.45 : main ? 0.26 : 0.16),
                        lineWidth: contrast == .increased ? 1.6 : 0.8))
                    .shadow(color: paint(0x0B365A).opacity(dark ? 0.18 : 0.07), radius: 1.5, y: 1)
                    .allowsHitTesting(false)
            }
            .modifier(InteractiveSettingsGlass(radius: radius))
            .contentShape(Rectangle())
            .onHover { hovered = $0 }
            .animation(reduce ? nil : .easeOut(duration: 0.12), value: over)
    }
}

struct SettingsConnectionBadge: View {
    let preview: Bool
    let connected: Bool
    let surface: SettingsSurface

    var body: some View {
        let ready = connected || preview
        let label = preview ? ECUL10n.text("本地预览") :
            (connected ? ECUL10n.text("已连接") : ECUL10n.text("待连接"))
        let foreground = ready ? paint(surface.dark ? 0xA4FFE6 : 0x1A6158) : paint(surface.text)
        let fill = ready ? paint(surface.dark ? 0x7FFFF0 : 0xE2FAF5) : Color.white
        HStack(spacing: 5) {
            Circle()
                .fill(ready ? paint(surface.dark ? 0x5BE5D0 : 0x00A586) : paint(0x8195AF))
                .frame(width: 6, height: 6).accessibilityHidden(true)
            Text(label).font(.system(size: 12, weight: .medium)).foregroundStyle(foreground)
                .lineLimit(1).minimumScaleFactor(0.85)
        }
        .fixedSize(horizontal: true, vertical: false)
        .padding(.horizontal, ECUL10n.isEnglish ? 6 : 9).frame(height: 25)
        .background(fill.opacity(surface.dark ? 0.14 : 0.9), in: Capsule())
        .accessibilityElement(children: .combine)
    }
}
