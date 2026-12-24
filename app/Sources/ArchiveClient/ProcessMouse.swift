import AppKit
import CoreGraphics
import Darwin
import ArchiveCore

/// Window-local routing for a process-only click. Posting a CGEvent with only
/// the two "window under pointer" hints leaves NSEvent.windowNumber at zero
/// on some versions of macOS. No process event ever becomes a system click.
struct ProcessMouse {
    struct Hit: Equatable {
        let number: CGWindowID
        let frame: CGRect

        func local(_ point: CGPoint) -> CGPoint {
            CGPoint(x:point.x-frame.minX,y:point.y-frame.minY)
        }
    }

    static func hit(pid: pid_t, point: CGPoint, rows: [[String:Any]]) -> Hit? {
        // CGWindowList is front to back. Include a target's floating panels.
        // Never choose an arbitrary first window when the point is outside.
        for row in rows {
            guard (row[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == pid,
                  let number = (row[kCGWindowNumber as String] as? NSNumber)?.uint32Value, number > 0,
                  let layer = (row[kCGWindowLayer as String] as? NSNumber)?.intValue, layer >= 0,
                  ((row[kCGWindowAlpha as String] as? NSNumber)?.doubleValue ?? 1) > 0,
                  let b = row[kCGWindowBounds as String] as? [String:CGFloat],
                  let x=b["X"], let y=b["Y"],let w=b["Width"],let h=b["Height"],w>0,h>0 else {continue}
            let frame=CGRect(x:x,y:y,width:w,height:h)
            if frame.contains(point) { return Hit(number:number,frame:frame) }
        }
        return nil
    }

    static func hit(pid:pid_t,point:CGPoint) -> Hit? {
        let flags:CGWindowListOption = [.optionOnScreenOnly,.excludeDesktopElements]
        guard let rows = CGWindowListCopyWindowInfo(flags,kCGNullWindowID) as? [[String:Any]] else { return nil }
        return hit(pid:pid,point:point,rows:rows)
    }

    static var supportsBoundClicks: Bool { setWindowPoint != nil }

    /// A video click may use physical button events only for a single
    /// unambiguous window of the shared process. Overlapping panels, sheets,
    /// duplicate bounds or an uncertain geometry prevent delivery.
    static func uniqueButtonWindow(pid: pid_t, at point: CGPoint, frame: CGRect,
                                   rows: [[String:Any]]) -> Hit? {
        var match: Hit?
        for row in rows where (row[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == pid {
            guard let next = hit(pid: pid, point: point, rows: [row]) else { continue }
            guard match == nil, next.frame == frame,
                  (row[kCGWindowLayer as String] as? NSNumber)?.intValue == 0 else { return nil }
            match = next
        }
        return match
    }

    static func uniqueButtonWindow(pid: pid_t, at point: CGPoint, frame: CGRect) -> Hit? {
        guard setWindowPoint != nil,
              let rows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                                                    kCGNullWindowID) as? [[String:Any]] else { return nil }
        return uniqueButtonWindow(pid: pid, at: point, frame: frame, rows: rows)
    }

    /// Only the adjacent move/press at one drag origin share a window.
    /// Individual moves, clicks and other commands always resolve afresh.
    static func dragOrigin(_ events: [OSEvent]) -> CGPoint? {
        guard events.count >= 4, events[0].kind == .mouseMove, events[1].kind == .mouseDown,
              events.last?.kind == .mouseUp, events.contains(where: { $0.kind == .mouseDrag }),
              let x = events[0].x, let y = events[0].y,
              events[1].x == x, events[1].y == y else { return nil }
        return CGPoint(x:x, y:y)
    }

    // macOS has no public window-relative setter for CGEvent. Changing the
    // global location erases that field. Resolve this geometry helper only
    // if available, and refuse the raw fallback instead of misrouting a click.
    private typealias LocationSetter = @convention(c) (CGEvent, CGPoint) -> Void
    private static let setWindowPoint: LocationSetter? = {
        guard let p = dlsym(UnsafeMutableRawPointer(bitPattern:-2),"CGEventSetWindowLocation") else { return nil }
        return unsafeBitCast(p,to:LocationSetter.self)
    }()

    // Resolve the native event factory while the app is connecting. This
    // creates one unposted object. No pointer location or target is retained.
    static func warmUp() {
        _ = try? make(OSEvent(.mouseMove, x: 0, y: 0), type: .mouseMoved, point: .zero,
                      hit: Hit(number: 0, frame: .zero), number: 0)
    }

    static func make(_ e: OSEvent, type:CGEventType, point:CGPoint, hit:Hit, number:Int) throws -> CGEvent {
        guard let setWindowPoint else { throw PostError.unsupportedWindowCoordinates }
        guard let kind = NSEvent.EventType(rawValue:UInt(type.rawValue)) else { throw PostError.createFailed(e.kind.rawValue) }
        let local = hit.local(point)
        let base = CGPoint(x:local.x, y:hit.frame.height-local.y)
        let pressure:Float = (e.kind == .mouseDown || e.kind == .mouseDrag) ? 1 : 0
        guard let event = NSEvent.mouseEvent(with:kind,location:base,modifierFlags:.init(rawValue:UInt(e.flags)),
                                             timestamp:ProcessInfo.processInfo.systemUptime,windowNumber:Int(hit.number),
                                             context:nil,eventNumber:number,clickCount:e.clickState,pressure:pressure),
              let mouse=event.cgEvent else { throw PostError.createFailed(e.kind.rawValue) }
        mouse.location=point
        setWindowPoint(mouse,local)
        mouse.setIntegerValueField(.mouseEventWindowUnderMousePointer,value:Int64(hit.number))
        mouse.setIntegerValueField(.mouseEventWindowUnderMousePointerThatCanHandleThisEvent,value:Int64(hit.number))
        mouse.setIntegerValueField(.mouseEventButtonNumber,value:e.button == .left ? 0 : e.button == .right ? 1 : 2)
        return mouse
    }
}
