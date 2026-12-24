import AppKit
import Testing
@testable import ArchiveClient

@MainActor
struct WingpinMenuTests {
    @Test func placementStaysOnTheRightDisplayAndUsesTheRoomierSide() {
        let screen = CGRect(x: -1680, y: -154, width: 1680, height: 960)
        let size = CGSize(width: 232, height: 205)
        let top = CGRect(x: -22, y: screen.maxY + 1, width: 22, height: 16)
        let bottom = CGRect(x: screen.minX, y: screen.minY + 2, width: 20, height: 10)
        let first = WingpinFlyout.placement(for: size, anchor: top, visible: screen)
        let last = WingpinFlyout.placement(for: size, anchor: bottom, visible: screen)
        #expect(screen.contains(first) && first.maxY < top.minY)
        #expect(screen.contains(last) && last.minY > bottom.maxY)
        let small = CGRect(x: 0, y: 0, width: 360, height: 308)
        let anchor = CGRect(x: 162, y: 137, width: 120, height: 31)
        let menu = WingpinFlyout.placement(for: .init(width: 380, height: 500),
                                          anchor: anchor, visible: small, scrollable: true)
        #expect(small.contains(menu) && !anchor.intersects(menu))
        #expect(menu.height < 200 && menu.width <= 360)
        #expect(WingpinMenu.wholeRows(fitting: 340) == 312)
        #expect(WingpinMenu.wholeRows(fitting: 355) == 355)
    }

    @Test func navigationSkipsNotesWrapsAndCannotCommitFromAClosedMenu() {
        var calls = 0
        let actions: [WingpinMenu.Item] = [
            .init("Note"), .init("第一项", selected: true) { calls += 1 },
            .init("Note 2"), .init("Cloud") { calls += 2 },
            .init("Cloud Plus") { calls += 3 }
        ]
        let menu = WingpinMenu.Navigation(actions)
        #expect(menu.cursor == nil && menu.selected == 1)
        menu.move(1)
        #expect(menu.cursor == 3)
        menu.move(1)
        menu.move(1)
        #expect(menu.cursor == 1)
        menu.move(-1)
        #expect(menu.cursor == 4)
        menu.find("C", at: 0)
        #expect(menu.cursor == 3)
        menu.find("loud P", at: 0.3)
        #expect(menu.cursor == 4)
        menu.find("第", at: 2.1)
        #expect(menu.cursor == 1)
        menu.choose(1)
        menu.choose(0)
        menu.choose(-1)
        #expect(calls == 0)
        let empty = WingpinMenu.Navigation([.init("信息")])
        empty.move(-1)
        #expect(empty.cursor == nil)
    }

    @Test func longMenusAreBoundedAndHaveSpaceForTheCheckmark() {
        let options: [WingpinMenu.Item] = (1...64).map { index in
            .init("Model-\(index)-\(String(repeating: "x", count: index))", selected: index == 57) {}
        }
        let size = WingpinMenu.size(for: options)
        #expect(size.height == WingpinMenu.size(for: Array(options.prefix(8))).height)
        #expect(size.width == 376)
        let labels: [WingpinMenu.Item] = [
            .init("Standard 720p", symbol: "display", selected: true) {},
            .init("System Default", symbol: "desktopcomputer", selected: true) {}
        ]
        #expect(WingpinMenu.size(for: labels).width >= 215)
        #expect(WingpinMenu.size(for: [.init("简体中文") {}]).width >= 180)
        #expect(WingpinMenu.size(for: [.init("English") {}], anchor: 260).width == 260)
    }
}
