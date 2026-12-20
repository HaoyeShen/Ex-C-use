import AppKit
import CoreGraphics
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

@Suite struct NativeWindowTests {
    let map = Mapping(shotW:400, shotH:200,
        display:DisplayGeometry(id:1,x:0,y:0,widthPt:200,heightPt:100,scale:2))

    func row(_ id: UInt32, _ pid: Int32, _ frame: CGRect,
             layer: Int = 0, alpha: Double = 1, onscreen: Bool = true) -> [String: Any] {
        [kCGWindowNumber as String: NSNumber(value:id), kCGWindowOwnerPID as String: NSNumber(value:pid),
         kCGWindowLayer as String:NSNumber(value:layer), kCGWindowAlpha as String:NSNumber(value:alpha),
         kCGWindowIsOnscreen as String:onscreen, kCGWindowBounds as String:frame.dictionaryRepresentation,
         kCGWindowName as String:"Window \(id)"]
    }

    func collect(_ rows: [[String:Any]], privateMode: Bool = false, bound: ProcessIdentity? = nil,
                 changed: Int32? = nil) -> [NativeWindowScope] {
        NativeWindows.collect(rows:rows, mapping:map, privateMode:privateMode, bound:bound, ownPID:99,
            identity:{ pid in ProcessIdentity(pid:pid, startSec:pid == changed ? 2:1, startUsec:0) },
            application:{ pid in ("App \(pid)", "test.app.\(pid)") })
    }

    @Test func returnsOnlyVisibleSharedWindowsWithPixelBounds() {
        let front = row(1,1,CGRect(x:0,y:0,width:100,height:100))
        let behind = row(2,2,CGRect(x:50,y:0,width:150,height:100))
        let covered = row(3,3,CGRect(x:5,y:5,width:20,height:20))
        let own = row(4,99,CGRect(x:0,y:0,width:200,height:100))
        let hidden = row(5,5,CGRect(x:0,y:0,width:30,height:30),onscreen:false)
        let transparent = row(6,6,CGRect(x:0,y:0,width:30,height:30),alpha:0)
        let elsewhere = row(7,7,CGRect(x:500,y:0,width:20,height:20))
        let systemOverlay = row(8,8,CGRect(x:0,y:0,width:40,height:40),layer:100)
        let scopes = collect([own,front,behind,covered,hidden,transparent,elsewhere,systemOverlay])
        #expect(scopes.map(\.info.id) == [1,2])
        #expect(scopes[0].info.bounds == [0,0,200,200])
        #expect(scopes[1].info.bounds == [100,0,300,200])
        #expect(scopes[0].info.app == "App 1" && scopes[0].info.app_id == "test.app.1")
        #expect(scopes[0].info.title == "Window 1")
        #expect(!scopes[1].visible.contains { $0.contains(CGPoint(x:75,y:50)) })
        #expect(scopes[1].visible.contains { $0.contains(CGPoint(x:150,y:50)) })
    }

    @Test func privateShareNeverListsOrIsOccludedByOtherApps() {
        let other = row(1,1,CGRect(x:0,y:0,width:200,height:100))
        let shared = row(2,2,CGRect(x:40,y:10,width:100,height:70))
        let bound = ProcessIdentity(pid:2,startSec:1,startUsec:0)
        #expect(collect([other,shared],privateMode:true,bound:nil).isEmpty)
        let results = collect([other,shared],privateMode:true,bound:bound)
        #expect(results.map(\.info.id) == [2])
        #expect(results[0].visible == [CGRect(x:40,y:10,width:100,height:70)])
        #expect(collect([other,shared],privateMode:true,bound:bound,changed:2).isEmpty)
    }

    @Test func scopesRejectPidReuseWindowMovementAndDisplayChanges() throws {
        let window = try #require(collect([row(7,3,CGRect(x:10,y:10,width:50,height:50))]).first)
        let same = try #require(collect([row(7,3,CGRect(x:11,y:10,width:50,height:50))]).first)
        let moved = try #require(collect([row(7,3,CGRect(x:30,y:10,width:50,height:50))]).first)
        let recycledPID = try #require(collect([row(7,3,CGRect(x:10,y:10,width:50,height:50))],changed:3).first)
        let newID = try #require(collect([row(8,3,CGRect(x:10,y:10,width:50,height:50))]).first)
        #expect(NativeWindows.sameWindow(window,same))
        #expect(!NativeWindows.sameWindow(window,moved))
        #expect(!NativeWindows.sameWindow(window,recycledPID))
        #expect(!NativeWindows.sameWindow(window,newID))
    }

    @Test func subtractsOccludedAreasWithoutLosingUncoveredPixels() {
        let rect = CGRect(x:0,y:0,width:100,height:80)
        let pieces = NativeWindows.subtract(rect,CGRect(x:20,y:10,width:60,height:50))
        #expect(pieces.count == 4)
        #expect(pieces.reduce(0) { $0 + $1.width * $1.height } == 5000)
        #expect(!pieces.contains { $0.contains(CGPoint(x:50,y:30)) })
        #expect(pieces.contains { $0.contains(CGPoint(x:10,y:30)) })
        #expect(NativeWindows.subtract(rect,rect).isEmpty)
    }
}
