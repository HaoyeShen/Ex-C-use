import AppKit
import AVFoundation
import Combine
import ArchiveClient
import ArchiveCore
import SwiftUI

enum ArchivePage: String, CaseIterable, Identifiable {
    case connections = "接入中心"
    case controls = "操作体验"
    case model = "任务模型"
    case access = "共享权限"
    case history = "任务记录"
    var id: String { rawValue }
    var title: String { ECUL10n.text(rawValue) }
}

/// One visible page per window. A task belongs to its history list, even
/// when that list was opened directly from the floating console.
final class ArchiveNavigation: ObservableObject {
    enum Screen: Hashable {
        case list
        case section(ArchivePage)
        case task(String)
    }

    private(set) var direction: SettingsPageMotion.Direction = .replace
    @Published private(set) var path: [Screen] = []
    var screen: Screen { path.last ?? .list }
    var section: ArchivePage? {
        if case .section(let page) = screen { return page }
        return nil
    }
    var backTitle: String {
        if case .section(let page) = path.dropLast().last { return page.title }
        return ECUL10n.choose("设置首页", "Settings home")
    }

    init(_ kind: String) { open(kind) }

    func open(_ kind: String) {
        direction = .replace
        switch kind {
        case "onboarding", "disclosure", "access": path = [.section(.access)]
        case "model": path = [.section(.model)]
        case "history": path = [.section(.history)]
        case "controls": path = [.section(.controls)]
        case "connections": path = [.section(.connections)]
        default: path = []
        }
    }

    func show(_ page: ArchivePage) {
        guard section != page else { return }
        direction = .forward
        path.append(.section(page))
    }
    func showTask(_ id: String) {
        guard section == .history else { return }
        direction = .forward
        path.append(.task(id))
    }
    func back() {
        guard !path.isEmpty else { return }
        direction = .back
        path.removeLast()
    }
}

struct SkySwitch: ToggleStyle {
    var labelVisible=false
    @Environment(\.isEnabled) private var enabled
    func makeBody(configuration: Configuration) -> some View {
        Button { configuration.isOn.toggle() } label:{
            HStack(spacing:8) {
                if labelVisible {configuration.label}
                SkySwitchIndicator(isOn: configuration.isOn)
            }.opacity(enabled ? 1:0.52).contentShape(Rectangle())
        }.buttonStyle(PressStyle(radius: 14))
            .accessibilityRepresentation {
                Toggle(isOn:configuration.$isOn) { configuration.label }.toggleStyle(.switch)
            }
    }
}

struct SkyButton: ButtonStyle {
    var main = false
    var danger = false
    var width: CGFloat = 0
    @Environment(\.isEnabled) private var enabled
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size:14,weight:.semibold))
            .lineLimit(1).minimumScaleFactor(0.85).padding(.horizontal,10)
            .frame(minWidth:width,minHeight:29)
            .modifier(SettingsButtonSurface(main: main, danger: danger))
            .opacity(enabled ? 1 : 0.58)
            .modifier(ConsolePressFeedback(isPressed: configuration.isPressed, radius: 9,
                                            tint: main ? .white : danger ? paint(0xD03F57) : paint(0x058EEA)))
    }
}

private struct HubBlock<Content: View>: View {
    let title:String
    @ViewBuilder var content: () -> Content
    var body: some View {
        VStack(alignment:.leading,spacing:8) {
            ConsoleSection(text:title)
            VStack(spacing:1) { content() }
                .padding(.horizontal,14).padding(.vertical,5)
                .frame(maxWidth:.infinity,alignment:.leading)
                .background { SettingsGlass() }
        }
    }
}

struct ArchiveHub: View {
    static let size = CGSize(width: 640, height: 398)
    static let setupSize = CGSize(width: size.width, height: 482)
    var windowSize: CGSize { needsStart ? Self.setupSize : Self.size }
    var isDashboard: Bool { navigation.screen == .list && !needsStart }
    static let demoLine="演示模式仅在本机模拟操作。"
    static let localVoiceNote="使用本地语音识别时，实时协作关闭。"
    static let manualProviders = BrainLaunch.providers.filter { $0.keyAccount != nil }
    @ObservedObject var state:AppState
    @ObservedObject var links:HarnessInventory
    var swap:SwapModel?
    let kind:String
    var done:()->Void
    @ObservedObject var navigation: ArchiveNavigation
    @ViewState private var hoveredPage: ArchivePage?
    @ViewState private var deck = SettingsLevel.common
    @ViewState private var modelDeck = SettingsLevel.common
    @ViewState private var applications:[String] = []
    @ViewState private var modelDraft = ""
    @ViewState private var catalogSources: [String: ProviderModelCatalog.Source]?
    @ViewState private var requestedLiveCatalog: String?
    @ViewState private var keyDraft = KeychainDraft()
    @ViewState private var liveKeyDraft = KeychainDraft()
    @ViewState private var personalModelDraft = ""
    @ViewState private var personalKeyDraft = KeychainDraft()
    @ViewState private var historyAnchor:String?
    @ViewState private var promptDrive = false
    @ViewState private var recordingShortcut: ShortcutRecorder.Slot?
    @ViewState private var proposedKeys: AppState.DefaultShortcuts?
    @ViewState private var showNotice = false
    @ViewState private var historySearch=""
    @ViewState private var historyRemoval: HistoryRemoval?
    @ViewState private var historyIssue: String?
    @ViewState private var onboardingPage = 0
    @ViewState private var stepDirection = SettingsPageMotion.Direction.replace
    @ViewState private var grants = DashboardGrants()
    @StateObject private var perms = PermissionsModel()
    private let ticker = Timer.publish(every: 3, tolerance: 0.35, on: .main, in: .common).autoconnect()
    private static var clientActivity: AnyPublisher<Notification, Never> {
        let center = NSWorkspace.shared.notificationCenter
        return center.publisher(for: NSWorkspace.didLaunchApplicationNotification)
            .merge(with: center.publisher(for: NSWorkspace.didTerminateApplicationNotification))
            .debounce(for: .milliseconds(180), scheduler: RunLoop.main)
            .eraseToAnyPublisher()
    }
    func refreshVisibleClients(afterCurrent: Bool = false) {
        guard isDashboard || navigation.section == .connections || navigation.section == .model else { return }
        let visible = NSApp.windows.contains { window in
            guard window.isVisible, !window.isMiniaturized,
                  let host = window.contentView as? NSHostingView<ArchiveHub> else { return false }
            return host.rootView.navigation === navigation
        }
        guard visible else { return }
        if isDashboard { refreshDashboardGrants() }
        links.refresh(quiet: true, afterCurrent: afterCurrent)
    }
    // No app enumeration, privacy prompts, keychain or model lookups here.
    private func refreshDashboardGrants() {
        let updated = DashboardGrants(state.currentPermissions())
        if grants != updated { grants = updated }
    }
    @Environment(\.accessibilityReduceMotion) private var reduced
    @Environment(\.colorScheme) private var appearance
    private var listSurface: SettingsSurface { appearance == .dark ? .night : .light }
    var preview: Bool { swap != nil }
    var needsStart: Bool { kind == "onboarding" || kind == "disclosure" }
    var choices:[String] {
        let matched = links.rows.filter(\.supportsModel).map(\.planner)
        let available=Self.manualProviders+BrainLaunch.providers.filter { $0.keyAccount == nil }
        let names = available.map(\.name).filter {
            !["Codex API Key","Claude Code","DeepSeek Harness","Gemini CLI"].contains($0) || matched.contains($0) || state.provider == $0
        }
        return ["MCP"] + names.filter { $0 != "MCP" }
    }
    init(state:AppState,kind:String = "settings",swap:SwapModel? = nil,
         links:HarnessInventory = .shared, done:@escaping ()->Void = {}) {
        self.state = state
        self.kind = kind
        self.swap = swap
        self.links = links
        self.done = done
        self.navigation = ArchiveNavigation(kind)
    }

