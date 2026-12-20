import Foundation
import Testing
@testable import ArchiveApp

@Test func historyDetailIgnoresASelectionHiddenBySearch() {
    let date = Date(timeIntervalSince1970: 0)
    let unrelated = TaskRecord(id: "1", title: "Shopping", state: "done", started: date, mode: "dryRun")
    let matching = TaskRecord(id: "2", title: "Draft notes", state: "done", started: date, mode: "dryRun")

    #expect(HistoryIndex.detailTask(from: [unrelated, matching], matching: "NOTES", selection: unrelated.id)?.id == matching.id)
    #expect(HistoryIndex.detailTask(from: [unrelated], matching: "notes", selection: unrelated.id) == nil)
    #expect(HistoryIndex.detailTask(from: [unrelated, matching], matching: "", selection: unrelated.id)?.id == unrelated.id)
}

@Test func historySearchIgnoresLeadingAndTrailingWhitespace() {
    let date = Date(timeIntervalSince1970: 0)
    let unrelated = TaskRecord(id: "1", title: "Shopping", state: "done", started: date, mode: "dryRun")
    let matching = TaskRecord(id: "2", title: "Draft notes", state: "done", started: date, mode: "dryRun")
    let tasks = [unrelated, matching]

    #expect(HistoryIndex.filter(tasks, matching: "  draft notes\n") == [matching])
    #expect(HistoryIndex.detailTask(from: tasks, matching: "\t \n", selection: unrelated.id)?.id == unrelated.id)
    #expect(HistoryIndex.filter(tasks, matching: "draft  notes").isEmpty)
}
