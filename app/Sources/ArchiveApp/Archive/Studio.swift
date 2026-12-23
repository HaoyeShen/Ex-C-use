import ArchiveCore
import AppKit
import SwiftUI
import ArchiveClient

extension BuddyState {
    var titleCN: String {
        switch self {
        case .working:return ECUL10n.text("常态")
        case .thinking:return ECUL10n.text("思考")
        case .listening:return ECUL10n.text("聆听")
        case .waiting:return ECUL10n.text("确认")
        case .idle:return ECUL10n.text("静止")
        case .paused:return ECUL10n.text("暂停")
        case .done:return ECUL10n.text("完成")
        case .error:return ECUL10n.text("异常")
        }
    }
}

/// Visual-only feedback. A normal SwiftUI Button still owns cancellation,
/// keyboard activation, VoiceOver and the original hit region.
struct ConsolePressFeedback: ViewModifier {
    let isPressed: Bool
    var radius: CGFloat = 10
    var tint: Color = Color(red: 0.03, green: 0.60, blue: 0.99)
    @Environment(\.isEnabled) private var enabled
    @Environment(\.accessibilityReduceMotion) private var reduce
    @Environment(\.colorSchemeContrast) private var contrast

    func body(content: Content) -> some View {
        let down = enabled && isPressed
        let shape = RoundedRectangle(cornerRadius: radius, style: .continuous)
        let animated = enabled && !reduce
        content
            .overlay {
                ZStack {
                    shape.fill(tint.opacity(down ? 0.14 : 0))
                    shape.strokeBorder(tint.opacity(down ? 0.82 : 0),
                                       lineWidth: contrast == .increased ? 2 : 1)
                    if animated {
                        Capsule()
                            .strokeBorder(tint, lineWidth: 1.6)
                            .scaleEffect(down ? 0.38 : 1.10)
                            .opacity(down ? 0.54 : 0)
                            .animation(down ? nil : .easeOut(duration: 0.23), value: down)
                    }
                }
                .clipShape(shape)
                .allowsHitTesting(false)
                .accessibilityHidden(true)
            }
            .scaleEffect(animated && down ? 0.967 : 1)
            .animation(animated ? (down ? .easeOut(duration: 0.065) : .snappy(duration: 0.21)) : nil, value: down)
    }
}

struct PressStyle: ButtonStyle {
    var radius: CGFloat = 10
    func makeBody(configuration: Configuration) -> some View {
        configuration.label.modifier(ConsolePressFeedback(isPressed: configuration.isPressed, radius: radius))
    }
}

struct FlightMark: View {
    var body: some View {
        HStack(spacing:4) {
            ArchiveEmblem().frame(width:45,height:45)
            WingpinWordmark(size: 25).environment(\.colorScheme, .dark)
                .foregroundStyle(.white)
        }
    }
}

struct AirControl<Label:View>: View {
    let help:String
    let action:()->Void
    @ViewBuilder var label:()->Label
    var body:some View {
        Button(action:action) {
            label().font(.system(size:13,weight:.bold)).foregroundStyle(.white)
                .frame(minWidth:32,minHeight:32)
                .padding(.horizontal,4)
                .background(paint(0x091D41,alpha:0.68),in:Capsule())
                .overlay(Capsule().stroke(Color.white.opacity(0.32),lineWidth:0.8))
                .contentShape(Capsule())
        }.buttonStyle(PressStyle()).help(help).accessibilityLabel(help)
    }
}

struct Playground: View {
    var state:BuddyState
    var level:SparkLevel
    var still:Double?
    var tail=true
    @LocalState private var dark = true
    @LocalState private var demo = Demo()
    @LocalState private var scale = 2.0
    @Environment(\.accessibilityReduceMotion) private var reduced
    private var playing:Bool {demo.point == nil && !reduced}

