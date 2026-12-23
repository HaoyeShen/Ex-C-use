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
        return ECUL10n.text("设置列表")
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
                ZStack(alignment:configuration.isOn ? .trailing:.leading) {
                    Capsule().fill(configuration.isOn ? paint(0x0D93EC):paint(0xC8D5E2))
                        .frame(width:35,height:20)
                    Circle().fill(.white).frame(width:16,height:16).padding(2)
                        .shadow(color:.black.opacity(0.14),radius:1,y:1)
                }.animation(Theme.Motion.reduce ? nil:.easeOut(duration:0.15),value:configuration.isOn)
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
            .font(.system(size:13,weight:.semibold))
            .lineLimit(1).minimumScaleFactor(0.85).padding(.horizontal,10)
            .frame(minWidth:width,minHeight:29)
            .modifier(SettingsButtonSurface(main: main, danger: danger))
            .opacity(enabled ? 1 : 0.58)
            .modifier(ConsolePressFeedback(isPressed: configuration.isPressed, radius: 9,
                                            tint: main ? .white : danger ? paint(0xD03F57) : paint(0x058EEA)))
    }
}

private struct HubRow<Widget: View>: View {
    let name: String
    var symbol: String?
    @ViewBuilder var widget: () -> Widget
    var body: some View {
        HStack(spacing:9) {
            if let symbol {
                Image(systemName:symbol).font(.system(size:14,weight:.semibold))
                    .frame(width:21).foregroundStyle(SettingsPalette.accent)
            }
            Text(name).font(.system(size:14,weight:.medium)).foregroundStyle(SettingsPalette.ink).layoutPriority(1)
            Spacer(minLength:6)
            widget()
        }.frame(minHeight:37)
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
    static let size=CGSize(width:360,height:476)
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
    @ViewState private var showNotice = false
    @ViewState private var historySearch=""
    @ViewState private var onboardingPage = 0
    @ViewState private var stepDirection = SettingsPageMotion.Direction.replace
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
        guard navigation.section == .connections || navigation.section == .model else { return }
        let visible = NSApp.windows.contains { window in
            guard window.isVisible, !window.isMiniaturized,
                  let host = window.contentView as? NSHostingView<ArchiveHub> else { return false }
            return host.rootView.navigation === navigation
        }
        if visible { links.refresh(quiet: true, afterCurrent: afterCurrent) }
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
            VStack(alignment: .leading, spacing: 14) {
                if navigation.screen == .list {
                    listHeader
                } else {
                    heading
                }
                content
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
                    .clipped()
            }
            .environment(\.settingsDirection, navigation.direction)
            .id(navigation.screen)
            .transition(motion.transition)
        }
        .padding(.horizontal,16).padding(.top,36).padding(.bottom,18)
        .frame(width:Self.size.width,height:Self.size.height)
        .background { SettingsBackdrop() }
        .overlay(alignment:.bottomTrailing) {
            if let note=links.note {
                HStack(spacing:7) {
                    Image(systemName:links.failed ? "exclamationmark.triangle.fill":"checkmark.circle.fill")
                    Text(note).lineLimit(2)
                    Button { links.note = nil } label: { Image(systemName:"xmark") }.buttonStyle(PressStyle())
                }.foregroundStyle(.white).font(.system(size:13,weight:.semibold))
                    .padding(.horizontal,13).padding(.vertical,9)
                    .background(links.failed ? paint(0xB62146) : paint(0x132E4A),in:RoundedRectangle(cornerRadius:12))
                    .padding(.trailing,22).padding(.bottom,15)
                    .transition(.opacity)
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
            if navigation.section == .connections || navigation.section == .model {
                links.refresh(quiet: navigation.section != .connections || !links.rows.isEmpty)
            }
            if navigation.section == .access { refreshAccess() }
        }
        .onChange(of:navigation.section) { _, p in
            hoveredPage = nil
            showNotice = false
            if p == .access { refreshAccess() } else { perms.stopPolling() }
            if p == .model { snapshotCatalogSources() }
            else { catalogSources = nil; requestedLiveCatalog = nil }
            if p == .connections || p == .model {
                links.refresh(quiet: p != .connections || !links.rows.isEmpty)
            }
        }
        .onDisappear { perms.stopPolling() }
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
        .alert(ECUL10n.text("允许前台控制？"),isPresented:$promptDrive) {
            Button(ECUL10n.text("允许")) { state.driveConsent = true }
            Button(ECUL10n.text("取消"),role:.cancel) {}
        } message: { Text(ECUL10n.text("前台模式会移动真实鼠标并发送键盘输入。连按两次 Esc 可停止。")) }
    }

