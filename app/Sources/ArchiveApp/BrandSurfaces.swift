import AppKit
import ArchiveClient
import SwiftUI

/// Console, popover and setup use the unboxed symbol on their own background.
struct ArchiveEmblem: View {
    @Environment(\.colorScheme) private var scheme
    private static let day = BrandIcon.light.render(.emblem, pixels: 192)
    private static let night = BrandIcon.dark.render(.emblem, pixels: 192)

    var body: some View {
        if let art = scheme == .dark ? Self.night : Self.day {
            Image(decorative: art, scale: 2)
                .resizable().interpolation(.high).scaledToFit()
                .accessibilityHidden(true)
        }
    }
}

/// Rounded monoline lettering in an optical 20 point grid.
private struct WingLetterform: Shape {
    let accent: Bool
    func path(in rect: CGRect) -> Path {
        var p = Path()
        func m(_ x: CGFloat, _ y: CGFloat) { p.move(to: .init(x: x, y: y)) }
        func l(_ x: CGFloat, _ y: CGFloat) { p.addLine(to: .init(x: x, y: y)) }
        func c(_ a: CGFloat, _ b: CGFloat, _ d: CGFloat, _ e: CGFloat, _ x: CGFloat, _ y: CGFloat) {
            p.addCurve(to: .init(x: x, y: y), control1: .init(x: a, y: b), control2: .init(x: d, y: e))
        }
        func ring(_ x: CGFloat) { p.addEllipse(in: CGRect(x: x, y: 6.6, width: 8.25, height: 8.55)) }
        func arch(_ x: CGFloat) {
            m(x, 6.7)
            l(x, 15)
            m(x, 10.2)
            c(x + 0.1, 5.7, x + 7.35, 5.0, x + 7.35, 10.0)
            l(x + 7.35, 15)
        }
        // The two dots follow the appearance of the symbol.
        if accent {
            for x in [CGFloat(21.5), 59.25] {
                p.addEllipse(in: CGRect(x: x - 1.47, y: 1.45, width: 2.94, height: 2.94))
            }
        } else {
            m(1.5, 2.6)
            l(4.65, 14.1)
            c(5, 15.5, 6.3, 15.45, 6.7, 14.1)
            l(9.85, 4.05)
            l(13, 14.1)
            c(13.45, 15.45, 14.7, 15.5, 15.1, 14.1)
            l(18.25, 2.6)
            for x in [CGFloat(21.5), 59.25] {
                m(x, 6.7)
                l(x, 15)
            }
            arch(25.7)
            ring(36.3)
            m(44.55, 6.75)
            l(44.55, 15.25)
            c(44.55, 19.2, 40.55, 20.85, 37.05, 18.5)
            ring(48.2)
            m(48.2, 6.75)
            l(48.2, 19.05)
            arch(63.5)
            p = p.strokedPath(StrokeStyle(lineWidth: 2.05, lineCap: .round, lineJoin: .round))
        }
        return p.applying(.init(scaleX: rect.width / 72.8, y: rect.height / 20.5))
    }
}

struct WingpinWordmark: View {
    var size: CGFloat = 18
    @Environment(\.colorScheme) private var scheme
    var body: some View {
        ZStack {
            WingLetterform(accent: false)
            WingLetterform(accent: true).foregroundStyle(
                scheme == .dark
                    ? Color(red: 0.36, green: 0.89, blue: 1)
                    : Color(red: 0.02, green: 0.44, blue: 0.99))
        }
        .frame(width: 72.8 * size / 18, height: 20.5 * size / 18)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Wingpin")
    }
}

enum StatusIcon {
    static func image(running: Bool, variant: BrandIcon = .light, highContrast: Bool = false) -> NSImage {
        let dark = variant == .dark
        let foreground = running ? (dark ? 0x66D9FF : 0x104FC2) : 0
        let droplet = running ? (dark ? 0x58FFE3 : 0x007C87) : 0
        let image = NSImage(size: NSSize(width: 18, height: 18), flipped: true) { _ in
            guard let c = NSGraphicsContext.current?.cgContext else { return false }
            c.saveGState()
            defer { c.restoreGState() }
            c.scaleBy(x: 0.18, y: 0.18)
            func fill(_ shape: CGPath, _ rgb: Int) {
                c.setFillColor(CGColor(srgbRed: CGFloat(rgb >> 16 & 255) / 255,
                                       green: CGFloat(rgb >> 8 & 255) / 255,
                                       blue: CGFloat(rgb & 255) / 255, alpha: 1))
                c.addPath(shape)
                c.fillPath()
            }
            fill(AzureArtwork.smallMark, highContrast && running ? (dark ? 0xFFFFFF : 0x001834) : foreground)
            fill(AzureArtwork.smallDrop, droplet)
            return true
        }
        image.isTemplate = !running
        return image
    }
}

/// Use the appearance of the menu item itself (it can differ from the app on a
/// light wallpaper). Never modify an installed bundle or its Finder metadata.
final class BrandAppearance {
    private var appObserver: NSKeyValueObservation?
    private var barObserver: NSKeyValueObservation?
    private var contrastObserver: NSObjectProtocol?
    private weak var button: NSStatusBarButton?
    private var running = false
    private var previous: BrandIcon?

    func start(button: NSStatusBarButton?) {
        self.button = button
        appObserver = NSApp.observe(\.effectiveAppearance, options: [.initial, .new]) { [weak self] _, _ in
            DispatchQueue.main.async { self?.applyApplicationIcon() }
        }
        barObserver = button?.observe(\.effectiveAppearance, options: [.new]) { [weak self] _, _ in
            DispatchQueue.main.async { self?.redraw() }
        }
        if let contrastObserver { NSWorkspace.shared.notificationCenter.removeObserver(contrastObserver) }
        contrastObserver = NSWorkspace.shared.notificationCenter.addObserver(
            forName: NSWorkspace.accessibilityDisplayOptionsDidChangeNotification,
            object: nil, queue: .main) { [weak self] _ in self?.redraw() }
        redraw()
    }

    func setRunning(_ next: Bool) {
        guard next != running else { return }
        running = next
        redraw()
    }

    private func redraw() {
        guard let button else { return }
        button.image = StatusIcon.image(running: running, variant: .resolve(button.effectiveAppearance),
                                        highContrast: NSWorkspace.shared.accessibilityDisplayShouldIncreaseContrast)
    }

    private func applyApplicationIcon() {
        let variant = BrandIcon.resolve(NSApp.effectiveAppearance)
        guard variant != previous else { return }
        let resource = variant == .dark ? "AppIconDark" : "AppIcon"
        if let url = Bundle.main.url(forResource: resource, withExtension: "icns"),
           let image = NSImage(contentsOf: url) {
            NSApp.applicationIconImage = image
            previous = variant
        }
    }

    deinit {
        if let contrastObserver { NSWorkspace.shared.notificationCenter.removeObserver(contrastObserver) }
    }
}