    var body:some View {
        ZStack {
            Sky(dark:dark)
            if let still {
                AnimatedArt(frame:Demo.replay(still,reduced:false),state:state,level:level,scale:scale,tail:tail)
            } else {
                TimelineView(.animation(minimumInterval:1.0/120,paused:false)) { _ in
                    AnimatedArt(frame:demo.frame(BuddyModel.now,reduced:reduced),state:state,level:level,scale:scale,tail:tail)
                }
                TargetArea { p in
                    demo.press(p,now:BuddyModel.now,reduced:reduced)
                } slide: { p in
                    demo.slide(p,now:BuddyModel.now,reduced:reduced)
                }.accessibilityLabel(ECUL10n.text("在这里点击或按住滑动"))
            }
            VStack(alignment:.leading,spacing:0) {
                HStack(spacing:8) {
                    FlightMark().shadow(color:.black.opacity(0.16),radius:4,y:2)
                    Spacer()
                    AirControl(help:dark ? ECUL10n.text("切到白天") : ECUL10n.text("切到夜景"),action:{ dark.toggle() }) {
                        Image(systemName:dark ? "sun.max.fill":"moon.stars.fill")
                    }
                }.padding(.top,41)
                Spacer()
                HStack(spacing:8) {
                    AirControl(help:ECUL10n.text("连续点击"),action:{demo=Demo()}) {
                        HStack(spacing:6) {
                            Image(systemName:"cursorarrow.click.2").font(.system(size:15,weight:.semibold)).foregroundStyle(aqua)
                            Text(ECUL10n.text("连点演示"))
                        }.padding(.horizontal,9)
                    }
                    Spacer()
                    AirControl(help:ECUL10n.text("切换预览倍率"),action:{scale = scale == 2 ? 1:2}) {
                        Text(scale == 2 ? "2×":"1×").monospacedDigit()
                    }
                    AirControl(help:playing ? ECUL10n.text("暂停演示"):ECUL10n.text("重播演示"),action:{
                        if playing { demo.stop(BuddyModel.now,reduced:reduced) }
                        else if reduced {demo.press(Demo.home,now:BuddyModel.now,reduced:true)}
                        else { demo=Demo() }
                    }) {
                        HStack(spacing:5) {
                            Image(systemName:playing ? "pause.fill":"arrow.clockwise").font(.system(size:11,weight:.bold))
                            Text(playing ? ECUL10n.text("暂停"):ECUL10n.text("重播"))
                        }.padding(.horizontal,9)
                    }
                }.padding(.bottom,24)
            }
            .padding(.horizontal,26)
        }
        .frame(width:Metrics.canvas.width,height:Metrics.canvas.height)
        .clipped()
    }
}

struct StateChoice:View {
    let option:BuddyState
    let active:Bool
    var pick:()->Void
    var body:some View {
        Button(action:pick) {
            VStack(spacing:6) {
                BuddyView(state:option,micLevel:0.68,time:0.55,breath:0.5)
                    .offset(x:-1,y:-1)
                Text(option.titleCN).font(.system(size:12,weight: active ? .bold:.medium))
                    .foregroundStyle(active ? accent:secondary)
            }
            .frame(width:62,height:75)
            .background(active ? paint(0xE1F5FF):paint(0xF2F6FA),in:RoundedRectangle(cornerRadius:9))
            .overlay(RoundedRectangle(cornerRadius:9).stroke(active ? paint(0x079FFF):.clear,lineWidth:1.5))
            .contentShape(Rectangle())
        }.buttonStyle(PressStyle())
        .accessibilityLabel(ECUL10n.choose("预览\(option.titleCN)状态", "Preview \(option.titleCN)"))
        .accessibilityAddTraits(active ? .isSelected:[])
    }
}

struct Studio: View {
    @ObservedObject var swap:SwapModel
    var still:Double? = nil
    @LocalState private var state = BuddyState.working
    @ObservedObject private var prefs:AppState
    var level:SparkLevel { prefs.sparkLevel }
    init(swap:SwapModel,still:Double?=nil) {
        self.swap=swap
        self.still=still
        self.prefs=swap.inside ? AppState.shared:swap.sample.model
    }
    private let rows:[[BuddyState]] = [[.working,.listening,.paused,.done]]
    private var effectPicker:some View {
        HStack(spacing:3) {
            ForEach(SparkLevel.allCases,id:\.self) { option in
                let current = level == option
                Button(action:{prefs.sparkLevel=option}) {
                    Text(option == .full ? ECUL10n.text("光环与碎光") : (option == .subtle ? ECUL10n.text("轻量"):ECUL10n.text("关闭")))
                        .font(.system(size:13,weight:current ? .bold:.medium))
                        .foregroundStyle(current ? .white:secondary)
                        .frame(maxWidth:.infinity,minHeight:30)
                        .background(current ? paint(0x127BD9):.clear,in:RoundedRectangle(cornerRadius:7))
                        .contentShape(Rectangle())
                }.buttonStyle(PressStyle()).accessibilityAddTraits(current ? .isSelected:[])
            }
        }.padding(3).background(paint(0xEDF3F8),in:RoundedRectangle(cornerRadius:9))
    }

