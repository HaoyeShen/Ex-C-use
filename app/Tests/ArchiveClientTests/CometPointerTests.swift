import AppKit
import SwiftUI
import Testing
@testable import ArchiveClient

@Suite struct CometPointerTests {
    @Test func sampledOnDisplayTimeOnly() {
        let still = CometPose.sample(time: 0, pressAge: nil, dragging: false, travel: 0, breath: 0, reduced: false)
        #expect(still.width == still.height)
        let down = CometPose.sample(time: 0.056, pressAge: 0.056, dragging: false, travel: 0, breath: 0, reduced: false)
        #expect(down.dropX < still.dropX && down.dropY < still.dropY && down.height < still.height)
        let release = CometPose.sample(time: 0.15, pressAge: 0.15, dragging: false, travel: 0, breath: 0, reduced: false)
        #expect(release.dropX > still.dropX && release.height > still.height)
        let grab = CometPose.sample(time: 7, pressAge: nil, dragging: true, travel: 0, breath: 0, reduced: false)
        #expect(grab.height < still.height && grab.dropX < still.dropX)
        for age in [-1, 0, 0.28, 1, Double.nan, .infinity] {
            #expect(CometPose.sample(time: 5, pressAge: age, dragging: false, travel: 0,
                                     breath: 0, reduced: false) == still)
        }
        #expect(CometPose.sample(time: 8, pressAge: 0.056, dragging: true, travel: 1,
                                 breath: 1, reduced: true) == still)
    }

    @Test func deformationNeverChangesTheHotspotOrClipsTheDrop() {
        let wing = AzurePointer.wing.boundingRect
        for frame in 0...120 {
            for dragging in [true, false] {
                let t = Double(frame) / 120
                let pose = CometPose.sample(time: t, pressAge: t, dragging: dragging, travel: 1,
                                            breath: 0.8, reduced: false)
                let transform = CGAffineTransform(translationX: 3, y: 3)
                    .scaledBy(x: pose.width, y: pose.height).translatedBy(x: -3, y: -3)
                let tip = CGPoint(x: 3, y: 3).applying(transform)
                #expect(abs(tip.x - 3) < 1e-9 && abs(tip.y - 3) < 1e-9)
                #expect(wing.applying(transform).maxX <= 28)
                #expect(wing.applying(transform).maxY <= 28)
                #expect(pose.dropX + 4.03 + 0.775 <= 28 && pose.dropY + 4.03 + 0.775 <= 28)
            }
        }
    }

    @MainActor @Test func largerArtworkKeepsItsTipOnTheExactGlobalPoint() throws {
        for point in [CGPoint.zero, CGPoint(x: -120.5, y: 83.5), CGPoint(x: 1234, y: -888)] {
            let center = Theme.Buddy.center(at: point)
            let size = Theme.Buddy.size
            #expect(size == 32)
            #expect(center.x - size / 2 + size * Theme.Buddy.anchor.x == point.x)
            #expect(center.y - size / 2 + size * Theme.Buddy.anchor.y == point.y)
        }
        for scale: CGFloat in [1, 2, 3] {
            func bounds(_ size: CGFloat) throws -> CGRect {
                let renderer = ImageRenderer(content: AzurePointer(state: .working, micLevel: 0, pointSize: size).padding(4))
                renderer.scale = scale
                let image = NSBitmapImageRep(cgImage: try #require(renderer.cgImage))
                var box = CGRect.null
                for x in 0..<image.pixelsWide {
                    for y in 0..<image.pixelsHigh where (image.colorAt(x: x, y: y)?.alphaComponent ?? 0) >= 0.55 {
                        box = box.union(CGRect(x: x, y: y, width: 1, height: 1))
                    }
                }
                try #require(!box.isNull)
                #expect(box.minX > 0 && box.minY > 0)
                #expect(box.maxX < CGFloat(image.pixelsWide) && box.maxY < CGFloat(image.pixelsHigh))
                return box
            }
            let old = try bounds(Theme.Buddy.artboard)
            let current = try bounds(Theme.Buddy.size)
            #expect(abs(current.minX - old.minX) <= 1)
            #expect(abs(current.minY - old.minY) <= 1)
            #expect(current.width - old.width >= 2 * scale)
            #expect(current.height - old.height >= 2 * scale)
        }
    }

    @MainActor @Test func allStatesRenderDistinctStatusDrops() throws {
        var images = Set<Data>()
        for state in BuddyState.allCases {
            let view = BuddyView(state: state, micLevel: 0.5, time: 0.22).padding(4)
            let renderer = ImageRenderer(content: view)
            renderer.scale = 3
            let cg = try #require(renderer.cgImage)
            #expect(cg.width == 120 && cg.height == 120)
            let data = try #require(cg.dataProvider?.data as Data?)
            images.insert(data)
        }
        #expect(images.count == BuddyState.allCases.count)
    }
}
