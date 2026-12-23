import Testing
@testable import ArchiveCore

@Suite struct BrowserKeyParserTests {
    @Test(arguments: ["return", "Enter", "RET", "↩", "↩\u{FE0E}", "↩\u{FE0F}", "⏎", "回车", "回车键"])
    func returnIsTheSamePhysicalKey(_ token: String) throws {
        for line in ["press \(token)", "key \(token)", "press \"\(token)\"", "press '\(token)'"] {
            let cmd = try #require(CommandParser.parse(line)?.command)
            #expect(cmd == .press(keys: ["return"]))
            var held = HeldState()
            let events = try EventPlanner.plan(cmd, mapping: nil, held: &held)
            #expect(events.map(\.kind) == [.keyDown, .keyUp])
            #expect(events.allSatisfy { evt in evt.key.flatMap { Keys.codes[$0] } == 36 && evt.flags == 0 })
        }
    }

    @Test func noImplicitSubmissionOrProse() throws {
        for line in ["enter", "回车", "press Return or click", "press enter,submit", "press 'enter' now",
                     "press cmd+ret urn", "press c md+return", "press \"enter+cmd\"", "hold return once"] {
            #expect(CommandParser.parse(line)?.command == nil)
        }
        let cmd = try #require(CommandParser.parse(#"type "https://example.com/return""#)?.command)
        var held = HeldState()
        let events = try EventPlanner.plan(cmd, mapping: nil, held: &held)
        #expect(!events.isEmpty && events.allSatisfy { $0.kind == .unicode })
        #expect(CommandParser.parse("press cmd + l")?.command == .press(keys: ["cmd", "l"]))
        #expect(CommandParser.parse("press ⌘+回车")?.command == .press(keys: ["cmd", "return"]))
        #expect(CommandParser.parse("press cmd+,")?.command == .press(keys: ["cmd", ","]))
        #expect(CommandParser.parse("press cmd++")?.command == .press(keys: ["cmd", "+"]))
    }

    @Test func editingAndNavigationKeysAreConsistentAcrossApps() {
        for (chord, expected) in [
            ("cmd++", ["cmd", "+"]), ("command+↑", ["cmd", "up"]), ("⌥+→", ["option", "right"]),
            ("shift+tab", ["shift", "tab"]), ("cmd+退格键", ["cmd", "delete"]),
            ("rctrl+arrowdown", ["rightcontrol", "down"]), ("cmd+del", ["cmd", "forwarddelete"]),
            ("空格键", ["space"]), ("制表键", ["tab"]), ("page_down", ["pagedown"])
        ] {
            #expect(CommandParser.parse("press " + chord)?.command == .press(keys: expected))
        }
        for line in ["press cmd+", "press cmd+++", "press cmd+nonsense", "hold mouse left now",
                     "hold mouse nowhere", "release mouse e", "hold all"] {
            #expect(CommandParser.parse(line)?.command == nil)
        }
        #expect(CommandParser.parse("release all")?.command == .release(key: "all"))
    }
}
