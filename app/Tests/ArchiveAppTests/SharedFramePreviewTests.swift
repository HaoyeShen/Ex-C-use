import AppKit
import ArchiveClient
import ArchiveCore
import Testing
@testable import ArchiveApp

@MainActor
struct SharedFramePreviewTests {
    private static func jpeg() throws -> Data {
        let bitmap = try #require(CGContext(data: nil, width: 1280, height: 720, bitsPerComponent: 8,
                                             bytesPerRow: 0, space: CGColorSpaceCreateDeviceRGB(),
                                             bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue))
        bitmap.setFillColor(red: 0, green: 0.6, blue: 0.8, alpha: 1)
        bitmap.fill(CGRect(x: 0, y: 0, width: 1280, height: 720))
        bitmap.setFillColor(gray: 0, alpha: 1)
        bitmap.fill(CGRect(x: 320, y: 260, width: 640, height: 200))
        let image = try #require(bitmap.makeImage())
        return try #require(NSBitmapImageRep(cgImage: image).representation(using: .jpeg, properties: [:]))
    }

    @Test func maskedRegionRemainsBlackAndPreviewIsSmall() throws {
        let thumbnail = try #require(SharedFramePreview.downsample(Self.jpeg()))
        #expect(thumbnail.width == 432 && thumbnail.height == 243)
        let bitmap = NSBitmapImageRep(cgImage: thumbnail)
        let center = try #require(bitmap.colorAt(x: 216, y: 121)?.usingColorSpace(.sRGB))
        #expect(max(center.redComponent, center.greenComponent, center.blueComponent) < 0.04)
        let outer = try #require(bitmap.colorAt(x: 30, y: 30)?.usingColorSpace(.sRGB))
        #expect(outer.blueComponent > 0.65)
        #expect(SharedFramePreview.downsample(Data([1, 2, 3])) == nil)
    }

    @Test func appScopeCannotShowFullDisplayOrAnotherApplication() {
        var cfg = SessionConfig()
        cfg.captureMode = .app
        cfg.targetApp = "Fixture"
        #expect(SharedFramePreview.matches(mode: .app, target: "Fixture", config: cfg, windows: 1))
        #expect(!SharedFramePreview.matches(mode: .app, target: "Other", config: cfg, windows: 1))
        #expect(!SharedFramePreview.matches(mode: .app, target: "Fixture", config: cfg, windows: nil))
        #expect(!SharedFramePreview.matches(mode: .app, target: "Fixture", config: cfg, windows: 0))
        #expect(!SharedFramePreview.matches(mode: .screen, target: nil, config: cfg, windows: 1))
        cfg.captureMode = .screen
        cfg.targetApp = nil
        #expect(SharedFramePreview.matches(mode: .screen, target: nil, config: cfg, windows: nil))
        #expect(!SharedFramePreview.matches(mode: .app, target: "Fixture", config: cfg, windows: nil))
        cfg.blankFrames = true
        #expect(!SharedFramePreview.matches(mode: .screen, target: nil, config: cfg, windows: nil))
        cfg.blankFrames = false
        cfg.captureEnabled = false
        #expect(!SharedFramePreview.matches(mode: .screen, target: nil, config: cfg, windows: nil))
    }

    @Test func hidingTheLastViewerOrRevokingDuringDecodeCannotRedisplayAFrame() async throws {
        let jpeg = try Self.jpeg()
        let store = SharedFramePreview()
        let a = UUID(), b = UUID()
        var calls = 0
        store.receive(jpeg, age: 0) { calls += 1; return true }
        #expect(!store.visible)
        store.setVisible(true, id: a)
        store.setVisible(true, id: b)
        store.receive(jpeg, age: 0) { calls += 1; return true }
        store.clear()
        try await Task.sleep(for: .milliseconds(40))
        #expect(calls == 0 && store.image == nil)
        store.receive(jpeg, age: 0) { calls += 1; return true }
        for _ in 0..<100 where store.image == nil { try await Task.sleep(for: .milliseconds(10)) }
        try #require(calls == 1 && store.image != nil)
        store.setVisible(false, id: a)
        #expect(store.visible && store.image != nil)
        store.setVisible(false, id: b)
        #expect(!store.visible && store.image == nil)
        store.setVisible(true, id: a)
        store.receive(jpeg, age: 0) { false }
        try await Task.sleep(for: .milliseconds(40))
        #expect(store.image == nil)
        store.receive(jpeg, age: 100) { calls += 1; return true }
        #expect(calls == 1 && store.image == nil)
    }

    @Test func pauseDisconnectDisclosureAndScopeChangesClearImmediately() async throws {
        let jpeg = try Self.jpeg()
        let state = ConsoleSample().model
        let store = state.sharedFramePreview
        store.setVisible(true, id: UUID())
        let blocks: [() -> Void] = [
            { state.label = .paused }, { state.status = .off },
            { state.needsDisclosure = true }, { state.captureChanged(true) }
        ]
        for block in blocks {
            state.status = .connected
            state.label = .idle
            state.needsDisclosure = false
            store.receive(jpeg, age: 0) { true }
            for _ in 0..<100 where store.image == nil { try await Task.sleep(for: .milliseconds(10)) }
            try #require(store.image != nil)
            block()
            #expect(store.image == nil)
        }
    }

    @Test func motionLoopsWithoutResettingAndPausesWithoutRebuildingLayers() {
        let size = CGSize(width: 620, height: 390)
        for light in SettingsSurface.lights {
            let start = LiquidBackdrop.center(of: light, size: size, phase: 0)
            let half = LiquidBackdrop.center(of: light, size: size, phase: 0.5)
            let end = LiquidBackdrop.center(of: light, size: size, phase: 1)
            #expect(abs(start.x - end.x) < 0.001 && abs(start.y - end.y) < 0.001)
            #expect(abs(start.x - half.x) > 100 && abs(start.y - half.y) > 80)
        }
        let view = LiquidBackdrop.Lights(frame: CGRect(origin: .zero, size: size))
        view.setPalette(dark: true)
        view.needsLayout = true
        view.layoutSubtreeIfNeeded()
        let plane = view.plane
        #expect(plane.speed == 0 && plane.sublayers?.count == 4)
        view.setPlaying(true)
        #expect(plane.speed == 1)
        view.setPlaying(false)
        #expect(plane.speed == 0)
        #expect(plane.sublayers?.allSatisfy { $0.animation(forKey: "drift") != nil } == true)
    }
}
