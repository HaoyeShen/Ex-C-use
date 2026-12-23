import ArchiveClient
import ArchiveCore
import SwiftUI

/// One system material for the whole command box. The host, text field and
/// title-bar controls stay in place when details or accessibility settings change.
struct ConsoleGlass: NSViewRepresentable {
    static let radius: CGFloat = 23

    static func usesOpaqueSurface(reduceTransparency: Bool, contrast: ColorSchemeContrast) -> Bool {
        reduceTransparency || contrast == .increased
    }

    func makeNSView(context: Context) -> NSView {
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            let glass = NSGlassEffectView()
            glass.style = .regular
            glass.cornerRadius = Self.radius
            return glass
        }
        #endif
        let blur = NSVisualEffectView()
        blur.blendingMode = .behindWindow
        blur.material = .popover
        blur.state = .active
        blur.wantsLayer = true
        blur.layer?.cornerRadius = Self.radius
        blur.layer?.cornerCurve = .continuous
        blur.layer?.masksToBounds = true
        return blur
    }

    func updateNSView(_ view: NSView, context: Context) {}
}

/// Menu-bar popover: ask, pick a mode, watch the steps. Width 360.
struct PopoverView: View {
    @Environment(\.accessibilityReduceTransparency) private var reduceTransparency
    @Environment(\.colorSchemeContrast) private var contrast
    @ObservedObject var state: AppState
    var openSettings: () -> Void = {}
    var openHistory: () -> Void = {}
    var openModels: () -> Void = {}
    var openAccess: () -> Void = {}
    /// The tallest the box may be on the screen it opens on
    /// (`CommandBox.maxHeight`); nil for previews and `--shot` renders.
    var maximumHeight: CGFloat?
    @ViewState private var detailsHeight: CGFloat = 0
    @FocusState var askFocused: Bool
    var sample:ConsoleSample? = nil
    @ViewState var showDetails=false
    @ViewState var showHistory=false
    @ViewState private var confirmAutomatic = false
    @ViewState private var previewChoice: ControlChoice?

    /// The controller for the popover or the floating window. AppKit places
    /// the popover from the view's size when the controller is attached, so
    /// the measured size is set first: a size that changed after placing
    /// pushed the box past the screen edge or under the menu bar (#854, #1007).
    func makeController() -> NSHostingController<PopoverView> {
        let host = NSHostingController(rootView: self)
        host.safeAreaRegions = []
        host.sizingOptions = [.preferredContentSize]
        host.view.setFrameSize(host.preferredContentSize)
        return host
    }

