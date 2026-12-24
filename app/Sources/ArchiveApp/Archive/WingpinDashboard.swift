import ArchiveClient
import ArchiveCore
import SwiftUI

struct DashboardGrants: Equatable {
    let accessibility: Bool
    let recording: Bool
    var count: Int { (accessibility ? 1 : 0) + (recording ? 1 : 0) }

    init(_ permissions: InputReadiness.Permissions? = nil) {
        accessibility = permissions?.accessibility ?? false
        recording = permissions?.screenRecordingWorks ?? false
    }
}

struct DashboardStatus: View {
    @ObservedObject var state: AppState
    let surface: SettingsSurface
    let preview: Bool

    private var status: (String, WingpinStatusBadge.Tone) {
        if preview { return (ECUL10n.text("本地预览"), .neutral) }
        switch state.status {
        case .off: return (ECUL10n.text("待连接"), .neutral)
        case .connecting: return (ECUL10n.text("连接中"), .active)
        case .unreachable: return (ECUL10n.text("离线"), .problem)
        case .connected:
            if state.inputPaused { return (ECUL10n.text("已暂停"), .attention) }
            let label = state.menuBarActivity.displayLabel
            switch label {
            case .paused, .waiting: return (label.consoleTitle, .attention)
            case .error: return (label.consoleTitle, .problem)
            case .working, .thinking, .listening: return (label.consoleTitle, .active)
            case .idle, .done: return (ECUL10n.text("已连接"), .ready)
            }
        }
    }

    var body: some View {
        let value = status
        WingpinStatusBadge(label: value.0, tone: value.1, surface: surface)
    }
}

/// Stop revokes input and cancels work. It does not end screen capture.
/// A privacy hold must never show the user-stop latch's resume action.
enum DashboardAction: Equatable {
    case pickApp, settings, pause, stop, resume

    @MainActor static func current(_ state: AppState) -> Self {
        if state.inputPaused { return .resume }
        if state.current != nil || state.live || state.realtimeVisual ||
            state.session?.isExecuting == true || !state.pendingText.isEmpty {
            return .stop
        }
        if state.captureMode == .app && state.sharedApp == nil { return .pickApp }
        guard state.status == .connected, state.label != .paused else { return .settings }
        return .pause
    }

    var title: String {
        switch self {
        case .pickApp: return ECUL10n.choose("选择共享应用", "Choose an app")
        case .settings: return ECUL10n.choose("管理共享范围", "Manage sharing")
        case .pause: return ECUL10n.choose("暂停操控", "Pause control")
        case .stop: return ECUL10n.choose("停止操作", "Stop activity")
        case .resume: return ECUL10n.text("允许新操作")
        }
    }

    var icon: String {
        switch self {
        case .pickApp, .settings: return "macwindow"
        case .pause: return "pause.fill"
        case .stop: return "stop.fill"
        case .resume: return "play.fill"
        }
    }

    var hint: String {
        switch self {
        case .pickApp, .settings: return ECUL10n.text("共享范围")
        case .pause, .stop:
            return ECUL10n.choose("停止当前操作，保留画面共享。", "Stop control. Screen sharing stays on.")
        case .resume:
            return ECUL10n.choose("仅允许新操作，不重放已停止的任务。", "Allow new actions without replaying stopped tasks.")
        }
    }
}

/// The last seven local calendar days, oldest first. Derive counts from
/// start dates only. Text, step descriptions and window titles stay out.
struct DashboardWeek: Equatable {
    private(set) var counts = Array(repeating: 0, count: 7)
    var today: Int { counts.last ?? 0 }

    init(_ tasks: [TaskRecord], now: Date = Date(), calendar: Calendar = .autoupdatingCurrent) {
        let today = calendar.startOfDay(for: now)
        for task in tasks {
            let day = calendar.startOfDay(for: task.started)
            if let delta = calendar.dateComponents([.day], from: day, to: today).day,
               counts.indices.contains(delta) {
                counts[6 - delta] += 1
            }
        }
    }
}

private struct DashboardTile<Content: View>: View {
    let page: ArchivePage
    let show: (ArchivePage) -> Void
    @ViewBuilder var content: () -> Content
    @Environment(\.colorScheme) private var appearance
    @SwiftUI.State private var hovered = false

    var body: some View {
        Button { show(page) } label: {
            content()
                .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .leading)
                .padding(.horizontal, 16).padding(.vertical, 14)
                .contentShape(RoundedRectangle(cornerRadius: 17, style: .continuous))
        }
        .buttonStyle(SettingsRowStyle(surface: appearance == .dark ? .night : .light, hovered: hovered, radius: 17))
        .onHover { hovered = $0 }
        .accessibilityHint(ECUL10n.text("打开详情"))
        .accessibilityIdentifier("dashboard." + String(describing: page))
    }
}

struct WingpinDashboard: View {
    @ObservedObject var state: AppState
    @ObservedObject var links: HarnessInventory
    let grants: DashboardGrants
    let preview: Bool
    let provider: String
    let show: (ArchivePage) -> Void

    @SwiftUI.State private var overScope = false
    @SwiftUI.State private var resumeBlocked = false
    @SwiftUI.State private var day = Date()

