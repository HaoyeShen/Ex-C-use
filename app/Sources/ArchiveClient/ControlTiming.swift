import Foundation
import ArchiveCore

/// Absolute deadlines eliminate the drift of a series of relative sleeps.
/// Never bunch overdue events together after a slow app or a confirmation.
struct ControlTiming {
    private(set) var id: String?
    private var start = 0.0
    private var lastOffset = 0.0
    private var lastTarget = 0.0
    private var firstPostPending = false

    mutating func acknowledge(_ cue:ControlCue, at posted:Double?) {
        guard cue.id == id,let posted,posted.isFinite,posted >= start else {return}
        if firstPostPending, cue.offset_us == 0 {
            firstPostPending = false
            start = posted
        }
        // Scheduling is based on the actual submitted event. If initial
        // layout or an AX read took a frame, don't compress the next two.
        // Let the next check run just before submission. Checking a live
        // window and posting the event have a non-zero cost of their own.
        lastTarget = max(lastTarget,posted-0.001)
    }

    mutating func delay(for cue: ControlCue, now: Double) -> Double? {
        guard !cue.id.isEmpty, cue.id.count <= 64, (0...5_000_000).contains(cue.offset_us) else { return nil }
        let offset = Double(cue.offset_us) / 1_000_000
        if cue.id != id {
            guard offset == 0 else { return nil }
            id = cue.id
            lastOffset = 0
            start = now
            firstPostPending = true
            lastTarget = now
            return 0
        }
        guard offset >= lastOffset else { return nil }
        let target = start + offset
        // A stale input after a modal prompt is never played later.
        guard now - target <= 0.12 else { return nil }
        let distance = offset - lastOffset
        let earliest = lastTarget + min(0.014, distance * 0.79)
        let actual = max(now, max(target, earliest))
        if actual > target + 0.008 { start += actual - target }
        lastOffset = offset
        lastTarget = actual
        return actual - now
    }
}
