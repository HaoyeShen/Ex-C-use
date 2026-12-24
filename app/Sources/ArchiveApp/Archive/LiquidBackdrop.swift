import AppKit
import QuartzCore
import SwiftUI

/// The compositor moves four translucent pools of light along independent
/// closed paths. No display link or SwiftUI timer invalidates the controls,
/// preview, secure fields or navigation stack.
struct LiquidBackdrop: NSViewRepresentable {
    let dark: Bool

    func makeNSView(context: Context) -> Lights {
        let view = Lights()
        view.setPalette(dark: dark)
        return view
    }

    func updateNSView(_ view: Lights, context: Context) {
        view.setPalette(dark: dark)
        view.refresh()
    }

    static func dismantleNSView(_ view: Lights, coordinator: ()) { view.setPlaying(false) }

    static func center(of light: SettingsSurface.Light, size: CGSize, phase: Double) -> CGPoint {
        let angle = phase * 2 * Double.pi
        let t = (1 - cos(angle)) * 0.5
        let cross = sin(angle) * (light.id.isMultiple(of: 2) ? 1 : -1)
        let x = light.x + light.dx * t * 1.60 + 0.07 * cross
        let y = light.y + light.dy * t * 1.55 + 0.16 * cross
        return CGPoint(x: size.width * x, y: size.height * y)
    }

    @MainActor final class Lights: WingpinWindowVisibility {
        override var isFlipped: Bool { true }
        private(set) var plane = CALayer()
        private var palette: Bool?
        private var lastSize: CGSize = .zero
        private var pools: [CAGradientLayer] = []
        private var pausedAt: CFTimeInterval = 0

        override init(frame: NSRect) {
            super.init(frame: frame)
            wantsLayer = true
            plane.speed = 0
            plane.masksToBounds = true
            layer?.addSublayer(plane)
            for _ in SettingsSurface.lights {
                let pool = CAGradientLayer()
                pool.type = .radial
                pool.startPoint = CGPoint(x: 0.5, y: 0.5)
                pool.endPoint = CGPoint(x: 1, y: 1)
                pool.locations = [0, 0.44, 0.78, 1]
                plane.addSublayer(pool)
                pools.append(pool)
            }
            visibilityChanged = { [weak self] visible in self?.setPlaying(visible) }
        }
        required init?(coder: NSCoder) { nil }

        func setPlaying(_ play: Bool) {
            guard play != (plane.speed != 0) else { return }
            let parentNow = plane.superlayer?.convertTime(CACurrentMediaTime(), from: nil) ?? CACurrentMediaTime()
            if play {
                plane.timeOffset = 0
                plane.beginTime = parentNow - pausedAt
                plane.speed = 1
            } else {
                pausedAt = plane.convertTime(CACurrentMediaTime(), from: nil)
                plane.speed = 0
                plane.timeOffset = pausedAt
            }
        }

        private func color(_ hex: Int, _ opacity: Double = 1) -> CGColor {
            CGColor(srgbRed: CGFloat((hex >> 16) & 255) / 255, green: CGFloat((hex >> 8) & 255) / 255,
                    blue: CGFloat(hex & 255) / 255, alpha: opacity)
        }

        func setPalette(dark: Bool) {
            guard palette != dark else { return }
            palette = dark
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            plane.backgroundColor = color(dark ? 0x10162B : 0xE8F4FF)
            for (pool, light) in zip(pools, SettingsSurface.lights) {
                let tint = dark ? light.night : light.light
                pool.colors = [1.0, 0.71, 0.18, 0].map { color(tint, $0 * light.opacity) }
            }
            CATransaction.commit()
        }

        override func layout() {
            super.layout()
            let size = bounds.size
            guard size.width > 0, size.height > 0, size != lastSize else { return }
            lastSize = size
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            plane.frame = bounds
            let radiusScale = min(1.16, max(0.70, size.width / 592))
            for (pool, light) in zip(pools, SettingsSurface.lights) {
                let radius = light.radius * radiusScale
                pool.bounds = CGRect(x: 0, y: 0, width: radius * 2.24, height: radius * 1.93)
                let cycle = CAKeyframeAnimation(keyPath: "position")
                cycle.values = (0...48).map { n in
                    NSValue(point: LiquidBackdrop.center(of: light, size: size, phase: Double(n) / 48))
                }
                cycle.calculationMode = .linear
                cycle.duration = light.seconds * 1.14
                cycle.repeatCount = .infinity
                cycle.beginTime = -Double(light.id) * 0.7 - 0.48
                pool.position = LiquidBackdrop.center(of: light, size: size, phase: 0)
                pool.add(cycle, forKey: "drift")

                let scale = CAKeyframeAnimation(keyPath: "transform.scale")
                scale.values = [1.0, 1.16, 1.03, 0.93, 1.0]
                scale.duration = light.seconds * 0.86
                scale.calculationMode = .cubic
                scale.beginTime = -Double(light.id) * 0.45 - 0.1
                scale.repeatCount = .infinity
                pool.add(scale, forKey: "breathe")
            }
            CATransaction.commit()
        }
    }
}