    var body: some View {
        VStack(spacing: 10) {
            HStack(spacing: 10) {
                scope.frame(width: 248)
                VStack(spacing: 10) {
                    connections
                    HStack(spacing: 10) {
                        permissions.frame(width: 181)
                        model
                    }
                }
            }
            HStack(spacing: 10) {
                history.frame(width: 348)
                controls
            }.frame(height: 104)
        }
        .padding(.horizontal, 14).padding(.bottom, 14)
        .onReceive(NotificationCenter.default.publisher(for: .NSCalendarDayChanged)) { _ in day = Date() }
    }

    private func title(_ text: String) -> some View {
        Text(text).font(.system(size: 18, weight: .semibold))
            .lineLimit(1).minimumScaleFactor(0.86)
    }

    private func chip(_ text: String) -> some View {
        Text(text).font(.system(size: 13, weight: .semibold)).lineLimit(1)
            .padding(.horizontal, 9).frame(height: 24)
            .background(SettingsPalette.selection, in: RoundedRectangle(cornerRadius: 8, style: .continuous))
    }

    private var scope: some View {
        let appOnly = state.captureMode == .app
        let target = appOnly ? state.sharedApp ?? ECUL10n.choose("未选择应用", "No app selected") :
                               ECUL10n.choose("整个屏幕", "Entire screen")
        let action = DashboardAction.current(state)
        return VStack(spacing: 12) {
            // Separate siblings keep a click on the action from opening settings.
            Button { show(.access) } label: {
                VStack(alignment: .leading, spacing: 0) {
                    HStack {
                        title(ECUL10n.text("共享范围"))
                        Spacer(minLength: 4)
                        chip(state.modeChoice.title).foregroundStyle(SettingsPalette.accent)
                    }
                    SharedFrameTile(preview: state.sharedFramePreview, target: target,
                                    appOnly: appOnly, available: state.previewAllowed)
                        .padding(.top, 8)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .leading)
                .contentShape(Rectangle())
            }
            .buttonStyle(PressStyle(radius: 12))
            .onHover { overScope = $0 }
            .accessibilityIdentifier("dashboard.scope")
            .accessibilityHint(ECUL10n.text("打开详情"))
            .help(target + " · " + ECUL10n.text("共享范围"))

            Button {
                // A stop, reconnect or privacy hold during the click may have
                // changed the meaning of this button. Never run the new action.
                guard DashboardAction.current(state) == action else { return }
                switch action {
                case .pickApp, .settings: show(.access)
                case .pause, .stop:
                    // Ignore the second half of a double-click on Stop. It
                    // must never resume input at the same screen position.
                    resumeBlocked = true
                    if action == .pause { state.pauseControl() } else { state.stop() }
                case .resume:
                    guard !resumeBlocked else { return }
                    state.allowNewControl()
                }
            } label: {
                Label(action.title, systemImage: action.icon)
                    .frame(maxWidth: .infinity, minHeight: 36).contentShape(Rectangle())
            }
            .buttonStyle(SkyButton(main: action != .stop, danger: action == .stop))
            .disabled(preview || (action == .resume && resumeBlocked))
            .accessibilityIdentifier("dashboard.primary")
            .accessibilityHint(action.hint).help(action.hint)
            .id(action)
        }
        .task(id: resumeBlocked) {
            guard resumeBlocked else { return }
            do {
                try await Task.sleep(for: .seconds(NSEvent.doubleClickInterval))
                resumeBlocked = false
            } catch {}
        }
        .padding(.horizontal, 16).padding(.top, 12).padding(.bottom, 16)
        .background {
            SettingsGlass(radius: 17, row: true, over: overScope)
                .modifier(InteractiveSettingsGlass(radius: 17))
        }
    }

    private var connections: some View {
        let clients = links.clients
        let loaded = clients.filter(\.running)
        let count = links.scanFailed ? ECUL10n.choose("扫描失败", "Scan failed") :
            ECUL10n.choose("已加载 \(loaded.count) 个", "\(loaded.count) loaded")
        let summary: String
        if links.scanFailed {
            summary = ECUL10n.choose("查看接入状态", "Check connections")
        } else if let first = loaded.first {
            summary = first.title + (loaded.count > 1 ? "  +\(loaded.count - 1)" : "")
        } else {
            summary = clients.contains(where: \.installed) ? ECUL10n.text("待重载") :
                ECUL10n.choose("接入客户端", "Connect a client")
        }
        return DashboardTile(page: .connections, show: show) {
            VStack(spacing: 0) {
                HStack {
                    title(ArchivePage.connections.title)
                    Spacer()
                    Text(count).font(.system(size: 14, weight: .medium))
                        .foregroundStyle(links.scanFailed ? SettingsPalette.caution : SettingsPalette.hint)
                }
                Spacer(minLength: 6)
                HStack(spacing: 9) {
                    chip("MCP")
                    Line().stroke(SettingsPalette.accent.opacity(0.42), style: StrokeStyle(lineWidth: 1.2, dash: [3, 3]))
                        .frame(minWidth: 18, maxWidth: .infinity, maxHeight: 2)
                        .accessibilityHidden(true)
                    if !loaded.isEmpty && !links.scanFailed {
                        Circle().fill(SettingsPalette.positive).frame(width: 8, height: 8).accessibilityHidden(true)
                    }
                    Text(verbatim: summary).font(.system(size: 15, weight: .medium))
                        .lineLimit(1).truncationMode(.middle).layoutPriority(1)
                }
            }
        }
    }

