import AppKit
import Foundation

// Local background-input test. Only this app's small canvas receives events.
final class DragPad: NSView {
    var start: CGPoint?
    var lastDrag: CGPoint?
    var eventTime: TimeInterval = 0
    var began: TimeInterval = 0
    var moves = 0
    var samples = 0
    var startSeen = false
    var endSeen = false
    var clock: DispatchSourceTimer?
    var serial = 0

    override var isFlipped: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override func isAccessibilityElement() -> Bool { true }
    override func accessibilityRole() -> NSAccessibility.Role? { .group }
    override func accessibilityLabel() -> String? { "测试滑动区域" }
    func sample(hz: Int) {
        let timer = DispatchSource.makeTimerSource(flags: .strict, queue: .main)
        timer.schedule(deadline: .now(), repeating: .nanoseconds(1_000_000_000 / hz))
        timer.setEventHandler { [weak self] in
            guard let self, let origin = self.start else { return }
            samples += 1
            if let end = lastDrag {
                if abs(end.x-origin.x) > 60 { endSeen = true }
            } else {
                startSeen = true
            }
        }
        timer.resume()
        clock = timer
    }
    override func mouseDown(with event: NSEvent) {
        began = Date().timeIntervalSince1970
        eventTime = event.timestamp
        start = event.locationInWindow
        lastDrag = nil
        samples = 0
        moves = 0
        startSeen = false
        endSeen = false
    }
    override func mouseDragged(with event: NSEvent) {
        moves += 1
        lastDrag = event.locationInWindow
    }
    override func mouseUp(with event: NSEvent) {
        let ended = Date().timeIntervalSince1970
        let origin = start ?? .zero
        let finish = event.locationInWindow
        let accurate = start != nil && moves > 0 && abs(finish.x-origin.x) > 60 &&
            lastDrag.map { abs($0.x-finish.x) < 1 && abs($0.y-finish.y) < 1 } == true
        serial += 1
        let report: [String:Any] = [
            "n": serial, "start": began, "end": ended, "os_ms": 1000 * (event.timestamp - eventTime),
            "from": origin.x, "to": finish.x, "moves": moves, "sample_ticks": samples,
            "endpoint": accurate, "sampled": startSeen && endSeen && accurate
        ]
        start = nil
        needsDisplay = true
        if let data = try? JSONSerialization.data(withJSONObject: report) {
            FileHandle.standardOutput.write(data + Data([10]))
        }
    }
    override func draw(_ dirtyRect: NSRect) {
        NSColor(calibratedRed:0.93,green:0.97,blue:1,alpha:1).setFill()
        bounds.fill()
        let bar = NSRect(x:20,y:bounds.midY-4,width:bounds.width-40,height:8)
        NSColor(calibratedRed:0.70,green:0.87,blue:1,alpha:1).setFill()
        NSBezierPath(roundedRect:bar,xRadius:4,yRadius:4).fill()
        let center = (lastDrag ?? CGPoint(x:bar.minX,y:0)).x
        (serial % 2 == 1 ? NSColor.systemBlue : NSColor.systemIndigo).setFill()
        NSBezierPath(ovalIn:NSRect(x:center-11,y:bar.midY-11,width:22,height:22)).fill()
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let screen = NSScreen.main!.visibleFrame
let window = NSPanel(contentRect: NSRect(x:screen.maxX-328, y:screen.minY+12, width:312, height:78),
                     styleMask:[.nonactivatingPanel,.titled], backing:.buffered, defer:false)
let pad = DragPad(frame: NSRect(x:0,y:0,width:312,height:78))
pad.setAccessibilityIdentifier("drag-pad")
window.contentView?.addSubview(pad)
window.title = "ECU · 拖动测试"
window.hidesOnDeactivate = false
window.isFloatingPanel = false
window.level = .normal
window.isReleasedWhenClosed = false
window.orderFrontRegardless()
pad.sample(hz:min(240,max(24,Int(CommandLine.arguments.dropFirst().first ?? "60") ?? 60)))
app.run()
