import AppKit
import SwiftUI
import Testing
@testable import ArchiveApp

@MainActor struct TaskComposerTests {
    @Test func returnIsScopedToTheTaskEditorAndDoesNotCommitAnIMESelection() {
        for key: UInt16 in [36, 76] {
            for flags: NSEvent.ModifierFlags in [[], .numericPad, .capsLock] {
                #expect(TaskTextView.action(keyCode: key, flags: flags, marked: false, repeated: false) == .submit)
                #expect(TaskTextView.action(keyCode: key, flags: flags, marked: true, repeated: false) == .system)
                #expect(TaskTextView.action(keyCode: key, flags: flags, marked: false, repeated: true) == .ignore)
                #expect(TaskTextView.action(keyCode: key, flags: flags.union(.shift), marked: false, repeated: false) == .newLine)
            }
            for flags: NSEvent.ModifierFlags in [.option, .command, .control, [.command, .shift]] {
                #expect(TaskTextView.action(keyCode: key, flags: flags, marked: false, repeated: false) == .ignore)
            }
        }
        #expect(TaskTextView.action(keyCode: 53, flags: [], marked: false, repeated: false) == .system)
    }

    @Test func realEditorReplacesSelectionMakesNewlinesAndOnlySendsOnce() throws {
        _ = NSApplication.shared
        let text = TaskTextView(frame: .init(x: 0, y: 0, width: 270, height: 40))
        var sent = [String]()
        text.submit = { sent.append($0) }
        // Deliver directly to the fixture. No CGEvent or global input.
        func key(_ modifiers: NSEvent.ModifierFlags = [], repeatKey: Bool = false, pad: Bool = false) throws {
            let e = try #require(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: modifiers,
                timestamp: 1, windowNumber: 0, context: nil, characters: "\r", charactersIgnoringModifiers: "\r",
                isARepeat: repeatKey, keyCode: pad ? 76 : 36))
            text.keyDown(with: e)
        }
        text.string = " \n  "
        try key()
        #expect(sent.isEmpty)
        text.string = "第一行…second line"
        text.setSelectedRange(.init(location: 3, length: 1))
        try key(.shift)
        #expect(text.string == "第一行\nsecond line")
        try key(.command)
        try key(.option)
        #expect(sent.isEmpty)
        try key()
        try key(repeatKey: true)
        #expect(sent == ["第一行\nsecond line"])
        text.string = "再次发送"
        try key(.numericPad, pad: true)
        #expect(sent == ["第一行\nsecond line", "再次发送"])
    }

    @Test func shortDraftGrowsForNewlinesAndLongDraftScrollsInPlace() async throws {
        _ = NSApplication.shared
        let state = ConsoleSample().model
        state.provider = "OpenAI"
        state.status = .connected
        let host = PopoverView(state: state, maximumHeight: 610).makeController()
        let window = NSWindow(contentViewController: host)
        window.alphaValue = 0
        window.orderBack(nil)
        defer { window.orderOut(nil) }
        func height(_ value: String) async throws -> CGFloat {
            state.draft = value
            for _ in 0..<5 {
                host.view.layoutSubtreeIfNeeded()
                try await Task.sleep(for: .milliseconds(12))
            }
            return host.sizeThatFits(in: CGSize(width: 360, height: 610)).height
        }
        let initial = try await height("hello")
        let split = try await height("hello\n")
        let long = try await height(String(repeating: "第二行\n", count: 30))
        #expect(initial <= 120 && split > initial && long > split && long < 218)
        func all(_ v: NSView) -> [NSView] { [v] + v.subviews.flatMap(all) }
        let editor = try #require(all(host.view).compactMap { $0 as? TaskTextView }.first)
        let scroll = try #require(editor.enclosingScrollView)
        #expect(editor.frame.height > scroll.contentSize.height)
        #expect(editor.string == state.draft)
        let compact = try await height("")
        #expect(abs(compact - initial) < 2)
    }
}