    // Keep the navigation path, onboarding step, unsaved drafts and consent
    // intact when switching languages. Only the display strings change.
    private var languageOptions: some View {
        ForEach(ECUInterfaceLanguage.allCases) { language in
            Text(language.title).tag(language)
        }
    }

    private var languageMenu: some View {
        Menu {
            Picker(ECUL10n.text("界面语言"), selection: $state.interfaceLanguage) {
                languageOptions
            }.pickerStyle(.inline)
        } label: {
            Image(systemName: "globe").font(.system(size: 15, weight: .medium))
                .frame(width: 24, height: 28).contentShape(Rectangle())
        }
        .menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize()
        .id(ECUL10n.language)
        .accessibilityLabel(ECUL10n.text("界面语言"))
        .accessibilityValue(state.interfaceLanguage.title)
        .help(ECUL10n.text("界面语言"))
    }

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
            if !preview && !needsStart {
                Button { NSApp.terminate(nil) } label: {
                    Image(systemName: "power").font(.system(size: 14, weight: .semibold))
                        .frame(width: 28, height: 28)
                        .modifier(SettingsButtonSurface(radius: 14, toolbar: true))
                }.buttonStyle(PressStyle(radius: 14)).help(ECUL10n.text("退出 Wingpin")).accessibilityLabel(ECUL10n.text("退出 Wingpin"))
            }
        }
        .foregroundStyle(paint(listSurface.text))
        .frame(height: 48).padding(.horizontal, ECUL10n.isEnglish ? 3 : 6.5)
    }

    private var sections: some View {
        VStack(spacing: 12) {
            VStack(spacing: 10) {
                ForEach(ArchivePage.allCases) { item in
                    Button { navigation.show(item) } label: {
                        Text(item.title)
                            .font(.system(size: 18, weight: .medium))
                            .tracking(ECUL10n.isEnglish ? 0 : 0.6)
                            .lineLimit(1).minimumScaleFactor(0.90)
                            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .center)
                    }.buttonStyle(SettingsRowStyle(surface: listSurface, hovered: hoveredPage == item))
                        .onHover { inside in
                            if inside { hoveredPage = item }
                            else if hoveredPage == item { hoveredPage = nil }
                        }
                        .accessibilityLabel(item.title).accessibilityHint(ECUL10n.text("打开详情"))
                }
            }
            .padding(.horizontal, 16)
            if needsStart {
                Button(ECUL10n.text("继续设置")) { navigation.show(.access) }.buttonStyle(SkyButton(main:true,width:142))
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
                TextField(ECUL10n.text("搜索任务"), text: $historySearch)
                    .modifier(SettingsInputSurface()).frame(width: 112)
                let count = HistoryIndex.filter(state.tasks, matching: historySearch).count
                Text(ECUL10n.choose("\(count) 项", "\(count)"))
                    .foregroundStyle(SettingsPalette.accent).font(.system(size:13,weight:.semibold))
            } else if navigation.section == .controls {
                Button { showNotice.toggle() } label: { Label(ECUL10n.text("状态预览"),systemImage:"rectangle.inset.filled") }
                    .buttonStyle(SkyButton())
                    .popover(isPresented:$showNotice,arrowEdge:.bottom) { StatusPreview(edge:state.edgeGlow).frame(width:400,height:268) }
            }
        }.frame(height:34)
    }

    @ViewBuilder private var content: some View {
        switch navigation.screen {
        case .list: sections
        case .section(.connections): connections
        case .section(.controls): scroll { controls }
        case .section(.access): access
        case .section(.model): scroll { models }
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

    private var connections:some View {
        let clients = links.clients
        return VStack(alignment:.leading,spacing:0) {
            HStack(spacing:0) {
                Text(ECUL10n.text("本机应用")).frame(maxWidth:.infinity,alignment:.leading)
                Text(ECUL10n.text("桌面工具")).frame(width:90)
                Text(ECUL10n.choose("任务模型", "Model")).frame(width:70)
            }.font(.system(size:13,weight:.bold)).foregroundStyle(SettingsPalette.ink)
                .padding(.horizontal,8).frame(height:33)
                .background { SettingsGlass(radius: 12) }
            ScrollView {
                LazyVStack(spacing:0) {
                    ForEach(clients) { row in
                        connectionRow(row)
                        if row.id != clients.last?.id { Rectangle().fill(SettingsPalette.divider).frame(height:1) }
                    }
                }
                .background { SettingsGlass() }
                .padding(.top, 8)
            }.scrollBounceBehavior(.basedOnSize)
            .overlay {
                if clients.isEmpty && !links.scanning {
                    Text(links.scanFailed ? ECUL10n.text("暂时无法读取本机应用") : ECUL10n.text("尚未检测到支持的客户端")).font(.system(size:15,weight:.medium))
                        .padding(.horizontal, 16).padding(.vertical, 14)
                        .background { SettingsGlass() }
                }
            }
        }
    }

    private func connectionRow(_ item:HarnessEntry) -> some View {
        HStack(spacing:0) {
            HStack(spacing:7) {
                if item.icon.isEmpty {
                    Image(systemName:"terminal.fill").font(.system(size:17)).foregroundStyle(SettingsPalette.accent).frame(width:24)
                } else {
                    Image(nsImage:NSWorkspace.shared.icon(forFile:item.icon)).resizable()
                        .interpolation(.high).frame(width:24,height:24)
                }
                VStack(alignment:.leading,spacing:2) {
                    Text(item.title).font(.system(size:13,weight:.semibold)).lineLimit(2).minimumScaleFactor(0.9)
                    if !item.clientDetail.isEmpty {
                        Text(item.clientDetail).font(.system(size:11,weight:.medium))
                            .foregroundStyle(SettingsPalette.hint).lineLimit(1).minimumScaleFactor(0.84)
                    }
                }
            }.frame(maxWidth:.infinity,alignment:.leading)
            Group {
                if links.busy == item.id {
                    ProgressView().controlSize(.small)
                } else if item.installed {
                    Menu {
                        if item.hasSkill { Text(ECUL10n.text("已安装操作技能")) }
                        if !item.running { Text(ECUL10n.text("请重启客户端或刷新工具")) }
                        Button(ECUL10n.text("断开接入"),role:.destructive) { links.change(item,swap:swap) }
                    } label:{
                        Label(item.toolLabel,systemImage:item.running ? "checkmark.circle.fill" : "clock")
                    }.menuStyle(.borderlessButton).fixedSize()
                } else if item.canRegister {
                    Button(item.buttonLabel) { links.change(item,swap:swap) }
                        .buttonStyle(SkyButton(width:74))
                        .accessibilityLabel(item.toolLabel)
                        .help(item.buttonLabel != item.toolLabel ? item.toolLabel :
                                item.hasSkill ? ECUL10n.text("添加 MCP 工具和操作技能") : ECUL10n.text("添加 MCP 工具和初始化指引"))
                } else {
                    Text(item.toolLabel).font(.system(size:13,weight:.medium)).foregroundStyle(SettingsPalette.hint)
                }
            }.frame(width:90)
            Group {
                if item.supportsModel {
                    let chosen = state.provider == item.planner
                    Button(chosen ? ECUL10n.text("已选用") : ECUL10n.text("选用")) { selectModel(item.planner) }
                        .buttonStyle(SkyButton(main:chosen,width:60))
                        .help(preview ? ECUL10n.text("设为安装后使用的任务模型") : ECUL10n.text("选为任务模型"))
                } else {
                    Text("—").foregroundStyle(SettingsPalette.hint)
                        .help(item.id == "claude-code" ? ECUL10n.text("任务规划需要安装独立的 Claude Code 命令行") : ECUL10n.text("未检测到可用的模型接口"))
                }
            }.frame(width:70)
        }.padding(.horizontal,8).frame(height:46)
            .disabled(links.busy != nil || links.scanFailed)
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

    private func providerTitle(_ value:String) -> String {
        switch value {
        case "MCP": return ECUL10n.text("由接入的客户端操作")
        case "Demo": return ECUL10n.text("模拟演示")
        case "Local": return "Ollama"
        case ChatGPTPlan.providerName: return "Codex"
        default: return value
        }
    }

    @ViewBuilder private var controls:some View {
        HubBlock(title: ECUL10n.text("界面语言")) {
            Picker(ECUL10n.text("界面语言"), selection: $state.interfaceLanguage) {
                languageOptions
            }
            // NSSegmentedControl caches labels by segment ID. Rebuild only
            // this control, never the window or the page with unsaved drafts.
            .pickerStyle(.segmented).labelsHidden().id(ECUL10n.language)
            .frame(maxWidth: .infinity, minHeight: 37).disabled(preview)
        }
        HubBlock(title:ECUL10n.text("指针与屏幕")) {
            HubRow(name:ECUL10n.text("显示指针"),symbol:"cursorarrow") {
                Toggle(ECUL10n.text("显示指针"),isOn:$state.showBuddy).labelsHidden()
            }
            HubRow(name:ECUL10n.text("滑动尾迹"),symbol:"wind") {
                Toggle(ECUL10n.text("滑动尾迹"),isOn:$state.cursorTrail).labelsHidden()
            }
            HubRow(name:ECUL10n.text("点击特效"),symbol:"sparkles") {
                Picker(ECUL10n.text("点击特效"),selection:$state.sparkLevel) {
                    Text(ECUL10n.choose("光环与碎光", "Ring & sparks")).tag(SparkLevel.full)
                    Text(ECUL10n.text("轻量")).tag(SparkLevel.subtle)
                    Text(ECUL10n.choose("关闭", "Off")).tag(SparkLevel.off)
                }.labelsHidden().id(ECUL10n.language).frame(width:135)
            }
            HubRow(name:ECUL10n.text("渐变屏幕边缘"),symbol:"rectangle.inset.filled") {
                Toggle(ECUL10n.text("渐变屏幕边缘"),isOn:$state.edgeGlow).labelsHidden()
            }
            HubRow(name:ECUL10n.text("传输画质"),symbol:"sparkles.tv") {
                Picker(ECUL10n.text("传输画质"),selection:$state.captureQuality) {
                    ForEach(CaptureQuality.allCases,id:\.self) { Text($0.localizedTitle).tag($0) }
                }.labelsHidden().id(ECUL10n.language).frame(width:140)
                    .help(ECUL10n.text("流畅/标准适合日常点击，延迟最低；高清/原画 4K 适合密集小字与精细排版，编码耗时更高。"))
            }
        }
        HubBlock(title:ECUL10n.text("操控")) {
            HubRow(name:ECUL10n.text("游戏模式"),symbol:"gamecontroller.fill") {
                Toggle(ECUL10n.text("游戏模式"),isOn:$state.gameMode).labelsHidden()
                    .help(ECUL10n.text("立即投递拖动，操作时加快画面刷新"))
            }
            if state.supportsRealtimeVisual {
                HubRow(name:ECUL10n.text("显示实时视觉控制"),symbol:"video.badge.checkmark") {
                    Toggle(ECUL10n.text("显示实时视觉控制"),isOn:$state.showRealtimeVisualOption).labelsHidden()
                        .help(ECUL10n.text("在控制台展示实时视觉控制开关与单应用提示，可随时关闭以免打扰"))
                }
            }
            HubRow(name:ECUL10n.text("允许前台控制"),symbol:"keyboard") {
                Toggle(ECUL10n.text("允许前台控制"),isOn:Binding(get:{ state.driveConsent },set:{ on in
                    if on { promptDrive = true } else { state.driveConsent = false }
                })).labelsHidden().disabled(preview)
            }
            HubRow(name:ECUL10n.text("操作前确认"),symbol:"checkmark.shield") {
                Toggle(ECUL10n.text("操作前确认"),isOn:$state.confirmRisky).labelsHidden()
                    .help(ECUL10n.text("关闭后跳过一般输入与高风险操作确认弹窗；关闭窗口或退出应用仍会询问"))
            }
            HubRow(name:ECUL10n.text("连续失败上限"),symbol:"arrow.clockwise") {
                HStack(spacing:8) {
                    Text(ECUL10n.choose("\(state.maxConsecutiveRefusals) 次", "\(state.maxConsecutiveRefusals)"))
                        .font(.system(size:13,weight:.medium,design:.rounded))
                        .monospacedDigit()
                        .foregroundStyle(SettingsPalette.hint)
                    Stepper(ECUL10n.text("连续失败上限"),value:$state.maxConsecutiveRefusals,in:SessionCreate.minMaxConsecutiveRefusals...SessionCreate.maxMaxConsecutiveRefusals)
                        .labelsHidden()
                }
                .help(ECUL10n.text("确认未发送的安全拒绝或过时画面连续达到此次数时才暂停（默认 8 次，范围 1–30）；结果不明的操作仍立即暂停"))
            }
            HubRow(name:ECUL10n.text("停止操作"),symbol:"stop.circle") {
                Text("Esc × 2").font(.system(size:14,weight:.semibold,design:.rounded)).foregroundStyle(SettingsPalette.accent)
            }
            if !preview && !needsStart {
                HubRow(name:ECUL10n.text("新手引导"),symbol:"sparkles.rectangle.stack") {
                    Button(ECUL10n.text("打开引导")) {
                        done()
                        state.runOnboarding()
                    }.buttonStyle(SkyButton())
                }
            }
        }
        HubBlock(title:ECUL10n.text("快捷键")) {
            HubRow(name:ECUL10n.text("打开控制台")) {
                ShortcutRecorder(current:state.companion.open,others:[state.companion.talk,state.companion.stop],clearable:true) {
                    state.companion.open = $0
                }
            }
            HubRow(name:ECUL10n.text("按住说话")) {
                ShortcutRecorder(current:state.companion.talk,others:[state.companion.open,state.companion.stop],clearable:false) {
                    if let key=$0 {state.companion.talk=key}
                }
            }
            HubRow(name:ECUL10n.text("快速停止")) {
                ShortcutRecorder(current:state.companion.stop,others:[state.companion.open,state.companion.talk],clearable:true) {
                    state.companion.stop = $0
                }
            }
        }.disabled(preview)
    }

    @ViewBuilder private var models:some View {
        HubBlock(title:ECUL10n.text("任务规划")) {
            HubRow(name:ECUL10n.text("来源"),symbol:"cpu") {
                Picker(ECUL10n.text("来源"),selection:Binding(get:{state.provider},set:selectModel)) {
                    ForEach(choices,id:\.self) { Text(providerTitle($0)).tag($0) }
                }.labelsHidden().id(ECUL10n.language).frame(width:174)
            }
            if state.provider != "MCP" && state.provider != "Demo" {
                HubRow(name:ECUL10n.text("模型")) {
                    TextField(ECUL10n.text("模型名称"),text:$modelDraft).modifier(SettingsInputSurface())
                        .frame(minWidth: 110, idealWidth: 165, maxWidth: 170)
                    Button(ECUL10n.text("保存")) {
                        state.model=modelDraft.trimmingCharacters(in:.whitespacesAndNewlines)
                        state.brainSettingsChanged()
                        links.message(ECUL10n.text("已保存模型"))
                    }.buttonStyle(SkyButton()).disabled(preview || modelDraft==state.model || modelDraft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                }
            }
            if state.provider=="Demo" { Text(ECUL10n.text(Self.demoLine)).font(.system(size:13)).frame(maxWidth:.infinity,alignment:.leading) }
            if let account=BrainLaunch.provider(named:state.provider).keyAccount {
                HubRow(name:ECUL10n.text("API 密钥"),symbol:"key") {
                    keyEditor(account, draft: $keyDraft) { state.keySaved(account: account) }
                }
                catalog(for: account, selected: modelDraft) { modelDraft = $0 }
            }
        }
        if state.provider=="MCP" {
            HubBlock(title:ECUL10n.text("客户端")) {
                HubRow(name:ECUL10n.text("从客户端发起桌面操作")) {
                    Button(ECUL10n.text("接入中心")) { navigation.show(.connections) }.buttonStyle(SkyButton())
                }
            }
            let personalOptions = [""] + choices.filter { $0 != "MCP" && $0 != "Demo" }
            HubBlock(title:ECUL10n.text("并行自备 API（MCP 运行时仍可发任务）")) {
                HubRow(name:ECUL10n.text("自备来源"),symbol:"sparkles") {
                    Picker(ECUL10n.text("自备来源"),selection:Binding(get:{ state.personalProvider },set:{ next in
                        state.personalProvider = next
                        state.personalModel = next.isEmpty ? "" : ModelChoice.preselectedModel(provider: next)
                        personalModelDraft = state.personalModel
                        personalKeyDraft = KeychainDraft()
                        if !preview { state.brainSettingsChanged() }
                    })) {
                        ForEach(personalOptions,id:\.self) { opt in
                            Text(opt.isEmpty ? ECUL10n.text("不启用") : providerTitle(opt)).tag(opt)
                        }
                    }.labelsHidden().id(ECUL10n.language).frame(width:168)
                }
                if !state.personalProvider.isEmpty {
                    HubRow(name:ECUL10n.text("自备模型")) {
                        TextField(ECUL10n.text("模型名称"),text:$personalModelDraft).modifier(SettingsInputSurface())
                            .frame(minWidth: 110, idealWidth: 165, maxWidth: 170)
                        Button(ECUL10n.text("保存")) {
                            state.personalModel = personalModelDraft.trimmingCharacters(in:.whitespacesAndNewlines)
                            if !preview { state.brainSettingsChanged() }
                            links.message(ECUL10n.text("已保存自备模型"))
                        }.buttonStyle(SkyButton()).disabled(preview || personalModelDraft == state.personalModel || personalModelDraft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                    }
                    if let pAccount = BrainLaunch.provider(named: state.personalProvider).keyAccount {
                        HubRow(name:ECUL10n.text("自备密钥"),symbol:"key") {
                            keyEditor(pAccount, draft: $personalKeyDraft) {
                                state.keySaved(account: pAccount)
                            }
                        }
                        catalog(for: pAccount, selected: personalModelDraft) { personalModelDraft = $0 }
                    }
                }
            }
        }
        liveSettings
        HubBlock(title:ECUL10n.text("个人设置")) {
            HubRow(name:ECUL10n.text("记住任务偏好"),symbol:"bookmark") {
                Toggle(ECUL10n.text("记住任务偏好"),isOn:$state.companion.memoryEnabled).labelsHidden()
            }
            HubRow(name:ECUL10n.text("本地语音识别"),symbol:"waveform") {
                Toggle(ECUL10n.text("本地语音识别"),isOn:Binding(get:{state.voiceLocal},set:{state.setVoiceLocal($0)})).labelsHidden()
            }
            if state.voiceKeptLocal {Text(ECUL10n.text(Self.localVoiceNote)).font(.system(size:13)) }
        }.disabled(preview)
        if !preview && !needsStart {
            HStack {
                Spacer()
                Button(state.status == .connected ? ECUL10n.text("重新连接"):ECUL10n.text("连接")) { state.connect() }
                    .buttonStyle(SkyButton(main:true,width:90))
            }
        }
    }

    private var liveSettings: some View {
        let current = state.liveProvider
        let choices = LiveProviders.appChoices + (LiveProviders.appChoices.contains(current) ? [] : [current])
        let account = LiveProviders.keyAccount(current)
        return HubBlock(title: ECUL10n.text("实时协作")) {
            HubRow(name: ECUL10n.text("实时模型"), symbol: "waveform.badge.mic") {
                Picker(ECUL10n.text("实时模型"), selection: Binding(get: { state.liveProvider }, set: { value in
                    liveKeyDraft = KeychainDraft()
                    requestedLiveCatalog = LiveProviders.keyAccount(value)
                    state.setLiveProvider(value)
                })) {
                    ForEach(choices, id: \.self) { value in
                        Text(value.split(separator: ":").last.map(String.init) ?? value).tag(value)
                    }
                }.labelsHidden().id(ECUL10n.language).frame(width: 168).disabled(preview || state.live)
            }
            HubRow(name: ECUL10n.text("实时密钥"), symbol: "key") {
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

    private func grant(_ name:String,icon:String,pane:String,ok:Bool) -> some View {
        HubRow(name:name,symbol:icon) {
            if ok && !sampleAccess {
                Label(ECUL10n.text("已允许"),systemImage:"checkmark.circle.fill")
                    .font(.system(size:13,weight:.medium)).foregroundStyle(SettingsPalette.positive)
            } else {
                Button(preview ? ECUL10n.text("安装后设置"):ECUL10n.text("去授权")) {PermissionsModel.open(pane)}
                    .buttonStyle(SkyButton(width:68)).disabled(sampleAccess)
            }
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
                            .font(.system(size: 11, weight: .bold, design: .rounded))
                            .frame(width: 16, height: 16)
                            .background(active ? .white.opacity(0.25) : (passed ? paint(0x0866BC) : SettingsPalette.divider), in: Circle())
                            .foregroundStyle(active || passed ? .white : SettingsPalette.accent)
                        Text(guideTitles[idx])
                            .font(.system(size: 11.5, weight: active ? .bold : .semibold))
                            .lineLimit(1)
                    }
                    .foregroundStyle(active ? .white : SettingsPalette.ink)
                    .frame(maxWidth: .infinity)
                    .frame(height: 28)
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
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: ECUL10n.text("第一步：设定共享边界与权限")) {
                    Text(ECUL10n.text("建议先选择「一个应用」，系统只采集该应用画面并对密码框自动打码，其余窗口完全隔离。"))
                        .font(.system(size: 13)).foregroundStyle(SettingsPalette.hint).padding(.vertical, 4)
                }
                accessContent
            }
        case 1:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: ECUL10n.text("第二步：了解操控模式")) {
                    guideRow(icon: "cursorarrow.and.square.on.square.dashed", title: ECUL10n.text("后台（默认）"),
                             detail: ECUL10n.text("使用独立虚拟指针，不抢夺你的真实鼠标，可边看边做别的事。"))
                    guideRow(icon: "arrow.triangle.2.circlepath", title: ECUL10n.text("自动 / 前台"),
                             detail: ECUL10n.text("游戏输入、全局快捷键等场景可切入前台，操作完成即自动回后台。"))
                    guideRow(icon: "hand.tap", title: ECUL10n.text("多键按住与并发点击"),
                             detail: ECUL10n.text("支持同批多点点击、并发点击多个控件，及 W+Shift 等多键同时按住。"))
                }
                HubBlock(title: ECUL10n.text("画面与安全确认")) {
                    HubRow(name: ECUL10n.text("传输画质"), symbol: "sparkles.tv") {
                        Picker(ECUL10n.text("传输画质"), selection: $state.captureQuality) {
                            ForEach(CaptureQuality.allCases, id: \.self) { Text($0.localizedTitle).tag($0) }
                        }.labelsHidden().id(ECUL10n.language).frame(width: 140)
                    }
                    HubRow(name: ECUL10n.text("操作前确认"), symbol: "checkmark.shield") {
                        Toggle(ECUL10n.text("操作前确认"), isOn: $state.confirmRisky).labelsHidden()
                    }
                }
            }
        case 2:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: ECUL10n.text("第三步：接入客户端或使用自备 API")) {
                    guideRow(icon: "point.3.connected.trianglepath.dotted", title: ECUL10n.text("MCP 客户端接入"),
                             detail: ECUL10n.text("自动识别 Codex、Claude Code、Gemini CLI、Antigravity、VS Code 等并一键写入配置。"))
                    guideRow(icon: "sparkles", title: ECUL10n.text("自备 API 并行使用"),
                             detail: ECUL10n.text("即使正在通过 MCP 协同操作，也能随时用个人 API 在控制台直接下达任务。"))
                }
                HubBlock(title: ECUL10n.text("快捷前往")) {
                    HubRow(name: ECUL10n.text("客户端一键接入"), symbol: "link") {
                        Button(ECUL10n.text("去接入中心")) { navigation.show(.connections) }.buttonStyle(SkyButton())
                    }
                    HubRow(name: ECUL10n.text("配置个人 API 与模型"), symbol: "cpu") {
                        Button(ECUL10n.text("去任务模型")) { navigation.show(.model) }.buttonStyle(SkyButton())
                    }
                }
            }
        default:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: ECUL10n.text("第四步：随时接管与安全急停")) {
                    guideRow(icon: "stop.circle", title: ECUL10n.text("连按两次 Esc 立即急停"),
                             detail: ECUL10n.text("任何模式下双击 Esc 均会立刻中断所有输入并松开全部按键。"))
                    guideRow(icon: "cursorarrow.motionlines", title: ECUL10n.text("人类接管优先"),
                             detail: ECUL10n.text("在前台模式或演示时移动鼠标，控制权会立即交还给你。"))
                    guideRow(icon: "questionmark.circle", title: ECUL10n.text("随时重看引导"),
                             detail: ECUL10n.text("日后可在菜单栏右键或「操作体验 → 新手引导」再次打开本向导。"))
                }
                HubBlock(title: ECUL10n.text("当前准备状态")) {
                    HubRow(name: ECUL10n.text("共享方式"), symbol: "rectangle.on.rectangle") {
                        Text(state.captureMode == .app ? (state.sharedApp ?? ECUL10n.text("待指定应用")) : ECUL10n.text("整个屏幕"))
                            .font(.system(size: 13, weight: .semibold)).foregroundStyle(SettingsPalette.accent)
                    }
                    HubRow(name: ECUL10n.text("主控模式"), symbol: "slider.horizontal.3") {
                        Text(providerTitle(state.provider))
                            .font(.system(size: 13, weight: .semibold)).foregroundStyle(SettingsPalette.accent)
                    }
                }
            }
        }
    }

    private func guideRow(icon: String, title: String, detail: String) -> some View {
        HStack(alignment: .top, spacing: 9) {
            Image(systemName: icon).font(.system(size: 14, weight: .semibold))
                .foregroundStyle(SettingsPalette.accent).frame(width: 20).padding(.top, 2)
            VStack(alignment: .leading, spacing: 2) {
                Text(title).font(.system(size: 13.5, weight: .semibold)).foregroundStyle(SettingsPalette.ink)
                Text(detail).font(.system(size: 12)).foregroundStyle(SettingsPalette.hint)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }.padding(.vertical, 4)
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

    @ViewBuilder
    private var accessContent: some View {
        HubBlock(title:ECUL10n.text("共享范围")) {
            HubRow(name:ECUL10n.text("画面"),symbol:"rectangle.on.rectangle") {
                Picker(ECUL10n.text("共享范围"),selection:$state.captureMode) {
                    Text(ECUL10n.text("一个应用")).tag(CaptureMode.app)
                    Text(ECUL10n.choose("整个屏幕", "Screen")).tag(CaptureMode.screen)
                }.pickerStyle(.segmented).frame(width:166).labelsHidden().id(ECUL10n.language)
            }
            if state.captureMode == .app {
                HubRow(name:ECUL10n.text("指定应用"),symbol:"app") {
                    Picker(ECUL10n.text("指定应用"), selection:$state.privateApp) {
                        Text(ECUL10n.text("选择正在运行的应用")).tag("")
                        if let selected=state.sharedApp,!applications.contains(selected) {
                            Text(selected).tag(selected)
                        }
                        ForEach(applications,id:\.self) {Text($0).tag($0)}
                    }.labelsHidden().id(ECUL10n.language).frame(width:166)
                }
            }
            HubRow(name:ECUL10n.text("操作来源"),symbol:"cpu") {
                Button(providerTitle(state.provider)) { navigation.show(.model) }.buttonStyle(SkyButton())
            }
        }.disabled(preview)
        HubBlock(title:ECUL10n.text("系统权限")) {
            grant(ECUL10n.text("屏幕录制"),icon:"rectangle.dashed",pane:"Privacy_ScreenCapture",ok:perms.screen)
            grant(ECUL10n.text("辅助功能"),icon:"cursorarrow.click",pane:"Privacy_Accessibility",ok:perms.accessibility)
            if !needsStart {
                grant(ECUL10n.text("输入监控"),icon:"keyboard",pane:"Privacy_ListenEvent",ok:!sampleAccess && CGPreflightListenEventAccess())
                grant(ECUL10n.text("麦克风"),icon:"mic",pane:"Privacy_Microphone",ok:!sampleAccess && AVCaptureDevice.authorizationStatus(for:.audio) == .authorized)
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

    @ViewBuilder private var history: some View {
        let records = HistoryIndex.filter(state.tasks, matching: historySearch)
        if records.isEmpty {
            VStack(spacing: 11) {
                Image(systemName: "clock.arrow.circlepath").font(.system(size: 38, weight: .light)).foregroundStyle(SettingsPalette.accent)
                Text(historySearch.isEmpty ? ECUL10n.text("还没有任务") : ECUL10n.text("未找到相关任务")).font(.system(size: 15, weight: .medium))
            }.frame(maxWidth: .infinity, maxHeight: .infinity)
        } else {
            ScrollViewReader { reader in
                ScrollView {
                    LazyVStack(spacing: 0) {
                        ForEach(records) { task in
                            Button {
                                historyAnchor = task.id
                                navigation.showTask(task.id)
                            } label: {
                                Text(task.title).font(.system(size:14,weight:.medium))
                                    .lineLimit(2).multilineTextAlignment(.center)
                                    .padding(.horizontal, ECUL10n.isEnglish ? 72 : 52).frame(maxWidth:.infinity, minHeight:56)
                                    .overlay(alignment:.leading) { taskIcon(task).padding(.leading,12) }
                                    .overlay(alignment:.trailing) {
                                        Text(stepCount(task)).font(.system(size:12))
                                            .foregroundStyle(SettingsPalette.hint).padding(.trailing,10)
                                    }
                                    .contentShape(Rectangle())
                            }.buttonStyle(PressStyle()).help(task.title).id(task.id)
                            if task.id != records.last?.id {
                                Rectangle().fill(SettingsPalette.divider).frame(height: 1).padding(.horizontal, 12)
                            }
                        }
                    }.background { SettingsGlass() }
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
                    HubBlock(title: ECUL10n.text("执行步骤")) {
                        ForEach(task.steps) { step in
                            HStack(alignment: .top, spacing: 9) {
                                StepGlyph(status: step.ok ? step.status : .failed)
                                Text(step.displayText).textSelection(.enabled)
                                    .fixedSize(horizontal: false, vertical: true)
                                Spacer(minLength: 4)
                                if step.totalMs > 0 {
                                    Text(ECUL10n.choose("\(Int(step.totalMs)) 毫秒", "\(Int(step.totalMs)) ms")).monospacedDigit().foregroundStyle(SettingsPalette.hint).fixedSize()
                                }
                            }.font(.system(size: 13)).padding(.vertical, 7)
                        }
                    }
                }
            }
        } else {
            Text(ECUL10n.text("此任务已不在历史记录中。")).frame(maxWidth: .infinity, maxHeight: .infinity)
        }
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