    var body: some View {
        let motion = SettingsPageMotion(direction: navigation.direction, reduced: reduced)
        ZStack(alignment: .topLeading) {
            Group {
                if isDashboard {
                    VStack(spacing: 0) {
                        dashboardHeader
                        WingpinDashboard(state: state, links: links, grants: grants,
                                         preview: preview, provider: providerTitle(state.provider),
                                         show: navigation.show)
                    }
                } else {
                    VStack(alignment: .leading, spacing: 14) {
                        if navigation.screen == .list { listHeader } else { heading }
                        content
                            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
                            .clipped()
                    }
                    .padding(.horizontal, 16).padding(.top, 36).padding(.bottom, 18)
                }
            }
            .environment(\.settingsDirection, navigation.direction)
            .id(navigation.screen)
            .transition(motion.transition)
        }
        .frame(width: windowSize.width, height: windowSize.height)
        .background { SettingsBackdrop() }
        .overlay(alignment:.bottomTrailing) {
            if let note = historyIssue ?? links.note {
                HStack(spacing:7) {
                    Image(systemName: historyIssue != nil || links.failed ? "exclamationmark.triangle.fill":"checkmark.circle.fill")
                    Text(note).lineLimit(2)
                    Button {
                        if historyIssue != nil { historyIssue = nil } else { links.note = nil }
                    } label: { Image(systemName:"xmark") }.buttonStyle(PressStyle())
                        .accessibilityLabel(ECUL10n.choose("关闭", "Close"))
                }.foregroundStyle(.white).font(.system(size:13,weight:.semibold))
                    .padding(.horizontal,13).padding(.vertical,9)
                    .background(historyIssue != nil || links.failed ? paint(0xB62146) : paint(0x132E4A),in:RoundedRectangle(cornerRadius:12))
                    .padding(.trailing,22).padding(.bottom,15)
                    .transition(.opacity)
            }
        }
        .disabled(historyRemoval != nil)
        .allowsHitTesting(historyRemoval == nil)
        .accessibilityHidden(historyRemoval != nil)
        .overlay {
            if let removal = historyRemoval {
                ZStack {
                    Button { historyRemoval = nil } label: {
                        Color.black.opacity(appearance == .dark ? 0.34 : 0.19)
                            .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .focusable(false)
                    .accessibilityHidden(true)
                    HistoryRemovalQuestion(removal: removal, cancel: { historyRemoval = nil }) {
                        confirmRemoval(removal)
                    }
                    .contentShape(Rectangle())
                    .id(removal.id)
                }
                .transition(.identity)
                .onExitCommand { historyRemoval = nil }
            }
        }
        .environment(\.locale, ECUL10n.locale)
        .tint(SettingsPalette.accent)
        .foregroundStyle(SettingsPalette.ink).toggleStyle(SkySwitch()).controlSize(.small)
        .ignoresSafeArea()
        .animation(motion.animation, value: navigation.screen)
        .animation(reduced ? nil : .easeOut(duration:0.12),value:links.note)
        .onAppear {
            modelDraft = state.model
            personalModelDraft = state.personalModel
            if navigation.section == .model { snapshotCatalogSources() }
            if isDashboard { refreshDashboardGrants() }
            if isDashboard || navigation.section == .connections || navigation.section == .model {
                links.refresh(quiet: navigation.section != .connections || !links.rows.isEmpty)
            }
            if navigation.section == .access { refreshAccess() }
        }
        .onChange(of:navigation.screen) { _, _ in
            let p = navigation.section
            hoveredPage = nil
            showNotice = false
            historyRemoval = nil
            historyIssue = nil
            if p == .access { refreshAccess() } else { perms.stopPolling() }
            if p == .model { snapshotCatalogSources() }
            if navigation.screen == .list { deck = .common; modelDeck = .common }
            if p != .model { catalogSources = nil; requestedLiveCatalog = nil }
            if isDashboard { refreshDashboardGrants() }
            if isDashboard || p == .connections || p == .model {
                links.refresh(quiet: p != .connections || !links.rows.isEmpty)
            }
        }
        .onDisappear { perms.stopPolling(); historyRemoval = nil }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didResignActiveNotification)) { _ in
            if historyRemoval != nil { historyRemoval = nil }
        }
        .onReceive(ticker) { _ in
            refreshVisibleClients()
        }
        .onReceive(Self.clientActivity) { _ in
            refreshVisibleClients(afterCurrent: true)
        }
        .onReceive(NotificationCenter.default.publisher(for:NSApplication.didBecomeActiveNotification)) { _ in
            refreshVisibleClients(afterCurrent: true)
            if navigation.section == .access { refreshAccess() }
            if navigation.section == .model { snapshotCatalogSources() }
        }
        .wingpinPopup(isPresented: $promptDrive, size: .init(width: 374, height: 196), dialog: true) {
            WingpinQuestion(title: ECUL10n.text("允许前台控制？"),
                            message: ECUL10n.text("前台模式会移动真实鼠标并发送键盘输入。连按两次 Esc 可停止。"),
                            confirm: ECUL10n.text("允许"), cancel: { promptDrive = false }) {
                guard promptDrive, !preview else { return }
                promptDrive = false
                state.driveConsent = true
            }
        }
    }

    // Keep the navigation path, onboarding step, unsaved drafts and consent
    // intact when switching languages. Only the display strings change.
    private var languageOptions: some View {
        ForEach(ECUInterfaceLanguage.allCases) { language in
            Text(language.title).tag(language)
        }
    }

    var languageMenuItems: [WingpinMenu.Item] {
        ECUInterfaceLanguage.allCases.map { language in
            let symbol: String? = language == .system ? "desktopcomputer" : nil
            let monogram: String? = language == .english ? "Aa" : language == .zhHans ? "中" : nil
            return WingpinMenu.Item(language.title, symbol: symbol, monogram: monogram,
                                    selected: state.interfaceLanguage == language) {
                if state.interfaceLanguage != language { state.interfaceLanguage = language }
            }
        }
    }

    private var languageMenu: some View {
        WingpinMenuButton(languageMenuItems) { open in
            Image(systemName: "globe").font(.system(size: 15, weight: .medium))
                .foregroundStyle(open ? SettingsPalette.accent : SettingsPalette.ink)
                .frame(width: 28, height: 28).contentShape(Circle())
        }
        .accessibilityLabel(ECUL10n.text("界面语言"))
        .accessibilityValue(state.interfaceLanguage.title)
        .help(ECUL10n.text("界面语言"))
    }

    private var dashboardHeader: some View {
        ZStack {
            ConsoleTitle(scale: 0.92)
            HStack(spacing: 8) {
                // Reserve the leading part for the native window controls.
                Spacer(minLength: 90)
                if !preview {
                    languageMenu.controlSize(.regular).tint(paint(listSurface.text))
                        .frame(width: 28, height: 28)
                        .modifier(SettingsButtonSurface(radius: 14, toolbar: true))
                    Button { NSApp.terminate(nil) } label: {
                        Image(systemName: "power").font(.system(size: 14, weight: .semibold))
                            .frame(width: 28, height: 28)
                            .modifier(SettingsButtonSurface(radius: 14, toolbar: true))
                    }
                    .buttonStyle(PressStyle(radius: 14))
                    .help(ECUL10n.text("退出 Wingpin")).accessibilityLabel(ECUL10n.text("退出 Wingpin"))
                }
                DashboardStatus(state: state, surface: listSurface, preview: preview)
                    .fixedSize()
            }
        }
        .padding(.horizontal, 16).frame(height: 52)
    }

    // Before consent, the setup menu has a separate path back to the guide.
    private var listHeader: some View {
        HStack(spacing: ECUL10n.isEnglish ? 4 : 7) {
            ConsoleTitle(scale: 1.47)
            Spacer(minLength: 1)
            SettingsConnectionBadge(preview: preview, connected: state.status == .connected, surface: listSurface)
            if !preview {
                languageMenu.controlSize(.regular).tint(paint(listSurface.text)).imageScale(.large)
                    .frame(width: 28, height: 28)
                    .modifier(SettingsButtonSurface(radius: 14, toolbar: true))
            }
        }
        .foregroundStyle(paint(listSurface.text))
        .frame(height: 48).padding(.horizontal, ECUL10n.isEnglish ? 3 : 6.5)
    }

    private func setupCard(_ page: ArchivePage, icon: String) -> some View {
        Button { navigation.show(page) } label: {
            VStack(spacing: 15) {
                Image(systemName: icon).foregroundStyle(SettingsPalette.accent)
                    .font(.system(size: 24, weight: .medium)).accessibilityHidden(true)
                Text(page == .access ? ECUL10n.text("继续设置") : page.title)
                    .font(.system(size: 18, weight: .semibold)).lineLimit(2)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .contentShape(RoundedRectangle(cornerRadius: 17, style: .continuous))
        }
        .buttonStyle(SettingsRowStyle(surface: listSurface, hovered: hoveredPage == page, radius: 17))
        .onHover { inside in
            if inside { hoveredPage = page }
            else if hoveredPage == page { hoveredPage = nil }
        }
    }

    private var sections: some View {
        HStack(spacing: 10) {
            setupCard(.access, icon: "checkmark.shield")
            VStack(spacing: 10) {
                setupCard(.connections, icon: "link")
                setupCard(.controls, icon: "cursorarrow")
            }
            VStack(spacing: 10) {
                setupCard(.model, icon: "cpu")
                setupCard(.history, icon: "clock")
            }
        }
    }

    private var heading: some View {
        HStack(spacing: 10) {
            Button { navigation.back() } label: {
                Image(systemName: "chevron.left")
                    .font(.system(size: 15, weight: .semibold))
                    .foregroundStyle(SettingsPalette.accent).frame(width: 32, height: 32)
                    .modifier(SettingsButtonSurface())
                    .contentShape(Rectangle())
            }.buttonStyle(PressStyle())
                .keyboardShortcut("[", modifiers: .command)
                .help(ECUL10n.choose("返回\(navigation.backTitle)（⌘[）", "Back to \(navigation.backTitle) (⌘[)"))
                .accessibilityLabel(ECUL10n.choose("返回\(navigation.backTitle)", "Back to \(navigation.backTitle)"))
            Text(needsStart && navigation.section == .access
                 ? (kind == "disclosure" ? ECUL10n.text("确认共享范围") : ECUL10n.text("开始使用"))
                 : navigation.section?.title ?? ECUL10n.text("任务详情"))
                .font(.system(size:20, weight:.bold)).lineLimit(1).minimumScaleFactor(0.83)
                .accessibilityAddTraits(.isHeader)
            Spacer(minLength: 6)
            if navigation.section == .access && needsStart && !preview {
                languageMenu
            } else if navigation.section == .connections {
                if links.scanning { ProgressView().controlSize(.small) }
                Button { links.refresh() } label: {
                    Label(links.scanFailed ? ECUL10n.choose("重新扫描", "Retry") :
                          ECUL10n.choose("自动扫描", "Auto-scan"),
                          systemImage: links.scanFailed ? "exclamationmark.triangle" : "arrow.triangle.2.circlepath")
                }
                .buttonStyle(SkyButton(danger: links.scanFailed))
                .disabled(links.scanning || links.busy != nil)
                .help(ECUL10n.choose("自动检测支持的客户端，点击立即刷新。扫描不会修改配置。",
                                     "Checks supported clients automatically. Click to rescan without changing settings."))
            } else if navigation.section == .history {
                historyActions
            } else if case .task(let id) = navigation.screen,
                      let task = state.tasks.first(where: { $0.id == id }), task.canRemoveFromHistory {
                Button { askToRemove(HistoryRemoval(task: task)) } label: {
                    Label(ECUL10n.choose("删除记录", "Delete record"), systemImage: "trash")
                }.buttonStyle(SkyButton(danger: true))
                    .disabled(preview)
                    .accessibilityIdentifier("history.deleteDetail")
            } else if navigation.section == .model && !preview && !needsStart {
                Button(state.status == .connected ? ECUL10n.text("重新连接") : ECUL10n.text("连接")) {
                    state.connect()
                }
                .buttonStyle(SkyButton(main: true, width: 90))
                .disabled(state.inputPaused || state.status == .connecting || state.live || state.current != nil)
            } else if navigation.section == .controls && deck == .advanced {
                Button { showNotice.toggle() } label: { Label(ECUL10n.text("状态预览"),systemImage:"rectangle.inset.filled") }
                    .buttonStyle(SkyButton())
                    .wingpinPopup(isPresented: $showNotice, size: .init(width: 400, height: 268)) {
                        StatusPreview(edge: state.edgeGlow)
                    }
            }
        }.frame(height:34)
        .overlay {
            if navigation.section == .controls {
                SettingsDeckPicker(selection: $deck).frame(width: 236)
            } else if navigation.section == .model {
                SettingsDeckPicker(selection: $modelDeck).frame(width: 236)
            }
        }
    }

    @ViewBuilder private var content: some View {
        switch navigation.screen {
        case .list: sections
        case .section(.connections): connections
        case .section(.controls):
            VStack(spacing: 8) {
                scroll { controls }
                    .id(deck)
                    .transition(.opacity)
            }
            .animation(reduced ? nil : .easeOut(duration: 0.15), value: deck)
        case .section(.access): access
        case .section(.model):
            VStack(spacing: 8) {
                scroll { models }.id(modelDeck).transition(.opacity)
            }
            .animation(reduced ? nil : .easeOut(duration: 0.15), value: modelDeck)
        case .section(.history): history
        case .task(let id): taskDetail(id)
        }
    }

    private func scroll<Content:View>(@ViewBuilder _ content:()->Content)->some View {
        ScrollView {
            VStack(alignment:.leading,spacing:16) { content() }.padding(.bottom,6)
                .frame(maxWidth:.infinity,alignment:.topLeading)
        }.scrollBounceBehavior(.basedOnSize)
    }

    private var connections: some View {
        let clients = links.clients
        return ScrollView {
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 270), spacing: 10)], spacing: 10) {
                ForEach(clients) { item in connectionCard(item) }
            }.padding(.bottom, 4)
        }
        .scrollBounceBehavior(.basedOnSize)
        .overlay {
            if clients.isEmpty {
                if links.scanning {
                    ProgressView().controlSize(.small)
                } else {
                    Text(links.scanFailed ? ECUL10n.text("暂时无法读取本机应用") :
                         ECUL10n.text("尚未检测到支持的客户端"))
                        .font(.system(size: 15, weight: .medium))
                        .padding(.horizontal, 16).padding(.vertical, 14)
                        .modifier(SettingsPanel())
                }
            }
        }
    }

    private func connectionCard(_ item: HarnessEntry) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 6) {
                HStack(spacing:7) {
                    if item.icon.isEmpty {
                        Image(systemName:"terminal.fill").font(.system(size:17)).foregroundStyle(SettingsPalette.accent).frame(width:24)
                    } else {
                        Image(nsImage:NSWorkspace.shared.icon(forFile:item.icon)).resizable()
                            .interpolation(.high).frame(width:32,height:32)
                    }
                    VStack(alignment:.leading,spacing:2) {
                        Text(item.title).font(.system(size:17,weight:.semibold)).lineLimit(2).minimumScaleFactor(0.9)
                        if !item.variant.isEmpty {
                            Text(ECUL10n.text(item.variant)).font(.system(size:12,weight:.medium))
                                .foregroundStyle(SettingsPalette.hint).lineLimit(1).minimumScaleFactor(0.84)
                        }
                    }
                }.frame(maxWidth:.infinity,alignment:.leading)
                if let running = item.applicationRunning {
                    Text(running ? ECUL10n.choose("运行中", "Running") : ECUL10n.choose("未运行", "Closed"))
                        .font(.system(size: 12, weight: .medium))
                        .foregroundStyle(running ? SettingsPalette.positive : SettingsPalette.hint)
                        .fixedSize()
                }
            }
            Spacer(minLength: 0)
            HStack(spacing: 7) {
                Group {
                    if links.busy == item.id {
                        ProgressView().controlSize(.small)
                    } else if item.installed {
                        WingpinMenuButton(harnessMenu(item)) { open in
                            HStack(spacing: 5) {
                                Label(item.toolLabel, systemImage: item.running ? "checkmark.circle.fill" : "clock")
                                Image(systemName: open ? "chevron.up" : "chevron.down")
                                    .font(.system(size: 10, weight: .semibold))
                            }
                            .font(.system(size: 13, weight: .semibold))
                            .padding(.horizontal, 9).frame(minHeight: 30)
                            .modifier(SettingsButtonSurface(radius: 12))
                        }.fixedSize()
                    } else if item.canRegister {
                        Button(item.buttonLabel) { links.change(item,swap:swap) }
                            .buttonStyle(SkyButton(width:74))
                            .accessibilityLabel(item.toolLabel)
                            .help(item.buttonLabel != item.toolLabel ? item.toolLabel :
                                    item.hasSkill ? ECUL10n.text("添加 MCP 工具和操作技能") : ECUL10n.text("添加 MCP 工具和初始化指引"))
                    } else {
                        Text(item.toolLabel).font(.system(size:13,weight:.medium)).foregroundStyle(SettingsPalette.hint)
                    }
                }
                Spacer(minLength: 0)
                if item.supportsModel {
                    let chosen = state.provider == item.planner
                    Button(chosen ? ECUL10n.choose("已设为模型", "Selected") :
                            ECUL10n.choose("设为任务模型", "Use for tasks")) {
                        selectModel(item.planner)
                    }
                    .buttonStyle(SkyButton(main: chosen))
                    .help(preview ? ECUL10n.text("设为安装后使用的任务模型") : ECUL10n.text("选为任务模型"))
                }
            }
        }
        .padding(15).frame(maxWidth: .infinity, minHeight: 137, alignment: .topLeading)
        .modifier(SettingsPanel())
        .disabled(links.busy != nil || links.scanFailed)
        .help(item.clientDetail)
    }

    private func selectModel(_ name:String) {
        guard choices.contains(name) else { return }
        if preview {
            state.provider = name
            state.model = ModelChoice.preselectedModel(provider:name)
            swap?.pendingPlanner = name
            links.message(ECUL10n.choose("安装或直接运行时使用 \(providerTitle(name))",
                                        "Use \(providerTitle(name)) after installation or direct launch."))
        } else {
            state.chooseModel(name)
            if state.onboarded && !state.disclosureAccepted {
                state.needsDisclosure = true
                state.showDisclosure()
            } else if state.onboarded && state.status == .off { state.connect() }
        }
        modelDraft = state.model
        keyDraft = KeychainDraft()
    }

    private func harnessMenu(_ item: HarnessEntry) -> [WingpinMenu.Item] {
        var items: [WingpinMenu.Item] = []
        if item.hasSkill { items.append(.init(ECUL10n.text("已安装操作技能"), symbol: "checkmark.seal")) }
        if !item.running { items.append(.init(ECUL10n.text("请重启客户端或刷新工具"), symbol: "arrow.clockwise")) }
        items.append(.init(ECUL10n.text("断开接入"), symbol: "link", destructive: true) {
            guard links.busy == nil,
                  let current = links.rows.first(where: { $0.id == item.id && $0.installed }) else { return }
            links.change(current, swap: swap)
        })
        return items
    }

    private func providerTitle(_ value:String) -> String {
        switch value {
        case "MCP": return ECUL10n.text("由接入的客户端操作")
        case "Demo": return ECUL10n.text("模拟演示")
        case "Local": return "Ollama"
        case ChatGPTPlan.providerName: return "Codex"
        default: return value
        }
    }

    @ViewBuilder private var controls: some View {
        switch deck {
        case .common:
            VStack(spacing: 10) {
                HStack(alignment: .top, spacing: 10) {
                    languageTile.frame(width: 299)
                    DisplaySwitchTile(name: ECUL10n.text("显示指针"), symbol: "cursorarrow", isOn: $state.showBuddy)
                }
                HStack(alignment: .top, spacing: 10) {
                    qualityTile
                    safetyTiles
                }
            }
        case .advanced:
            VStack(alignment: .leading, spacing: 10) {
                LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 10), count: 3), spacing: 10) {
                    effectsTiles
                    tuningTiles
                }
                HStack {
                    Text(ECUL10n.text("快捷键"))
                        .font(.system(size: 18, weight: .semibold))
                        .accessibilityAddTraits(.isHeader)
                    Spacer()
                    if !preview && !needsStart {
                        Button {
                            recordingShortcut = nil
                            done()
                            state.runOnboarding()
                        } label: {
                            Label(ECUL10n.text("新手引导"), systemImage: "sparkles.rectangle.stack")
                        }.buttonStyle(SkyButton())
                    }
                }.padding(.top, 8)
                shortcutTiles
            }
        }
    }

    private var languageTile: some View {
        SettingsTile(name: ECUL10n.text("界面语言"), symbol: "globe") {
            Picker(ECUL10n.text("界面语言"), selection: $state.interfaceLanguage) {
                languageOptions
            }
            // NSSegmentedControl caches menu names. Only recreate this picker.
            .pickerStyle(.segmented).labelsHidden().id(ECUL10n.language)
            .disabled(preview)
        }
    }

    var qualityChoice: WingpinChoice<CaptureQuality> {
        WingpinChoice(ECUL10n.text("传输画质"), selection: $state.captureQuality,
                      choices: CaptureQuality.allCases, symbol: { _ in "display" }) { $0.localizedTitle }
    }

    private var qualityTile: some View {
        SettingsTile(name:ECUL10n.text("传输画质"),symbol:"sparkles.tv") {
            qualityChoice.frame(width: 154)
                .help(ECUL10n.text("流畅/标准适合日常点击，延迟最低；高清/原画 4K 适合密集小字与精细排版，编码耗时更高。"))
        }
    }

    @ViewBuilder private var safetyTiles: some View {
        SettingsTile(name:ECUL10n.text("允许前台控制"),symbol:"keyboard") {
            Toggle(ECUL10n.text("允许前台控制"),isOn:Binding(get:{ state.driveConsent },set:{ on in
                if on { promptDrive = true } else { state.driveConsent = false }
            })).labelsHidden().disabled(preview)
        }
        SettingsTile(name:ECUL10n.text("操作前确认"),symbol:"checkmark.shield") {
            Toggle(ECUL10n.text("操作前确认"),isOn:$state.confirmRisky).labelsHidden()
                .help(ECUL10n.text("关闭后跳过一般输入与高风险操作确认弹窗；关闭窗口或退出应用仍会询问"))
        }
    }

    @ViewBuilder private var effectsTiles: some View {
        DisplaySwitchTile(name: ECUL10n.text("滑动尾迹"), symbol: "wind", isOn: $state.cursorTrail)
        SettingsTile(name:ECUL10n.text("点击特效"),symbol:"sparkles") {
            WingpinChoice(ECUL10n.text("点击特效"), selection: $state.sparkLevel, choices: SparkLevel.allCases,
                          symbol: { $0 == .full ? "sparkles" : $0 == .subtle ? "circle.dotted" : "circle.slash" }) {
                switch $0 {
                case .full: return ECUL10n.choose("光环与碎光", "Ring & sparks")
                case .subtle: return ECUL10n.text("轻量")
                case .off: return ECUL10n.choose("关闭", "Off")
                }
            }.frame(width: 154)
        }
        DisplaySwitchTile(name: ECUL10n.text("渐变屏幕边缘"), symbol: "rectangle.inset.filled", isOn: $state.edgeGlow)
    }

    @ViewBuilder private var tuningTiles: some View {
        SettingsTile(name:ECUL10n.text("游戏模式"),symbol:"gamecontroller.fill") {
            Toggle(ECUL10n.text("游戏模式"),isOn:$state.gameMode).labelsHidden()
                .help(ECUL10n.text("立即投递拖动，操作时加快画面刷新"))
        }
        if state.supportsRealtimeVisual {
            SettingsTile(name:ECUL10n.text("显示实时视觉控制"),symbol:"video.badge.checkmark") {
                Toggle(ECUL10n.text("显示实时视觉控制"),isOn:$state.showRealtimeVisualOption).labelsHidden()
                    .help(ECUL10n.text("在控制台展示实时视觉控制开关与单应用提示，可随时关闭以免打扰"))
            }
        }
        SettingsTile(name:ECUL10n.text("连续失败上限"),symbol:"arrow.clockwise") {
            HStack(spacing:8) {
                Text(ECUL10n.choose("\(state.maxConsecutiveRefusals) 次", "\(state.maxConsecutiveRefusals)"))
                    .font(.system(size:16,weight:.medium,design:.rounded))
                    .monospacedDigit()
                    .foregroundStyle(SettingsPalette.hint)
                Stepper(ECUL10n.text("连续失败上限"),value:$state.maxConsecutiveRefusals,in:SessionCreate.minMaxConsecutiveRefusals...SessionCreate.maxMaxConsecutiveRefusals)
                    .labelsHidden()
            }
            .help(ECUL10n.text("确认未发送的安全拒绝或过时画面连续达到此次数时才暂停（默认 8 次，范围 1–30）；结果不明的操作仍立即暂停"))
        }
    }

    private var shortcutTiles: some View {
        VStack(spacing: 10) {
            HStack(spacing: 10) {
                SettingsTile(name: ECUL10n.text("打开控制台"), symbol: "macwindow") {
                    ShortcutRecorder(slot: .open, active: $recordingShortcut, current: state.companion.open,
                                     others: [state.companion.talk, state.companion.stop], clearable: true) {
                        state.companion.open = $0
                    }
                }
                SettingsTile(name: ECUL10n.text("按住说话"), symbol: "mic.fill") {
                    ShortcutRecorder(slot: .talk, active: $recordingShortcut, current: state.companion.talk,
                                     others: [state.companion.open, state.companion.stop], clearable: false) {
                        if let key = $0 { state.companion.talk = key }
                    }
                }
            }
            HStack(spacing: 10) {
                SettingsTile(name: ECUL10n.text("快速停止"), symbol: "stop.circle") {
                    ShortcutRecorder(slot: .stop, active: $recordingShortcut, current: state.companion.stop,
                                     others: [state.companion.open, state.companion.talk], clearable: true) {
                        state.companion.stop = $0
                    }
                }
                SettingsTile(name: ECUL10n.choose("默认快捷键", "Default shortcuts"), symbol: "arrow.counterclockwise") {
                    Button {
                        recordingShortcut = nil
                        proposedKeys = .init(symbolicHotKeys: AppState.symbolicHotKeys,
                                             keyboardSources: AppState.keyboardSources)
                    } label: {
                        Label(ECUL10n.choose("查看并恢复", "Review and restore"), systemImage: "keyboard")
                    }.buttonStyle(SkyButton())
                }
            }
        }
        .disabled(preview)
        .wingpinPopup(isPresented: Binding(get: { proposedKeys != nil }, set: { if !$0 { proposedKeys = nil } }),
                      size: .init(width: 390, height: 254), dialog: true) {
            if let keys = proposedKeys {
                WingpinQuestion(title: ECUL10n.choose("恢复默认快捷键？", "Restore default shortcuts?"),
                                message: ECUL10n.choose(
                                    "打开控制台  \(keys.open.display)\n按住说话  \(keys.talk.display)\n快速停止  Esc × 2\n\n会移除额外的停止快捷键，其他设置保持不变。",
                                    "Open console  \(keys.open.display)\nPush to talk  \(keys.talk.display)\nQuick stop  Esc × 2\n\nThis removes the extra stop shortcut and keeps all other settings."),
                                confirm: ECUL10n.choose("恢复默认", "Restore defaults"), symbol: "keyboard",
                                cancel: { proposedKeys = nil }) {
                    guard !preview, proposedKeys != nil else { return }
                    proposedKeys = nil
                    state.restoreShortcuts(keys)
                }
            }
        }
    }

    private var models: some View {
        // Use eager stacks for both providers, so draft/key field identity is
        // independent of scrolling and so keyboard traversal is predictable.
        VStack(alignment: .leading, spacing: 10) {
            if modelDeck == .advanced {
                personalPreferences
            } else {
                HStack(alignment: .top, spacing: 10) {
                    taskSettings
                    liveSettings
                }
            }
        }
    }

    @ViewBuilder private var personalPreferences: some View {
        if state.provider == "MCP" { personalSettings }
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 258), spacing: 10)], spacing: 10) {
            SettingsTile(name: ECUL10n.text("记住任务偏好"), symbol: "bookmark", height: 99) {
                Toggle(ECUL10n.text("记住任务偏好"), isOn: $state.companion.memoryEnabled).labelsHidden()
            }
            SettingsTile(name: ECUL10n.text("本地语音识别"), symbol: "waveform", height: 99) {
                Toggle(ECUL10n.text("本地语音识别"), isOn: Binding(
                    get: { state.voiceLocal }, set: { state.setVoiceLocal($0) })).labelsHidden()
            }
            if let offline = LocalSpeechModel.named(state.speechModel) {
                SettingsTile(name: offline.name, symbol: "waveform", height: 99) {
                    Button(ECUL10n.choose("停用离线模型", "Disable offline model")) {
                        state.speechModel = ""
                    }.buttonStyle(SkyButton())
                }
            }
        }.disabled(preview)
        if state.voiceKeptLocal {
            Label(ECUL10n.text(Self.localVoiceNote), systemImage: "mic.slash")
                .font(.system(size: 14)).foregroundStyle(SettingsPalette.caution)
        }
    }

    var sourceChoice: WingpinChoice<String> {
        WingpinChoice(ECUL10n.text("来源"), selection: Binding(get: { state.provider }, set: selectModel),
                      choices: choices, title: providerTitle)
    }

    private var taskSettings: some View {
        ModelPanel(title: ECUL10n.text("任务规划"), symbol: "cpu") {
            Group {
                sourceChoice
            }
            if state.provider != "MCP" && state.provider != "Demo" {
                ModelField(name:ECUL10n.text("模型")) {
                    TextField(ECUL10n.text("模型名称"),text:$modelDraft).modifier(SettingsInputSurface())
                        .frame(minWidth: 110, idealWidth: 165, maxWidth: 170)
                    Button(ECUL10n.text("保存")) {
                        state.model=modelDraft.trimmingCharacters(in:.whitespacesAndNewlines)
                        state.brainSettingsChanged()
                        links.message(ECUL10n.text("已保存模型"))
                    }.buttonStyle(SkyButton()).disabled(preview || modelDraft==state.model || modelDraft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                }
            }
            if state.provider == "MCP" {
                Button(ECUL10n.text("接入中心")) { navigation.show(.connections) }.buttonStyle(SkyButton())
                Button(ECUL10n.choose("并行自备 API", "Personal API")) { modelDeck = .advanced }
                    .buttonStyle(SkyButton())
            }
            if state.provider=="Demo" { Text(ECUL10n.text(Self.demoLine)).font(.system(size:13)).frame(maxWidth:.infinity,alignment:.leading) }
            if let account=BrainLaunch.provider(named:state.provider).keyAccount {
                ModelField(name:ECUL10n.text("API 密钥"),symbol:"key") {
                    keyEditor(account, draft: $keyDraft) { state.keySaved(account: account) }
                }
                catalog(for: account, selected: modelDraft) { modelDraft = $0 }
            }
        }
    }

    private var personalSettings: some View {
        let personalOptions = [""] + choices.filter { $0 != "MCP" && $0 != "Demo" }
        return ModelPanel(title: ECUL10n.choose("并行自备 API", "Personal API"), symbol: "sparkles", minHeight: 105) {
            Group {
                WingpinChoice(ECUL10n.text("自备来源"), selection: Binding(get:{ state.personalProvider },set:{ next in
                    state.personalProvider = next
                    state.personalModel = next.isEmpty ? "" : ModelChoice.preselectedModel(provider: next)
                    personalModelDraft = state.personalModel
                    personalKeyDraft = KeychainDraft()
                    if !preview { state.brainSettingsChanged() }
                }), choices: personalOptions) { $0.isEmpty ? ECUL10n.text("不启用") : providerTitle($0) }
            }
            if !state.personalProvider.isEmpty {
                ModelField(name:ECUL10n.text("自备模型")) {
                    TextField(ECUL10n.text("模型名称"),text:$personalModelDraft).modifier(SettingsInputSurface())
                        .frame(minWidth: 110, idealWidth: 165, maxWidth: 170)
                    Button(ECUL10n.text("保存")) {
                        state.personalModel = personalModelDraft.trimmingCharacters(in:.whitespacesAndNewlines)
                        if !preview { state.brainSettingsChanged() }
                        links.message(ECUL10n.text("已保存自备模型"))
                    }.buttonStyle(SkyButton()).disabled(preview || personalModelDraft == state.personalModel || personalModelDraft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                }
                if let pAccount = BrainLaunch.provider(named: state.personalProvider).keyAccount {
                    ModelField(name:ECUL10n.text("自备密钥"),symbol:"key") {
                        keyEditor(pAccount, draft: $personalKeyDraft) {
                            state.keySaved(account: pAccount)
                        }
                    }
                    catalog(for: pAccount, selected: personalModelDraft) { personalModelDraft = $0 }
                }
            }
        }
    }

    private var liveSettings: some View {
        let current = state.liveProvider
        let choices = LiveProviders.appChoices + (LiveProviders.appChoices.contains(current) ? [] : [current])
        let account = LiveProviders.keyAccount(current)
        return ModelPanel(title: ECUL10n.text("实时协作"), symbol: "waveform.badge.mic") {
            Group {
                WingpinChoice(ECUL10n.text("实时模型"), selection: Binding(get: { state.liveProvider }, set: { value in
                    guard !preview, !state.live else { return }
                    liveKeyDraft = KeychainDraft()
                    requestedLiveCatalog = LiveProviders.keyAccount(value)
                    state.setLiveProvider(value)
                }), choices: choices) { value in
                    value.split(separator: ":").last.map(String.init) ?? value
                }.disabled(preview || state.live)
            }
            ModelField(name: ECUL10n.text("实时密钥"), symbol: "key") {
                keyEditor(account, draft: $liveKeyDraft) { state.liveKeySaved() }
                    .disabled(state.live)
            }
            catalog(for: account, selected: current, live: true) { next in
                guard !state.live, next != state.liveProvider else { return }
                liveKeyDraft = KeychainDraft()
                state.setLiveProvider(next)
            }.disabled(state.live)
        }
    }

    /// Read and parse the configuration on entry, activation and key changes,
    /// never on each keystroke while rendering a secure field or model name.
    @discardableResult
    private func snapshotCatalogSources() -> [String: ProviderModelCatalog.Source] {
        guard !sampleAccess, state.defaults === UserDefaults.standard else { return [:] }
        let snapshot = ProviderModelCatalog.sources(environment: ProcessInfo.processInfo.environment,
                                                     configText: state.brainConfigText)
        if catalogSources != snapshot { catalogSources = snapshot }
        return snapshot
    }

    @ViewBuilder private func catalog(for account: String, selected: String,
                                      live: Bool = false, choose: @escaping (String) -> Void) -> some View {
        if !sampleAccess, state.defaults === UserDefaults.standard, let catalogSources, state.keyIsSaved(account) {
            if let source = catalogSources[account] {
                // Opening the planner must not query an unrelated live provider.
                ModelCatalogRow(store: state.modelCatalog, source: source, live: live,
                                automatic: !live || state.live || requestedLiveCatalog == account,
                                selected: selected, choose: choose)
                    .id(source)
            } else {
                Text(ProviderModelCatalog.Failure.address.message)
                    .font(.system(size: 12)).foregroundStyle(SettingsPalette.hint)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    @ViewBuilder private func keyEditor(_ account: String, draft: Binding<KeychainDraft>, saved: @escaping () -> Void) -> some View {
        if preview {
            Text(ECUL10n.text("安装后设置")).foregroundStyle(SettingsPalette.accent)
        } else if state.keyIsSaved(account) && !draft.wrappedValue.replacing {
            Button(ECUL10n.text("更换密钥")) { draft.wrappedValue.beginReplacement() }.buttonStyle(SkyButton())
        } else {
            SecureField(ECUL10n.choose("存入登录钥匙串", "Keychain"), text: draft.value).modifier(SettingsInputSurface())
                .frame(minWidth: 96, idealWidth: 128, maxWidth: 145)
                .help(ECUL10n.text("存入登录钥匙串"))
                .accessibilityLabel(ECUL10n.text("存入登录钥匙串"))
            Button(ECUL10n.text("保存")) {
                guard !sampleAccess, state.defaults === UserDefaults.standard else { return }
                if draft.wrappedValue.save(using: { KeychainStore.save($0, account: account) }) {
                    state.modelCatalog.invalidate(account: account)
                    saved()
                    if let source = snapshotCatalogSources()[account] {
                        state.modelCatalog.refresh(source)
                    }
                    links.message(ECUL10n.text("已保存到钥匙串"))
                } else {
                    links.message(ECUL10n.text("钥匙串写入失败"), problem: true)
                }
            }.buttonStyle(SkyButton(main: true))
                .disabled(sampleAccess || state.defaults !== UserDefaults.standard || !draft.wrappedValue.canSave)
        }
    }

    // A sample may render the live onboarding layout without a SwapModel.
    // Do not populate a sample from real application names or permission grants.
    private var sampleAccess: Bool { preview || state.defaults is PreviewPreferences }

    private func refreshAccess() {
        guard !sampleAccess else {return}
        applications=AppState.shareableApps()
        perms.poll()
    }

    @ViewBuilder private func grant(_ name: String, icon: String, pane: String, ok: Bool) -> some View {
        SettingsTile(name: name, symbol: icon) { grantAction(pane, ok: ok) }
    }

    @ViewBuilder private func grantAction(_ pane: String, ok: Bool) -> some View {
        if ok && !sampleAccess {
            Label(ECUL10n.text("已允许"), systemImage: "checkmark.circle.fill")
                .font(.system(size: 13, weight: .medium)).foregroundStyle(SettingsPalette.positive)
        } else {
            Button(preview ? ECUL10n.text("安装后设置") : ECUL10n.text("去授权")) {
                guard !sampleAccess else { return }
                PermissionsModel.open(pane)
            }
            .buttonStyle(SkyButton(width: 68)).disabled(sampleAccess)
        }
    }

    private var guideTitles: [String] {
        [ECUL10n.choose("共享权限", "Share"), ECUL10n.text("模式画质"),
         ECUL10n.text("接入模型"), ECUL10n.text("急停启航")]
    }

    private func changeStep(to next: Int) {
        guard guideTitles.indices.contains(next), next != onboardingPage else { return }
        stepDirection = next > onboardingPage ? .forward : .back
        onboardingPage = next
    }

    private var access:some View {
        let stepMotion = SettingsPageMotion(direction: stepDirection, reduced: reduced)
        return VStack(alignment:.leading,spacing:12) {
            if kind == "onboarding" {
                onboardingStepper
            }
            if kind == "onboarding" {
                ZStack(alignment: .topLeading) {
                    scroll { onboardingStepContent }
                        .environment(\.settingsDirection, stepDirection)
                        .id(onboardingPage)
                        .transition(stepMotion.transition)
                }
                .clipped()
                .animation(stepMotion.animation, value: onboardingPage)
            } else {
                scroll { accessContent }
            }
            if needsStart {
                if kind == "onboarding" {
                    onboardingFooter
                } else {
                    HStack {
                        Text(ECUL10n.text("连按两次 Esc 可停止")).font(.system(size:13,weight:.medium))
                        Spacer()
                        Button(ECUL10n.text("同意并连接")) {
                            finishOnboarding()
                        }.buttonStyle(SkyButton(main:true,width:122))
                            .disabled(preview || (state.captureMode == .app && state.sharedApp == nil))
                    }.padding(.top,2)
                }
            }
        }
    }

    private func finishOnboarding() {
        if kind == "onboarding" {
            state.onboarded = true
            state.onboardingResumeStep = nil
        }
        state.acceptDisclosure()
        done()
    }

    private var onboardingStepper: some View {
        HStack(spacing: 5) {
            ForEach(0..<guideTitles.count, id: \.self) { idx in
                let active = onboardingPage == idx
                let passed = onboardingPage > idx
                Button {
                    changeStep(to: idx)
                } label: {
                    HStack(spacing: 4) {
                        Text("\(idx + 1)")
                            .font(.system(size: 13, weight: .bold, design: .rounded))
                            .frame(width: 21, height: 21)
                            .background(active ? .white.opacity(0.25) : (passed ? paint(0x0866BC) : SettingsPalette.divider), in: Circle())
                            .foregroundStyle(active || passed ? .white : SettingsPalette.accent)
                        Text(guideTitles[idx])
                            .font(.system(size: 15, weight: active ? .bold : .semibold))
                            .lineLimit(1)
                    }
                    .foregroundStyle(active ? .white : SettingsPalette.ink)
                    .frame(maxWidth: .infinity)
                    .frame(height: 34)
                    .background(active ? paint(0x0866BC) : SettingsPalette.selection, in: RoundedRectangle(cornerRadius: 8, style: .continuous))
                    .contentShape(Rectangle())
                }.buttonStyle(PressStyle())
            }
        }
    }

    @ViewBuilder
    private var onboardingStepContent: some View {
        switch onboardingPage {
        case 0:
            accessContent
        case 1:
            HStack(alignment: .top, spacing: 10) {
                guideTile(icon: "cursorarrow.and.square.on.square.dashed", title: ECUL10n.text("后台（默认）"),
                          detail: ECUL10n.text("使用独立虚拟指针，不抢夺你的真实鼠标，可边看边做别的事。"))
                guideTile(icon: "arrow.triangle.2.circlepath", title: ECUL10n.text("自动 / 前台"),
                          detail: ECUL10n.text("游戏输入、全局快捷键等场景可切入前台，操作完成即自动回后台。"))
                guideTile(icon: "hand.tap", title: ECUL10n.text("多键按住与并发点击"),
                          detail: ECUL10n.text("支持同批多点点击、并发点击多个控件，及 W+Shift 等多键同时按住。"))
            }
            HStack(spacing: 10) {
                SettingsTile(name: ECUL10n.text("传输画质"), symbol: "sparkles.tv", height: 108) {
                    qualityChoice.frame(width: 174)
                }
                SettingsTile(name: ECUL10n.text("操作前确认"), symbol: "checkmark.shield", height: 108) {
                    Toggle(ECUL10n.text("操作前确认"), isOn: $state.confirmRisky).labelsHidden()
                }
            }
        case 2:
            HStack(alignment: .top, spacing: 10) {
                guideTile(icon: "point.3.connected.trianglepath.dotted", title: ECUL10n.text("MCP 客户端接入"),
                          detail: ECUL10n.text("自动识别 Codex、Claude Code、Gemini CLI、Antigravity、VS Code 等并一键写入配置。"))
                guideTile(icon: "sparkles", title: ECUL10n.text("自备 API 并行使用"),
                          detail: ECUL10n.text("即使正在通过 MCP 协同操作，也能随时用个人 API 在控制台直接下达任务。"))
            }
            HStack(spacing: 10) {
                SettingsTile(name: ECUL10n.text("客户端一键接入"), symbol: "link", height: 108) {
                    Button(ECUL10n.text("去接入中心")) { navigation.show(.connections) }.buttonStyle(SkyButton())
                }
                SettingsTile(name: ECUL10n.text("配置个人 API 与模型"), symbol: "cpu", height: 108) {
                    Button(ECUL10n.text("去任务模型")) { navigation.show(.model) }.buttonStyle(SkyButton())
                }
            }
        default:
            HStack(alignment: .top, spacing: 10) {
                guideTile(icon: "stop.circle", title: ECUL10n.text("连按两次 Esc 立即急停"),
                          detail: ECUL10n.text("任何模式下双击 Esc 均会立刻中断所有输入并松开全部按键。"))
                guideTile(icon: "cursorarrow.motionlines", title: ECUL10n.text("人类接管优先"),
                          detail: ECUL10n.text("在前台模式或演示时移动鼠标，控制权会立即交还给你。"))
                guideTile(icon: "questionmark.circle", title: ECUL10n.text("随时重看引导"),
                          detail: ECUL10n.text("日后可在菜单栏右键或「操作体验 → 高级设置 → 新手引导」再次打开本向导。"))
            }
            HStack(spacing: 10) {
                SettingsTile(name: ECUL10n.text("共享方式"), symbol: "rectangle.on.rectangle", height: 108) {
                    Text(state.captureMode == .app ? (state.sharedApp ?? ECUL10n.text("待指定应用")) : ECUL10n.text("整个屏幕"))
                        .lineLimit(2).truncationMode(.middle)
                }
                SettingsTile(name: ECUL10n.text("主控模式"), symbol: "slider.horizontal.3", height: 108) {
                    Text(providerTitle(state.provider))
                }
            }.font(.system(size: 16, weight: .medium))
        }
    }

    private func guideTile(icon: String, title: String, detail: String) -> some View {
        VStack(alignment: .leading, spacing: 9) {
            Image(systemName: icon).font(.system(size: 19, weight: .semibold))
                .foregroundStyle(SettingsPalette.accent).accessibilityHidden(true)
            Text(title).font(.system(size: 17, weight: .semibold))
            Text(detail).font(.system(size: 14)).foregroundStyle(SettingsPalette.hint)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(15).frame(maxWidth: .infinity, minHeight: 160, maxHeight: .infinity, alignment: .topLeading)
        .modifier(SettingsPanel())
    }

    private var onboardingFooter: some View {
        let missingApp = state.captureMode == .app && state.sharedApp == nil
        return HStack(spacing: 8) {
            if onboardingPage > 0 {
                Button(ECUL10n.text("上一步")) { changeStep(to: onboardingPage - 1) }.buttonStyle(SkyButton())
            } else {
                Text(ECUL10n.text("Esc × 2 急停")).font(.system(size: 12.5, weight: .medium)).foregroundStyle(SettingsPalette.hint)
            }
            Spacer()
            if onboardingPage < guideTitles.count - 1 {
                Button(ECUL10n.text("直接完成")) { finishOnboarding() }
                    .buttonStyle(SkyButton())
                    .disabled(preview || missingApp)
                Button(ECUL10n.text("下一步")) { changeStep(to: onboardingPage + 1) }
                    .buttonStyle(SkyButton(main: true, width: 78))
            } else {
                Button(ECUL10n.text("同意并开始使用")) { finishOnboarding() }
                    .buttonStyle(SkyButton(main: true, width: 132))
                    .disabled(preview || missingApp)
            }
        }.padding(.top, 2)
    }

    private var capturePicker: some View {
        Picker(ECUL10n.text("共享范围"), selection: $state.captureMode) {
            Text(ECUL10n.text("一个应用")).tag(CaptureMode.app)
            Text(ECUL10n.choose("整个屏幕", "Screen")).tag(CaptureMode.screen)
        }.pickerStyle(.segmented).labelsHidden().id(ECUL10n.language)
    }

    private var appPicker: some View {
        var choices = [""]
        if let selected = state.sharedApp, !applications.contains(selected) { choices.append(selected) }
        return WingpinChoice(ECUL10n.text("指定应用"), selection: $state.privateApp,
                             choices: choices + applications, symbol: { $0.isEmpty ? "macwindow" : "app" }) {
            $0.isEmpty ? ECUL10n.text("选择正在运行的应用") : $0
        }
    }

    private var sourceButton: some View {
        Button(providerTitle(state.provider)) { navigation.show(.model) }.buttonStyle(SkyButton())
    }

    @ViewBuilder private var essentialGrants: some View {
        let seen = InputReadiness.framesSeen(lastFrame: state.session?.lastScreenFrameAt, now: Date())
        grant(ECUL10n.text("屏幕录制"), icon: "rectangle.dashed", pane: "Privacy_ScreenCapture", ok: perms.screen || seen)
        grant(ECUL10n.text("辅助功能"), icon: "cursorarrow.click", pane: "Privacy_Accessibility", ok: perms.accessibility)
    }

    private var accessContent: some View {
        HStack(alignment: .top, spacing: 10) {
            VStack(alignment: .leading, spacing: 12) {
                Text(ECUL10n.text("共享范围")).font(.system(size: 18, weight: .semibold))
                capturePicker
                if state.captureMode == .app {
                    appPicker
                } else {
                    Image(systemName: "display")
                        .font(.system(size: 36, weight: .light))
                        .foregroundStyle(SettingsPalette.accent)
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                        .accessibilityHidden(true)
                }
                if kind == "onboarding" {
                    Text(ECUL10n.text("建议先选择「一个应用」，系统只采集该应用画面并对密码框自动打码，其余窗口完全隔离。"))
                        .font(.system(size: 14)).foregroundStyle(SettingsPalette.hint)
                        .fixedSize(horizontal: false, vertical: true)
                }
                Spacer(minLength: 0)
                Text(ECUL10n.text("操作来源")).font(.system(size: 18, weight: .semibold))
                sourceButton
            }
            .controlSize(.regular)
            .padding(16).frame(width: needsStart ? 330 : 236, height: 288, alignment: .topLeading)
            .modifier(SettingsPanel()).disabled(preview)
            LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 10), count: needsStart ? 1 : 2), spacing: 10) {
                essentialGrants
                if !needsStart {
                    grant(ECUL10n.text("输入监控"), icon: "keyboard", pane: "Privacy_ListenEvent",
                          ok: !sampleAccess && CGPreflightListenEventAccess())
                    grant(ECUL10n.text("麦克风"), icon: "mic", pane: "Privacy_Microphone",
                          ok: !sampleAccess && AVCaptureDevice.authorizationStatus(for: .audio) == .authorized)
                }
            }
        }
    }

    private func taskIcon(_ task: TaskRecord) -> some View {
        let symbol: String
        let color: Color
        switch task.state {
        case "done": (symbol, color) = ("checkmark.circle.fill", SettingsPalette.accent)
        case "failed": (symbol, color) = ("xmark.circle.fill", SettingsPalette.danger)
        case "stopped": (symbol, color) = ("stop.circle.fill", SettingsPalette.hint)
        default: (symbol, color) = ("clock.fill", SettingsPalette.accent)
        }
        return Image(systemName: symbol).foregroundStyle(color).font(.system(size: 16))
            .accessibilityLabel(taskStatus(task))
    }

    private func taskStatus(_ task: TaskRecord) -> String {
        switch task.state {
        case "done": return ECUL10n.text("已完成")
        case "failed": return ECUL10n.text("未完成")
        case "stopped": return ECUL10n.text("已停止")
        case "queued": return ECUL10n.text("排队中")
        default: return ECUL10n.text("执行中")
        }
    }

    private func stepCount(_ task: TaskRecord) -> String {
        let n = task.steps.count
        return ECUL10n.choose("\(n) 步", n == 1 ? "1 step" : "\(n) steps")
    }

    private var historyActions: some View {
        let records = HistoryIndex.filter(state.tasks, matching: historySearch)
        let searching = !HistoryIndex.searchTerm(historySearch).isEmpty
        let available = records.contains(where: \.canRemoveFromHistory)
        return HStack(spacing: 12) {
            HStack(spacing: 4) {
                TextField(ECUL10n.text("搜索任务"), text: $historySearch)
                    .accessibilityIdentifier("history.search")
                if !historySearch.isEmpty {
                    Button { historySearch = "" } label: {
                        Image(systemName: "xmark.circle.fill").foregroundStyle(SettingsPalette.hint)
                            .frame(width: 20, height: 22).contentShape(Rectangle())
                    }
                    .buttonStyle(PressStyle(radius: 8))
                    .accessibilityLabel(ECUL10n.choose("清除搜索词", "Reset search"))
                    .help(ECUL10n.choose("清除搜索词", "Reset search"))
                    .accessibilityIdentifier("history.resetSearch")
                }
            }
            .modifier(SettingsInputSurface()).frame(width: 158)
            Text(ECUL10n.choose("\(records.count) 项", "\(records.count)"))
                .foregroundStyle(SettingsPalette.accent).font(.system(size: 13, weight: .semibold))
            Button {
                askToRemove(HistoryRemoval(tasks: state.tasks, matching: historySearch))
            } label: {
                Label(searching ? ECUL10n.choose("清除匹配项", "Clear matches") :
                         ECUL10n.choose("清空记录", "Clear history"), systemImage: "trash")
            }
            .buttonStyle(SkyButton(danger: available))
            .disabled(preview || !available)
            .help(ECUL10n.choose("仅清理当前范围内已结束的记录", "Remove finished records in this view only"))
            .accessibilityIdentifier("history.clear")
        }
    }

    private func askToRemove(_ request: HistoryRemoval?) {
        guard !preview, let request, historyRemoval == nil else { return }
        historyIssue = nil
        historyRemoval = request
    }

    private func confirmRemoval(_ request: HistoryRemoval) {
        guard !preview, historyRemoval?.id == request.id else { return }
        historyRemoval = nil
        switch state.removeHistory(request) {
        case .changed:
            historyIssue = ECUL10n.choose("记录已变化，请重新选择。", "The records changed. Select them again.")
        case .writeFailed:
            historyIssue = ECUL10n.choose("保存失败，记录已保留。请检查可用空间和文件权限。",
                                           "Couldn’t save. Your records were kept. Check free space and file permissions.")
        case .removed:
            if let historyAnchor, !state.tasks.contains(where: { $0.id == historyAnchor }) {
                self.historyAnchor = nil
            }
            if case .task = navigation.screen { navigation.back() }
        }
    }

    @ViewBuilder private var history: some View {
        let records = HistoryIndex.filter(state.tasks, matching: historySearch)
        if records.isEmpty {
            VStack(spacing: 11) {
                Image(systemName: "clock.arrow.circlepath").font(.system(size: 38, weight: .light)).foregroundStyle(SettingsPalette.accent)
                Text(HistoryIndex.searchTerm(historySearch).isEmpty ? ECUL10n.text("还没有任务") : ECUL10n.text("未找到相关任务")).font(.system(size: 15, weight: .medium))
            }.frame(maxWidth: .infinity, maxHeight: .infinity)
        } else {
            ScrollViewReader { reader in
                ScrollView {
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 264), spacing: 10)], spacing: 10) {
                        ForEach(records) { task in
                            Button {
                                historyAnchor = task.id
                                navigation.showTask(task.id)
                            } label: {
                                VStack(alignment: .leading, spacing: 10) {
                                    HStack(spacing: 6) {
                                        taskIcon(task).accessibilityHidden(true)
                                        Text(taskStatus(task))
                                        Spacer(minLength: 4)
                                        Text(task.started, format: .dateTime.month().day().hour().minute())
                                            .lineLimit(1).minimumScaleFactor(0.88)
                                    }.font(.system(size: 12, weight: .medium)).foregroundStyle(SettingsPalette.hint)
                                    Text(task.title).font(.system(size: 17, weight: .semibold))
                                        .multilineTextAlignment(.leading).lineLimit(2)
                                        .frame(maxWidth: .infinity, alignment: .leading)
                                    Spacer(minLength: 0)
                                    Text(stepCount(task)).font(.system(size: 12, weight: .medium))
                                        .foregroundStyle(SettingsPalette.hint)
                                }
                                .padding(15)
                                .frame(maxWidth: .infinity, minHeight: 136, alignment: .topLeading)
                                .modifier(SettingsPanel())
                                .contentShape(RoundedRectangle(cornerRadius: 17, style: .continuous))
                            }.buttonStyle(PressStyle(radius: 17)).help(task.title)
                                .accessibilityIdentifier("history.open")
                                .overlay(alignment: .bottomTrailing) {
                                    if task.canRemoveFromHistory {
                                        Button { askToRemove(HistoryRemoval(task: task)) } label: {
                                            Image(systemName: "trash")
                                                .font(.system(size: 14, weight: .medium))
                                                .frame(width: 32, height: 30)
                                                .foregroundStyle(SettingsPalette.hint)
                                                .contentShape(Rectangle())
                                        }
                                        .buttonStyle(PressStyle(radius: 9))
                                        .accessibilityIdentifier("history.delete")
                                        .accessibilityLabel(ECUL10n.choose("删除记录", "Delete record"))
                                        .help(ECUL10n.choose("删除这条记录", "Delete this record"))
                                        .disabled(preview)
                                        .padding(7)
                                    }
                                }
                                .id(task.id)
                        }
                    }.padding(.bottom, 5)
                }
                .scrollBounceBehavior(.basedOnSize)
                .onAppear {
                    if let historyAnchor, records.contains(where: { $0.id == historyAnchor }) {
                        reader.scrollTo(historyAnchor, anchor: .center)
                    }
                }
                .onChange(of: historySearch) { _, _ in
                    historyAnchor = nil
                    if let first = records.first { reader.scrollTo(first.id, anchor: .top) }
                }
            }
        }
    }

    @ViewBuilder private func taskDetail(_ id: String) -> some View {
        if let task = state.tasks.first(where: { $0.id == id }) {
            scroll {
                VStack(alignment: .leading, spacing: 10) {
                    Text(task.title).font(.system(size: 17, weight: .semibold))
                        .fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
                    HStack(spacing: 8) {
                        taskIcon(task).accessibilityHidden(true)
                        Text(taskStatus(task))
                        Text("·").accessibilityHidden(true)
                        Text(stepCount(task))
                        if task.ended != nil {
                            Text("·").accessibilityHidden(true)
                            Text(formatDuration(task.duration)).monospacedDigit()
                        }
                    }.font(.system(size: 13)).foregroundStyle(SettingsPalette.hint)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.horizontal, 14).padding(.vertical, 12)
                .background { SettingsGlass() }
                if !task.notes.isEmpty {
                    HubBlock(title: ECUL10n.text("任务说明")) {
                        ForEach(Array(task.notes.enumerated()), id: \.offset) { _, note in
                            Text(note).font(.system(size: 14)).textSelection(.enabled)
                                .fixedSize(horizontal: false, vertical: true)
                                .frame(maxWidth: .infinity, alignment: .leading).padding(.vertical, 6)
                        }
                    }
                }
                if !task.steps.isEmpty {
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 258), spacing: 10)], spacing: 10) {
                        ForEach(Array(task.steps.enumerated()), id: \.element.id) { index, step in
                            VStack(alignment: .leading, spacing: 10) {
                                HStack(spacing: 7) {
                                    StepGlyph(status: step.ok ? step.status : .failed)
                                    Text(ECUL10n.choose("第 \(index + 1) 步", "Step \(index + 1)"))
                                        .font(.system(size: 14, weight: .semibold))
                                    Spacer(minLength: 4)
                                    if step.totalMs > 0 {
                                        Text(ECUL10n.choose("\(Int(step.totalMs)) 毫秒", "\(Int(step.totalMs)) ms"))
                                            .monospacedDigit().foregroundStyle(SettingsPalette.hint)
                                    }
                                }
                                Text(step.displayText).textSelection(.enabled)
                                    .fixedSize(horizontal: false, vertical: true)
                            }
                            .font(.system(size: 14)).padding(14)
                            .frame(maxWidth: .infinity, minHeight: 93, alignment: .topLeading)
                            .modifier(SettingsPanel())
                        }
                    }
                }
            }
        } else {
            Text(ECUL10n.text("此任务已不在历史记录中。")).frame(maxWidth: .infinity, maxHeight: .infinity)
        }
    }
}

