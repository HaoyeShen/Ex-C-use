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
}

/// One visible page per window. A task belongs to its history list, even
/// when that list was opened directly from the floating console.
final class ArchiveNavigation: ObservableObject {
    enum Screen: Hashable {
        case list
        case section(ArchivePage)
        case task(String)
    }

    @Published private(set) var path: [Screen] = []
    var screen: Screen { path.last ?? .list }
    var section: ArchivePage? {
        if case .section(let page) = screen { return page }
        return nil
    }
    var backTitle: String {
        if case .section(let page) = path.dropLast().last { return page.rawValue }
        return "设置列表"
    }

    init(_ kind: String) { open(kind) }

    func open(_ kind: String) {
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
        if section != page { path.append(.section(page)) }
    }
    func showTask(_ id: String) {
        if section == .history { path.append(.task(id)) }
    }
    func back() {
        if !path.isEmpty { path.removeLast() }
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
        }.buttonStyle(.plain)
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
            .foregroundStyle(danger ? paint(0xCE314C) : main ? Color.white : paint(0x0065BD))
            .lineLimit(1).padding(.horizontal,10)
            .frame(minWidth:width,minHeight:29)
            .background(main ? paint(0x0879DF) : danger ? paint(0xFFECF1) : paint(0xE7F4FF),
                        in:RoundedRectangle(cornerRadius:9, style:.continuous))
            .contentShape(Rectangle())
            .opacity(enabled ? (configuration.isPressed ? 0.72 : 1) : 0.43)
            .scaleEffect(configuration.isPressed && !Theme.Motion.reduce ? 0.97 : 1)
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
                    .frame(width:21).foregroundStyle(accent)
            }
            Text(name).font(.system(size:14,weight:.medium)).foregroundStyle(ink).layoutPriority(1)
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
                .background(paint(0xF2F7FC),in:RoundedRectangle(cornerRadius:14,style:.continuous))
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
    @ViewState private var keyDraft = KeychainDraft()
    @ViewState private var liveKeyDraft = KeychainDraft()
    @ViewState private var personalModelDraft = ""
    @ViewState private var personalKeyDraft = KeychainDraft()
    @ViewState private var historyAnchor:String?
    @ViewState private var promptDrive = false
    @ViewState private var showNotice = false
    @ViewState private var historySearch=""
    @ViewState private var onboardingPage = 0
    @StateObject private var perms = PermissionsModel()
    private let ticker = Timer.publish(every:3,on:.main,in:.common).autoconnect()
    @Environment(\.accessibilityReduceMotion) private var reduced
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
        VStack(alignment:.leading,spacing:14) {
            if navigation.screen == .list {
                listHeader
            } else {
                heading
            }
            content.id(navigation.screen)
                .transition(.opacity)
                .frame(maxWidth:.infinity,maxHeight:.infinity,alignment:.topLeading)
                .clipped()
        }
        .padding(.horizontal,16).padding(.top,36).padding(.bottom,18)
        .frame(width:Self.size.width,height:Self.size.height)
        .background(Color.white.ignoresSafeArea())
        .overlay(alignment:.bottomTrailing) {
            if let note=links.note {
                HStack(spacing:7) {
                    Image(systemName:links.failed ? "exclamationmark.triangle.fill":"checkmark.circle.fill")
                    Text(note).lineLimit(2)
                    Button { links.note = nil } label: { Image(systemName:"xmark") }.buttonStyle(.plain)
                }.foregroundStyle(.white).font(.system(size:13,weight:.semibold))
                    .padding(.horizontal,13).padding(.vertical,9)
                    .background(links.failed ? paint(0xB62146) : ink,in:RoundedRectangle(cornerRadius:12))
                    .padding(.trailing,22).padding(.bottom,15)
                    .transition(.opacity)
            }
        }
        .environment(\.colorScheme,.light).tint(accent)
        .foregroundStyle(ink).toggleStyle(SkySwitch()).controlSize(.small)
        .ignoresSafeArea()
        .animation(reduced ? nil : .easeOut(duration:0.13),value:navigation.screen)
        .animation(reduced ? nil : .easeOut(duration:0.12),value:links.note)
        .onAppear {
            modelDraft = state.model
            personalModelDraft = state.personalModel
            if navigation.section == .connections || navigation.section == .model {
                links.refresh(quiet: navigation.section != .connections || !links.rows.isEmpty)
            }
            if navigation.section == .access { refreshAccess() }
        }
        .onChange(of:navigation.section) { _, p in
            hoveredPage = nil
            showNotice = false
            if p == .access { refreshAccess() } else { perms.stopPolling() }
            if p == .connections || (p == .model && links.rows.isEmpty) {
                links.refresh(quiet: p != .connections || !links.rows.isEmpty)
            }
        }
        .onDisappear { perms.stopPolling() }
        .onReceive(ticker) { _ in
            if navigation.section == .connections, links.rows.contains(where:\.installed), NSApp.isActive { links.refresh(quiet:true) }
        }
        .onReceive(NotificationCenter.default.publisher(for:NSApplication.didBecomeActiveNotification)) { _ in
            if navigation.section == .access { refreshAccess() }
        }
        .alert("允许前台控制？",isPresented:$promptDrive) {
            Button("允许") { state.driveConsent = true }
            Button("取消",role:.cancel) {}
        } message: { Text("前台模式会移动真实鼠标并发送键盘输入。连按两次 Esc 可停止。") }
    }

    private var listHeader: some View {
        HStack(spacing: 10) {
            ConsoleTitle(scale: 1.58)
            Spacer()
            Circle()
                .fill(preview || state.status == .connected ? paint(0x00A68A) : paint(0x839AB0))
                .frame(width: 7, height: 7).accessibilityHidden(true)
            Text(preview ? "本地预览" : state.status == .connected ? "已连接" : "待连接")
                .font(.system(size: 13, weight: .medium)).foregroundStyle(secondary)
            if !preview && !needsStart {
                Button { NSApp.terminate(nil) } label: {
                    Image(systemName: "power").font(.system(size: 14, weight: .semibold))
                        .frame(width: 28, height: 28).contentShape(Rectangle())
                }.buttonStyle(.plain).help("退出 Ex C-use").accessibilityLabel("退出 Ex C-use")
            }
        }.frame(height: 48).padding(.horizontal, 3)
    }

    private var sections: some View {
        VStack(spacing: 12) {
            VStack(spacing: 10) {
                ForEach(ArchivePage.allCases) { item in
                    let shape = RoundedRectangle(cornerRadius: 14, style: .continuous)
                    let hovered = hoveredPage == item
                    Button { navigation.show(item) } label: {
                        Text(item.rawValue)
                            .font(.system(size: 18, weight: .semibold))
                            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .center)
                            .background(hovered ? paint(0xEBF5FF) : paint(0xF6F9FC), in: shape)
                            .overlay(shape.strokeBorder(hovered ? paint(0x99CAEF) : paint(0xDFE9F3)))
                            .contentShape(shape)
                    }.buttonStyle(PressStyle())
                        .onHover { inside in
                            if inside { hoveredPage = item }
                            else if hoveredPage == item { hoveredPage = nil }
                        }
                        .accessibilityLabel(item.rawValue).accessibilityHint("打开详情")
                }
            }
            .padding(.horizontal, 16)
            if needsStart {
                Button("继续设置") { navigation.show(.access) }.buttonStyle(SkyButton(main:true,width:142))
            }
        }
    }

    private var heading: some View {
        HStack(spacing: 10) {
            Button { navigation.back() } label: {
                Image(systemName: "chevron.left")
                    .font(.system(size: 15, weight: .semibold))
                    .foregroundStyle(accent).frame(width: 32, height: 32)
                    .background(paint(0xEAF4FE), in: RoundedRectangle(cornerRadius: 10))
                    .contentShape(Rectangle())
            }.buttonStyle(PressStyle())
                .keyboardShortcut("[", modifiers: .command)
                .help("返回\(navigation.backTitle)（⌘[）").accessibilityLabel("返回\(navigation.backTitle)")
            Text(needsStart && navigation.section == .access
                 ? (kind == "disclosure" ? "确认共享范围" : "开始使用")
                 : navigation.section?.rawValue ?? "任务详情")
                .font(.system(size:20, weight:.bold)).accessibilityAddTraits(.isHeader)
            Spacer(minLength: 6)
            if navigation.section == .connections {
                if links.scanning { ProgressView().controlSize(.small) }
                Button { links.refresh() } label: { Label("重新检测",systemImage:"arrow.clockwise") }
                    .buttonStyle(SkyButton()).disabled(links.busy != nil)
            } else if navigation.section == .history {
                TextField("搜索任务",text:$historySearch).textFieldStyle(.roundedBorder).frame(width:112)
                Text("\(HistoryIndex.filter(state.tasks,matching:historySearch).count) 项")
                    .foregroundStyle(accent).font(.system(size:13,weight:.semibold))
            } else if navigation.section == .controls {
                Button { showNotice.toggle() } label: { Label("状态预览",systemImage:"rectangle.inset.filled") }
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
        VStack(alignment:.leading,spacing:0) {
            HStack(spacing:0) {
                Text("本机应用").frame(maxWidth:.infinity,alignment:.leading)
                Text("桌面工具").frame(width:90)
                Text("任务模型").frame(width:70)
            }.font(.system(size:13,weight:.bold)).foregroundStyle(paint(0x326186))
                .padding(.horizontal,8).frame(height:33)
                .background(paint(0xEDF6FF),in:RoundedRectangle(cornerRadius:8))
            ScrollView {
                LazyVStack(spacing:0) {
                    ForEach(links.rows) { row in
                        connectionRow(row)
                        if row.id != links.rows.last?.id { Rectangle().fill(muted).frame(height:1) }
                    }
                }.padding(.top,4)
            }.scrollBounceBehavior(.basedOnSize)
            .overlay {
                if links.rows.isEmpty && !links.scanning {
                    Text("尚未检测到支持的客户端").font(.system(size:15,weight:.medium))
                }
            }
        }
    }

    private func connectionRow(_ item:HarnessEntry) -> some View {
        HStack(spacing:0) {
            HStack(spacing:7) {
                if item.icon.isEmpty {
                    Image(systemName:"terminal.fill").font(.system(size:17)).foregroundStyle(accent).frame(width:24)
                } else {
                    Image(nsImage:NSWorkspace.shared.icon(forFile:item.icon)).resizable()
                        .interpolation(.high).frame(width:24,height:24)
                }
                VStack(alignment:.leading,spacing:2) {
                    Text(item.title).font(.system(size:13,weight:.semibold)).lineLimit(2).minimumScaleFactor(0.9)
                    if !item.variant.isEmpty {
                        Text(item.variant).font(.system(size:11,weight:.medium)).foregroundStyle(secondary)
                    }
                }
            }.frame(maxWidth:.infinity,alignment:.leading)
            Group {
                if links.busy == item.id {
                    ProgressView().controlSize(.small)
                } else if item.installed {
                    Menu {
                        if item.hasSkill { Text("已安装操作技能") }
                        if !item.running { Text("请重启客户端或刷新工具") }
                        Button("断开接入",role:.destructive) { links.change(item,swap:swap) }
                    } label:{
                        Label(item.toolLabel,systemImage:item.running ? "checkmark.circle.fill" : "clock")
                    }.menuStyle(.borderlessButton).fixedSize()
                } else if item.canRegister {
                    Button(item.toolLabel) { links.change(item,swap:swap) }
                        .buttonStyle(SkyButton(width:74))
                        .help(item.hasSkill ? "添加 MCP 工具和操作技能" : "添加 MCP 工具和初始化指引")
                } else {
                    Text(item.toolLabel).font(.system(size:13,weight:.medium)).foregroundStyle(secondary)
                }
            }.frame(width:90)
            Group {
                if item.supportsModel {
                    let chosen = state.provider == item.planner
                    Button(chosen ? "已选用" : "选用") { selectModel(item.planner) }
                        .buttonStyle(SkyButton(main:chosen,width:60))
                        .help(preview ? "设为安装后使用的任务模型" : "选为任务模型")
                } else if item.id == "togedoc", !item.icon.isEmpty {
                    Button("打开") { NSWorkspace.shared.open(URL(fileURLWithPath:item.icon)) }
                        .buttonStyle(SkyButton(width:60))
                } else {
                    Text("—").foregroundStyle(secondary)
                        .help(item.id == "claude-code" ? "任务规划需要安装独立的 Claude Code 命令行" : "未检测到可用的模型接口")
                }
            }.frame(width:70)
        }.padding(.horizontal,8).frame(height:46)
            .disabled(links.busy != nil)
    }

    private func selectModel(_ name:String) {
        guard choices.contains(name) else { return }
        if preview {
            state.provider = name
            state.model = ModelChoice.preselectedModel(provider:name)
            swap?.pendingPlanner = name
            links.message("安装或直接运行时使用 \(providerTitle(name))")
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
        case "MCP": return "由接入的客户端操作"
        case "Demo": return "模拟演示"
        case "Local": return "Ollama"
        case ChatGPTPlan.providerName: return "Codex"
        default: return value
        }
    }

    @ViewBuilder private var controls:some View {
        HubBlock(title:"指针与屏幕") {
            HubRow(name:"显示指针",symbol:"cursorarrow") {
                Toggle("显示指针",isOn:$state.showBuddy).labelsHidden()
            }
            HubRow(name:"滑动尾迹",symbol:"wind") {
                Toggle("滑动尾迹",isOn:$state.cursorTrail).labelsHidden()
            }
            HubRow(name:"点击特效",symbol:"sparkles") {
                Picker("点击特效",selection:$state.sparkLevel) {
                    Text("光环与碎光").tag(SparkLevel.full)
                    Text("轻量").tag(SparkLevel.subtle)
                    Text("关闭").tag(SparkLevel.off)
                }.labelsHidden().frame(width:135)
            }
            HubRow(name:"渐变屏幕边缘",symbol:"rectangle.inset.filled") {
                Toggle("渐变屏幕边缘",isOn:$state.edgeGlow).labelsHidden()
            }
            HubRow(name:"传输画质",symbol:"sparkles.tv") {
                Picker("传输画质",selection:$state.captureQuality) {
                    ForEach(CaptureQuality.allCases,id:\.self) { Text($0.titleCN).tag($0) }
                }.labelsHidden().frame(width:140)
                    .help("流畅/标准适合日常点击，延迟最低；高清/原画 4K 适合密集小字与精细排版，编码耗时更高。")
            }
        }
        HubBlock(title:"操控") {
            HubRow(name:"游戏模式",symbol:"gamecontroller.fill") {
                Toggle("游戏模式",isOn:$state.gameMode).labelsHidden()
                    .help("立即投递拖动，操作时加快画面刷新")
            }
            if state.supportsRealtimeVisual {
                HubRow(name:"显示实时视觉控制",symbol:"video.badge.checkmark") {
                    Toggle("显示实时视觉控制",isOn:$state.showRealtimeVisualOption).labelsHidden()
                        .help("在控制台展示实时视觉控制开关与单应用提示，可随时关闭以免打扰")
                }
            }
            HubRow(name:"允许前台控制",symbol:"keyboard") {
                Toggle("允许前台控制",isOn:Binding(get:{ state.driveConsent },set:{ on in
                    if on { promptDrive = true } else { state.driveConsent = false }
                })).labelsHidden().disabled(preview)
            }
            HubRow(name:"操作前确认",symbol:"checkmark.shield") {
                Toggle("操作前确认",isOn:$state.confirmRisky).labelsHidden()
                    .help("关闭后跳过一般输入与高风险操作确认弹窗；关闭窗口或退出应用仍会询问")
            }
            HubRow(name:"停止操作",symbol:"stop.circle") {
                Text("Esc × 2").font(.system(size:14,weight:.semibold,design:.rounded)).foregroundStyle(accent)
            }
            if !preview && !needsStart {
                HubRow(name:"新手引导",symbol:"sparkles.rectangle.stack") {
                    Button("打开引导") {
                        done()
                        state.runOnboarding()
                    }.buttonStyle(SkyButton())
                }
            }
        }
        HubBlock(title:"快捷键") {
            HubRow(name:"打开控制台") {
                ShortcutRecorder(current:state.companion.open,others:[state.companion.talk,state.companion.stop],clearable:true) {
                    state.companion.open = $0
                }
            }
            HubRow(name:"按住说话") {
                ShortcutRecorder(current:state.companion.talk,others:[state.companion.open,state.companion.stop],clearable:false) {
                    if let key=$0 {state.companion.talk=key}
                }
            }
            HubRow(name:"快速停止") {
                ShortcutRecorder(current:state.companion.stop,others:[state.companion.open,state.companion.talk],clearable:true) {
                    state.companion.stop = $0
                }
            }
        }.disabled(preview)
    }

    @ViewBuilder private var models:some View {
        HubBlock(title:"任务规划") {
            HubRow(name:"来源",symbol:"cpu") {
                Picker("来源",selection:Binding(get:{state.provider},set:selectModel)) {
                    ForEach(choices,id:\.self) { Text(providerTitle($0)).tag($0) }
                }.labelsHidden().frame(width:174)
            }
            if state.provider != "MCP" && state.provider != "Demo" {
                HubRow(name:"模型") {
                    TextField("模型名称",text:$modelDraft).textFieldStyle(.roundedBorder)
                        .frame(minWidth: 110, idealWidth: 165, maxWidth: 170)
                    Button("保存") {
                        state.model=modelDraft.trimmingCharacters(in:.whitespacesAndNewlines)
                        state.brainSettingsChanged()
                        links.message("已保存模型")
                    }.buttonStyle(SkyButton()).disabled(preview || modelDraft==state.model || modelDraft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                }
            }
            if state.provider=="Demo" { Text(Self.demoLine).font(.system(size:13)).frame(maxWidth:.infinity,alignment:.leading) }
            if let account=BrainLaunch.provider(named:state.provider).keyAccount {
                HubRow(name:"API 密钥",symbol:"key") {
                    keyEditor(account, draft: $keyDraft) { state.keySaved(account: account) }
                }
            }
        }
        if state.provider=="MCP" {
            HubBlock(title:"客户端") {
                HubRow(name:"从客户端发起桌面操作") {
                    Button("接入中心") { navigation.show(.connections) }.buttonStyle(SkyButton())
                }
            }
            let personalOptions = [""] + choices.filter { $0 != "MCP" && $0 != "Demo" }
            HubBlock(title:"并行自备 API（MCP 运行时仍可发任务）") {
                HubRow(name:"自备来源",symbol:"sparkles") {
                    Picker("自备来源",selection:Binding(get:{ state.personalProvider },set:{ next in
                        state.personalProvider = next
                        state.personalModel = next.isEmpty ? "" : ModelChoice.preselectedModel(provider: next)
                        personalModelDraft = state.personalModel
                        personalKeyDraft = KeychainDraft()
                        if !preview { state.brainSettingsChanged() }
                    })) {
                        ForEach(personalOptions,id:\.self) { opt in
                            Text(opt.isEmpty ? "不启用" : providerTitle(opt)).tag(opt)
                        }
                    }.labelsHidden().frame(width:168)
                }
                if !state.personalProvider.isEmpty {
                    HubRow(name:"自备模型") {
                        TextField("模型名称",text:$personalModelDraft).textFieldStyle(.roundedBorder)
                            .frame(minWidth: 110, idealWidth: 165, maxWidth: 170)
                        Button("保存") {
                            state.personalModel = personalModelDraft.trimmingCharacters(in:.whitespacesAndNewlines)
                            if !preview { state.brainSettingsChanged() }
                            links.message("已保存自备模型")
                        }.buttonStyle(SkyButton()).disabled(preview || personalModelDraft == state.personalModel || personalModelDraft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty)
                    }
                    if let pAccount = BrainLaunch.provider(named: state.personalProvider).keyAccount {
                        HubRow(name:"自备密钥",symbol:"key") {
                            keyEditor(pAccount, draft: $personalKeyDraft) {
                                state.keySaved(account: pAccount)
                            }
                        }
                    }
                }
            }
        }
        liveSettings
        HubBlock(title:"个人设置") {
            HubRow(name:"记住任务偏好",symbol:"bookmark") {
                Toggle("记住任务偏好",isOn:$state.companion.memoryEnabled).labelsHidden()
            }
            HubRow(name:"本地语音识别",symbol:"waveform") {
                Toggle("本地语音识别",isOn:Binding(get:{state.voiceLocal},set:{state.setVoiceLocal($0)})).labelsHidden()
            }
            if state.voiceKeptLocal {Text(Self.localVoiceNote).font(.system(size:13)) }
        }.disabled(preview)
        if !preview && !needsStart {
            HStack {
                Spacer()
                Button(state.status == .connected ? "重新连接":"连接") { state.connect() }
                    .buttonStyle(SkyButton(main:true,width:90))
            }
        }
    }

    private var liveSettings: some View {
        let current = state.liveProvider
        let choices = LiveProviders.appChoices + (LiveProviders.appChoices.contains(current) ? [] : [current])
        let account = LiveProviders.keyAccount(current)
        return HubBlock(title: "实时协作") {
            HubRow(name: "实时模型", symbol: "waveform.badge.mic") {
                Picker("实时模型", selection: Binding(get: { state.liveProvider }, set: { value in
                    liveKeyDraft = KeychainDraft()
                    state.setLiveProvider(value)
                })) {
                    ForEach(choices, id: \.self) { value in
                        Text(value.split(separator: ":").last.map(String.init) ?? value).tag(value)
                    }
                }.labelsHidden().frame(width: 168).disabled(preview || state.live)
            }
            HubRow(name: "实时密钥", symbol: "key") {
                keyEditor(account, draft: $liveKeyDraft) { state.liveKeySaved() }
                    .disabled(state.live)
            }
        }
    }

    @ViewBuilder private func keyEditor(_ account: String, draft: Binding<KeychainDraft>, saved: @escaping () -> Void) -> some View {
        if preview {
            Text("安装后设置").foregroundStyle(accent)
        } else if state.keyIsSaved(account) && !draft.wrappedValue.replacing {
            Button("更换密钥") { draft.wrappedValue.beginReplacement() }.buttonStyle(SkyButton())
        } else {
            SecureField("存入登录钥匙串", text: draft.value).textFieldStyle(.roundedBorder)
                .frame(minWidth: 96, idealWidth: 128, maxWidth: 145)
            Button("保存") {
                if draft.wrappedValue.save(using: { KeychainStore.save($0, account: account) }) {
                    saved()
                    links.message("已保存到钥匙串")
                } else {
                    links.message("钥匙串写入失败", problem: true)
                }
            }.buttonStyle(SkyButton(main: true)).disabled(!draft.wrappedValue.canSave)
        }
    }

    private func refreshAccess() {
        guard !preview else {return}
        applications=AppState.shareableApps()
        perms.poll()
    }

    private func grant(_ name:String,icon:String,pane:String,ok:Bool) -> some View {
        HubRow(name:name,symbol:icon) {
            if ok && !preview {
                Label("已允许",systemImage:"checkmark.circle.fill")
                    .font(.system(size:13,weight:.medium)).foregroundStyle(paint(0x057886))
            } else {
                Button(preview ? "安装后设置":"去授权") {PermissionsModel.open(pane)}
                    .buttonStyle(SkyButton(width:68)).disabled(preview)
            }
        }
    }

    private let guideTitles = ["共享权限", "模式画质", "接入模型", "急停启航"]

    private var access:some View {
        VStack(alignment:.leading,spacing:12) {
            if kind == "onboarding" {
                onboardingStepper
            }
            scroll {
                if kind == "onboarding" {
                    onboardingStepContent
                } else {
                    accessContent
                }
            }
            if needsStart {
                if kind == "onboarding" {
                    onboardingFooter
                } else {
                    HStack {
                        Text("连按两次 Esc 可停止").font(.system(size:13,weight:.medium))
                        Spacer()
                        Button("同意并连接") {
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
                    onboardingPage = idx
                } label: {
                    HStack(spacing: 4) {
                        Text("\(idx + 1)")
                            .font(.system(size: 11, weight: .bold, design: .rounded))
                            .frame(width: 16, height: 16)
                            .background(active ? .white.opacity(0.25) : (passed ? accent : paint(0xD8E7F5)), in: Circle())
                            .foregroundStyle(active || passed ? .white : accent)
                        Text(guideTitles[idx])
                            .font(.system(size: 11.5, weight: active ? .bold : .semibold))
                            .lineLimit(1)
                    }
                    .foregroundStyle(active ? .white : ink)
                    .frame(maxWidth: .infinity)
                    .frame(height: 28)
                    .background(active ? accent : paint(0xEFF6FC), in: RoundedRectangle(cornerRadius: 8, style: .continuous))
                    .contentShape(Rectangle())
                }.buttonStyle(.plain)
            }
        }
    }

    @ViewBuilder
    private var onboardingStepContent: some View {
        switch onboardingPage {
        case 0:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: "第一步：设定共享边界与权限") {
                    Text("建议先选择「一个应用」，系统只采集该应用画面并对密码框自动打码，其余窗口完全隔离。")
                        .font(.system(size: 13)).foregroundStyle(secondary).padding(.vertical, 4)
                }
                accessContent
            }
        case 1:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: "第二步：了解操控模式") {
                    guideRow(icon: "cursorarrow.and.square.on.square.dashed", title: "后台（默认）",
                             detail: "使用独立虚拟指针，不抢夺你的真实鼠标，可边看边做别的事。")
                    guideRow(icon: "arrow.triangle.2.circlepath", title: "自动 / 前台",
                             detail: "游戏输入、全局快捷键等场景可切入前台，操作完成即自动回后台。")
                    guideRow(icon: "hand.tap", title: "多键按住与并发点击",
                             detail: "支持同批多点点击、并发点击多个控件，及 W+Shift 等多键同时按住。")
                }
                HubBlock(title: "画面与安全确认") {
                    HubRow(name: "传输画质", symbol: "sparkles.tv") {
                        Picker("传输画质", selection: $state.captureQuality) {
                            ForEach(CaptureQuality.allCases, id: \.self) { Text($0.titleCN).tag($0) }
                        }.labelsHidden().frame(width: 140)
                    }
                    HubRow(name: "操作前确认", symbol: "checkmark.shield") {
                        Toggle("操作前确认", isOn: $state.confirmRisky).labelsHidden()
                    }
                }
            }
        case 2:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: "第三步：接入客户端或使用自备 API") {
                    guideRow(icon: "point.3.connected.trianglepath.dotted", title: "MCP 客户端接入",
                             detail: "自动识别 Codex、Claude Code、Gemini CLI、Antigravity、VS Code 等并一键写入配置。")
                    guideRow(icon: "sparkles", title: "自备 API 并行使用",
                             detail: "即使正在通过 MCP 协同操作，也能随时用个人 API 在控制台直接下达任务。")
                }
                HubBlock(title: "快捷前往") {
                    HubRow(name: "客户端一键接入", symbol: "link") {
                        Button("去接入中心") { navigation.show(.connections) }.buttonStyle(SkyButton())
                    }
                    HubRow(name: "配置个人 API 与模型", symbol: "cpu") {
                        Button("去任务模型") { navigation.show(.model) }.buttonStyle(SkyButton())
                    }
                }
            }
        default:
            VStack(alignment: .leading, spacing: 12) {
                HubBlock(title: "第四步：随时接管与安全急停") {
                    guideRow(icon: "stop.circle", title: "连按两次 Esc 立即急停",
                             detail: "任何模式下双击 Esc 均会立刻中断所有输入并松开全部按键。")
                    guideRow(icon: "cursorarrow.motionlines", title: "人类接管优先",
                             detail: "在前台模式或演示时移动鼠标，控制权会立即交还给你。")
                    guideRow(icon: "questionmark.circle", title: "随时重看引导",
                             detail: "日后可在菜单栏右键或「操作体验 → 新手引导」再次打开本向导。")
                }
                HubBlock(title: "当前准备状态") {
                    HubRow(name: "共享方式", symbol: "rectangle.on.rectangle") {
                        Text(state.captureMode == .app ? (state.sharedApp ?? "待指定应用") : "整个屏幕")
                            .font(.system(size: 13, weight: .semibold)).foregroundStyle(accent)
                    }
                    HubRow(name: "主控模式", symbol: "slider.horizontal.3") {
                        Text(providerTitle(state.provider))
                            .font(.system(size: 13, weight: .semibold)).foregroundStyle(accent)
                    }
                }
            }
        }
    }

    private func guideRow(icon: String, title: String, detail: String) -> some View {
        HStack(alignment: .top, spacing: 9) {
            Image(systemName: icon).font(.system(size: 14, weight: .semibold))
                .foregroundStyle(accent).frame(width: 20).padding(.top, 2)
            VStack(alignment: .leading, spacing: 2) {
                Text(title).font(.system(size: 13.5, weight: .semibold)).foregroundStyle(ink)
                Text(detail).font(.system(size: 12)).foregroundStyle(secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }.padding(.vertical, 4)
    }

    private var onboardingFooter: some View {
        let missingApp = state.captureMode == .app && state.sharedApp == nil
        return HStack(spacing: 8) {
            if onboardingPage > 0 {
                Button("上一步") { onboardingPage -= 1 }.buttonStyle(SkyButton())
            } else {
                Text("Esc × 2 急停").font(.system(size: 12.5, weight: .medium)).foregroundStyle(secondary)
            }
            Spacer()
            if onboardingPage < guideTitles.count - 1 {
                Button("直接完成") { finishOnboarding() }
                    .buttonStyle(SkyButton())
                    .disabled(preview || missingApp)
                Button("下一步") { onboardingPage += 1 }
                    .buttonStyle(SkyButton(main: true, width: 78))
            } else {
                Button("同意并开始使用") { finishOnboarding() }
                    .buttonStyle(SkyButton(main: true, width: 132))
                    .disabled(preview || missingApp)
            }
        }.padding(.top, 2)
    }

    @ViewBuilder
    private var accessContent: some View {
        HubBlock(title:"共享范围") {
            HubRow(name:"画面",symbol:"rectangle.on.rectangle") {
                Picker("共享范围",selection:$state.captureMode) {
                    Text("一个应用").tag(CaptureMode.app)
                    Text("整个屏幕").tag(CaptureMode.screen)
                }.pickerStyle(.segmented).frame(width:166).labelsHidden()
            }
            if state.captureMode == .app {
                HubRow(name:"指定应用",symbol:"app") {
                    Picker("指定应用", selection:$state.privateApp) {
                        Text("选择正在运行的应用").tag("")
                        if let selected=state.sharedApp,!applications.contains(selected) {
                            Text(selected).tag(selected)
                        }
                        ForEach(applications,id:\.self) {Text($0).tag($0)}
                    }.labelsHidden().frame(width:166)
                }
            }
            HubRow(name:"操作来源",symbol:"cpu") {
                Button(providerTitle(state.provider)) { navigation.show(.model) }.buttonStyle(SkyButton())
            }
        }.disabled(preview)
        HubBlock(title:"系统权限") {
            grant("屏幕录制",icon:"rectangle.dashed",pane:"Privacy_ScreenCapture",ok:perms.screen)
            grant("辅助功能",icon:"cursorarrow.click",pane:"Privacy_Accessibility",ok:perms.accessibility)
            if !needsStart {
                grant("输入监控",icon:"keyboard",pane:"Privacy_ListenEvent",ok:CGPreflightListenEventAccess())
                grant("麦克风",icon:"mic",pane:"Privacy_Microphone",ok:AVCaptureDevice.authorizationStatus(for:.audio) == .authorized)
            }
        }
    }

    private func taskIcon(_ task: TaskRecord) -> some View {
        let symbol: String
        let color: Color
        switch task.state {
        case "done": (symbol, color) = ("checkmark.circle.fill", accent)
        case "failed": (symbol, color) = ("xmark.circle.fill", paint(0xC23C58))
        case "stopped": (symbol, color) = ("stop.circle.fill", secondary)
        default: (symbol, color) = ("clock.fill", accent)
        }
        return Image(systemName: symbol).foregroundStyle(color).font(.system(size: 16))
            .accessibilityLabel(taskStatus(task))
    }

    private func taskStatus(_ task: TaskRecord) -> String {
        switch task.state {
        case "done": return "已完成"
        case "failed": return "未完成"
        case "stopped": return "已停止"
        case "queued": return "排队中"
        default: return "执行中"
        }
    }

    @ViewBuilder private var history: some View {
        let records = HistoryIndex.filter(state.tasks, matching: historySearch)
        if records.isEmpty {
            VStack(spacing: 11) {
                Image(systemName: "clock.arrow.circlepath").font(.system(size: 38, weight: .light)).foregroundStyle(accent)
                Text(historySearch.isEmpty ? "还没有任务" : "未找到相关任务").font(.system(size: 15, weight: .medium))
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
                                    .padding(.horizontal, 52).frame(maxWidth:.infinity, minHeight:56)
                                    .overlay(alignment:.leading) { taskIcon(task).padding(.leading,12) }
                                    .overlay(alignment:.trailing) {
                                        Text("\(task.steps.count) 步").font(.system(size:12))
                                            .foregroundStyle(secondary).padding(.trailing,10)
                                    }
                                    .contentShape(Rectangle())
                            }.buttonStyle(PressStyle()).help(task.title).id(task.id)
                            if task.id != records.last?.id {
                                Rectangle().fill(muted).frame(height: 1).padding(.horizontal, 12)
                            }
                        }
                    }.background(paint(0xF6F9FC), in: RoundedRectangle(cornerRadius: 14))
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
                        Text("\(task.steps.count) 步")
                        if task.ended != nil {
                            Text("·").accessibilityHidden(true)
                            Text(formatDuration(task.duration)).monospacedDigit()
                        }
                    }.font(.system(size: 13)).foregroundStyle(secondary)
                }
                if !task.notes.isEmpty {
                    HubBlock(title: "任务说明") {
                        ForEach(Array(task.notes.enumerated()), id: \.offset) { _, note in
                            Text(note).font(.system(size: 14)).textSelection(.enabled)
                                .fixedSize(horizontal: false, vertical: true)
                                .frame(maxWidth: .infinity, alignment: .leading).padding(.vertical, 6)
                        }
                    }
                }
                if !task.steps.isEmpty {
                    HubBlock(title: "执行步骤") {
                        ForEach(task.steps) { step in
                            HStack(alignment: .top, spacing: 9) {
                                StepGlyph(status: step.ok ? step.status : .failed)
                                Text(step.text).textSelection(.enabled)
                                    .fixedSize(horizontal: false, vertical: true)
                                Spacer(minLength: 4)
                                if step.totalMs > 0 {
                                    Text("\(Int(step.totalMs)) 毫秒").monospacedDigit().foregroundStyle(secondary).fixedSize()
                                }
                            }.font(.system(size: 13)).padding(.vertical, 7)
                        }
                    }
                }
            }
        } else {
            Text("此任务已不在历史记录中。").frame(maxWidth: .infinity, maxHeight: .infinity)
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
                Button("重播预览"){stopped=false}.buttonStyle(SkyButton()).padding(.top,26)
            } else {
                ControlBanner(phase:still ? 0.7:nil,expanded:expanded,
                              plan:.init(action:"按下 CMD + F",intent:"查找本周的课程安排",
                                         client:"Codex",index:1,total:3,next:"输入 4 个字符"),
                              target:"备忘录",toggle:{expanded.toggle()},stop:{stopped=true}).padding(.top,18)
            }
        }.clipped().animation(Theme.Motion.reduce ? nil:.easeOut(duration:0.2),value:expanded)
    }
}
