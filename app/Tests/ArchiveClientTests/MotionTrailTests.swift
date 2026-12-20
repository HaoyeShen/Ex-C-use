import AppKit
import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

@Suite(.serialized) struct MotionTrailTests {
    @Test func taperedStrokeIsBoundedAndDisappearsAfterRelease() {
        var m=MotionTrail()
        for i in 0..<1000 {
            m.record(CGPoint(x:Double(i)*3.2,y:0),at:Double(i)/240)
        }
        let end=999.0/240
        #expect(m.samples.count<=48)
        let full=m.stroke(at:end)
        let short=m.stroke(at:end+0.24)
        #expect(full.opacity==1)
        #expect(full.points.first==short.points.first)
        #expect(full.points.count>1 && short.points.count>1)
        #expect(abs((full.points.first!.x-full.points.last!.x)-122)<0.001)
        #expect(short.points.last!.x > full.points.last!.x)
        #expect(m.stroke(at:end+0.30).points.count==1)
        #expect(m.stroke(at:end+0.34).points.isEmpty)
    }

    @Test func stationarySamplesCannotKeepTailAlive() {
        var m=MotionTrail()
        m.record(.zero,at:0)
        m.record(CGPoint(x:20,y:23),at:0.1)
        for i in 1...30 {m.record(CGPoint(x:20,y:23),at:0.1+Double(i)/60)}
        #expect(m.stroke(at:0.61).points.isEmpty)
        m.record(CGPoint(x:Double.nan,y:0),at:1)
        #expect(m.samples.isEmpty)
    }

    @Test func everyDragPointComesFromTheExecutor() throws {
        let e=Executor(mode:.background,poster:RecordingPoster())
        var seen:[CGPoint]=[], resize:[Bool]=[]
        e.onMotion = {p,fresh in seen.append(p); resize.append(fresh)}
        let a=CGPoint(x:13,y:44),b=CGPoint(x:115,y:24)
        try e.postAll([OSEvent(.mouseMove,x:a.x,y:a.y),OSEvent(.mouseDown,x:a.x,y:a.y),
                       OSEvent(.mouseDrag,x:b.x,y:b.y),OSEvent(.mouseUp,x:b.x,y:b.y)],to:.process(42))
        #expect(seen==[a,b])
        #expect(resize==[true,false])
        try e.postAll([OSEvent(.mouseMove,x:6,y:21),OSEvent(.mouseDown,x:6,y:21),OSEvent(.mouseUp,x:6,y:21)],to:.process(42))
        #expect(seen==[a,b])
    }

    @Test func streamedMovesNeverLagBehindOrFollowLocalPointer() {
        let m=BuddyModel()
        let start=BuddyModel.now
        for i in 0..<120 {
            let target=CGPoint(x:Double(i),y:40+sin(Double(i)*0.07)*20)
            let t=start+Double(i)/120
            m.postedMotion(target,at:t,began:i==0)
            m.advance(pointer:CGPoint(x:5000,y:1444),now:t+0.0001)
            #expect(m.pose.tip==target)
        }
        if !Theme.Motion.reduce { #expect(m.pose.trail.points.count>2) }
        m.showTrail=false
        #expect(m.pose.trail.points.isEmpty)
        #expect(m.sparks.isEmpty)
        let last=m.pose.tip
        m.advance(pointer:CGPoint(x:45,y:12),now:start+1.5)
        #expect(m.pose.tip==last)
    }
}