    func makePanel() -> NSPanel {
        let panel = NSPanel(contentViewController: makeController())
        panel.styleMask = [.titled, .closable, .fullSizeContentView]
        panel.title = "Ex C-use"
        panel.titleVisibility = .hidden
        panel.titlebarAppearsTransparent = true
        Self.hideTitlebarButtons(in: panel)
        panel.isMovableByWindowBackground = true
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = true
        panel.level = .floating
        panel.hidesOnDeactivate = false
        panel.isReleasedWhenClosed = false
        panel.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary]
        panel.setAccessibilityLabel("Ex C-use 控制台")
        return panel
    }

    // A transparent title bar can still draw disabled window buttons on top
    // of the logo. Keep the native title bar for dragging and rounded corners.
    static func hideTitlebarButtons(in window: NSWindow) {
        for kind in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] {
            window.standardWindowButton(kind)?.isHidden = true
        }
    }

    private var solid: Bool {
        ConsoleGlass.usesOpaqueSurface(reduceTransparency: reduceTransparency, contrast: contrast)
    }

    private var insetColor: Color {
        P.surfaceSunken.opacity(solid || showDetails ? 1 : 0.48)
    }

    private var backdrop: some View {
        let outline = RoundedRectangle(cornerRadius: ConsoleGlass.radius, style: .continuous)
        return ZStack {
            if solid {
                outline.fill(P.surface)
            } else {
                ConsoleGlass()
                // Preserve the native refractive edge around the opaque reading area.
                outline.inset(by: 1.25).fill(P.surface.opacity(showDetails ? 0.94 : 0.10))
            }
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    var body: some View {
        VStack(spacing: 0) {
            header.padding(.bottom,11).layoutPriority(1)
            if sample == nil && state.inputPaused {
                Button(action:state.allowNewControl) {
                    HStack(spacing:9) {
                        Image(systemName:"pause.circle.fill")
                        Text("已停止").font(.system(size:14,weight:.semibold))
                        Spacer()
                        Text("允许新操作").font(.system(size:13,weight:.semibold))
                        Image(systemName:"play.fill").font(.system(size:11))
                    }.foregroundStyle(P.canopy).padding(.horizontal,12).frame(height:40)
                        .background(P.canopySoft,in:RoundedRectangle(cornerRadius:12)).contentShape(Rectangle())
                }.buttonStyle(PressStyle()).padding(.horizontal,14)
            } else if sample == nil && state.provider == "MCP" && state.activePersonalTaskSpec == nil {
                Button(action:openModels) {
                    HStack(spacing:9) {
                        Image(systemName:"point.3.connected.trianglepath.dotted")
                        Text("由客户端发起").font(.system(size:14,weight:.semibold))
                        Spacer()
                        Text("选择任务模型").font(.system(size:13,weight:.medium))
                        Image(systemName:"chevron.right").font(.system(size:12,weight:.medium))
                    }.foregroundStyle(P.canopy).padding(.horizontal,12).frame(height:40)
                        .background(P.canopySoft,in:RoundedRectangle(cornerRadius:12)).contentShape(Rectangle())
                }.buttonStyle(PressStyle()).padding(.horizontal,14)
            } else {askField.padding(.horizontal, 14)}
            if showDetails {
                if maximumHeight != nil {
                    ScrollView {
                        details.onGeometryChange(for: CGFloat.self, of: { $0.size.height }) { detailsHeight = $0 }
                    }
                    .frame(idealHeight: detailsHeight, maxHeight: detailsHeight)
                    .scrollBounceBehavior(.basedOnSize)
                } else {
                    details
                }
            }
        }
        .padding(.bottom, showDetails ? 0 : 12)
        .frame(width: 360)
        .frame(maxHeight: maximumHeight)
        .fixedSize(horizontal: false, vertical: true)
        .background { backdrop }
        .onExitCommand { state.hideCommandBox() }
    }

    private var details: some View {
        VStack(spacing: 0) {
            if let note = state.brainNote, state.status != .connected {
                brainProblem(note).padding(.horizontal, 14).padding(.top, 10)
            }
            if sample == nil, state.provider != "MCP", let offer = state.modelOffer {
                modelOffer(offer).padding(.horizontal, 14).padding(.top, 10)
            }
            if let note = state.talkMovedNote {
                shortcutNotice(note, dismissable: true).padding(.horizontal, 14).padding(.top, 6)
            }
            mode.padding(.horizontal, 14).padding(.top, 10).padding(.bottom, 12)
            activity
                .animation(Theme.Motion.snappy, value: state.current?.id)
                .animation(Theme.Motion.snappy, value: state.answer != nil)
        }
    }

    private var activity: some View {
        VStack(spacing: 0) {
            if let a = state.answer {
                Divider().overlay(P.hairline)
                answerCard(a).padding(14)
            }
            if let t = state.current {
                Divider().overlay(P.hairline)
                now(t).padding(14)
            }
            if !state.recent.isEmpty {
                Divider().overlay(P.hairline)
                recent.padding(.horizontal,14).padding(.vertical,12)
            } else if state.current == nil && state.answer == nil {
                Color.clear.frame(height:1)
            }
        }
    }

    var statusText: (String, Color) {
        switch state.status {
        case .off:return ("待机",P.ink2)
        case .connecting:return ("连接中",P.canopy)
        case .unreachable:return ("离线",P.cutaway)
        case .connected:
            let status = sample != nil ? state.label:state.menuBarActivity.displayLabel
            if !showDetails && state.answerIsProblem && state.answer != nil { return ("需要处理", P.cutaway) }
            if status == .idle && state.session?.isExecuting == true { return ("执行中", P.canopy) }
            return (state.listening ? "聆听中":status.consoleTitle,status == .error ? P.cutaway:P.canopy)
        }
    }

    /// Why the brain is not there, in plain words, with a retry.
    func brainProblem(_ note: String) -> some View {
        let failed: Bool = { if case .unreachable = state.status { return true }; return false }()
        return HStack(alignment: .top, spacing: 8) {
            if failed {
                Image(systemName: "exclamationmark.triangle.fill").font(.system(size: 11)).foregroundStyle(P.cutaway)
            } else {
                ProgressView().controlSize(.mini)
            }
            Text(note).font(T.callout).foregroundStyle(P.ink2).fixedSize(horizontal: false, vertical: true)
                .textSelection(.enabled)
            Spacer(minLength: 0)
            if failed { Button("重试") { state.connect() }.buttonStyle(LinkButton()) }
        }
        .accessibilityElement(children: .combine)
    }

    func modelOffer(_ offer: ModelChoice.Offer) -> some View {
        HStack(spacing:9) {
            Image(systemName:"cpu").foregroundStyle(P.canopy)
            Text(state.provider=="Demo" ? "演示模式":"模型待配置").font(T.headline)
            Spacer()
            Button("设置模型") {openModels()}.buttonStyle(LinkButton(color:P.canopy))
        }.padding(10).background(P.surfaceSunken,in:RoundedRectangle(cornerRadius:10))
    }

    var header:some View {
        ZStack {
            HStack(spacing:8) {
                ConsoleTitle()
                Spacer(minLength:0)
                Button {
                    showDetails.toggle()
                } label: {
                    HStack(spacing: 5) {
                        Circle().fill(statusText.1).frame(width: 6, height: 6)
                        Text(statusText.0).font(.system(size: 12, weight: .semibold)).lineLimit(1)
                        Image(systemName: showDetails ? "chevron.up" : "chevron.down")
                            .font(.system(size: 9, weight: .bold))
                    }
                    .foregroundStyle(statusText.1).padding(.horizontal, 8).frame(height: 23)
                    .background(P.canopySoft, in: Capsule())
                    .background(P.surface.opacity(solid || showDetails ? 0 : 0.72), in: Capsule())
                    .contentShape(Capsule())
                }
                .help(showDetails ? "收起详情" : "展开详情")
                .accessibilityLabel(showDetails ? "收起详情" : "展开详情")
                .accessibilityValue(statusText.0)
                Button {
                    openHistory()
                } label: {
                    Image(systemName:"clock.arrow.circlepath").frame(width:25,height:28).contentShape(Rectangle())
                }.help("历史记录").accessibilityLabel("历史记录")
                Button {
                    openSettings()
                } label:{
                    Image(systemName:"gearshape").frame(width:25,height:28).contentShape(Rectangle())
                }.help("设置").accessibilityLabel("设置")
                Button {
                    state.hideCommandBox()
                } label: {
                    Image(systemName: "xmark")
                        .font(.system(size: 13, weight: .semibold))
                        .frame(width: 25, height: 28).contentShape(Rectangle())
                }
                .keyboardShortcut("w", modifiers: .command)
                .help("关闭窗口（⌘W），任务会继续运行")
                .accessibilityLabel("关闭窗口")
            }.font(.system(size:15,weight:.medium)).foregroundStyle(P.ink)
                .buttonStyle(PressStyle()).padding(.horizontal,14)
        }.frame(height:34).padding(.top,12)
    }

    func submit() {
        if let sample { sample.submit() }
        else {state.ask(state.draft)}
    }
    var askField: some View {
        let empty=state.draft.trimmingCharacters(in:.whitespacesAndNewlines).isEmpty
        return HStack(spacing:10) {
            Button {
                if sample != nil {state.listening.toggle()}
                else {state.listening ? state.stopListening():state.startListening()}
            } label: {
                Meter(active:state.listening)
                    .foregroundStyle(state.listening ? .white:P.canopy)
                    .frame(width:31,height:31).background(state.listening ? P.canopy:P.canopySoft,in:Circle())
                    .contentShape(Circle())
            }
            .buttonStyle(PressStyle())
            .accessibilityLabel(state.listening ? "停止聆听":"语音输入")
            .help("按住 \(state.companion.talk.display) 说话")
            TextField(state.listening ? "正在聆听…" : (sample == nil && state.provider == "MCP" ? "输入任务（自备模型，与 MCP 并行）…" : "输入任务…"), text: $state.draft)
                .textFieldStyle(.plain)
                .font(.system(size:14,weight:.medium))
                .foregroundStyle(P.ink)
                .focused($askFocused)
                .onSubmit {submit()}
            Button {submit()} label:{
                Image(systemName:"arrow.up").font(.system(size:16,weight:.bold))
                    .foregroundStyle(empty ? P.canopy:.white)
                    .frame(width:31,height:31)
                    .background(empty ? P.canopySoft:P.canopy,in:RoundedRectangle(cornerRadius:9))
                    .contentShape(Rectangle())
            }.buttonStyle(PressStyle()).accessibilityLabel("执行任务").help("执行任务（回车）")
                .disabled(empty).animation(Theme.Motion.snappy,value:empty)
        }
        .padding(.horizontal,7).frame(height:47)
        .background(insetColor, in: RoundedRectangle(cornerRadius: 15, style: .continuous))
        .overlay {
            RoundedRectangle(cornerRadius: 15, style: .continuous)
                .strokeBorder(askFocused ? P.canopy.opacity(0.85) : P.hairlineStrong,
                              lineWidth: askFocused ? 1.4 : 0.7)
                .allowsHitTesting(false)
        }
        .animation(Theme.Motion.snappy,value:askFocused)
    }

    func shortcutNotice(_ note: String, dismissable: Bool) -> some View {
        HStack(alignment: .top, spacing: 6) {
            Image(systemName: "keyboard").font(.system(size: 10)).foregroundStyle(P.hold)
            Text(note).font(T.caption).foregroundStyle(P.ink2).fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
            if dismissable {
                Button("知道了") { state.talkMovedNote = nil }.buttonStyle(LinkButton())
            } else {
                Button("更改") { openSettings() }.buttonStyle(LinkButton())
            }
        }
    }

    var mode:some View {
        let demo = sample != nil
        let names = demo ? [] : state.recipients(includeLive:state.live,forDisplay:true)
        let source = state.captureMode == .screen ? "屏幕":(state.sharedApp ?? "选择应用")
        let share = demo ? "本地预览":state.status != .connected ? "未共享":names.isEmpty ? "仅本机":
            "\(source) → \(names.joined(separator:"、"))"
        let details = demo ? "预览不会操作你的电脑。":Disclosure.indicator(capture:state.captureMode,targetApp:state.sharedApp,
                          recipients:names,active:state.menuBarActivity.isActive,voiceLocal:state.voiceStaysLocal)
        return VStack(alignment:.leading,spacing:10) {
            ModeSegments(mode: Binding(get: { previewChoice ?? state.modeChoice }, set: { choice in
                if demo {
                    previewChoice = choice
                    return
                }
                if choice == .automatic && !state.driveConsent {
                    confirmAutomatic = true
                    return
                }
                state.chooseMode(choice)
            }), driveAllowed: demo || state.driveConsent)
                .disabled(!demo && state.inputPaused)
                .alert("允许模型切换前后台？", isPresented: $confirmAutomatic) {
                    Button("允许并开启自动") {
                        guard !state.inputPaused else { return }
                        state.driveConsent = true
                        state.chooseMode(.automatic)
                    }
                    Button("取消", role: .cancel) {}
                } message: {
                    Text("将开启「允许前台控制」。模型优先在后台操作，需要时会移动真实鼠标并发送键盘输入。连按两次 Esc 可停止。")
                }
                .onChange(of:state.modeChoice) { _,_ in
                    if !demo && state.onboarded && state.status == .off {state.connect()}
                }
            if (previewChoice ?? state.modeChoice) == .automatic {
                Text(demo ? "模型按步骤选择前后台，优先后台" : state.automaticStatus)
                    .font(T.caption).foregroundStyle(P.canopy).fixedSize(horizontal:false,vertical:true)
            }
            HStack(spacing:7) {
                Button {
                    if demo {openSettings()} else {openAccess()}
                } label:{
                    HStack(spacing:5) {
                        Image(systemName:demo ? "eye":"lock.shield").font(.system(size:13,weight:.semibold))
                        Text(share).font(.system(size:12.5,weight:.semibold)).lineLimit(2)
                            .multilineTextAlignment(.leading)
                    }.foregroundStyle(P.canopy).contentShape(Rectangle())
                }.buttonStyle(.plain).help(details).accessibilityLabel(details)
                Spacer(minLength:3)
                Text("实时协作").font(.system(size:13,weight:.medium)).foregroundStyle(P.ink)
                Toggle("",isOn:Binding(get:{state.live},set:{
                    if demo {state.live=$0; state.listening=$0}
                    else {state.setLive($0)}
                })).toggleStyle(SkySwitch()).controlSize(.small).labelsHidden().accessibilityLabel("实时协作")
                    .help(state.liveDetail ?? "将已共享的画面与麦克风持续发送给实时模型")
            }.padding(.horizontal,2)
            if let liveDetail = state.liveDetail {
                Text(liveDetail).font(T.caption).foregroundStyle(P.canopy).fixedSize(horizontal:false,vertical:true)
            }
            if sample == nil && state.supportsRealtimeVisual && state.showRealtimeVisualOption {
                HStack(spacing:7) {
                    Image(systemName:"video.badge.checkmark").font(.system(size:12,weight:.medium)).foregroundStyle(P.canopy)
                    Text("实时视觉控制").font(.system(size:12.5,weight:.medium)).foregroundStyle(P.ink)
                    Spacer(minLength:3)
                    Toggle("",isOn:Binding(get:{state.realtimeVisual},set:{state.setRealtimeVisual($0)}))
                        .toggleStyle(SkySwitch()).controlSize(.small).labelsHidden().accessibilityLabel("实时视觉控制")
                        .help("仅针对单个共享应用开启 30 fps 实时画面闭环操作（连按两次 Esc 可随时急停）")
                    Button {
                        state.disableRealtimeVisualOption()
                    } label: {
                        Image(systemName:"xmark.circle.fill").font(.system(size:12)).foregroundStyle(P.ink3)
                    }.buttonStyle(.plain).help("关闭并隐藏实时视觉控制开关与提示（可在 操作体验 中重新开启）").accessibilityLabel("关闭实时视觉控制")
                }.padding(.horizontal,2)
                if let rvDetail = state.realtimeVisualDetail {
                    HStack(alignment:.top,spacing:6) {
                        Text(rvDetail).font(T.caption).foregroundStyle(P.canopy).fixedSize(horizontal:false,vertical:true)
                        Spacer(minLength:4)
                        if rvDetail.contains("单个共享应用") {
                            Button("去选应用") { demo ? openSettings() : openAccess() }.buttonStyle(LinkButton())
                        }
                        Button("关闭") { state.dismissRealtimeVisualNotice() }.buttonStyle(LinkButton())
                    }
                }
            }
            if !demo && BrainLaunch.provider(named:state.provider).scripted && state.mode != .guide && state.mode != .drive {
                Text("模拟运行").font(T.headline).foregroundStyle(P.canopy)
            }
        }
    }

    /// The latest answer in words: copy it, or type it into the field you were in.
    func answerCard(_ text: String) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader(text: state.answerIsProblem ? "需要处理" : "答复",
                          trailing: AnyView(Button("关闭") { state.answer = nil }.buttonStyle(LinkButton())))
            Text(text).font(T.body).foregroundStyle(P.ink).lineLimit(6).textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
            HStack(spacing: 8) {
                Button("复制") { state.copyAnswer() }.buttonStyle(SecondaryButton())
                if !state.answerIsProblem {  // an error is for reading, never for typing into an app
                    Button("插入") { state.insertAnswer() }.buttonStyle(SecondaryButton())
                        .help("将答复插入之前的输入框")
                } else {
                    Button("复制报告") { state.copyReport() }.buttonStyle(SecondaryButton())
                        .help(DiagnosticReport.contents)
                    if text.contains("实时视觉控制") {
                        Button("去选应用") { sample != nil ? openSettings() : openAccess() }.buttonStyle(SecondaryButton())
                        Button("不再显示") { state.disableRealtimeVisualOption() }.buttonStyle(SecondaryButton())
                    }
                }
                Spacer()
            }
        }
        .padding(10)
        .background(RoundedRectangle(cornerRadius: Theme.Radius.card).fill(insetColor))
    }

    func now(_ t: TaskRecord) -> some View {
        TimelineView(.periodic(from: .now, by: 0.25)) { ctx in
            VStack(alignment: .leading, spacing: 8) {
                ConsoleSection(text:"当前任务")
                VStack(alignment: .leading, spacing: 0) {
                    HStack {
                        Text(t.title).font(T.headline).foregroundStyle(P.ink).lineLimit(1)
                        Spacer()
                        Text(elapsed(t.duration)).font(T.mono.monospacedDigit()).foregroundStyle(P.ink2)
                        Button { if let sample { sample.stop() } else { state.stop() } } label: {
                            HStack(spacing: 4) {
                                RoundedRectangle(cornerRadius: 1.5).fill(P.cutaway).frame(width: 7, height: 7)
                                Text("停止").font(T.label).foregroundStyle(P.ink)
                            }
                            .padding(.horizontal, 7).frame(height: 22)
                            .background(Capsule().fill(P.surface))
                            .overlay(Capsule().stroke(P.hairlineStrong, lineWidth: 0.5))
                        }
                        .buttonStyle(.plain)
                        .accessibilityLabel("停止任务")
                    }
                    .padding(.bottom, t.steps.isEmpty ? 0 : 8)
                    if !t.steps.isEmpty {
                        ConsoleProgress(steps:t.steps).padding(.bottom,8)
                        ZStack(alignment: .topLeading) {
                            Rectangle().fill(P.hairlineStrong).frame(width: 1).padding(.leading, 7.5).padding(.vertical, 8)
                            VStack(alignment: .leading, spacing: 0) {
                                ForEach(t.steps) { s in
                                    stepRow(s, time: ctx.date.timeIntervalSinceReferenceDate)
                                        .transition(.move(edge: .top).combined(with: .opacity))
                                }
                            }
                        }
                    }
                }
                .padding(10)
                .background(RoundedRectangle(cornerRadius: Theme.Radius.card).fill(insetColor))
                .animation(Theme.Motion.soft, value: t.steps)
            }
        }
    }

    func stepRow(_ s: Step, time: Double) -> some View {
        HStack(spacing: 8) {
            StepGlyph(status: s.status, time: time).background(Circle().fill(P.surfaceSunken))
            Text(s.text).font(s.status == .active || s.status == .waiting ? T.headline : T.body)
                .foregroundStyle(s.status == .todo ? P.ink3 : P.ink).lineLimit(1)
            Spacer()
            if s.status == .waiting {
                Text("\(state.countdown) 秒").font(T.mono).foregroundStyle(P.hold)
            }
        }
        .frame(height: 24)
        .accessibilityElement(children: .combine)
        .accessibilityValue("\(s.status.rawValue), \(String(format: "%.1f", s.totalMs / 1000)) seconds")
    }

    var recent:some View {
        VStack(alignment:.leading,spacing:6) {
            HStack {
                ConsoleSection(text:"最近任务")
                Spacer()
                if sample == nil {
                    Button("全部",action:openHistory).buttonStyle(LinkButton())
                }
            }
            ForEach(state.recent) { task in
                HStack(spacing:9) {
                    StepGlyph(status:task.landed ? .done:.failed)
                    Text(task.title).font(.system(size:13,weight:.medium)).foregroundStyle(P.ink)
                        .lineLimit(1).truncationMode(.middle)
                    Spacer()
                    if sample != nil && showHistory {
                        Text(formatDuration(task.duration)).font(T.mono).foregroundStyle(P.canopy)
                    }
                }.frame(height:23).help(task.title+" · "+formatDuration(task.duration))
                    .accessibilityElement(children:.combine)
            }
        }
    }

    func elapsed(_ s: Double) -> String { String(format: "%d:%02d", Int(s) / 60, Int(s) % 60) }
}
