import AppKit
import ArchiveClient

/// F5 冰川白与 F1 深空蓝。所有入口共用同一张 100 单位的矢量画板，
/// 菜单栏单独校正留白和线宽，指针和水滴的轮廓来自 ArchiveClient。
enum BrandIcon: String, CaseIterable {
    case light, dark

    static func resolve(_ appearance: NSAppearance) -> Self {
        appearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? .dark : .light
    }

    private var base: [Int] {
        self == .dark ? [0x173454, 0x081B36, 0x07132D, 0x030819] : [0xFFFFFF, 0xF0F7FF, 0xEEF4FF, 0xCCDDF1]
    }
    private var glass: [Int] {
        self == .dark ? [0xDCFFFF, 0x53E4FF, 0x0094FF, 0x2555ED] : [0x40CFFF, 0x188EF9, 0x006AF7, 0x134ABF]
    }
    private var trail: [Int] { self == .dark ? [0xA3F9FF, 0x278EFF] : [0x62CDFF, 0x1444D6] }
    private var glow: [Int] { self == .dark ? [0x0089FF, 0x0036F8] : [0xC8E2FF, 0xCADBFD] }
    private var drop: [Int] { self == .dark ? [0x60FFE0, 0x01BFDC] : [0x46EFDF, 0x0084D7] }

    // 周围的负空间只用于传统 icns，系统图标合成器自行裁切外缘。
    enum Part { case application, emblem, backgroundLayer, symbolLayer }
    private static let space = CGColorSpace(name: CGColorSpace.sRGB)!
    private static let tile: CGPath = {
        let path = CGMutablePath()
        path.move(to: .init(x: 0.341, y: 0))
        for quarter in 0..<4 {
            let t = CGAffineTransform(translationX: 0.5, y: 0.5)
                .rotated(by: CGFloat(quarter) * .pi / 2).translatedBy(x: -0.5, y: -0.5)
            func point(_ x: CGFloat, _ y: CGFloat) -> CGPoint { CGPoint(x: x, y: y).applying(t) }
            path.addLine(to: point(0.659, 0))
            path.addCurve(to: point(0.909, 0.034), control1: point(0.791, 0), control2: point(0.856, 0))
            path.addCurve(to: point(0.966, 0.091), control1: point(0.933, 0.049), control2: point(0.951, 0.067))
            path.addCurve(to: point(1, 0.341), control1: point(1, 0.144), control2: point(1, 0.209))
        }
        path.closeSubpath()
        var t = CGAffineTransform(translationX: 9.6, y: 9.6).scaledBy(x: 80.8, y: 80.8)
        return path.copy(using: &t)!
    }()

    func render(_ part: Part = .application, pixels: Int = 1024) -> CGImage? {
        guard (1...2048).contains(pixels),
              let c = CGContext(data: nil, width: pixels, height: pixels, bitsPerComponent: 8, bytesPerRow: 0,
                                space: Self.space, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        else { return nil }
        c.translateBy(x: 0, y: CGFloat(pixels))
        let side: CGFloat = switch part {
        case .application: 100
        case .emblem: 63
        case .backgroundLayer, .symbolLayer: 80.8
        }
        let scale = CGFloat(pixels) / side
        c.scaleBy(x: scale, y: -scale)
        c.translateBy(x: (side - 100) / 2, y: (side - 100) / 2)
        let paint = IconPaint(c: c, space: Self.space, scale: scale)
        switch part {
        case .application:
            paint.shadow(Self.tile, dy: 1.3, blur: 1.9, color: ink(0x070F1B, 0.22))
            paint.inside(Self.tile) {
                background(paint)
                paint.rim(Self.tile, 2.5, [ink(white, 0.12), ink(white, 0.01), ink(0x10182A, 0.04), ink(0x10182A, 0.08)])
                paint.rim(Self.tile, 0.8, [ink(white, 0.75), ink(white, 0.21), ink(white, 0.04), ink(white, 0.26)])
                c.addPath(Self.tile)
                c.setStrokeColor(ink(0x2C3E6E, 0.075))
                c.setLineWidth(0.44)
                c.strokePath()
            }
            symbol(paint)
        case .emblem, .symbolLayer: symbol(paint)
        case .backgroundLayer: background(paint)
        }
        return c.makeImage()
    }

    private func background(_ p: IconPaint) {
        p.ramp((43, 9.6), (57, 90.4), base.map { ink($0) })
        p.halo(27, 17, 66, 56, glow[0], 0.38)
        p.halo(13, 80, 47, 35, glow[1], 0.30)
        p.halo(88, 91, 42, 41, glow[1], 0.22)
    }

    private func symbol(_ p: IconPaint) {
        for arc in AzureArtwork.trails(compact: false) {
            p.inside(arc) { p.ramp((0, 43), (0, 76), trail.map { ink($0) }) }
            p.rim(arc, 0.44, [ink(white, 0.45), ink(white, 0.15)])
        }
        let wing = AzureArtwork.wingPath(x: 29, y: 28.9, width: 44.9)
        let b = wing.boundingBoxOfPath
        var t = CGAffineTransform(translationX: 0, y: 1.02)
        let edge = wing.copy(using: &t) ?? wing
        p.shadow(edge, dy: 1.78, blur: 2.875, color: ink(0x001039, 0.37))
        p.inside(edge) {
            p.ramp((b.minX, b.minY), (b.maxX, b.maxY), [ink(glass[1]), ink(glass[3]), ink(0x001237)])
        }
        p.inside(wing) {
            p.ramp((b.midX + b.width * 0.15, b.minY), (b.midX - b.width * 0.31, b.maxY), glass.map { ink($0) })
            p.halo(b.minX + b.width * 0.8, b.minY + b.height * 0.1, b.width * 0.5, b.height * 0.33, white, 0.29)
            p.halo(b.minX + b.width * 0.31, b.maxY, b.width * 0.5, b.height * 0.28, white, 0.16)
        }
        p.rim(wing, 0.874, [ink(white, 0.95), ink(white, 0.33), ink(white, 0.13), ink(0xE4FCFF, 0.62)])
        p.inside(wing) {
            p.halo(59, 32, 31, 28, glass[2], 0.48)
            p.halo(29, 48, 26, 26, glass[1], 0.52)
            p.halo(32, 33, 25, 22, glass[0], 0.57)
        }

        let d = CGRect(x: 62.7199, y: 62.6199, width: 12.7516, height: 12.7516)
        let bead = CGPath(ellipseIn: d, transform: nil)
        p.shadow(bead, dy: 0.84, blur: 1.28, color: ink(0x000927, 0.32))
        p.inside(bead) {
            p.ramp((d.minX, d.minY), (d.maxX, d.maxY), [ink(white), ink(drop[0]), ink(drop[1])], [0, 0.41, 1])
            p.halo(d.midX, d.maxY, d.width * 0.5, d.width * 0.2, white, 0.44)
            p.halo(d.midX - d.width * 0.13, d.minY + d.width * 0.14, d.width * 0.38, d.width * 0.24, white, 0.68)
        }
        p.rim(bead, d.width * 0.055, [ink(white, 0.93), ink(white, 0.28), ink(white, 0.45)])
    }
}

private let white = 0xFFFFFF
private func ink(_ rgb: Int, _ alpha: CGFloat = 1) -> CGColor {
    CGColor(srgbRed: CGFloat(rgb >> 16 & 255) / 255, green: CGFloat(rgb >> 8 & 255) / 255,
            blue: CGFloat(rgb & 255) / 255, alpha: alpha)
}

private struct IconPaint {
    let c: CGContext
    let space: CGColorSpace
    let scale: CGFloat

