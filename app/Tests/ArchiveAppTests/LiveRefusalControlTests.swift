import AppKit
import ArchiveClient
import ArchiveCore
import SwiftUI
import Testing
@testable import ArchiveApp

@Suite @MainActor struct LiveRefusalControlTests {
    private func rehearsal() -> (AppState, ClientSession) {
        let state = ConsoleSample().model
        var config = SessionConfig()
        config.mode = .dryRun
        config.inputTap = false
        config.captureEnabled = false
        config.maxConsecutiveRefusals = state.maxConsecutiveRefusals
        let session = ClientSession(config: config)
        state.session = session
        return (state, session)
    }

    @Test func clampAlsoPersistsAndReachesTheExistingSession() {
        let (state, session) = rehearsal()
        defer { session.close() }
        for (input, expected) in [(3, 3), (99, 30), (0, 8), (1, 1)] {
            state.maxConsecutiveRefusals = input
            #expect(state.maxConsecutiveRefusals == expected)
            #expect(state.defaults.integer(forKey: "maxConsecutiveRefusals") == expected)
            #expect(session.refusalLimit.value == expected)
            #expect(state.session === session)
        }
    }

    @Test func controlsStepperUpdatesTheRunningSession() async throws {
        _ = NSApplication.shared
        let (state, session) = rehearsal()
        defer { session.close() }
        let window = AppWindows.make("controls", state: state, links: HarnessInventory(snapshot: []))
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.close() }
        let host = try #require(window.contentView as? NSHostingView<ArchiveHub>)
        let current = session.refusalLimit
        #expect(host.rootView.navigation.section == .controls)
        #expect(current.value == 8)

        func descendants(_ v: NSView) -> [NSView] {
            [v] + v.subviews.flatMap { descendants($0) }
        }
        func findStepper() -> NSStepper? {
            host.layoutSubtreeIfNeeded()
            return descendants(host).compactMap { $0 as? NSStepper }.first
        }
        host.layoutSubtreeIfNeeded()
        try await Task.sleep(for: .milliseconds(100))
        #expect(findStepper() == nil)
        for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
            let input = try #require(NSEvent.mouseEvent(with: type,
                location: CGPoint(x: window.frame.width / 2 + 58, y: window.frame.height - 52),
                modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber,
                context: nil, eventNumber: 1, clickCount: 1, pressure: 1))
            window.sendEvent(input)
        }
        for _ in 0..<50 where findStepper() == nil { try await Task.sleep(for: .milliseconds(20)) }
        let stepper = try #require(findStepper())
        #expect(stepper.isEnabled)
        // Exercise the actual target/action of this private test window. No input
        // synthesis, system accessibility access or real desktop session.
        stepper.doubleValue += stepper.increment
        #expect(stepper.sendAction(stepper.action, to: stepper.target))
        for _ in 0..<50 where current.value != 9 { try await Task.sleep(for: .milliseconds(10)) }
        #expect(current.value == 9)
        #expect(state.maxConsecutiveRefusals == 9)
        stepper.doubleValue -= stepper.increment
        #expect(stepper.sendAction(stepper.action, to: stepper.target))
        for _ in 0..<50 where current.value != 8 { try await Task.sleep(for: .milliseconds(10)) }
        #expect(current.value == 8)
        #expect(state.session === session)
    }
}