private struct HistoryRemovalQuestion: View {
    let removal: HistoryRemoval
    let cancel: () -> Void
    let accept: () -> Void

    private var title: String {
        switch removal.scope {
        case .single: return ECUL10n.choose("删除这条任务记录？", "Delete this record?")
        case .matches: return ECUL10n.choose("清除匹配的记录？", "Clear matching records?")
        case .all: return ECUL10n.choose("清空已结束的记录？", "Clear finished records?")
        }
    }

    private var message: String {
        if removal.scope == .single {
            return ECUL10n.choose("这条记录的步骤和任务说明会一并删除，且无法撤销。",
                                  "This also removes the steps and notes for this task. This can’t be undone.")
        }
        let n = removal.count
        return ECUL10n.choose(
            "将删除 \(n) 条已结束的记录及其步骤和说明。执行中和排队中的任务会保留。此操作无法撤销。",
            "Delete \(n) finished \(n == 1 ? "record" : "records") with steps and notes. Running and queued tasks will be kept. This can’t be undone.")
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 13) {
            HStack(spacing: 9) {
                Image(systemName: "trash").foregroundStyle(SettingsPalette.danger).accessibilityHidden(true)
                Text(verbatim: title).font(.system(size: 18, weight: .bold))
                    .accessibilityAddTraits(.isHeader)
            }
            Text(verbatim: message)
                .font(.system(size: 14, weight: .medium)).foregroundStyle(SettingsPalette.hint)
                .lineSpacing(3).fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
            HStack(spacing: 12) {
                HistoryDialogButton(delete: false, action: cancel)
                HistoryDialogButton(delete: true, action: accept)
            }
            .frame(height: 40)
        }
        .padding(21)
        .frame(width: 388, height: 218)
        .background {
            ZStack {
                RoundedRectangle(cornerRadius: 20, style: .continuous)
                    .fill(.regularMaterial)
                SettingsGlass(radius: 20)
            }
            .allowsHitTesting(false)
            .accessibilityHidden(true)
        }
        .shadow(color: .black.opacity(0.17), radius: 20, y: 7)
        .accessibilityElement(children: .contain)
        .accessibilityAddTraits(.isModal)
    }
}

