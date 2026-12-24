import AppKit
import Foundation

var indicator: NSView?
var flipped=false
func log(_ s:String) {
    if s.hasPrefix("ACK ") {
        if CommandLine.arguments.contains("--check-background"), NSApp.isActive {
            FileHandle.standardError.write(Data("UNEXPECTED_FOCUS\n".utf8))
        }
        FileHandle.standardError.write(Data((s+" time=\(Date().timeIntervalSince1970)\n").utf8))
        flipped.toggle()
        indicator?.layer?.backgroundColor=(flipped ? NSColor.systemGreen:NSColor.systemIndigo).cgColor
    } else {FileHandle.standardError.write(Data((s+"\n").utf8))}
}
final class Pressable: NSView {
    let name: String
    let roleKind: NSAccessibility.Role
    let enabled: Bool
    init(_ n:String, _ role:NSAccessibility.Role, _ rect:CGRect, enabled:Bool=true) {
        self.name=n; self.roleKind=role; self.enabled=enabled
        super.init(frame:rect)
        setAccessibilityIdentifier(name)
    }
    required init?(coder:NSCoder){fatalError()}
    override func isAccessibilityElement() -> Bool { true }
    override func accessibilityRole() -> NSAccessibility.Role? { roleKind }
    override func accessibilityLabel() -> String? { name }
    override func isAccessibilityEnabled() -> Bool { enabled }
    override func accessibilityPerformPress() -> Bool {
        if !enabled { log("ERROR disabled");return false }
        log("ACK \(name) AX")
        return true
    }
    override func draw(_ dirtyRect:NSRect) {
        NSColor.systemBlue.setFill()
        NSBezierPath(roundedRect:bounds,xRadius:6,yRadius:6).fill()
        (name as NSString).draw(at:CGPoint(x:5,y:6),withAttributes:[.foregroundColor:NSColor.white])
    }
}

final class Wrapper: NSView {
    override func isAccessibilityElement() -> Bool {true}
    override func accessibilityRole() -> NSAccessibility.Role? { .group }
}
final class Pixel: NSView {
    private var down:TimeInterval?
    override func isAccessibilityElement() -> Bool {true}
    override func accessibilityRole() -> NSAccessibility.Role? { .group }
    override func acceptsFirstMouse(for event:NSEvent?) -> Bool {true}
    override func mouseDown(with event: NSEvent) {log("DOWN \(event.locationInWindow)"); down = event.timestamp}
    override func mouseUp(with event: NSEvent) {
        log("UP \(event.locationInWindow)"); if let d=down {
            let dt = 1000*(event.timestamp-d)
            log("duration \(dt)")
            if dt>=12 { log("ACK \(accessibilityIdentifier()) event") }
        }
        down=nil
    }
    override func draw(_ dirtyRect:NSRect){
        NSColor.systemTeal.setFill(); NSBezierPath(roundedRect:bounds,xRadius:6,yRadius:6).fill()
        ("pixel" as NSString).draw(at:.init(x:10,y:5),withAttributes:[.foregroundColor:NSColor.white])
    }
}
final class MultistepButton: NSView {
    let index: Int
    let titleText: String
    let activeColor: NSColor
    var isStepActive = false { didSet { needsDisplay = true } }
    var isStepDone = false { didSet { needsDisplay = true } }
    private var onTrigger: ((Int) -> Void)?
    init(index: Int, title: String, activeColor: NSColor, frame: CGRect, onTrigger: @escaping (Int) -> Void) {
        self.index = index; self.titleText = title; self.activeColor = activeColor; self.onTrigger = onTrigger
        super.init(frame: frame)
        setAccessibilityIdentifier("step\(index)")
    }
    required init?(coder: NSCoder) { fatalError() }
    override func isAccessibilityElement() -> Bool { true }
    override func accessibilityRole() -> NSAccessibility.Role? { .button }
    override func accessibilityLabel() -> String? { "Step \(index)" }
    override func isAccessibilityEnabled() -> Bool { isStepActive }
    override func accessibilityPerformPress() -> Bool {
        onTrigger?(index)
        return true
    }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override func mouseUp(with event: NSEvent) {
        if bounds.contains(convert(event.locationInWindow, from: nil)) { onTrigger?(index) }
    }
    override func draw(_ dirtyRect: NSRect) {
        let bg: NSColor = isStepDone ? NSColor.systemGray : (isStepActive ? activeColor : NSColor(white: 0.28, alpha: 1))
        bg.setFill()
        NSBezierPath(roundedRect: bounds, xRadius: 8, yRadius: 8).fill()
        let text = isStepDone ? "✓ \(titleText)" : titleText
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.boldSystemFont(ofSize: 15),
            .foregroundColor: isStepActive || isStepDone ? NSColor.white : NSColor(white: 0.72, alpha: 1)
        ]
        let sz = (text as NSString).size(withAttributes: attrs)
        (text as NSString).draw(at: CGPoint(x: (bounds.width - sz.width) / 2, y: (bounds.height - sz.height) / 2), withAttributes: attrs)
    }
}

