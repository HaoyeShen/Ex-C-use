import AppKit
import Foundation
import Testing
import SwiftUI
import ArchiveCore
@testable import ArchiveApp

@MainActor @Suite(.serialized)
struct HarnessDiscoveryTests {
    private func row(_ id: String = "codex", _ state: String = "available",
                     icon: String = "Fixture.app", variant: String = "") -> HarnessEntry {
        .init(id: id, title: id, icon: icon, planner: id == "ollama" ? "Local" : "",
              variant: variant, state: state, hasSkill: false)
    }

    @Test func onlySupportedClientsAreActionableAndAppStatusIsIndependent() {
        var checked: [String] = []
        let found = HarnessIO.withApplicationStatus([
            row("codex", "available"), row("codex", "configured"), row("unknown"), row("togedoc", "unsupported"),
            row("claude-code", "loaded", variant: "CLI"), row("ollama", "unsupported"),
            row("antigravity", "configured", icon: "Second.app")
        ]) { name in
            checked.append(name)
            return name == "Fixture.app"
        }
        #expect(checked == ["Fixture.app", "Second.app"])
        let inventory = HarnessInventory(snapshot: found)
        #expect(inventory.clients.map(\.id) == ["codex", "claude-code", "antigravity"])
        #expect(inventory.rows.count == 4) // local planner stays available to the model picker
        #expect(inventory.clients[0].applicationRunning == true && !inventory.clients[0].running)
        #expect(inventory.clients[1].applicationRunning == nil && inventory.clients[1].running)
        #expect(inventory.clients[2].applicationRunning == false && inventory.clients[2].installed)
        #expect(!row("unrecognized").canRegister)
        #expect(!row("codex", "unrecognized").canRegister)
        #expect(!row("ollama", "unsupported").canRegister)
    }

    private final class Scanner: @unchecked Sendable {
        private let lock = NSLock()
        private var queue: [[HarnessEntry]?] = []
        private var calls = 0
        var count: Int { lock.withLock { calls } }
        let gate = DispatchSemaphore(value: 0)
        func send(_ rows: [HarnessEntry]?) { lock.withLock { queue.append(rows) } }
        func inspect(_ url: URL) throws -> [HarnessEntry] {
            let pair = lock.withLock { () -> (Int, [HarnessEntry]?) in
                calls += 1
                return (calls, queue.isEmpty ? [] : queue.removeFirst())
            }
            if pair.0 == 1 && gate.wait(timeout: .now()+3) != .success { throw CocoaError(.fileReadUnknown) }
            guard let rows = pair.1 else { throw CocoaError(.fileReadUnknown) }
            return rows
        }
    }

    private func eventually(_ condition: () -> Bool) async throws {
        let end = ContinuousClock.now.advanced(by: .seconds(4))
        while !condition() && ContinuousClock.now < end { try await Task.sleep(for: .milliseconds(10)) }
        try #require(condition())
    }

    @Test func coalescesSilentRefreshAndRecoversFromFailuresWithoutWriting() async throws {
        let feed = Scanner()
        feed.send([])
        feed.send([row()])
        feed.send(nil)
        feed.send([row("codex","loaded")])
        feed.send([])
        let inventory = HarnessInventory(inspect: feed.inspect)
        inventory.refresh(quiet: true)
        try await eventually { feed.count == 1 }
        for _ in 0..<20 { inventory.refresh(quiet: true) }
        #expect(!inventory.scanning && inventory.inFlight && feed.count == 1)
        for _ in 0..<20 { inventory.refresh(quiet: true, afterCurrent: true) }
        feed.gate.signal()
        try await eventually { !inventory.inFlight && feed.count == 2 }
        #expect(inventory.clients.first?.installed == false)
        inventory.refresh(quiet: true)
        try await eventually { !inventory.inFlight }
        #expect(inventory.scanFailed && inventory.clients.count == 1)
        inventory.refresh(quiet: true)
        try await eventually { !inventory.inFlight }
        #expect(!inventory.scanFailed && inventory.clients.first?.running == true)
        inventory.refresh(quiet: true)
        try await eventually { !inventory.inFlight }
        #expect(inventory.clients.isEmpty && feed.count == 5)
        let frozen = HarnessInventory(snapshot: [row()], inspect: feed.inspect)
        frozen.refresh()
        #expect(!frozen.inFlight && frozen.clients.count == 1)
    }

    @Test func anEmptyOpenPageDiscoversAnInstallAndTracksLaunchAndQuit() async throws {
        _ = NSApplication.shared
        let feed = Scanner()
        feed.send([])
        feed.gate.signal()
        let inventory = HarnessInventory(inspect: feed.inspect)
        let sample = SwapModel()
        let window = AppWindows.make("connections", state: sample.sample.model, swap: sample, links: inventory)
        window.isReleasedWhenClosed = false
        window.alphaValue = 0
        window.ignoresMouseEvents = true
        window.orderBack(nil)
        defer { window.close() }
        let root = try #require((window.contentView as? NSHostingView<ArchiveHub>)?.rootView)
        try await eventually { feed.count >= 1 && !inventory.inFlight }
        #expect(inventory.clients.isEmpty)
        var active = row()
        active.applicationRunning = true
        feed.send([active])
        root.refreshVisibleClients(afterCurrent: true)
        try await eventually { inventory.clients.first?.applicationRunning == true }
        active.applicationRunning = false
        feed.send([active])
        root.refreshVisibleClients(afterCurrent: true)
        try await eventually { inventory.clients.first?.applicationRunning == false }
        feed.send([])
        root.refreshVisibleClients(afterCurrent: true)
        try await eventually { inventory.clients.isEmpty }
        #expect(inventory.busy == nil)
        root.navigation.back()
        // The dashboard shows the loaded-client count and must stay current.
        feed.send([row("codex", "loaded")])
        root.refreshVisibleClients()
        try await eventually { inventory.clients.first?.running == true && !inventory.inFlight }
        root.navigation.show(.history)
        root.refreshVisibleClients()
        #expect(!inventory.inFlight)
        window.orderOut(nil)
        root.navigation.show(.connections)
        root.refreshVisibleClients()
        #expect(!inventory.inFlight)
    }
}