    @ViewBuilder private var apply:some View {
        if !swap.inside {
            HStack {
                Toggle(ECUL10n.text("接入 Codex"),isOn:$swap.connect)
                    .toggleStyle(.checkbox).font(.system(size:13,weight:.semibold)).foregroundStyle(ink)
                    .help(ECUL10n.text("在已有的 Codex 配置中新增 ex_c_use，保留原有连接。重启 Codex 后可用。"))
                    .disabled(swap.busy)
                Spacer()
                Button(ECUL10n.text("直接运行")) { swap.openHere() }
                    .font(.system(size:13,weight:.semibold)).foregroundStyle(accent)
                    .buttonStyle(PressStyle()).disabled(swap.busy)
                    .help(ECUL10n.text("从当前目录启动，不安装或更改 Codex 配置"))
            }
        }
        Button(action:{swap.change()}) {
            ZStack {
                Slant(cut:12).fill(paint(0x76DBFF))
                HStack(spacing:9) {
                    Image(systemName:swap.busy ? "clock" : (swap.installed ? "arrow.up.forward":"arrow.down.to.line"))
                        .font(.system(size:15,weight:.bold))
                    Text(swap.busy ? ECUL10n.text("正在安装…") : (swap.inside ? ECUL10n.text("关闭预览") : swap.installed ? ECUL10n.text("打开应用") : ECUL10n.text("安装并打开")))
                        .font(.system(size:17,weight:.heavy))
                }.foregroundStyle(ink)
            }.frame(height:46).contentShape(Slant(cut:12))
        }.buttonStyle(PressStyle()).disabled(swap.busy)
        if let note = swap.message {
            Text(note).font(.system(size:13,weight:.medium))
                .lineLimit(3).minimumScaleFactor(0.88)
                .foregroundStyle(swap.failed ? paint(0xB32044) : secondary)
                .multilineTextAlignment(.center).frame(maxWidth:.infinity)
        }
    }
    private var sidebar:some View {
        VStack(alignment:.leading,spacing:0) {
            HStack(alignment:.center,spacing:8) {
                Text(ECUL10n.text("蔚蓝光标")).font(.system(size:27,weight:.heavy)).foregroundStyle(ink)
                Spacer()
                Text(ECUL10n.text("预览")).font(.system(size:12,weight:.bold)).foregroundStyle(accent)
                    .padding(.horizontal,12).padding(.vertical,4)
                    .background(Slant(cut:6).fill(paint(0xDDF5FF)))
            }
            HStack(spacing:7) {
                Slant(cut:3.5).fill(paint(0x16BCF5)).frame(width:7,height:14)
                Text(ECUL10n.text("光标状态"))
            }.font(.system(size:14,weight:.bold)).foregroundStyle(ink).padding(.top,35)
            VStack(spacing:9) {
                ForEach(0..<rows.count,id:\.self) { index in
                    HStack(spacing:0) {
                        ForEach(rows[index],id:\.self) { option in
                            if option != rows[index].first {Spacer(minLength:5)}
                            StateChoice(option:option,active:state == option,pick:{state=option})
                        }
                    }
                }
            }.padding(.top,12)
            HStack(spacing:7) {
                Slant(cut:3.5).fill(paint(0x16BCF5)).frame(width:7,height:14)
                Text(ECUL10n.text("点击特效"))
            }.font(.system(size:14,weight:.bold)).foregroundStyle(ink).padding(.top,22)
            effectPicker.padding(.top,11)
            HStack {
                Toggle(ECUL10n.text("滑动尾迹"),isOn:$prefs.cursorTrail)
                Spacer(minLength:8)
                Toggle(ECUL10n.text("渐变边缘"),isOn:$prefs.edgeGlow)
            }.font(.system(size:13,weight:.medium)).foregroundStyle(ink).controlSize(.small)
                .toggleStyle(SkySwitch(labelVisible:true)).tint(accent).padding(.top,15)
            HStack(spacing:8) {
            Button(action:{swap.showConsole()}) {
                HStack(spacing:8) {
                    Image(systemName:"macwindow").font(.system(size:14,weight:.semibold))
                    Text(ECUL10n.text("控制台")).font(.system(size:13,weight:.semibold)).lineLimit(1)
                    Spacer()
                    Image(systemName:"chevron.right").font(.system(size:12,weight:.medium))
                }
                .foregroundStyle(accent).padding(.horizontal,11).frame(height:37)
                .background(paint(0xEBF7FF),in:RoundedRectangle(cornerRadius:9)).contentShape(Rectangle())
            }.buttonStyle(PressStyle())
            Button(action:{swap.showConnections()}) {
                HStack(spacing:7) {
                    Image(systemName:"point.3.connected.trianglepath.dotted").font(.system(size:14,weight:.semibold))
                    Text(ECUL10n.text("接入中心")).font(.system(size:13,weight:.semibold)).lineLimit(1)
                    Spacer()
                    Image(systemName:"chevron.right").font(.system(size:12,weight:.medium))
                }.foregroundStyle(accent).padding(.horizontal,11).frame(height:37)
                    .background(paint(0xEBF7FF),in:RoundedRectangle(cornerRadius:9)).contentShape(Rectangle())
            }.buttonStyle(PressStyle())
            }.padding(.top,15)
            Spacer(minLength:11)
            Rectangle().fill(paint(0xE2ECF4)).frame(height:1).padding(.bottom,18)
            VStack(spacing:11) { apply }
        }
        .padding(.horizontal,30)
        .padding(.top,38).padding(.bottom,32)
        .frame(width:340,height:Metrics.window.height)
        .background(Color.white)
    }
    var body:some View {
        HStack(spacing:0) {
            Playground(state:state,level:level,still:still,tail:prefs.cursorTrail)
            sidebar
        }.frame(width:Metrics.window.width,height:Metrics.window.height)
            .environment(\.colorScheme,.light).ignoresSafeArea()
    }
}