final class MultistepBanner: NSView {
    var stage = 0 { didSet { needsDisplay = true } }
    override func draw(_ dirtyRect: NSRect) {
        let bg: NSColor
        let label: String
        switch stage {
        case 0: bg = NSColor(calibratedRed: 0.12, green: 0.34, blue: 0.78, alpha: 1); label = "STAGE 0/3 - CLICK STEP 1"
        case 1: bg = NSColor(calibratedRed: 0.85, green: 0.45, blue: 0.08, alpha: 1); label = "STAGE 1/3 - CLICK STEP 2"
        case 2: bg = NSColor(calibratedRed: 0.52, green: 0.20, blue: 0.72, alpha: 1); label = "STAGE 2/3 - CLICK STEP 3"
        default: bg = NSColor(calibratedRed: 0.12, green: 0.62, blue: 0.28, alpha: 1); label = "DONE 3/3 - COMPLETED"
        }
        bg.setFill()
        NSBezierPath(roundedRect: bounds, xRadius: 8, yRadius: 8).fill()
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.boldSystemFont(ofSize: 18),
            .foregroundColor: NSColor.white
        ]
        let sz = (label as NSString).size(withAttributes: attrs)
        (label as NSString).draw(at: CGPoint(x: (bounds.width - sz.width) / 2, y: (bounds.height - sz.height) / 2), withAttributes: attrs)
    }
}

