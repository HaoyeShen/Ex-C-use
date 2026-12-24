import AppKit
import SwiftUI

/// Frost the app's own tint layer, without sampling other windows or making
/// the text contrast depend on the desktop underneath it.
struct WingpinGlassSurface: View {
    @Environment(\.colorScheme) private var scheme
    @Environment(\.accessibilityReduceTransparency) private var solid
    @Environment(\.colorSchemeContrast) private var contrast
    var body: some View {
        let dark = scheme == .dark
        ZStack {
            if dark { Color(red: 0.083, green: 0.117, blue: 0.208) }
            else { Color(red: 0.948, green: 0.975, blue: 1) }
            if !solid && contrast != .increased {
                RadialGradient(colors: [Color.cyan.opacity(dark ? 0.24 : 0.13), .clear],
                               center: .topLeading, startRadius: 0, endRadius: 162)
                RadialGradient(colors: [Color.indigo.opacity(dark ? 0.37 : 0.15), .clear],
                               center: .bottomTrailing, startRadius: 0, endRadius: 184)
                LinearGradient(colors: [.white.opacity(dark ? 0.105 : 0.68), .white.opacity(0.02),
                                        .white.opacity(dark ? 0.048 : 0.19)], startPoint: .top, endPoint: .bottom)
                #if compiler(>=6.2)
                if #available(macOS 26, *) {
                    Color.clear.glassEffect(.clear, in: .rect(cornerRadius: 20))
                }
                #endif
            }
        }
        .allowsHitTesting(false)
    }
}

struct WingpinGlassRim: View {
    @Environment(\.colorScheme) private var scheme
    var body: some View {
        let shape = RoundedRectangle(cornerRadius: 20, style: .continuous)
        shape.strokeBorder(.primary.opacity(0.13), lineWidth: 0.75)
            .overlay {
                shape.inset(by: 0.6).strokeBorder(LinearGradient(
                    colors: [.white.opacity(0.82), .white.opacity(0.21), .white.opacity(0.54)],
                    startPoint: .topLeading, endPoint: .bottomTrailing), lineWidth: scheme == .dark ? 0.8 : 1.1)
            }.allowsHitTesting(false).accessibilityHidden(true)
    }
}

@MainActor
public enum WingpinMenu {
    public struct Item {
        public let title: String
        public let symbol: String?
        public let monogram: String?
        public let selected: Bool
        public let destructive: Bool
        public let shortcut: String?
        let invoke: (() -> Void)?
        public var enabled: Bool { invoke != nil }
        public init(_ title: String, symbol: String? = nil, monogram: String? = nil, selected: Bool = false,
                    destructive: Bool = false, shortcut: String? = nil, action: (() -> Void)? = nil) {
            self.title = title
            self.symbol = symbol
            self.monogram = monogram
            self.selected = selected
            self.destructive = destructive
            self.shortcut = shortcut
            self.invoke = action
        }
    }

    static let rowHeight: CGFloat = 40
    static let gap: CGFloat = 3
    static let inset: CGFloat = 7

    static func wholeRows(fitting available: CGFloat) -> CGFloat {
        let slots = floor((available - 2 * inset + gap) / (rowHeight + gap))
        return slots < 1 ? available : slots * (rowHeight + gap) + 2 * inset - gap
    }

    static func size(for items: [Item], anchor: CGFloat = 0) -> CGSize {
        let font = NSFont.systemFont(ofSize: 15, weight: .semibold)
        let width = items.map { item -> CGFloat in
            let text = (item.title as NSString).size(withAttributes: [.font: font]).width
            // Reserve the trailing checkmark on unselected rows as well.
            // The width must not change when a different row is chosen.
            let icon: CGFloat = item.symbol != nil || item.monogram != nil ? 30 : 0
            let trailing = item.shortcut.map { ($0 as NSString).size(withAttributes: [.font: font]).width } ?? 16
            return text + icon + max(16, trailing) + 26 + 2 * inset + 2 * 9 + 12
        }.max() ?? 0
        let count = min(items.count, 8)
        return CGSize(width: ceil(min(376, max(196, anchor, width))),
                      height: 2 * inset + CGFloat(count) * (rowHeight + gap) - gap)
    }

    /// The index under keyboard control is deliberately separate from the
    /// selected value. Looking through a menu never changes the setting.
    @MainActor final class Navigation: ObservableObject {
        let items: [Item]
        @Published var cursor: Int?
        @Published var hover: Int?
        private var prefix = ""
        private var lastType = -Double.infinity
        private let enabled: [Int]
        weak var panel: WingpinFlyout?

        init(_ items: [Item]) {
            self.items = items
            self.enabled = items.indices.filter { items[$0].enabled }
        }

        var selected: Int? { enabled.first { items[$0].selected } }