    func inside(_ path: CGPath, _ draw: () -> Void) {
        c.saveGState()
        c.addPath(path)
        c.clip()
        draw()
        c.restoreGState()
    }

    func ramp(_ start: (CGFloat, CGFloat), _ end: (CGFloat, CGFloat), _ colors: [CGColor], _ stops: [CGFloat]? = nil) {
        guard let gradient = CGGradient(colorsSpace: space, colors: colors as CFArray, locations: stops) else { return }
        c.drawLinearGradient(gradient, start: .init(x: start.0, y: start.1), end: .init(x: end.0, y: end.1),
                             options: [.drawsBeforeStartLocation, .drawsAfterEndLocation])
    }

    func halo(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat, _ rgb: Int, _ alpha: CGFloat) {
        let colors = [ink(rgb, alpha), ink(rgb, alpha * 0.58), ink(rgb, alpha * 0.14), ink(rgb, 0)]
        guard let g = CGGradient(colorsSpace: space, colors: colors as CFArray, locations: [0, 0.39, 0.74, 1])
        else { return }
        c.saveGState()
        c.translateBy(x: x, y: y)
        c.scaleBy(x: w, y: h)
        c.drawRadialGradient(g, startCenter: .zero, startRadius: 0, endCenter: .zero, endRadius: 1, options: [])
        c.restoreGState()
    }

    func shadow(_ path: CGPath, dy: CGFloat, blur: CGFloat, color: CGColor) {
        c.saveGState()
        c.setShadow(offset: CGSize(width: 0, height: -dy * scale), blur: blur * scale, color: color)
        c.setFillColor(ink(0))
        c.addPath(path)
        c.fillPath()
        c.restoreGState()
    }

    func rim(_ path: CGPath, _ width: CGFloat, _ colors: [CGColor]) {
        let b = path.boundingBoxOfPath
        let outline = path.copy(strokingWithWidth: 2 * width, lineCap: .round, lineJoin: .round, miterLimit: 1)
        inside(path) { inside(outline) { ramp((b.minX, b.minY), (b.midX, b.maxY), colors) } }
    }
}



extension BrandIcon {
    /// Xcode 26+ accepts an Icon Composer document as an actool input. Keep
    /// backgrounds full bleed so the OS clips exactly once. The same source
    /// paths also render both conventional icns files for older systems.
    static func exportLayers(to directory: URL) throws {
        let assets = directory.appendingPathComponent("Assets", isDirectory: true)
        try FileManager.default.createDirectory(at: assets, withIntermediateDirectories: true)
        var groups = [[String: Any]]()
        for (label, part) in [("Plate", Part.backgroundLayer), ("Comet", Part.symbolLayer)] {
            var images = [[String: String]]()
            for variant in allCases {
                let name = "\(label)-\(variant.rawValue).png"
                guard let image = variant.render(part) else { throw SwapError("无法绘制图标图层") }
                try DrawShots.writePNG(image, to: assets.appendingPathComponent(name))
                var specialization = ["value": name]
                if variant == .dark { specialization["appearance"] = "dark" }
                images.append(specialization)
            }
            let layer: [String: Any] = ["name": label, "image-name-specializations": images, "glass": false]
            groups.append(["name": label, "layers": [layer], "specular": false,
                           "translucency": ["enabled": false, "value": 0],
                           "shadow": ["kind": "neutral", "opacity": 0]])
        }
        let manifest: [String: Any] = [
            "fill-specializations": [["value": "system-light"], ["appearance": "dark", "value": "system-dark"]],
            "groups": groups,
            "supported-platforms": ["squares": "shared"]
        ]
        let data = try JSONSerialization.data(withJSONObject: manifest, options: [.prettyPrinted, .sortedKeys])
        try data.write(to: directory.appendingPathComponent("icon.json"), options: .atomic)
    }
}