final class Controller:NSObject,NSApplicationDelegate {
    var window:NSWindow!
    var panel:NSPanel!
    var stage = 0
    var banner: MultistepBanner?
    var stepButtons: [MultistepButton] = []
    func applicationDidBecomeActive(_ notification: Notification) {
        if CommandLine.arguments.contains("--check-background") { log("UNEXPECTED_FOCUS") }
    }
    @objc func press(_ sender:NSButton) {log("ACK standard native")}
    func applicationDidFinishLaunching(_ n:Notification) {
        let frame = NSScreen.main!.visibleFrame
        if CommandLine.arguments.contains("--multistep") {
            let w = NSWindow(contentRect: .init(x: frame.maxX - 400, y: frame.minY + 16, width: 380, height: 220),
                             styleMask: [.titled, .closable], backing: .buffered, defer: false)
            w.acceptsMouseMovedEvents = true
            w.title = "ECU · 多步任务测试"
            w.isReleasedWhenClosed = false
            w.backgroundColor = NSColor(white: 0.12, alpha: 1)
            let b = MultistepBanner(frame: .init(x: 16, y: 128, width: 348, height: 68))
            w.contentView!.addSubview(b)
            banner = b
            let specs: [(Int, String, NSColor)] = [
                (1, "Step 1", NSColor(calibratedRed: 0.12, green: 0.45, blue: 0.92, alpha: 1)),
                (2, "Step 2", NSColor(calibratedRed: 0.88, green: 0.48, blue: 0.08, alpha: 1)),
                (3, "Step 3", NSColor(calibratedRed: 0.56, green: 0.22, blue: 0.78, alpha: 1)),
            ]
            for (idx, (num, title, col)) in specs.enumerated() {
                let btn = MultistepButton(index: num, title: title, activeColor: col,
                                          frame: .init(x: 16 + idx * 120, y: 30, width: 108, height: 64)) { [weak self] clicked in
                    guard let self else { return }
                    let ts = Date().timeIntervalSince1970
                    if clicked == self.stage + 1 {
                        self.stage += 1
                        self.banner?.stage = self.stage
                        for (i, sb) in self.stepButtons.enumerated() {
                            sb.isStepDone = (i + 1) <= self.stage
                            sb.isStepActive = (i + 1) == self.stage + 1
                        }
                        self.window.displayIfNeeded()
                        log("FIXTURE_STEP step=\(clicked) stage=\(self.stage) time=\(ts)")
                        if self.stage >= 3 { log("FIXTURE_DONE time=\(ts)") }
                    } else {
                        log("FIXTURE_WRONG clicked=\(clicked) stage=\(self.stage) time=\(ts)")
                    }
                }
                btn.isStepActive = (num == 1)
                w.contentView!.addSubview(btn)
                stepButtons.append(btn)
            }
            w.orderFront(nil)
            self.window = w
            log("windows normal=\(w.windowNumber) multistep=1 stage=0 time=\(Date().timeIntervalSince1970)")
            DispatchQueue.main.asyncAfter(deadline: .now() + 180) { NSApp.terminate(nil) }
            return
        }
        let w=NSWindow(contentRect:.init(x:frame.maxX-335,y:frame.minY+12,width:318,height:160),styleMask:[.titled,.closable],backing:.buffered,defer:false)
        w.acceptsMouseMovedEvents=true
        w.title="C-use · 按钮延迟测试"
        w.isReleasedWhenClosed=false
        let standard=NSButton(title:"standard",target:self,action:#selector(press(_:)))
        standard.frame = .init(x:8,y:112,width:140,height:32)
        standard.setAccessibilityIdentifier("standard")
        w.contentView!.addSubview(standard)
        w.contentView!.addSubview(Pressable("custom",.group,.init(x:162,y:112,width:140,height:32)))
        let deep = Pressable("nested",.button,.init(x:10,y:60,width:140,height:32))
        var parent:NSView = deep
        for _ in 0..<6 {
            let layer = Wrapper(frame:parent.bounds.insetBy(dx:1,dy:1))
            parent.addSubview(layer); parent = layer
        }
        let label=NSTextField(labelWithString:"nested")
        label.frame = parent.bounds
        parent.addSubview(label)
        w.contentView!.addSubview(deep)
        w.contentView!.addSubview(Pressable("disabled",.button,.init(x:162,y:60,width:140,height:32),enabled:false))
        let pix=Pixel(frame:.init(x:10,y:12,width:140,height:32))
        pix.setAccessibilityIdentifier("pixel")
        w.contentView!.addSubview(pix)
        let lamp = NSView(frame:NSRect(x:4,y:50,width:308,height:8))
        lamp.wantsLayer=true
        lamp.layer?.backgroundColor=NSColor.systemIndigo.cgColor
        w.contentView!.addSubview(lamp)
        indicator=lamp
        w.orderFront(nil)
        self.window=w
        let panel=NSPanel(contentRect:.init(x:w.frame.minX+162,y:w.frame.minY+10,width:140,height:34),styleMask:[.nonactivatingPanel,.borderless],backing:.buffered,defer:false)
        panel.level = .floating
        panel.hidesOnDeactivate=false
        let target=Pixel(frame:panel.contentView!.bounds)
        target.setAccessibilityIdentifier("panel")
        panel.contentView!.addSubview(target)
        panel.orderFront(nil)
        self.panel=panel
        log("windows normal=\(w.windowNumber) float=\(panel.windowNumber)")
        DispatchQueue.main.asyncAfter(deadline:.now()+60){NSApp.terminate(nil)}
    }
}
let app=NSApplication.shared
let delegate=Controller()
app.setActivationPolicy(.accessory)
app.delegate=delegate
app.run()