        func move(_ direction: Int) {
            guard !enabled.isEmpty else { return }
            let previous = (cursor ?? selected).flatMap { enabled.firstIndex(of: $0) }
            let start = previous ?? (direction < 0 ? 0 : -1)
            hover = nil
            cursor = enabled[(start + direction + enabled.count) % enabled.count]
        }

        func find(_ text: String, at time: TimeInterval) {
            guard !text.isEmpty else { return }
            if time - lastType > 0.8 { prefix = "" }
            lastType = time
            prefix += text
            func match(_ p: String) -> Int? {
                enabled.first { items[$0].title.range(of: p, options: [.anchored, .caseInsensitive, .diacriticInsensitive]) != nil }
            }
            if match(prefix) == nil { prefix = text }
            if let index = match(prefix) { hover = nil; cursor = index }
        }

        func choose(_ index: Int) {
            guard let panel, WingpinFlyout.active === panel, panel.isVisible,
                  items.indices.contains(index), let action = items[index].invoke else { return }
            panel.dismiss()
            action()
        }

        func key(_ event: NSEvent) -> Bool {
            if event.modifierFlags.intersection([.command, .control, .option, .shift]) == .command,
               let name = event.charactersIgnoringModifiers?.uppercased(),
               let index = enabled.first(where: { items[$0].shortcut == "⌘" + name }) {
                if !event.isARepeat { choose(index) }
                return true
            }
            guard event.modifierFlags.intersection([.command, .control, .option]).isEmpty else { return false }
            switch event.keyCode {
            case 125: move(1)
            case 126: move(-1)
            case 115: hover = nil; cursor = enabled.first
            case 119: hover = nil; cursor = enabled.last
            case 48: move(event.modifierFlags.contains(.shift) ? -1 : 1)
            case 36, 49, 76:
                if !event.isARepeat, let index = cursor ?? selected { choose(index) }
            default:
                guard let value = event.characters, !value.isEmpty,
                      value.unicodeScalars.allSatisfy({ !$0.properties.isWhitespace && $0.value < 0xF700 }) else { return false }
                find(value, at: event.timestamp)
            }
            return true
        }
    }

    @discardableResult
    static func open(_ items: [Item], at view: NSView, point: CGPoint? = nil,
                     onClose: @escaping () -> Void = {}) -> WingpinFlyout? {
        guard !items.isEmpty else { return nil }
        let navigation = Navigation(items)
        let size = Self.size(for: items, anchor: point == nil ? view.bounds.width : 0)
        let panel = WingpinFlyout.open(at: view, point: point, size: size, scrollable: true,
                                      key: navigation.key, onClose: onClose) { _ in
            Rows(navigation: navigation)
        }
        navigation.panel = panel
        return panel
    }

    public static func show(_ items: [Item], at view: NSView, screenPoint: CGPoint? = nil) {
        _ = open(items, at: view, point: screenPoint)
    }

    struct Rows: View {
        @ObservedObject var navigation: Navigation
        @SwiftUI.State private var offset: CGFloat = 0
        private struct ScrollPosition: ViewModifier {
            @Binding var offset: CGFloat

            @ViewBuilder func body(content: Content) -> some View {
                if #available(macOS 15, *) {
                    content.onScrollGeometryChange(for: CGFloat.self) { geometry in
                        geometry.contentOffset.y + geometry.contentInsets.top
                    } action: { _, value in offset = value }
                } else {
                    content.scrollIndicators(.automatic)
                }
            }
        }
        @Environment(\.colorScheme) private var scheme
        @Environment(\.accessibilityReduceMotion) private var reduce
        @Environment(\.colorSchemeContrast) private var contrast

