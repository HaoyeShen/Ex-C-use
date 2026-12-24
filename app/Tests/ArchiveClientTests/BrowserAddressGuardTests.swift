import ApplicationServices
import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

/// All identifiers and fields are synthetic. No browser, window or real input.
@Suite struct BrowserAddressGuardTests {
    private typealias Guard = BrowserAddressGuard
    private let url = "https://test.invalid/a?b=1#c"
    private let process = ProcessIdentity(pid: 1_900_000_002, startSec: 2, startUsec: 4)

    private func command(_ action: String, _ seq: UInt32, url alternate: String? = nil) -> WireCommand {
        let link = alternate ?? url
        var cmd = WireCommand(cmdID: "c\(seq)", line: action == "fill" ? "type \"\(link)\"" : "press return",
                              frameSeq: seq, mode: "background")
        cmd.browser_guard = action
        cmd.browser_url = link
        return cmd
    }

    private func fixture() -> (Executor, RecordingPoster) {
        let poster = RecordingPoster()
        let executor = Executor(mode: .background, targetApp: "Synthetic", poster: poster)
        executor.injected = InjectedInput()
        executor.requireCaptureBinding = true
        executor.boundTarget = { process }
        executor.targetAlive = { $0 == process }
        executor.bundleIDForPID = { $0 == process.pid ? "com.google.Chrome" : nil }
        return (executor, poster)
    }

    private final class FakeBar {
        var value = "previous"
        var range = NSRange(location: 0, length: 8)
        var number: CGWindowID = 1
        var x = 0
        var window = "window"
        var field = "field"
        var focused = true
        var secure = false
        var writable = true
        var acknowledged = true
        var reads = 0
        var writes = 0
        var onSet = {}
        var onRead = {}

        var snapshot: Guard.Focus {
            let bar = Guard.Bar(number: number, bounds: CGRect(x: x, y: 0, width: 640, height: 480),
                                window: window as CFString, element: field as CFString)
            var text = Executor.AXTextField(isSecure: secure, readValue: {
                self.reads += 1
                self.onRead()
                return self.value
            }, isSettable: { _ in self.writable }, set: { _, value in
                self.writes += 1
                self.value = value
                self.range = NSRange(location: value.utf16.count, length: 0)
                self.onSet()
                return self.acknowledged
            }, summary: {
                Issue.record("地址栏摘要不得写入回执")
                return [:]
            })
            text.readRange = { self.range }
            return Guard.Focus(bar: bar, field: text, stillFocused: { self.focused })
        }
    }

    @Test func configurationRequiresPrivateAuthenticatedBackgroundCapture() {
        var base = SessionConfig()
        base.targetApp = "Synthetic"
        base.captureMode = .app
        base.ownerToken = "synthetic"
        #expect(Guard.eligible(base))
        for change: (inout SessionConfig) -> Void in [
            { $0.mode = .drive }, { $0.mode = .guide }, { $0.mode = .dryRun },
            { $0.captureMode = .screen }, { $0.targetApp = nil }, { $0.ownerToken = nil },
            { $0.ownerToken = "" }, { $0.captureEnabled = false }, { $0.blankFrames = true },
            { $0.autoConfirm = true }, { $0.capture.targetApp = "Other" },
            { $0.brainURL = URL(string: "wss://test.invalid/v1/session")! },
        ] {
            var copy = base
            change(&copy)
            #expect(!Guard.eligible(copy))
        }
    }

    @Test func pairedAssertionsOnlyOnOneFreshBuiltInCommand() throws {
        let fill = command("fill", 3)
        var event = CommandsEvent(cmds: [fill], turn: "task:7", frameSeq: 3)
        #expect(!Guard.matches(event, task: "7"))
        event.control_active = false
        #expect(Guard.matches(event, task: "7"))
        #expect(!Guard.matches(event, task: "8"))
        for change: (inout CommandsEvent) -> Void in [
            { $0.control_active = true }, { $0.turn = nil }, { $0.turn = "7" },
            { $0.cmds.append(fill) }, { $0.frame_seq = 4 },
            { $0.cmds[0].mode = "drive" }, { $0.cmds[0].video_epoch = "video" },
            { $0.cmds[0].browser_guard = nil }, { $0.cmds[0].browser_url = nil },
            { $0.cmds[0].browser_guard = "submit" }, { $0.cmds[0].browser_guard = "other" },
            { $0.cmds[0].line = "type \"https://other.invalid/\"" }, { $0.cmds[0].ax_only = true },
        ] {
            var copy = event
            change(&copy)
            #expect(!Guard.matches(copy, task: "7"))
        }
        for invalid in ["press cmd+return", "press #1", "hold return", "press return extra", "type \"\\n\""] {
            var cmd = command("submit", 4)
            cmd.line = invalid
            #expect(Guard.Request(cmd) == nil)
        }
        for invalid in ["file:///tmp", "https://a.invalid/%0A", "http://a.invalid/%00", "https://a b/",
                        "http://a@b.invalid/", "https://", "https://a.invalid:99999", "http://a.invalid/\\x"] {
            #expect(Guard.Request(command("fill", 3, url: invalid)) == nil)
        }
        let roundtrip = try JSONDecoder().decode(WireCommand.self, from: JSONEncoder().encode(fill))
        #expect(roundtrip == fill)
        let redacted = try JSONEncoder().encode(fill.forLocalCallback)
        #expect(!String(decoding: redacted, as: UTF8.self).contains("test.invalid"))
        #expect(fill.forLocalCallback.browser_url == nil && fill.forLocalCallback.activity == nil)
    }

