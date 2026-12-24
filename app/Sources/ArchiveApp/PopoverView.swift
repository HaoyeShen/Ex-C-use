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

/// A short panel shows the upper portion of the same artwork as Settings.
/// Reserve enough height for the four glows even when the editor has one line.
/// The native material stays mounted while an opaque reading area expands.
private struct ConsoleBackdrop: View {
    let expanded: Bool
    @Environment(\.colorScheme) private var scheme
    @Environment(\.accessibilityReduceTransparency) private var reduceTransparency
    @Environment(\.colorSchemeContrast) private var contrast

    var body: some View {
        let solid = ConsoleGlass.usesOpaqueSurface(reduceTransparency: reduceTransparency, contrast: contrast)
        let surface = scheme == .dark ? SettingsSurface.night : .light
        let outline = RoundedRectangle(cornerRadius: ConsoleGlass.radius, style: .continuous)
        ZStack {
            if !solid { ConsoleGlass() }
            Color.clear.background(alignment: .top) {
                if contrast == .increased {
                    surface.base
                } else {
                    SettingsBackdrop().frame(minHeight: 260)
                }
            }
            .clipShape(outline.inset(by: solid ? 0 : 1))
            .opacity(solid || expanded ? 1 : surface.dark ? 0.84 : 0.87)
            outline.strokeBorder(LinearGradient(
                colors: [.white.opacity(surface.dark ? 0.36 : 0.95), .white.opacity(0.09),
                         .white.opacity(surface.dark ? 0.18 : 0.65)],
                startPoint: .topLeading, endPoint: .bottomTrailing), lineWidth: 1)
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

/// Menu-bar popover: ask, pick a mode, watch the steps. Width 360.
struct PopoverView: View {
    @Environment(\.colorScheme) private var scheme
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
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
    @ViewState private var askFocused = false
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
        panel.title = "Wingpin"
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
        panel.setAccessibilityLabel(ECUL10n.text("Wingpin 控制台"))
        return panel
    }

    // A transparent title bar can still draw disabled window buttons on top
    // of the logo. Keep the native title bar for dragging and rounded corners.
    static func hideTitlebarButtons(in window: NSWindow) {
        for kind in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] {
            window.standardWindowButton(kind)?.isHidden = true
        }
    }

    var body: some View {
        VStack(spacing: 0) {
            header.padding(.bottom,11).layoutPriority(1)
            if sample == nil && state.inputPaused {
                Button(action:state.allowNewControl) {
                    HStack(spacing:9) {
                        Image(systemName:"pause.circle.fill")
                        Text(ECUL10n.text("已停止")).font(.system(size:14,weight:.semibold))
                        Spacer()
                        Text(ECUL10n.text("允许新操作")).font(.system(size:13,weight:.semibold))
                        Image(systemName:"play.fill").font(.system(size:11))
                    }.foregroundStyle(SettingsPalette.accent).padding(.horizontal,12).frame(height:40)
                        .background { SettingsGlass(radius: 16) }.contentShape(Rectangle())
                }.buttonStyle(PressStyle()).padding(.horizontal,14)
            } else if sample == nil && state.provider == "MCP" && state.activePersonalTaskSpec == nil {
                Button(action:openModels) {
                    HStack(spacing:9) {
                        Image(systemName:"point.3.connected.trianglepath.dotted")
                        Text(ECUL10n.text("由客户端发起")).font(.system(size:14,weight:.semibold))
                        Spacer()
                        Text(ECUL10n.text("选择任务模型")).font(.system(size:13,weight:.medium))
                        Image(systemName:"chevron.right").font(.system(size:12,weight:.medium))
                    }.foregroundStyle(SettingsPalette.accent).padding(.horizontal,12).frame(height:40)
                        .background { SettingsGlass(radius: 16) }.contentShape(Rectangle())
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
        .environment(\.locale, ECUL10n.locale)
        .background { ConsoleBackdrop(expanded: showDetails) }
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
                .animation(reduceMotion ? nil : Theme.Motion.snappy, value: state.current?.id)
                .animation(reduceMotion ? nil : Theme.Motion.snappy, value: state.answer != nil)
        }
    }

    @ViewBuilder private var activity: some View {
        if state.displayedAnswer != nil || state.current != nil || !state.recent.isEmpty {
            VStack(spacing: 10) {
                if let answer = state.displayedAnswer { activityCard { answerCard(answer) } }
                if let task = state.current { activityCard { now(task) } }
                if !state.recent.isEmpty { activityCard { recent } }
            }
            .padding(.horizontal, 14).padding(.bottom, 12)
        }
    }

    private func activityCard<Content: View>(@ViewBuilder _ content: () -> Content) -> some View {
        content()
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(12)
            .background { SettingsGlass() }
    }

    struct Status {
        let title: String
        let tone: WingpinStatusBadge.Tone
        let badgeTitle: String

        init(_ title: String, _ tone: WingpinStatusBadge.Tone, compactEnglish: String? = nil) {
            self.title = title
            self.tone = tone
            // Leave room for all three toolbar controls at 360 pt. VoiceOver
            // and the tooltip keep the full status in either language.
            badgeTitle = ECUL10n.isEnglish ? (compactEnglish ?? title) : title
        }
    }

    var statusText: Status {
        switch state.status {
        case .off: return Status(ECUL10n.text("待机"), .neutral)
        case .connecting: return Status(ECUL10n.text("连接中"), .active)
        case .unreachable: return Status(ECUL10n.text("离线"), .problem)
        case .connected:
            let status = sample != nil ? state.label : state.menuBarActivity.displayLabel
            if !showDetails && state.answerIsProblem && state.answer != nil {
                return Status(ECUL10n.text("需要处理"), .problem, compactEnglish: "Attention")
            }
            if status == .idle && state.session?.isExecuting == true { return Status(ECUL10n.text("执行中"), .active) }
            if state.listening { return Status(ECUL10n.text("聆听中"), .active) }
            switch status {
            case .idle, .done: return Status(status.consoleTitle, .ready)
            case .waiting: return Status(status.consoleTitle, .attention, compactEnglish: "Waiting")
            case .paused: return Status(status.consoleTitle, .attention)
            case .error: return Status(status.consoleTitle, .problem)
            case .listening, .thinking, .working: return Status(status.consoleTitle, .active)
            }
        }
    }

    /// Why the brain is not there, in plain words, with a retry.
    func brainProblem(_ note: String) -> some View {
        let failed: Bool = { if case .unreachable = state.status { return true }; return false }()
        return HStack(alignment: .top, spacing: 8) {
            if failed {
                Image(systemName: "exclamationmark.triangle.fill").font(.system(size: 11)).foregroundStyle(SettingsPalette.danger)
            } else {
                ProgressView().controlSize(.mini)
            }
            Text(note).font(T.callout).foregroundStyle(SettingsPalette.hint).fixedSize(horizontal: false, vertical: true)
                .textSelection(.enabled)
            Spacer(minLength: 0)
            if failed { Button(ECUL10n.text("重试")) { state.connect() }.buttonStyle(LinkButton()) }
        }
        .accessibilityElement(children: .combine)
    }

    func modelOffer(_ offer: ModelChoice.Offer) -> some View {
        HStack(spacing:9) {
            Image(systemName:"cpu").foregroundStyle(SettingsPalette.accent)
            Text(state.provider=="Demo" ? ECUL10n.text("演示模式"):ECUL10n.text("模型待配置")).font(T.headline)
            Spacer()
            Button(ECUL10n.text("设置模型")) {openModels()}.buttonStyle(LinkButton())
        }.padding(10).background { SettingsGlass(radius: 14) }
    }

    var header: some View {
        let status = statusText
        let action = showDetails ? ECUL10n.text("收起详情") : ECUL10n.text("展开详情")
        return HStack(spacing: 6) {
            ConsoleTitle()
            Spacer(minLength: 0)
            Button { showDetails.toggle() } label: {
                WingpinStatusBadge(label: status.badgeTitle, tone: status.tone,
                                   surface: scheme == .dark ? .night : .light, expanded: showDetails)
            }
            .help(status.title + " · " + action)
            .accessibilityLabel(action)
            .accessibilityValue(status.title)
            Button(action: openHistory) { toolbarIcon("clock.arrow.circlepath") }
                .help(ECUL10n.text("历史记录")).accessibilityLabel(ECUL10n.text("历史记录"))
            Button(action: openSettings) { toolbarIcon("gearshape") }
                .help(ECUL10n.text("设置")).accessibilityLabel(ECUL10n.text("设置"))
            Button { state.hideCommandBox() } label: { toolbarIcon("xmark", size: 12.5) }
                .keyboardShortcut("w", modifiers: .command)
                .help(ECUL10n.text("关闭窗口（⌘W），任务会继续运行"))
                .accessibilityLabel(ECUL10n.text("关闭窗口"))
        }
        .buttonStyle(PressStyle(radius: 14))
        .padding(.horizontal, 14).frame(height: 34).padding(.top, 12)
    }

    private func toolbarIcon(_ symbol: String, size: CGFloat = 14) -> some View {
        Image(systemName: symbol).font(.system(size: size, weight: .semibold))
            .frame(width: 28, height: 28)
            .modifier(SettingsButtonSurface(radius: 14, toolbar: true))
    }

    func submit(_ value: String) {
        guard !value.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return }
        if state.draft != value { state.draft = value }
        if let sample { sample.submit() }
        else { state.ask(value) }
    }

    var askField: some View {
        let hint = state.listening ? ECUL10n.text("正在聆听…") :
            (sample == nil && state.provider == "MCP" ? ECUL10n.text("输入任务（自备模型，与 MCP 并行）…") : ECUL10n.text("输入任务…"))
        return HStack(spacing:10) {
            Button {
                if sample != nil {state.listening.toggle()}
                else {state.listening ? state.stopListening():state.startListening()}
            } label: {
                Meter(active: state.listening)
                    .foregroundStyle(state.listening ? .white : SettingsPalette.accent)
                    .frame(width: 31, height: 31)
                    .modifier(SettingsButtonSurface(main: state.listening, radius: 15.5, toolbar: true))
            }
            .buttonStyle(PressStyle(radius: 15.5))
            .accessibilityLabel(state.listening ? ECUL10n.text("停止聆听"):ECUL10n.text("语音输入"))
            .help(ECUL10n.choose("按住 \(state.companion.talk.display) 说话", "Hold \(state.companion.talk.display) to talk"))
            TaskComposer(text: $state.draft, focused: $askFocused, placeholder: hint, submit: submit)
                .frame(maxWidth: .infinity)
                .padding(.trailing, 5)
        }
        .padding(.horizontal, 7).padding(.vertical, 8).frame(minHeight: 47)
        .background { SettingsGlass(radius: 19) }
        .overlay {
            if askFocused {
                RoundedRectangle(cornerRadius: 19, style: .continuous)
                    .strokeBorder(SettingsPalette.accent.opacity(contrast == .increased ? 1 : 0.84),
                                  lineWidth: contrast == .increased ? 2 : 1.25)
                    .allowsHitTesting(false)
                    .accessibilityHidden(true)
            }
        }
        .animation(reduceMotion ? nil : .easeOut(duration: 0.15), value: askFocused)
    }

    func shortcutNotice(_ note: String, dismissable: Bool) -> some View {
        HStack(alignment: .top, spacing: 6) {
            Image(systemName: "keyboard").font(.system(size: 10)).foregroundStyle(SettingsPalette.caution)
            Text(note).font(T.caption).foregroundStyle(SettingsPalette.hint).fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
            if dismissable {
                Button(ECUL10n.text("知道了")) { state.talkMovedNote = nil }.buttonStyle(LinkButton())
            } else {
                Button(ECUL10n.text("更改")) { openSettings() }.buttonStyle(LinkButton())
            }
        }
    }

    var mode:some View {
        let demo = sample != nil
        let names = demo ? [] : state.recipients(includeLive:state.live,forDisplay:true)
        let source = state.captureMode == .screen ? ECUL10n.text("屏幕"):(state.sharedApp ?? ECUL10n.text("选择应用"))
        let share = demo ? ECUL10n.text("本地预览"):state.status != .connected ? ECUL10n.text("未共享"):names.isEmpty ? ECUL10n.text("仅本机"):
            "\(source) → \(names.joined(separator:ECUL10n.choose("、", ", ")))"
        let details = demo ? ECUL10n.text("预览不会操作你的电脑。"):Disclosure.indicator(capture:state.captureMode,targetApp:state.sharedApp,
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
                .wingpinPopup(isPresented: $confirmAutomatic, size: .init(width: 374, height: 228), dialog: true) {
                    WingpinQuestion(title: ECUL10n.text("允许模型切换前后台？"),
                                    message: ECUL10n.text("将开启「允许前台控制」。模型优先在后台操作，需要时会移动真实鼠标并发送键盘输入。连按两次 Esc 可停止。"),
                                    confirm: ECUL10n.text("允许并开启自动"), cancel: { confirmAutomatic = false }) {
                        guard confirmAutomatic, !demo, !state.inputPaused else { return }
                        confirmAutomatic = false
                        state.driveConsent = true
                        state.chooseMode(.automatic)
                    }
                }
                .onChange(of:state.modeChoice) { _,_ in
                    if !demo && state.onboarded && state.status == .off {state.connect()}
                }
            if (previewChoice ?? state.modeChoice) == .automatic {
                Text(demo ? ECUL10n.text("模型按步骤选择前后台，优先后台") : state.automaticStatus)
                    .font(T.caption).foregroundStyle(SettingsPalette.accent).fixedSize(horizontal:false,vertical:true)
            }
            HStack(spacing:7) {
                Button {
                    if demo {openSettings()} else {openAccess()}
                } label:{
                    HStack(spacing:5) {
                        Image(systemName:demo ? "eye":"lock.shield").font(.system(size:13,weight:.semibold))
                        Text(share).font(.system(size:12.5,weight:.semibold)).lineLimit(2)
                            .multilineTextAlignment(.leading)
                    }.foregroundStyle(SettingsPalette.accent).contentShape(Rectangle())
                }.buttonStyle(PressStyle()).help(details).accessibilityLabel(details)
                Spacer(minLength:3)
                Text(ECUL10n.text("实时协作")).font(.system(size:13,weight:.medium)).foregroundStyle(SettingsPalette.ink)
                Toggle("",isOn:Binding(get:{state.live},set:{
                    if demo {state.live=$0; state.listening=$0}
                    else {state.setLive($0)}
                })).toggleStyle(SkySwitch()).controlSize(.small).labelsHidden().accessibilityLabel(ECUL10n.text("实时协作"))
                    .help(state.liveDetail ?? ECUL10n.text("将已共享的画面与麦克风持续发送给实时模型"))
            }.padding(.horizontal,2)
            if let liveDetail = state.liveDetail {
                Text(liveDetail).font(T.caption).foregroundStyle(SettingsPalette.accent).fixedSize(horizontal:false,vertical:true)
            }
            if sample == nil && state.supportsRealtimeVisual && state.showRealtimeVisualOption {
                HStack(spacing:7) {
                    Image(systemName:"video.badge.checkmark").font(.system(size:12,weight:.medium)).foregroundStyle(SettingsPalette.accent)
                    Text(ECUL10n.text("实时视觉控制")).font(.system(size:12.5,weight:.medium)).foregroundStyle(SettingsPalette.ink)
                    Spacer(minLength:3)
                    Toggle("",isOn:Binding(get:{state.realtimeVisual},set:{state.setRealtimeVisual($0)}))
                        .toggleStyle(SkySwitch()).controlSize(.small).labelsHidden().accessibilityLabel(ECUL10n.text("实时视觉控制"))
                        .help(ECUL10n.text("仅针对单个共享应用开启 30 fps 实时画面闭环操作（连按两次 Esc 可随时急停）"))
                    Button {
                        state.disableRealtimeVisualOption()
                    } label: {
                        Image(systemName:"xmark.circle.fill").font(.system(size:12)).foregroundStyle(SettingsPalette.hint)
                    }.buttonStyle(PressStyle()).help(ECUL10n.text("关闭并隐藏实时视觉控制开关与提示（可在 操作体验 中重新开启）")).accessibilityLabel(ECUL10n.text("关闭实时视觉控制"))
                }.padding(.horizontal,2)
                if let rvDetail = state.realtimeVisualDetail {
                    HStack(alignment:.top,spacing:6) {
                        Text(rvDetail).font(T.caption).foregroundStyle(SettingsPalette.accent).fixedSize(horizontal:false,vertical:true)
                        Spacer(minLength:4)
                        if state.realtimeNotice == .missingApp {
                            Button(ECUL10n.text("去选应用")) { demo ? openSettings() : openAccess() }.buttonStyle(LinkButton())
                        }
                        Button(ECUL10n.text("关闭")) { state.dismissRealtimeVisualNotice() }.buttonStyle(LinkButton())
                    }
                }
            }
            if !demo && BrainLaunch.provider(named:state.provider).scripted && state.mode != .guide && state.mode != .drive {
                Text(ECUL10n.text("模拟运行")).font(T.headline).foregroundStyle(SettingsPalette.accent)
            }
        }
    }

    /// The latest answer in words: copy it, or type it into the field you were in.
    func answerCard(_ text: String) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                ConsoleSection(text: state.answerIsProblem ? ECUL10n.text("需要处理") : ECUL10n.text("答复"))
                Spacer()
                Button(ECUL10n.text("关闭")) { state.answer = nil }.buttonStyle(LinkButton())
            }
            Text(text).font(T.body).foregroundStyle(SettingsPalette.ink).lineLimit(6).textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
            HStack(spacing: 8) {
                Button(ECUL10n.text("复制")) { state.copyAnswer() }.buttonStyle(SkyButton())
                if !state.answerIsProblem {  // an error is for reading, never for typing into an app
                    Button(ECUL10n.text("插入")) { state.insertAnswer() }.buttonStyle(SkyButton())
                        .help(ECUL10n.text("将答复插入之前的输入框"))
                } else {
                    Button(ECUL10n.text("复制报告")) { state.copyReport() }.buttonStyle(SkyButton())
                        .help(DiagnosticReport.contents)
                }
                Spacer(minLength: 0)
            }
            if state.answerIsProblem, state.realtimeAnswer != nil {
                HStack(spacing: 8) {
                    if state.realtimeAnswer == .missingApp {
                        Button(ECUL10n.text("去选应用")) { sample != nil ? openSettings() : openAccess() }.buttonStyle(SkyButton())
                    }
                    Button(ECUL10n.text("不再显示")) { state.disableRealtimeVisualOption() }.buttonStyle(SkyButton())
                    Spacer(minLength: 0)
                }
            }
        }
    }

    func now(_ t: TaskRecord) -> some View {
        TimelineView(.periodic(from: .now, by: 0.25)) { ctx in
            VStack(alignment: .leading, spacing: 8) {
                ConsoleSection(text: ECUL10n.text("当前任务"))
                VStack(alignment: .leading, spacing: 0) {
                    HStack {
                        Text(t.title).font(T.headline).foregroundStyle(SettingsPalette.ink).lineLimit(1)
                        Spacer()
                        Text(elapsed(t.duration)).font(T.mono.monospacedDigit()).foregroundStyle(SettingsPalette.hint).fixedSize()
                        Button { if let sample { sample.stop() } else { state.stop() } } label: {
                            HStack(spacing: 4) {
                                RoundedRectangle(cornerRadius: 1.5).fill(SettingsPalette.danger).frame(width: 7, height: 7)
                                Text(ECUL10n.text("停止")).font(T.label)
                            }
                            .padding(.horizontal, 7).frame(height: 22)
                            .modifier(SettingsButtonSurface(danger: true, radius: 11, toolbar: true))
                        }
                        .buttonStyle(PressStyle(radius: 11)).fixedSize()
                        .accessibilityLabel(ECUL10n.text("停止任务"))
                    }
                    .padding(.bottom, t.steps.isEmpty ? 0 : 8)
                    if !t.steps.isEmpty {
                        ConsoleProgress(steps:t.steps).padding(.bottom,8)
                        ZStack(alignment: .topLeading) {
                            Rectangle().fill(SettingsPalette.divider).frame(width: 1).padding(.leading, 7.5).padding(.vertical, 8)
                            VStack(alignment: .leading, spacing: 0) {
                                ForEach(t.steps) { s in
                                    stepRow(s, time: ctx.date.timeIntervalSinceReferenceDate)
                                        .transition(.move(edge: .top).combined(with: .opacity))
                                }
                            }
                        }
                    }
                }
                .animation(reduceMotion ? nil : Theme.Motion.soft, value: t.steps)
            }
        }
    }

    func stepRow(_ s: Step, time: Double) -> some View {
        HStack(spacing: 8) {
            StepGlyph(status: s.status, time: time).background(Circle().fill(scheme == .dark ? paint(0x162440) : .white))
            Text(s.displayText).font(s.status == .active || s.status == .waiting ? T.headline : T.body)
                .foregroundStyle(s.status == .todo ? SettingsPalette.hint : SettingsPalette.ink).lineLimit(1)
            Spacer()
            if s.status == .waiting {
                Text(ECUL10n.choose("\(state.countdown) 秒", "\(state.countdown) s")).font(T.mono).foregroundStyle(SettingsPalette.caution)
            }
        }
        .frame(height: 24)
        .accessibilityElement(children: .combine)
        .accessibilityValue("\(s.status.rawValue), \(String(format: "%.1f", s.totalMs / 1000)) seconds")
    }

    var recent:some View {
        VStack(alignment:.leading,spacing:6) {
            HStack {
                ConsoleSection(text:ECUL10n.text("最近任务"))
                Spacer()
                if sample == nil {
                    Button(ECUL10n.text("全部"),action:openHistory).buttonStyle(LinkButton())
                }
            }
            ForEach(state.recent) { task in
                HStack(spacing:9) {
                    StepGlyph(status:task.landed ? .done:.failed)
                    Text(task.title).font(.system(size:13,weight:.medium)).foregroundStyle(SettingsPalette.ink)
                        .lineLimit(1).truncationMode(.middle)
                    Spacer()
                    if sample != nil && showHistory {
                        Text(formatDuration(task.duration)).font(T.mono).foregroundStyle(SettingsPalette.accent)
                    }
                }.frame(height:23).help(task.title+" · "+formatDuration(task.duration))
                    .accessibilityElement(children:.combine)
            }
        }
    }

    func elapsed(_ s: Double) -> String { String(format: "%d:%02d", Int(s) / 60, Int(s) % 60) }
}
