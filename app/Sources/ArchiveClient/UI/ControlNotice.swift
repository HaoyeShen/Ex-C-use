import AppKit
import SwiftUI
import ArchiveCore

/// This status surface is independent of the decorative pointer.
final class ControlNotice: ObservableObject {
    @Published private(set) var display: CGDirectDisplayID?
    @Published private(set) var expanded = false
    @Published var edge = true
    private(set) var plan = ControlPlan(action:"桌面操作")
    private(set) var destination = ""
    private(set) var phase = "准备中"
    var onStop: (() -> Void)?
    // A control session includes the quiet time between two inputs. Only its
    // owner can signal completion. Never infer it from a lull in the queue.
    private(set) var hasInput = false

    static func shouldShow(_ command: Command, mode: InputMode) -> Bool {
        (mode == .drive || mode == .background) && !command.isGuideSafe
    }

    func begin(on id: CGDirectDisplayID, activity: ControlPlan?, target: String, preparing: Bool = false) {
        if !preparing { hasInput = true }
        let current = activity ?? ControlPlan(action:"桌面操作")
        if expanded, plan != current || target != destination { objectWillChange.send() }
        if plan != current { plan = current }
        if target != destination { destination = target }
        setPhase(preparing ? "准备中" : "执行中")
        if display != id { display = id }
    }

    func setPhase(_ text: String) {
        if phase != text {
            if expanded { objectWillChange.send() }
            phase = text
        }
    }

    func toggle() {
        guard display != nil else { return }
        expanded.toggle()
    }

    func waiting() {
        guard display != nil else { return }
        if hasInput { setPhase("等待下一步") }
        else { stop() }
    }

    func blocked() {
        if hasInput { setPhase("已拦截") }
        else { stop() }
    }

    /// App-only capture can change displays independently of new commands.
    func follow(_ id: CGDirectDisplayID) {
        if display != nil, display != id { display = id }
    }

    func stop() {
        hasInput = false
        if display != nil { display = nil }
        if expanded { expanded = false }
        plan = ControlPlan(action:"桌面操作")
        destination = ""
        phase = "准备中"
    }

    // Fixed geometry means no SwiftUI layout measurement on the input path.
    // Only the chevron and Stop take clicks. All surrounding pixels pass through.
    func controls(screen: CGRect, top: CGFloat) -> [CGRect] {
        guard display != nil else { return [] }
        let y = screen.minY + top + 9
        let right = screen.midX + ControlBanner.width(expanded) / 2
        var zones = [CGRect(x:right-42,y:y+2,width:40,height:38)]
        if expanded { zones.append(CGRect(x:right-79,y:y+49,width:67,height:32)) }
        return zones
    }
}

public struct ControlBanner: View {
    public static let title = "ECU正在控制您的电脑"
    public static func width(_ expanded: Bool) -> CGFloat { expanded ? 330 : 250 }
    private let fixedPhase: Double?
    private let expanded: Bool
    private let plan: ControlPlan
    private let target: String
    private let status: String
    private let toggle: () -> Void
    private let stop: () -> Void
    private let navy = Color(nsColor: NSColor(hex: 0x10365E))
    private let blue = Color(nsColor: NSColor(hex: 0x0069CE))
    private let sky = Color(nsColor: NSColor(hex: 0x66DEFF))

    public init(phase: Double? = nil, expanded: Bool = false,
                plan: ControlPlan = ControlPlan(action:"桌面操作"), target: String = "",
                status: String = "执行中", toggle: @escaping () -> Void = {}, stop: @escaping () -> Void = {}) {
        self.fixedPhase = phase
        self.expanded = expanded
        self.plan = plan
        self.target = target
        self.status = status
        self.toggle = toggle
        self.stop = stop
    }

    private func signal(_ phase: Double) -> some View {
        ZStack {
            Circle().fill(blue.opacity(0.15)).frame(width:14,height:14).scaleEffect(0.82 + 0.26 * phase)
            Circle().fill(blue).frame(width:6.5,height:6.5)
        }.frame(width:18,height:18)
    }

    private var header: some View {
        HStack(spacing: 0) {
            ZStack {
                Circle().fill(Color(nsColor: NSColor(hex: 0xDEF5FF)))
                AzurePointer(state:.working,micLevel:0).frame(width:36,height:36).scaleEffect(0.69)
            }.frame(width:28,height:28).padding(.leading,7).padding(.trailing,8)
                .accessibilityHidden(true)
            (Text("ECU").foregroundColor(blue).font(.custom("AvenirNext-HeavyItalic",size:16))
              + Text("正在控制您的电脑").foregroundColor(navy).font(.system(size:14,weight:.bold)))
                .lineLimit(1).fixedSize().accessibilityLabel(Self.title)
            Spacer(minLength:2)
            if let fixedPhase { signal(fixedPhase) }
            else if Theme.Motion.reduce { signal(1) }
            else {
                TimelineView(.animation(minimumInterval:1/18)) { tick in
                    signal(0.5 + 0.5 * sin(tick.date.timeIntervalSinceReferenceDate * 4.8))
                }
            }
            Button(action:toggle) {
                Image(systemName:"chevron.down").font(.system(size:12,weight:.heavy)).foregroundStyle(blue)
                    .rotationEffect(.degrees(expanded ? 180:0))
                    .frame(width:40,height:38).contentShape(Rectangle())
            }.buttonStyle(.plain).padding(.trailing,2)
                .accessibilityLabel(expanded ? "收起操作计划":"展开操作计划")
        }.frame(height:42)
    }

