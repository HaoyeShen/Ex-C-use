import AppKit
import ScreenCaptureKit
import SwiftUI
import Testing
@testable import ArchiveApp

/// Optional WindowServer test. Only this synthetic background and this test
/// process's own panel are eligible. No desktop rectangle or overlay capture.
@MainActor
private final class GlassPreviewWindow: NSWindow {
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}

private struct GlassWallpaper: View {
    let light: Bool
    var body: some View {
        GeometryReader { space in
            let w = space.size.width
            let h = space.size.height
            let darkColors = [Color(red: 0.035, green: 0.08, blue: 0.18),
                              Color(red: 0.085, green: 0.21, blue: 0.42),
                              Color(red: 0.08, green: 0.10, blue: 0.22)]
            let lightColors = [Color(red: 0.71, green: 0.88, blue: 1),
                               Color(red: 0.87, green: 0.86, blue: 1),
                               Color(red: 0.77, green: 0.94, blue: 0.97)]
            ZStack {
                LinearGradient(colors: light ? lightColors : darkColors, startPoint: .topLeading, endPoint: .bottomTrailing)
                ForEach(0..<5) { i in
                    let step = CGFloat(i) * 24
                    Path { p in
                        p.move(to: CGPoint(x: -10, y: h * 0.77 + step))
                        p.addCurve(to: CGPoint(x: w * 0.86 + step, y: -34),
                                   control1: CGPoint(x: 0.37 * w, y: h * 0.98 + step),
                                   control2: CGPoint(x: w * 0.42 + step, y: h * 0.29))
                    }
                    .stroke(LinearGradient(colors: [.cyan, .blue, .indigo], startPoint: .leading,
                                            endPoint: .trailing), lineWidth: 36)
                    .opacity(light ? 0.26 : 0.40)
                }
            }
        }
        .clipped()
    }
}

@MainActor
@Test(.enabled(if: ProcessInfo.processInfo.environment["ECU_GLASS_FIXTURES"] != nil))
func renderOwnGlassFixtures() async throws {
    let folder = try #require(ProcessInfo.processInfo.environment["ECU_GLASS_FIXTURES"])
    _ = NSApplication.shared
    NSApp.setActivationPolicy(.accessory)
    let screen = try #require(NSScreen.main)
    let scale = screen.backingScaleFactor
    for light in [false, true] {
        for details in [false, true] {
            let sample = ConsoleSample()
            if !details { sample.stop() }
            let console = PopoverView(state: sample.model, sample: sample, showDetails: details)
            let size = console.makeController().preferredContentSize
            let target = CGRect(x: screen.frame.minX - size.width - 62, y: screen.frame.minY,
                                width: size.width + 64, height: ceil(size.height) + 64)
            try #require(NSScreen.screens.allSatisfy { $0.frame.intersection(target).width <= 2.01 })
            let win = GlassPreviewWindow(contentRect: target, styleMask: .borderless, backing: .buffered, defer: false, screen: screen)
            defer { win.orderOut(nil); win.close() }
            win.isReleasedWhenClosed = false
            win.hasShadow = false
            win.isOpaque = true
            win.ignoresMouseEvents = true
            win.isRestorable = false
            win.level = NSWindow.Level(rawValue: NSWindow.Level.normal.rawValue - 1)
            win.animationBehavior = .none
            win.appearance = NSAppearance(named: light ? .aqua : .darkAqua)
            win.colorSpace = .sRGB
            let view = ZStack {
                GlassWallpaper(light: light)
                console.shadow(color: .black.opacity(light ? 0.13 : 0.30), radius: 12, y: 7)
            }.frame(width: target.width, height: target.height)
            let host = NSHostingView(rootView: view)
            host.sizingOptions = []
            win.contentView = host
            win.setFrame(target, display: false)
            win.orderBack(nil)
            win.display()
            try await Task.sleep(for: .milliseconds(460))
            let shareable = try await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: false)
            let window = try #require(shareable.windows.first {
                $0.owningApplication?.processID == getpid() && $0.windowID == CGWindowID(win.windowNumber)
            })
            try #require(win.isVisible && !win.isKeyWindow && window.frame.size == target.size)
            let filter = SCContentFilter(desktopIndependentWindow: window)
            let config = SCStreamConfiguration()
            config.width = Int(target.width * scale)
            config.height = Int(target.height * scale)
            config.showsCursor = false
            config.ignoreShadowsSingleWindow = true
            let image = try await SCScreenshotManager.captureImage(contentFilter: filter, configuration: config)
            try #require(image.width == config.width && image.height == config.height)
            let png = try #require(NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:]))
            let name = (light ? "light" : "dark") + (details ? "-expanded" : "-compact")
            try png.write(to: URL(fileURLWithPath: folder).appendingPathComponent(name + ".png"))
        }
    }
}
