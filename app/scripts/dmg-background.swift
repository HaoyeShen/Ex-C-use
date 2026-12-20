// 用系统字体和矢量图形绘制 Finder 的普通与 Retina 安装背景。
import AppKit

guard CommandLine.arguments.count == 3 else { exit(64) }
let output = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
let version = CommandLine.arguments[2]
let width: CGFloat = 640, height: CGFloat = 370

func color(_ rgb: Int, alpha: CGFloat = 1) -> NSColor {
    NSColor(srgbRed: CGFloat(rgb >> 16) / 255, green: CGFloat((rgb >> 8) & 255) / 255,
            blue: CGFloat(rgb & 255) / 255, alpha: alpha)
}
func label(_ value: String, top: CGFloat, size: CGFloat, weight: NSFont.Weight, ink: Int) {
    let attributes: [NSAttributedString.Key: Any] = [
        .font: NSFont.systemFont(ofSize: size, weight: weight), .foregroundColor: color(ink)
    ]
    let text = value as NSString
    let box = text.size(withAttributes: attributes)
    text.draw(at: NSPoint(x: (width - box.width) / 2, y: height - top - box.height), withAttributes: attributes)
}
func point(_ x: CGFloat, _ y: CGFloat) -> NSPoint { NSPoint(x: x, y: height - y) }
func draw() {
    let frame = NSRect(x: 0, y: 0, width: width, height: height)
    NSGradient(starting: color(0xFCFDFF), ending: color(0xE6F4FF))!.draw(in: frame, angle: -90)
    for center in [point(-70, 344), point(700, 18)] {
        for radius in stride(from: CGFloat(120), through: 256, by: 22) {
            let ring = NSBezierPath()
            ring.appendArc(withCenter: center, radius: radius, startAngle: 0, endAngle: 360)
            color(0x399FEE, alpha: 0.085).setStroke()
            ring.lineWidth = 1
            ring.stroke()
        }
    }
    label("安装 Ex C-use", top: 30, size: 27, weight: .bold, ink: 0x102E50)
    label("将左侧的应用拖到右侧的「应用程序」文件夹", top: 76, size: 15, weight: .medium, ink: 0x3B5875)
    for x in [CGFloat(163), 477] {
        let plate = NSBezierPath(roundedRect: NSRect(x: x - 87, y: height - 284, width: 174, height: 167),
                                 xRadius: 30, yRadius: 30)
        color(0xFFFFFF, alpha: 0.86).setFill()
        plate.fill()
        color(0xD8E8F7).setStroke()
        plate.lineWidth = 1
        plate.stroke()
    }
    let arrow = NSBezierPath()
    arrow.move(to: point(284, 188))
    arrow.line(to: point(354, 188))
    arrow.move(to: point(337, 171))
    arrow.line(to: point(354, 188))
    arrow.line(to: point(337, 205))
    arrow.lineCapStyle = .round
    arrow.lineJoinStyle = .round
    arrow.lineWidth = 5
    color(0x0579D4).setStroke()
    arrow.stroke()
    label("v\(version)    ·    Apple Silicon    ·    macOS 14+", top: 317, size: 13, weight: .medium, ink: 0x4A6986)
}
for scale in [1, 2] {
    let bmp = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(width) * scale,
                               pixelsHigh: Int(height) * scale, bitsPerSample: 8, samplesPerPixel: 4,
                               hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                               bytesPerRow: 0, bitsPerPixel: 0)!
    bmp.size = NSSize(width: width, height: height)
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: bmp)!
    draw()
    NSGraphicsContext.restoreGraphicsState()
    let name = scale == 1 ? "background.png" : "background@2x.png"
    try bmp.representation(using: .png, properties: [:])!.write(to: output.appendingPathComponent(name))
}
