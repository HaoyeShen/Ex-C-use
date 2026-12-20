import SwiftUI
import ArchiveCore
import ArchiveClient

/// The console surface stays flat. Only the microphone and step progress move.
struct ConsoleTitle:View {
    var scale: CGFloat = 1
    var body:some View {
        HStack(spacing:4 * scale) {
            Canvas { ctx,_ in
                ctx.scaleBy(x:scale, y:scale)
                var ring=Path()
                ring.addArc(center:.init(x:14.5,y:14.5),radius:11.3,startAngle:.degrees(38),endAngle:.degrees(321),clockwise:false)
                ctx.stroke(ring,with:.color(P.canopy),style:.init(lineWidth:3.15,lineCap:.round))
                ctx.translateBy(x:8.55,y:6.4)
                ctx.scaleBy(x:0.70,y:0.70)
                let arrow=Path(AzureArtwork.pointerPath)
                ctx.fill(arrow,with:.color(paint(0xA3E2FF)))
                ctx.stroke(arrow,with:.color(paint(0x143E69)),style:.init(lineWidth:1.9,lineJoin:.round))
            }.frame(width:29 * scale,height:29 * scale).accessibilityHidden(true)
            Text("Ex C-use").font(.custom("AvenirNext-BoldItalic",size:18 * scale)).kerning(-0.64 * scale)
                .foregroundStyle(Color(nsColor:NSColor(name:nil){ a in
                    a.bestMatch(from:[.darkAqua,.aqua]) == .darkAqua ? NSColor.white:
                    NSColor(srgbRed:0.066,green:0.186,blue:0.326,alpha:1)
                })).fixedSize()
        }.accessibilityElement(children:.combine)
    }
}

struct Meter:View {
    let active:Bool
    var body:some View {
        if active {
            TimelineView(.animation(minimumInterval:1/30,paused:Theme.Motion.reduce)) { context in
                let t=Theme.Motion.reduce ? 0:context.date.timeIntervalSinceReferenceDate
                HStack(spacing:2) {
                    ForEach(0..<5,id:\.self) { i in
                        let k=abs(sin(t*8.7+Double(i)*0.94))
                        Capsule().fill(Color.white).frame(width:2.1,height:5+k*Double(13-abs(i-2)*3))
                    }
                }.frame(width:22,height:22)
            }
        } else { Image(systemName:"mic.fill").font(.system(size:15,weight:.semibold)) }
    }
}

struct ConsoleSection:View {
    let text:String
    var body:some View {
        Text(text).font(.system(size:14,weight:.bold)).foregroundStyle(P.ink)
            .accessibilityAddTraits(.isHeader)
    }
}

struct ConsoleProgress:View {
    let steps:[Step]
    var body:some View {
        let complete=steps.filter { $0.status == .done || $0.status == .failed }.count
        let ratio=Double(complete)/Double(max(1,steps.count))
        GeometryReader { g in
            ZStack(alignment:.leading) {
                Capsule().fill(P.canopySoft)
                Capsule().fill(paint(0x19B4F7))
                    .frame(width:g.size.width*ratio)
                    .animation(Theme.Motion.snappy,value:ratio)
            }
        }.frame(height:3)
        .accessibilityLabel("已完成 \(complete) 步，共 \(steps.count) 步")
    }
}

extension BuddyState {
    var consoleTitle:String {
        switch self {
        case .idle: return "就绪"
        case .working:return "执行中"
        case .waiting:return "等待确认"
        case .paused:return "已暂停"
        case .thinking:return "思考中"
        case .listening:return "聆听中"
        case .error:return "异常"
        case .done:return "已完成"
        }
    }
}

/// Sample state is isolated from the actual session, keychain and saved tasks.
final class PreviewPreferences: UserDefaults {
    private var values: [String:Any] = [:]
    init() {super.init(suiteName:"local.ex-c-use.temporary")!}
    override func object(forKey key: String) -> Any? {values[key]}
    override func set(_ value:Any?,forKey key:String) {values[key]=value}
    override func removeObject(forKey key:String) {values[key]=nil}
    override func string(forKey key:String)->String? {values[key] as? String}
    override func bool(forKey key:String)->Bool {values[key] as? Bool ?? false}
    override func integer(forKey key:String)->Int {values[key] as? Int ?? 0}
    override func data(forKey key:String)->Data? {values[key] as? Data}
}

final class ConsoleSample: ObservableObject {
    let model:AppState
    private var generation=0
    init() {
        let store=PreviewPreferences()
        model=AppState(store:store,rehearsal:true)
        model.keyIsSaved={_ in false}
        model.savedKeyAccounts={[]}
        model.brainKeys={_ in [:]}
        model.status = .connected
        model.label = .working
        model.tasks = [
            TaskRecord(id:"sample",title:"整理今天的课堂笔记",state:"active",started:Date(),mode:"background",
                       steps:[Step(id:"1",line:"",text:"已找到笔记",status:.done),Step(id:"2",line:"",text:"提取重点",status:.active),
                              Step(id:"3",line:"",text:"生成复习清单",status:.todo)]),
            TaskRecord(id:"last",title:"查找明天的课程",state:"done",started:Date().addingTimeInterval(-16),
                       ended:Date().addingTimeInterval(-12),mode:"background")]
    }
    func stop() {
        generation+=1
        model.listening=false
        model.tasks.removeAll{$0.state == "active"}
        model.label = .idle
    }
    func finishDemo(after delay:Double) {
        generation += 1
        let ticket=generation
        for stage in 1...3 {
            DispatchQueue.main.asyncAfter(deadline:.now()+delay+0.76*Double(stage-1)) { [weak self] in
                guard let self,self.generation==ticket,self.model.tasks.first?.state == "active" else {return}
                var current=self.model.tasks[0]
                if stage == 3 {
                    current.state="done"
                    current.ended=Date()
                    self.model.label = .done
                }
                for i in current.steps.indices {
                    current.steps[i].status = i < stage ? .done : i == stage ? .active : .todo
                }
                self.model.tasks[0]=current
            }
        }
    }
    func submit() {
        let title=model.draft.trimmingCharacters(in:.whitespacesAndNewlines)
        guard !title.isEmpty else {return}
        stop()
        model.draft=""
        model.label = .working
        let steps = ["读取任务","模拟操作","检查结果"].enumerated().map { idx,name in
            Step(id:String(idx),line:"",text:name,status:idx==0 ? .active:.todo)
        }
        model.tasks.insert(TaskRecord(id:UUID().uuidString,title:title,state:"active",started:Date(),mode:model.mode.rawValue,steps:steps),at:0)
        if model.tasks.count>3 {model.tasks.removeLast(model.tasks.count-3)}
        finishDemo(after:0.6)
    }
}