    private struct Line: Shape {
        func path(in rect: CGRect) -> Path {
            Path { path in
                path.move(to: CGPoint(x: rect.minX, y: rect.midY))
                path.addLine(to: CGPoint(x: rect.maxX, y: rect.midY))
            }
        }
    }

    private func grant(_ label: String, _ enabled: Bool) -> some View {
        HStack(spacing: 5) {
            Image(systemName: enabled ? "checkmark.circle.fill" : "exclamationmark.circle")
                .foregroundStyle(enabled ? SettingsPalette.positive : SettingsPalette.caution)
                .accessibilityHidden(true)
            Text(label).foregroundStyle(SettingsPalette.hint)
                .lineLimit(1).minimumScaleFactor(0.86)
        }
        .font(.system(size: 12, weight: .medium))
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(label)
        .accessibilityValue(enabled ? ECUL10n.text("已允许") : ECUL10n.choose("待授权", "Not granted"))
    }

    private var permissions: some View {
        DashboardTile(page: .access, show: show) {
            VStack(alignment: .leading, spacing: 0) {
                HStack {
                    title(ArchivePage.access.title)
                    Spacer(minLength: 4)
                    Text("\(grants.count)/2").font(.system(size: 14, weight: .semibold)).monospacedDigit()
                        .foregroundStyle(grants.count == 2 ? SettingsPalette.positive : SettingsPalette.caution)
                }
                Spacer(minLength: 4)
                ViewThatFits(in: .horizontal) {
                    HStack(spacing: 11) { grantLabels }.fixedSize()
                    VStack(alignment: .leading, spacing: 4) { grantLabels }
                }
            }
        }
    }

    @ViewBuilder private var grantLabels: some View {
        grant(ECUL10n.text("辅助功能"), grants.accessibility)
        grant(ECUL10n.text("屏幕录制"), grants.recording)
    }

    private var model: some View {
        let external = state.provider == "MCP"
        let name = external ? ECUL10n.choose("由客户端选择", "Client managed") :
            state.model.isEmpty ? ECUL10n.choose("默认模型", "Default model") : state.model
        let source = external ? "MCP" : provider
        return DashboardTile(page: .model, show: show) {
            VStack(alignment: .leading, spacing: 0) {
                title(ArchivePage.model.title)
                Spacer(minLength: 4)
                Text(verbatim: source).font(.system(size: 13, weight: .medium))
                    .foregroundStyle(SettingsPalette.hint).lineLimit(1)
                Text(verbatim: name).font(.system(size: 15, weight: .semibold))
                    .lineLimit(1).minimumScaleFactor(0.87).truncationMode(.middle).padding(.top, 2)
            }
        }.help(source + " · " + name)
    }

    private var history: some View {
        let week = DashboardWeek(state.tasks, now: day)
        let peak = CGFloat(max(1, week.counts.max() ?? 0))
        return DashboardTile(page: .history, show: show) {
            HStack(spacing: 10) {
                VStack(alignment: .leading, spacing: 7) {
                    title(ArchivePage.history.title)
                    Text(ECUL10n.choose("今日 \(week.today) 次", "Today: \(week.today)"))
                        .foregroundStyle(SettingsPalette.hint).font(.system(size: 14))
                }
                Spacer(minLength: 0)
                HStack(alignment: .bottom, spacing: 6) {
                    ForEach(week.counts.indices, id: \.self) { index in
                        let count = CGFloat(week.counts[index])
                        let fill = index == 6 ? SettingsPalette.accent : SettingsPalette.accent.opacity(0.32)
                        RoundedRectangle(cornerRadius: 3.8, style: .continuous)
                            .fill(count > 0 ? fill : SettingsPalette.divider)
                            .frame(width: 10, height: count > 0 ? 6 + count / peak * 34 : 3)
                    }
                }
                .frame(height: 40, alignment: .bottom)
                .accessibilityHidden(true)
            }
        }
        .help(ECUL10n.choose("近 7 天的任务数，最右是今天。", "Tasks over seven days, ending today."))
    }

    private var controls: some View {
        // Esc twice is available even when a custom hotkey is already taken.
        let shortcut = state.shortcutNote == nil ? state.companion.stop?.display : nil
        return DashboardTile(page: .controls, show: show) {
            HStack(spacing: 8) {
                VStack(alignment: .leading, spacing: 7) {
                    title(ArchivePage.controls.title)
                    Text(ECUL10n.text("快速停止"))
                        .foregroundStyle(SettingsPalette.hint).font(.system(size: 14))
                }
                Spacer(minLength: 0)
                chip(shortcut ?? "Esc × 2")
            }
        }
        .help(ECUL10n.text("连按两次 Esc 可停止"))
    }
}
