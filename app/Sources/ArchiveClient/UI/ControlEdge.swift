import SwiftUI
import AppKit
import QuartzCore

/// A single animated conic gradient clipped by a static, feathered border.
/// Core Animation handles the color cycle without a full-screen redraw loop.
public struct ControlEdge: NSViewRepresentable {
    public static let colors:[UInt32] = [0x50EFFB,0x188EFF,0x6D77FF,0xBB92FF,0x45BFFF,0x65FAED,0x409CFF,0x656EFF]
    public var animate: Bool
    public init(animate: Bool = true) { self.animate = animate }
    public func makeNSView(context: Context) -> EdgeView { EdgeView(frame:.zero) }
    public func updateNSView(_ view: EdgeView, context: Context) {
        view.setAnimating(animate && !Theme.Motion.reduce)
    }
    public final class EdgeView: NSView {
        private var running = false
        private let gradient = CAGradientLayer()
        private let rim = CALayer()
        private let widths: [CGFloat] = [46,38,31,25,20,15,11,8,5.5,3]
        private let strength: [Float] = [0.016,0.018,0.025,0.032,0.047,0.07,0.10,0.15,0.35,0.95]
        private var strokes: [CAShapeLayer] = []
        private let palette: [CGColor] = ControlEdge.colors.map { NSColor(hex:$0).cgColor }
        public override init(frame: NSRect) {
            super.init(frame:frame)
            wantsLayer = true
            layer?.masksToBounds = true
            gradient.type = .conic
            gradient.startPoint = CGPoint(x:0.5,y:0.5)
            gradient.endPoint = CGPoint(x:1,y:0.5)
            gradient.colors = palette + [palette[0]]
            for (i,width) in widths.enumerated() {
                let stroke = CAShapeLayer()
                stroke.fillColor = nil
                stroke.lineWidth = width
                stroke.opacity = strength[i]
                stroke.strokeColor = NSColor.white.cgColor
                rim.addSublayer(stroke)
                strokes.append(stroke)
            }
            gradient.mask = rim
            layer?.addSublayer(gradient)
        }
        required init?(coder: NSCoder) { nil }
        public override func hitTest(_ point: NSPoint) -> NSView? { nil }
        public override func layout() {
            super.layout()
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            gradient.frame = bounds
            rim.frame = bounds
            let scale = window?.backingScaleFactor ?? 2
            gradient.contentsScale = scale
            for line in strokes {
                line.frame = bounds
                line.contentsScale = scale
                line.path = CGPath(roundedRect:bounds.insetBy(dx:1.5,dy:1.5),
                                   cornerWidth:15,cornerHeight:15,transform:nil)
            }
            CATransaction.commit()
        }
        func setAnimating(_ on: Bool) {
            guard on != running else { return }
            running = on
            gradient.removeAnimation(forKey:"activeEdge")
            guard on else { return }
            let animation = CAKeyframeAnimation(keyPath:"colors")
            var values: [[CGColor]] = []
            for i in 0...palette.count {
                values.append((0...palette.count).map { palette[($0 + i) % palette.count] })
            }
            animation.values = values
            animation.duration = 10.4
            animation.calculationMode = .linear
            animation.repeatCount = .infinity
            gradient.add(animation,forKey:"activeEdge")
        }
    }
}