struct StatusPreview:View {
    var edge=true
    var still=false
    @ViewState private var expanded=true
    @ViewState private var stopped=false
    var body:some View {
        ZStack(alignment:.top) {
            Sky(dark:true)
            if edge && !stopped {
                if still {
                    let palette=ControlEdge.colors.map {paint(Int($0))}
                    let colors=palette+[palette[0]]
                    ForEach(0..<7,id:\.self) { i in
                        RoundedRectangle(cornerRadius:16)
                            .strokeBorder(AngularGradient(colors:colors,center:.center),lineWidth:[15,11,8,6,4,2.5,1.6][i])
                            .opacity([0.045,0.06,0.09,0.13,0.19,0.35,1.0][i])
                    }
                } else {ControlEdge().allowsHitTesting(false)}
            }
            if stopped {
                Button(ECUL10n.text("重播预览")){stopped=false}.buttonStyle(SkyButton()).padding(.top,26)
            } else {
                ControlBanner(phase:still ? 0.7:nil,expanded:expanded,
                              plan:.init(action:ECUL10n.text("按下 CMD + F"),intent:ECUL10n.text("查找本周的课程安排"),
                                         client:"Codex",index:1,total:3,next:ECUL10n.text("输入 4 个字符")),
                              target:ECUL10n.text("备忘录"),toggle:{expanded.toggle()},stop:{stopped=true}).padding(.top,18)
            }
        }.clipped().animation(Theme.Motion.reduce ? nil:.easeOut(duration:0.2),value:expanded)
    }
}
