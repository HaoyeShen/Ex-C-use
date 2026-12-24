import ArchiveClient
import ArchiveCore
import SwiftUI

/// Use the model's original bindings. Re-selecting a row must not reconnect,
/// clear an unsaved key or reset an edited model name.
struct WingpinChoice<Value: Hashable>: View {
    let label: String
    @Binding var selection: Value
    let choices: [Value]
    let title: (Value) -> String
    let symbol: (Value) -> String?
    @Environment(\.accessibilityReduceMotion) private var reduce

    init(_ label: String, selection: Binding<Value>, choices: [Value],
         symbol: @escaping (Value) -> String? = { _ in nil }, title: @escaping (Value) -> String) {
        self.label = label
        self._selection = selection
        self.choices = choices
        self.symbol = symbol
        self.title = title
    }

    var items: [WingpinMenu.Item] {
        let current = selection
        var seen: Set<Value> = []
        return choices.filter { seen.insert($0).inserted }.map { value in
            WingpinMenu.Item(title(value), symbol: symbol(value), selected: current == value) {
                guard selection == current, current != value else { return }
                selection = value
            }
        }
    }

    var body: some View {
        WingpinMenuButton(items) { open in
            HStack(spacing: 5) {
                Text(verbatim: title(selection))
                    .font(.system(size: 14, weight: .semibold))
                    .lineLimit(1).minimumScaleFactor(0.90).truncationMode(.middle)
                Spacer(minLength: 0)
                Image(systemName: "chevron.down")
                    .font(.system(size: 10.5, weight: .bold))
                    .rotationEffect(.degrees(open ? 180 : 0))
                    .animation(reduce ? nil : .spring(duration: 0.25, bounce: 0.12), value: open)
                    .accessibilityHidden(true)
            }
            .padding(.horizontal, 11).frame(maxWidth: .infinity, minHeight: 32)
            .modifier(SettingsButtonSurface(radius: 13))
            .contentShape(RoundedRectangle(cornerRadius: 13, style: .continuous))
        }
        .accessibilityLabel(Text(verbatim: label))
        .accessibilityValue(Text(verbatim: title(selection)))
        .help(title(selection))
    }
}

/// This surface offers no default/Return approval. Closing it by any means
/// other than pressing the explicit action leaves permission unchanged.
struct WingpinQuestion: View {
    let title: String
    let message: String
    let confirm: String
    var symbol = "hand.raised.fill"
    let cancel: () -> Void
    let accept: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 13) {
            HStack(spacing: 9) {
                Image(systemName: symbol).foregroundStyle(SettingsPalette.accent).accessibilityHidden(true)
                Text(verbatim: title).font(.system(size: 18, weight: .bold))
                    .accessibilityAddTraits(.isHeader)
            }
            Text(verbatim: message).font(.system(size: 14, weight: .medium))
                .lineSpacing(3).fixedSize(horizontal: false, vertical: true)
                .foregroundStyle(SettingsPalette.hint)
            Spacer(minLength: 0)
            HStack(spacing: 12) {
                Spacer(minLength: 0)
                Button(ECUL10n.text("取消"), action: cancel).buttonStyle(SkyButton())
                    .keyboardShortcut(.cancelAction)
                Button(action: accept) { Text(verbatim: confirm) }
                    .buttonStyle(SkyButton(main: true))
                    .accessibilityIdentifier("wingpin.confirm")
            }
        }
        .foregroundStyle(SettingsPalette.ink)
        .padding(20)
    }
}
