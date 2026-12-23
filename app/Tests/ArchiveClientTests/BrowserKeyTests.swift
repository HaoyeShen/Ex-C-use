import ApplicationServices
import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

/// Synthetic identities only. All events go to RecordingPoster; no browser is launched.
@Suite struct BrowserKeyTests {
    private let identity = ProcessIdentity(pid: 1_900_000_000, startSec: 101, startUsec: 2)

    private func fixture(_ mode: InputMode = .background) -> (Executor, RecordingPoster) {
        let poster = RecordingPoster()
        let executor = Executor(mode: mode, targetApp: "Synthetic", poster: poster)
        executor.requireCaptureBinding = true
        executor.boundTarget = { identity }
        executor.targetAlive = { $0 == identity }
        executor.bundleIDForPID = { $0 == identity.pid ? "com.google.Chrome" : nil }
        executor.frontmostPID = { nil }
        executor.frontmostWait = 0
        return (executor, poster)
    }

    @Test func chromeLocationShortcutAndReturnStayInTheBackground() throws {
        let (executor, poster) = fixture()
        executor.lastFocused = AXNode.application(pid: identity.pid)
        let address = try #require(CommandParser.parse("press cmd+l")?.command)
        #expect(executor.execute(address, mapping: nil).ok)
        #expect(executor.lastFocused == nil)
        #expect(poster.log.map { $0.0.key } == ["cmd", "l", "l", "cmd"])
        #expect(poster.log.allSatisfy { $0.1 == .process(identity.pid) })
        poster.clear()
        var requests = 0
        executor.bundleIDForPID = { pid in
            requests += 1
            #expect(pid == identity.pid)
            return "com.google.Chrome"
        }
        let enter = try #require(CommandParser.parse("press 回车")?.command)
        let receipt = executor.execute(enter, mapping: nil)
        #expect(requests == 1 && receipt.ok && receipt.via == "pid-events")
        #expect(poster.log.map { $0.0.kind } == [.keyDown, .keyUp])
        #expect(poster.log.allSatisfy { $0.1 == .process(identity.pid) && $0.0.key == "return" && $0.0.flags == 0 })
        #expect(executor.held.isEmpty)
    }

    @Test func noPostingWhenBindingIsLostReplacedOrCancelled() {
        for mode in [InputMode.drive, .background] {
            let (executor, poster) = fixture(mode)
            executor.boundTarget = { nil }
            #expect(!executor.execute(.press(keys: ["return"]), mapping: nil).ok)
            #expect(poster.log.isEmpty)
        }
        let (executor, poster) = fixture()
        executor.bundleIDForPID = { pid in
            executor.boundTarget = { ProcessIdentity(pid: pid, startSec: identity.startSec + 1, startUsec: 0) }
            return "com.google.Chrome"
        }
        #expect(executor.execute(.press(keys: ["return"]), mapping: nil).error == "stale_target")
        #expect(poster.log.isEmpty)
        let (cancelled, recorded) = fixture()
        cancelled.cancelled = { true }
        #expect(!cancelled.execute(.press(keys: ["return"]), mapping: nil).ok)
        #expect(recorded.log.isEmpty)
    }

    @Test func ambiguousNativeConfirmNeverFallsThroughToASecondSubmission() {
        for status in [AXError.cannotComplete, .failure, .invalidUIElement] {
            let result = Executor.axKeyResult(status, postedAt: 0, planned: [], summary: [:])
            #expect(result?.ok == false)
            if status != .invalidUIElement { #expect(result?.error?.hasPrefix("press_unconfirmed") == true) }
        }
        #expect(Executor.axKeyResult(.actionUnsupported, postedAt: 0, planned: [], summary: [:]) == nil)
        #expect(Executor.axKeyResult(.notImplemented, postedAt: 0, planned: [], summary: [:]) == nil)
        #expect(Executor.axKeyResult(.success, postedAt: 0, planned: [], summary: [:])?.ok == true)
    }

    @Test func selectedAddressIsReplacedExactlyOnce() {
        let (executor, poster) = fixture()
        executor.axTypeSettleTimeout = 0
        let old = "https://example.com/旧网址", new = "https://example.org/"
        for ignored in [false, true] {
            var value = old
            var writes: [String] = []
            var field = Executor.AXTextField(readValue: { value },
                isSettable: { $0 == kAXValueAttribute },
                set: { _, text in writes.append(text); if !ignored { value = text }; return true })
            field.readRange = { NSRange(location: 0, length: old.utf16.count) }
            let result = executor.axType(new, field: field, planned: [])
            #expect(result?.ok == !ignored)
            if ignored { #expect(result?.error == "replacement_unverified") }
            #expect(value == (ignored ? old : new))
            #expect(writes == [new] && poster.log.isEmpty)
        }
    }

    @Test func fallbackOnlyBeforeAnyWriteAndNoReplayAfterCancellation() {
        let (executor, _) = fixture()
        var field = Executor.AXTextField(readValue: { "old" }, isSettable: { _ in false },
            set: { _, _ in Issue.record("unsupported write"); return false })
        field.readRange = { NSRange(location: 0, length: 3) }
        #expect(executor.axType("new", field: field, planned: []) == nil)

        var cancelled = false
        var writes = 0
        executor.cancelled = { cancelled }
        field.isSettable = { _ in true }
        field.set = { _, _ in writes += 1; cancelled = true; return true }
        #expect(executor.axType("new", field: field, planned: [])?.error == "replacement_unverified")
        #expect(writes == 1)
    }

    @Test func changedSelectionIsNotOverwrittenAndSecureRangesStayUnread() {
        let (executor, _) = fixture()
        var reads = 0
        var field = Executor.AXTextField(readValue: { "old" }, isSettable: { _ in true },
                                        set: { _, _ in Issue.record("unexpected write"); return false })
        field.readRange = { reads += 1; return NSRange(location: 0, length: reads == 1 ? 3 : 0) }
        #expect(executor.axType("new", field: field, planned: [])?.error == "stale_target")
        field.isSecure = true
        field.readValue = { Issue.record("secure value queried"); return nil }
        field.readRange = { Issue.record("secure range queried"); return nil }
        field.set = { _, _ in true }
        #expect(executor.axType("fixture", field: field, planned: [])?.ok == true)
    }
}