    @MainActor @Test func untrustedTaskOrMixedBatchIsRejectedBeforeRouting() throws {
        var config = SessionConfig()
        config.inputTap = false
        config.captureEnabled = false
        let poster = RecordingPoster()
        let client = ClientSession(config: config, recording: poster)
        defer { client.close() }
        #expect(!client.capabilities.contains(Guard.capability))
        var results = [CommandResult]()
        var logged = [String]()
        client.connection.sentTap = {
            if let batch = try? $0.payload(CommandResults.self) { results += batch.results }
        }
        client.events.log = { logged.append($0) }
        client.events.commandDone = { _, _ in Issue.record("未授权命令不应进入执行器") }
        client.handle(Envelope(type: EventType.taskUpdated, ts: 0,
                               data: ["task_id": "7", "state": "running", "title": "隔离测试"]))
        for cmds in [[command("fill", 3)], [command("submit", 4), WireCommand(cmdID: "5", line: "press return")]] {
            var event = CommandsEvent(cmds: cmds, turn: "task:7")
            event.control_active = false
            client.handle(Envelope(type: EventType.commands, ts: 0, data: try JSONValue.from(event)))
        }
        #expect(results.count == 3)
        #expect(results.allSatisfy { !$0.ok && $0.error == "stale_target" && $0.observed == Guard.stale.observedJSON })
        #expect(logged.allSatisfy { !$0.contains("test.invalid") })
        #expect(!client.busy && client.queue.isEmpty && poster.log.isEmpty)
    }

    @Test func refusedGuardCannotBecomeAnUnguardedRetry() {
        #expect(Guard.stale.error == "stale_target" && Guard.stale.via == "none")
        #expect(Guard.stale.observed == ["guard_reason": "address_unverified"])
        for line in ["type \"sample\"", "type #1 \"sample\"", "press 回车", "press cmd+return",
                     "hold return", "press cmd+v"] {
            #expect(Guard.unguardedRetry(WireCommand(cmdID: "1", line: line)))
        }
        #expect(!Guard.unguardedRetry(command("submit", 4)))
        #expect(!Guard.unguardedRetry(WireCommand(cmdID: "2", line: "press cmd+l")))
        #expect(!Guard.unguardedRetry(WireCommand(cmdID: "3", line: "release return")))
    }

