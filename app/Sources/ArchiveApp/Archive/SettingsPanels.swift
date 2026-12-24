import SwiftUI
import ArchiveCore

/// The native lens stays behind its controls. Wrapping the entire form in
/// a glass button would intercept clicks and break secure text editing.
struct SettingsPanel: ViewModifier {
    var radius: CGFloat = 17

    func body(content: Content) -> some View {
        content.background {
            SettingsGlass(radius: radius)
                .modifier(InteractiveSettingsGlass(radius: radius, interactive: false))
        }
    }
}

struct SettingsTile<Widget: View>: View {
    let name: String
    var symbol: String?
    var height: CGFloat = 139
    var pressable = false
    @ViewBuilder var widget: () -> Widget

    var body: some View {
        VStack(alignment: .leading, spacing: 9) {
            HStack(alignment: .top, spacing: 8) {
                if let symbol {
                    Image(systemName: symbol)
                        .font(.system(size: 17, weight: .semibold))
                        .foregroundStyle(SettingsPalette.accent)
                        .frame(width: 19, height: 19)
                        .accessibilityHidden(true)
                }
                Text(name).font(.system(size: 18, weight: .semibold))
                    .lineLimit(2).minimumScaleFactor(0.88)
                    .fixedSize(horizontal: false, vertical: true)
            }.frame(maxWidth: .infinity, alignment: .leading)
            Spacer(minLength: 0)
            HStack(spacing: 7) { widget() }
                .frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(15)
        .frame(maxWidth: .infinity, minHeight: height, alignment: .topLeading)
        .controlSize(.regular)
        .background {
            if !pressable {
                SettingsGlass(radius: 17)
                    .modifier(InteractiveSettingsGlass(radius: 17, interactive: false))
            }
        }
        .accessibilityElement(children: .contain)
    }
}

struct SkySwitchIndicator: View {
    let isOn: Bool
    @Environment(\.accessibilityReduceMotion) private var reduce
    var body: some View {
        ZStack(alignment: isOn ? .trailing : .leading) {
            Capsule().fill(isOn ? paint(0x0D93EC) : paint(0xC8D5E2))
                .frame(width: 39, height: 23)
            Circle().fill(.white).frame(width: 19, height: 19).padding(2)
                .shadow(color: .black.opacity(0.14), radius: 1, y: 1)
        }
        .animation(reduce ? nil : .easeOut(duration: 0.15), value: isOn)
        .accessibilityHidden(true)
    }
}

/// Only display preferences use a full-card target. Consent and safety
/// settings retain a dedicated switch, so blank space cannot grant access.
struct DisplaySwitchTile: View {
    let name: String
    let symbol: String
    @Binding var isOn: Bool
    @Environment(\.colorScheme) private var scheme
    @SwiftUI.State private var hovered = false

    var body: some View {
        Button { isOn.toggle() } label: {
            SettingsTile(name: name, symbol: symbol, pressable: true) {
                SkySwitchIndicator(isOn: isOn)
            }
            .contentShape(RoundedRectangle(cornerRadius: 17, style: .continuous))
        }
        .buttonStyle(SettingsRowStyle(surface: scheme == .dark ? .night : .light, hovered: hovered, radius: 17))
        .onHover { hovered = $0 }
        .accessibilityRepresentation { Toggle(name, isOn: $isOn).toggleStyle(.switch) }
    }
}

enum SettingsLevel: CaseIterable, Hashable {
    case common, advanced
    var name: String {
        switch self {
        case .common: return ECUL10n.choose("常用", "General")
        case .advanced: return ECUL10n.choose("高级设置", "Advanced")
        }
    }
}

struct SettingsDeckPicker: View {
    @Binding var selection: SettingsLevel
    @Namespace private var pill
    @Environment(\.accessibilityReduceMotion) private var reduce
    @Environment(\.colorSchemeContrast) private var contrast

    var body: some View {
        HStack(spacing: 1) {
            ForEach(SettingsLevel.allCases, id: \.self) { item in
                let selected = item == selection
                Button { selection = item } label: {
                    Text(item.name)
                        .font(.system(size: 15, weight: selected ? .semibold : .medium))
                        .lineLimit(1).minimumScaleFactor(0.9)
                        .frame(maxWidth: .infinity, minHeight: 27)
                        .foregroundStyle(selected ? Color.white : SettingsPalette.ink)
                        .background {
                            if selected {
                                Capsule().fill(LinearGradient(colors: [paint(0x1072D8), paint(0x095CB6)],
                                                               startPoint: .top, endPoint: .bottom))
                                    .matchedGeometryEffect(id: "selection", in: pill)
                            }
                        }
                        .contentShape(Rectangle())
                }
                .buttonStyle(PressStyle(radius: 14))
                .accessibilityAddTraits(selected ? .isSelected : [])
            }
        }
        .padding(3)
        .modifier(SettingsPanel(radius: 17))
        .animation(reduce || contrast == .increased ? nil : .snappy(duration: 0.21), value: selection)
    }
}

/// One visual unit per provider. The picker, editable model and key always
/// belong to the same card, including when the window contains two providers.
struct ModelPanel<Fields: View>: View {
    let title: String
    let symbol: String
    var minHeight: CGFloat = 274
    @ViewBuilder var fields: () -> Fields

    var body: some View {
        VStack(alignment: .leading, spacing: 11) {
            Label(title, systemImage: symbol)
                .font(.system(size: 18, weight: .semibold))
                .foregroundStyle(SettingsPalette.ink, SettingsPalette.accent)
                .accessibilityAddTraits(.isHeader)
            fields()
        }
        .padding(15)
        .frame(maxWidth: .infinity, minHeight: minHeight, maxHeight: .infinity, alignment: .topLeading)
        .modifier(SettingsPanel())
    }
}

struct ModelField<Editor: View>: View {
    let name: String
    var symbol: String?
    @ViewBuilder var editor: () -> Editor
    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            HStack(spacing: 5) {
                if let symbol { Image(systemName: symbol).accessibilityHidden(true) }
                Text(name)
            }
            .font(.system(size: 15, weight: .medium))
            .foregroundStyle(SettingsPalette.hint)
            HStack(spacing: 7) { editor() }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}