        var body: some View {
            ScrollViewReader { proxy in
                ScrollView(.vertical, showsIndicators: false) {
                    LazyVStack(spacing: gap) {
                        ForEach(navigation.items.indices, id: \.self) { index in
                            row(index, navigation.items[index]).id(index)
                        }
                    }
                }
                .modifier(ScrollPosition(offset: $offset))
                .overlay(alignment: .trailing) {
                    GeometryReader { geo in
                        let total = CGFloat(navigation.items.count) * (rowHeight + gap) - gap
                        let height = geo.size.height
                        if #available(macOS 15, *), total > height + 1 {
                            let thumb = max(20, height * height / total)
                            let progress = min(1, max(0, offset / (total - height)))
                            Capsule().fill(.primary.opacity(contrast == .increased ? 0.65 : 0.29))
                                .frame(width: 2.5, height: thumb)
                                .offset(y: progress * (height - thumb))
                        }
                    }
                    .frame(width: 3).offset(x: 3)
                    .allowsHitTesting(false).accessibilityHidden(true)
                }
                .scrollBounceBehavior(.basedOnSize)
                .onAppear {
                    if let index = navigation.selected { proxy.scrollTo(index) }
                }
                .onChange(of: navigation.cursor) { _, index in
                    if let index { proxy.scrollTo(index) }
                }
            }
            .padding(inset)
        }

        @ViewBuilder private func row(_ index: Int, _ item: Item) -> some View {
            let over = (navigation.hover ?? navigation.cursor) == index && item.enabled
            let dark = scheme == .dark
            let ink = dark ? Color(red: 0.947, green: 0.976, blue: 1) : Color(red: 0.075, green: 0.167, blue: 0.282)
            let accent = dark ? Color(red: 0.52, green: 0.901, blue: 1) : Color(red: 0.017, green: 0.323, blue: 0.589)
            let danger = dark ? Color(red: 1, green: 0.67, blue: 0.71) : Color(red: 0.674, green: 0.103, blue: 0.206)
            let shape = RoundedRectangle(cornerRadius: 13, style: .continuous)
            let tint = item.destructive ? danger : accent
            Button { navigation.choose(index) } label: {
                HStack(spacing: 9) {
                    if let mark = item.monogram {
                        Text(verbatim: mark).font(.system(size: 14, weight: .bold, design: .rounded))
                            .foregroundStyle(tint).frame(width: 21).accessibilityHidden(true)
                    } else if let symbol = item.symbol {
                        Image(systemName: symbol).font(.system(size: 15, weight: .medium))
                            .foregroundStyle(tint).frame(width: 21).accessibilityHidden(true)
                    }
                    Text(verbatim: item.title)
                        .font(.system(size: item.enabled ? 15 : 14, weight: item.selected ? .semibold : .medium))
                        .lineLimit(1).truncationMode(.middle).minimumScaleFactor(0.94)
                    Spacer(minLength: 2)
                    if item.selected {
                        Image(systemName: "checkmark").font(.system(size: 13, weight: .bold))
                            .foregroundStyle(accent).accessibilityHidden(true)
                    } else if let hint = item.shortcut {
                        Text(verbatim: hint).font(.system(size: 13, weight: .medium)).opacity(0.8)
                    }
                }
                .padding(.leading, 12).padding(.trailing, 14)
                .frame(maxWidth: .infinity, minHeight: rowHeight, maxHeight: rowHeight, alignment: .leading)
                .foregroundStyle(item.destructive ? danger : item.selected ? accent : ink)
                .background {
                    if item.selected || over {
                        shape.fill(LinearGradient(colors: [
                            tint.opacity(item.selected ? (dark ? 0.22 : 0.12) : 0.08),
                            Color.indigo.opacity(item.selected ? 0.15 : 0.06)
                        ], startPoint: .leading, endPoint: .trailing))
                        .overlay { shape.fill(.white.opacity(over ? (dark ? 0.1 : 0.37) : 0.01)) }
                        .overlay { shape.strokeBorder(tint.opacity(contrast == .increased ? 0.78 : over ? 0.43 : 0.25)) }
                    }
                }
                .contentShape(shape)
            }
            .buttonStyle(WingpinMenuPress())
            .disabled(!item.enabled)
            .accessibilityAddTraits(item.selected ? .isSelected : [])
            .accessibilityLabel(Text(verbatim: item.title))
            .modifier(MenuOverflowHelp(title: item.title))
            .onHover { inside in
                if inside && item.enabled { navigation.hover = index }
                else if navigation.hover == index { navigation.hover = nil }
            }
            .animation(reduce ? nil : .easeOut(duration: 0.13), value: over)
        }
    }
}

private struct MenuOverflowHelp: ViewModifier {
    let title: String
    @ViewBuilder func body(content: Content) -> some View {
        if title.count >= 28 { content.help(Text(verbatim: title)) }
        else { content }
    }
}

private struct WingpinMenuPress: ButtonStyle {
    @Environment(\.accessibilityReduceMotion) private var reduce
    func makeBody(configuration: Configuration) -> some View {
        configuration.label.scaleEffect(configuration.isPressed && !reduce ? 0.975 : 1)
            .opacity(configuration.isPressed ? 0.74 : 1)
            .animation(reduce ? nil : .easeOut(duration: 0.10), value: configuration.isPressed)
    }
}

/// A button retains its SwiftUI label and normal accessibility action. The
/// AppKit anchor only supplies coordinates and follows its window's lifetime.
public struct WingpinMenuButton<Label: View>: View {
    let items: [WingpinMenu.Item]
    let label: (Bool) -> Label
    @SwiftUI.State private var presented = false

    public init(_ items: [WingpinMenu.Item], @ViewBuilder label: @escaping (Bool) -> Label) {
        self.items = items
        self.label = label
    }

    public var body: some View {
        Button { presented.toggle() } label: { label(presented) }
            .buttonStyle(WingpinMenuPress())
            .disabled(items.isEmpty)
            .background {
                WingpinAnchor(presented: $presented, signature: items.map {
                    Signature(title: $0.title, selected: $0.selected, enabled: $0.enabled)
                }) { view, close in
                    WingpinMenu.open(items, at: view, onClose: close)
                }
            }
    }
    private struct Signature: Hashable {
        let title: String
        let selected: Bool
        let enabled: Bool
    }
}