    @Test func nativeBarMustBeUnderTheNativeToolbarAllTheWayToTheWindow() {
        func allowed(_ middle: String = "AXGroup", role: String = "AXTextField", sub: String? = nil,
                     id: String? = nil, name: String = "地址和搜索栏", end: String = "AXWindow") -> Bool {
            Guard.nativeBar(role: role, subrole: sub, identifier: id, name: name,
                            ancestors: ["AXGroup", "AXToolbar", middle, end])
        }
        #expect(allowed())
        #expect(allowed(name: "Address and search bar"))
        #expect(allowed(name: "網址與搜尋列"))
        #expect(allowed(id: "kOmniboxElementId", name: ""))
        #expect(!allowed(role: "AXSecureTextField"))
        #expect(!allowed(sub: "AXSecureTextField"))
        #expect(!allowed(id: "unrelated"))
        #expect(!allowed(name: "请输入网址"))
        #expect(!allowed(end: "AXSheet"))
        for role in ["AXWebArea", "AXForm", "AXMenu", "AXList", "AXRow", "AXUnknown", "AXDialog", "AXComboBox"] {
            #expect(!allowed(role))
        }
        #expect(!Guard.nativeBar(role: "AXTextField", subrole: nil, identifier: "omnibox", name: nil,
                                 ancestors: ["AXGroup", "AXWindow"]))
    }

    @Test func fillAndExplicitReturnAreTwoDistinctReceipts() throws {
        let (executor, poster) = fixture()
        let bar = FakeBar()
        let fill = try #require(Guard.Request(command("fill", 3)))
        let submit = try #require(Guard.Request(command("submit", 4)))
        let (first, previous) = executor.guardedAddress(fill, task: "7", process: process, previous: nil) { bar.snapshot }
        #expect(first.ok && first.observed.isEmpty && first.planned.isEmpty)
        #expect(bar.writes == 1 && bar.value == url && poster.log.isEmpty)
        let (second, consumed) = executor.guardedAddress(submit, task: "7", process: process, previous: previous) { bar.snapshot }
        #expect(second.ok && second.via == "pid-events" && consumed == nil)
        #expect(poster.log.map { $0.0.kind } == [.keyDown, .keyUp])
        #expect(poster.log.allSatisfy { $0.1 == .process(process.pid) && $0.0.key == "return" && $0.0.flags == 0 })
        let (again, _) = executor.guardedAddress(submit, task: "7", process: process, previous: consumed) { bar.snapshot }
        #expect(again.error == "stale_target" && again.via == "none" && poster.log.count == 2)
    }

    @Test func staleWindowAppTaskFocusOrValueNeverPostsReturn() throws {
        let fill = try #require(Guard.Request(command("fill", 3)))
        let submit = try #require(Guard.Request(command("submit", 4)))
        for change: (Executor, FakeBar) -> Void in [
            { _, b in b.number = 2 }, { _, b in b.window = "other" }, { _, b in b.field = "other" },
            { _, b in b.x = 5 }, { _, b in b.focused = false }, { _, b in b.secure = true },
            { _, b in b.range.length = 1 }, { _, b in b.value += "/" },
            { e, _ in e.boundTarget = { nil } }, { e, _ in e.targetAlive = { _ in false } },
            { e, _ in e.bundleIDForPID = { _ in "other" } }, { e, _ in e.mode = .drive },
            { e, _ in e.cancelled = { true } }, { e, b in b.onRead = { e.cancelled = { true } } },
        ] {
            let (executor, poster) = fixture()
            let bar = FakeBar()
            let (_, previous) = executor.guardedAddress(fill, task: "7", process: process, previous: nil) { bar.snapshot }
            let pending = try #require(previous)
            #expect(!pending.permits(submit, task: "8", process: process))
            #expect(!pending.permits(try #require(Guard.Request(command("submit", 3))), task: "7", process: process))
            let altered = try #require(Guard.Request(command("submit", 4, url: url + "/")))
            #expect(!pending.permits(altered, task: "7", process: process))
            change(executor, bar)
            let (refusal, consumed) = executor.guardedAddress(submit, task: "7", process: process, previous: pending) { bar.snapshot }
            #expect(refusal.error == "stale_target" && refusal.via == "none" && consumed == nil)
            #expect(poster.log.isEmpty && bar.writes == 1)
        }
    }

    @Test func secureChangedOrUnknownFieldNeverGetsTypedInto() throws {
        let fill = try #require(Guard.Request(command("fill", 3)))
        for change: (FakeBar) -> Void in [
            { $0.secure = true }, { $0.focused = false }, { $0.range.length = 1 }, { $0.writable = false },
        ] {
            let (executor, poster) = fixture()
            let bar = FakeBar()
            change(bar)
            let (refusal, _) = executor.guardedAddress(fill, task: "7", process: process, previous: nil) { bar.snapshot }
            #expect(refusal.error == "stale_target" && refusal.via == "none")
            #expect(poster.log.isEmpty && bar.writes == 0)
            if bar.secure || !bar.focused { #expect(bar.reads == 0) }
        }
    }

    @Test func delayedOmniboxValuesNeedExactBytesAndContinuousFocus() throws {
        let fill = try #require(Guard.Request(command("fill", 3)))
        for problem in ["none", "suffix", "loss", "cancel"] {
            let (executor, poster) = fixture()
            let bar = FakeBar()
            var sleeps = 0
            bar.onSet = { [weak bar] in bar?.value = "previous" }
            executor.axTypeSettleTimeout = 0.05
            executor.axTypeSleep = { [weak executor] _ in
                sleeps += 1
                if sleeps == 2 {
                    if problem == "loss" { bar.focused = false }
                    if problem == "cancel" { executor?.cancelled = { true } }
                    bar.value = fill.url + (problem == "suffix" ? "\n" : "")
                }
            }
            let (receipt, next) = executor.guardedAddress(fill, task: "7", process: process, previous: nil) { bar.snapshot }
            #expect(receipt.ok == (problem == "none"))
            #expect((next != nil) == receipt.ok)
            #expect(bar.writes == 1 && poster.log.isEmpty)
            if problem != "suffix" { #expect(sleeps == 2) }
        }
    }

    @Test func uncertainWritesAreNeverRetriedOrSubmitted() throws {
        let fill = try #require(Guard.Request(command("fill", 3)))
        for change: (Executor, FakeBar) -> Void in [
            { _, b in b.acknowledged = false },
            { e, b in b.onSet = { e.cancelled = { true } } },
            { _, b in b.onSet = { [weak b] in b?.value = "" } },
        ] {
            let (executor, poster) = fixture()
            let bar = FakeBar()
            change(executor, bar)
            let (receipt, next) = executor.guardedAddress(fill, task: "7", process: process, previous: nil) { bar.snapshot }
            #expect(!receipt.ok && receipt.error == "interrupted" && next == nil)
            #expect(poster.log.isEmpty && bar.writes == 1)
        }
    }
}
