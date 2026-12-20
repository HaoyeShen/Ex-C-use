import ECUNative
import CoreGraphics
import Foundation
import SwiftUI

/// Only affects the companion. Never alters the command, its target, or the OS pointer.
enum PointerMotion {
    static func home(_ p: CGPoint, display: CGRect?) -> CGPoint {
        let dx = Theme.Buddy.restOffset.width, dy = Theme.Buddy.restOffset.height
        guard let display else { return CGPoint(x:p.x+dx,y:p.y+dy) }
        // Move the companion to the other side before it would leave the display.
        // Keep space for its 28 pt body and 4 pt outline.
        let x = p.x+dx+32 < display.maxX ? p.x+dx : p.x-dx-26
        let y = p.y+dy+32 < display.maxY ? p.y+dy : p.y-dy-26
        return CGPoint(x:max(display.minX+3,x),y:max(display.minY+3,y))
    }

    /// Exact critically damped solution, so an uneven refresh rate cannot cause
    /// a spurious oscillation. Snap sub-pixel drift and suppress directional overshoot.
    static func follow(from p: CGPoint, velocity: inout CGPoint, to target: CGPoint, dt: Double,
                       speed: Double, reduce: Bool) -> CGPoint {
        ecu_follow_pointer(p, &velocity, target, dt, speed, reduce)
    }

    /// Controls stay on the display that owns the hotspot, even at an outer corner.
    static func pill(center: CGPoint, size: CGSize, in frame: CGRect) -> CGPoint {
        let halfW = size.width/2, halfH = size.height/2
        let x = min(max(center.x,frame.minX+halfW+8),frame.maxX-halfW-8)
        let gap = Theme.Buddy.pillGap+halfH+2
        let below = center.y+gap
        let proposed = below+halfH+8 <= frame.maxY ? below : center.y-gap-12
        return CGPoint(x:x, y:min(max(proposed,frame.minY+halfH+8),frame.maxY-halfH-8))
    }
}

/// Measures the actual current pill instead of reserving an invisible 600 pt strip.
struct PillLayout: Layout {
    let center: CGPoint
    let screen: CGSize
    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize { screen }
    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        for v in subviews {
            let s = v.sizeThatFits(.unspecified)
            let p = PointerMotion.pill(center:center, size:s, in:CGRect(origin:.zero,size:screen))
            v.place(at:CGPoint(x:bounds.minX+p.x,y:bounds.minY+p.y),anchor:.center,proposal:.init(s))
        }
    }
}