    private var details: some View {
        VStack(alignment:.leading,spacing:0) {
            HStack(spacing:7) {
                Text(plan.client ?? "ECU").lineLimit(1)
                Image(systemName:"arrow.right").font(.system(size:11,weight:.bold))
                Text(target.isEmpty ? "共享画面" : target).lineLimit(1)
                Spacer(minLength:4)
                Button(action:stop) {
                    HStack(spacing:5) {
                        Image(systemName:"stop.fill").font(.system(size:9,weight:.heavy))
                        Text("停止")
                    }.font(.system(size:12,weight:.bold))
                        .foregroundStyle(Color(nsColor:NSColor(hex:0xCE2444)))
                        .frame(width:67,height:28)
                        .background(Color(nsColor:NSColor(hex:0xFFECF1)),in:Capsule()).contentShape(Capsule())
                }.buttonStyle(.plain).accessibilityLabel("立即停止控制")
            }.font(.system(size:13,weight:.bold)).foregroundStyle(blue).frame(height:32)
            Text(plan.intent ?? plan.action)
                .font(.system(size:16,weight:.bold)).foregroundStyle(navy)
                .lineLimit(2).frame(maxWidth:.infinity,minHeight:40,alignment:.leading)
                .padding(.vertical,3)
            HStack(spacing:7) {
                Text(status).foregroundStyle(blue)
                if plan.intent != nil {
                    Text(plan.action).foregroundStyle(navy).lineLimit(1)
                }
                Spacer(minLength:1)
                if plan.total > 1 {
                    Text("\(plan.index) / \(plan.total)").monospacedDigit().foregroundStyle(blue)
                }
            }.font(.system(size:13,weight:.semibold)).frame(height:21)
            if let next = plan.next {
                HStack(spacing:7) {
                    Image(systemName:"arrow.turn.down.right").foregroundStyle(blue)
                    Text("接下来  " + next).lineLimit(1).foregroundStyle(navy)
                }.font(.system(size:12,weight:.medium)).frame(height:22)
            }
        }.padding(.leading,17).padding(.trailing,12).padding(.top,7).padding(.bottom,14)
            .overlay(alignment:.top) { Rectangle().fill(sky.opacity(0.33)).frame(height:1).padding(.horizontal,14) }
    }

    public var body: some View {
        VStack(spacing:0) {
            header
            if expanded {
                details.transition(.opacity)
            }
        }.frame(width:Self.width(expanded))
            .background {
                RoundedRectangle(cornerRadius:21,style:.continuous).fill(.white)
                    .shadow(color:navy.opacity(0.20),radius:8,y:3)
            }
            .overlay(RoundedRectangle(cornerRadius:21,style:.continuous).strokeBorder(sky.opacity(0.84),lineWidth:1.2))
            .animation(Theme.Motion.reduce ? nil : .spring(duration:0.22,bounce:0.12),value:expanded)
    }
}

struct ControlNoticeLayer: View {
    @ObservedObject var notice: ControlNotice
    let screenID: CGDirectDisplayID
    let top: CGFloat
    var body: some View {
        // Lay out the static header when the panel is created. No animation,
        // click target, accessibility element or task content while idle.
        let active = notice.display == screenID
        ZStack(alignment:.top) {
            if notice.edge {
                ControlEdge(animate:active).allowsHitTesting(false).accessibilityHidden(true)
                    .opacity(active ? 1 : 0)
            }
            ControlBanner(phase:active ? nil : 0, expanded:active && notice.expanded,
                          plan:active ? notice.plan : ControlPlan(action:""),
                          target:active ? notice.destination : "", status:active ? notice.phase : "",
                          toggle:notice.toggle,stop:{notice.onStop?()})
                .padding(.top,top + 9)
                .opacity(active ? 1 : 0)
                .offset(y:active || Theme.Motion.reduce ? 0 : -12)
                .allowsHitTesting(active)
                .accessibilityHidden(!active)
        }
        .frame(maxWidth:.infinity, maxHeight:.infinity, alignment:.top)
        .animation(Theme.Motion.reduce ? nil : .easeOut(duration:0.16),value:notice.display)
    }
}
