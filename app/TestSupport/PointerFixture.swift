import AppKit
import Foundation

func report(_ data: [String: Any]) {
    let bytes = try! JSONSerialization.data(withJSONObject: data)
    FileHandle.standardOutput.write(bytes + Data([10]))
}

final class Board: NSView {
    override var isFlipped: Bool { true }
    let centers = [39.0, 116, 201, 280].flatMap { x in [48.0, 111, 170].map { CGPoint(x:x,y:$0) } }
    var n = 0
    var down: CGPoint?
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override func draw(_ dirtyRect: NSRect) {
        NSColor(srgbRed:0.09,green:0.18,blue:0.31,alpha:1).setFill()
        bounds.fill()
        NSColor(srgbRed:0.95,green:0.10,blue:0.81,alpha:1).setFill()
        for p in centers { NSRect(x:p.x-8,y:p.y-8,width:16,height:16).fill() }
        (n.isMultiple(of:2) ? NSColor.cyan : NSColor.green).setFill()
        NSRect(x:155,y:89,width:11,height:10).fill()
    }
    override func mouseDown(with event: NSEvent) { down = convert(event.locationInWindow, from:nil) }
    override func mouseUp(with event: NSEvent) {
        let up = convert(event.locationInWindow, from:nil)
        guard let down else { return }
        n += 1
        self.down = nil
        needsDisplay = true
        report(["n": n, "x":down.x, "y":down.y, "up_x":up.x, "up_y":up.y,
                "end":Date().timeIntervalSince1970])
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)
let screen = NSScreen.main!.visibleFrame
let origin = CGPoint(x: screen.midX-210, y:screen.midY-100)
let window = NSPanel(contentRect: NSRect(origin:origin,size:CGSize(width:320,height:205)),
                     styleMask:[.nonactivatingPanel,.titled], backing:.buffered, defer:false)
window.title = "ECU · 前台落点测试"
window.hidesOnDeactivate = false
window.level = .normal
window.isReleasedWhenClosed = false
let pad = Board(frame:NSRect(x:0,y:0,width:320,height:205))
window.contentView = pad
window.makeKeyAndOrderFront(nil)
app.activate()
report(["ready": true])
let trigger = CommandLine.arguments[1]
let mover = Timer.scheduledTimer(withTimeInterval:0.04,repeats:true) { timer in
    if FileManager.default.fileExists(atPath:trigger) {
        timer.invalidate()
        window.setFrameOrigin(CGPoint(x:origin.x+43,y:origin.y+36))
        report(["moved": true])
    }
}
app.run()
