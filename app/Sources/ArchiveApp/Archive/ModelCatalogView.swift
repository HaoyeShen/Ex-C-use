import ArchiveClient
import ArchiveCore
import SwiftUI

struct ModelCatalogRow: View {
    @ObservedObject var store: ModelCatalogStore
    let source: ProviderModelCatalog.Source
    let live: Bool
    var automatic = true
    let selected: String
    let choose: (String) -> Void
    @SwiftUI.State private var showing = false

    var body: some View {
        let entry = store.entries[source] ?? .init()
        let options = entry.visible(live: live)
        let refresh = ECUL10n.choose("刷新模型列表", "Refresh models")
        VStack(alignment: .leading, spacing: 5) {
            HStack(spacing: 7) {
                if entry.loading {
                    ProgressView().controlSize(.small)
                    Text(ECUL10n.choose("正在获取模型…", "Loading models…"))
                } else {
                    Image(systemName: "list.bullet").foregroundStyle(SettingsPalette.accent)
                    Text(live ? ECUL10n.choose("实时模型列表", "Live catalog") :
                            ECUL10n.choose("模型列表", "Model catalog"))
                }
                Spacer(minLength: 0)
                if !options.isEmpty {
                    Button(ECUL10n.choose("选择 · \(options.count)", "Choose · \(options.count)")) {
                        showing = true
                    }
                    .buttonStyle(SkyButton())
                    .wingpinPopup(isPresented: $showing, size: .init(width: 486, height: 312),
                                  identity: [selected] + options.map(\.id)) {
                        CatalogResults(options: options, selected: selected, choose: { option in
                            showing = false
                            if live {
                                if let spec = option.liveSpec { choose(spec) }
                            } else {
                                choose(option.id)
                            }
                        }, close: { showing = false })
                    }
                }
                Button { store.refresh(source, manual: true) } label: {
                    Image(systemName: "arrow.clockwise").frame(width: 14)
                }
                .disabled(entry.loading)
                .buttonStyle(SkyButton())
                .accessibilityLabel(refresh)
                .help(refresh)
            }
            .font(.system(size: 13, weight: .medium))
            if source.custom, let host = source.endpoint.host, !entry.loaded && !entry.loading {
                Text(ECUL10n.choose("自定义服务 \(host) · 点击刷新后读取", "Custom server \(host) · Refresh to load"))
                    .font(.system(size: 12)).foregroundStyle(SettingsPalette.hint)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if let failure = entry.failure {
                Text(failure.message).foregroundStyle(SettingsPalette.danger)
                    .font(.system(size: 12)).fixedSize(horizontal: false, vertical: true)
            } else if !entry.loading, entry.loaded, options.isEmpty {
                Text(live ? ECUL10n.choose("未发现兼容的实时模型，保留内置选项。", "No live models found. Built-in choices remain available.") :
                        ECUL10n.choose("没有可列出的模型，仍可手动填写。", "No models listed. You can enter one manually."))
                    .font(.system(size: 12)).foregroundStyle(SettingsPalette.hint).fixedSize(horizontal: false, vertical: true)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .onChange(of: automatic, initial: true) { _, enabled in
            if enabled { store.refresh(source) }
        }
        .onChange(of: entry.loading) { _, loading in if loading { showing = false } }
        .onChange(of: options.isEmpty) { _, empty in if empty { showing = false } }
    }
}

struct CatalogResults: View {
    let options: [ProviderModelCatalog.Item]
    let selected: String
    let choose: (ProviderModelCatalog.Item) -> Void
    let close: () -> Void
    @SwiftUI.State private var query = ""
    @FocusState private var searching: Bool

    static func matches(_ rows: [ProviderModelCatalog.Item], query: String) -> [ProviderModelCatalog.Item] {
        let term = query.trimmingCharacters(in: .whitespacesAndNewlines)
        return term.isEmpty ? rows : rows.filter { $0.id.localizedCaseInsensitiveContains(term) }
    }

    var body: some View {
        let results = Self.matches(options, query: query)
        VStack(spacing: 8) {
            HStack {
                Image(systemName: "magnifyingglass").foregroundStyle(SettingsPalette.hint)
                TextField(ECUL10n.choose("搜索模型名称", "Search models"), text: $query)
                    .textFieldStyle(.plain).focused($searching)
                Button(action: close) { Image(systemName: "xmark.circle.fill").foregroundStyle(SettingsPalette.hint) }
                    .buttonStyle(PressStyle()).accessibilityLabel(ECUL10n.text("关闭"))
            }.font(.system(size: 14)).padding(8)
                .background { SettingsGlass(radius: 10) }
            if results.isEmpty {
                Text(ECUL10n.choose("没有匹配的模型", "No matching models")).foregroundStyle(SettingsPalette.hint)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 202), spacing: 8)], spacing: 8) {
                        ForEach(results) { item in
                            let active = item.id == selected || item.liveSpec == selected
                            Button { choose(item) } label: {
                                HStack(spacing: 6) {
                                    Image(systemName: "checkmark").foregroundStyle(SettingsPalette.accent)
                                        .opacity(active ? 1 : 0).accessibilityHidden(true)
                                    Text(verbatim: item.id).lineLimit(2).truncationMode(.middle)
                                        .multilineTextAlignment(.leading)
                                    Spacer(minLength: 0)
                                    if item.acceptsImages == true {
                                        Image(systemName: "photo").foregroundStyle(SettingsPalette.accent)
                                            .help(ECUL10n.choose("支持图像输入", "Accepts images"))
                                    }
                                }
                                .padding(.horizontal, 9).padding(.vertical, 7)
                                .frame(maxWidth: .infinity, minHeight: 54)
                                .background(active ? SettingsPalette.selection : .clear, in: RoundedRectangle(cornerRadius: 12))
                                .modifier(SettingsPanel(radius: 12))
                                .contentShape(Rectangle())
                            }.buttonStyle(PressStyle()).help(item.id)
                                .accessibilityAddTraits(active ? .isSelected : [])
                        }
                    }
                }.id(query).padding(.vertical, 3)
            }
        }
        .frame(width: 462, height: 288).padding(12)
        .font(.system(size: 14, weight: .medium)).foregroundStyle(SettingsPalette.ink)
        .onAppear { searching = true }.onExitCommand(perform: close)
    }
}
