import ArchiveClient
import ArchiveCore
import Foundation
import Testing
@testable import ArchiveApp

@MainActor
struct HistoryRemovalTests {
    private func record(_ id: String, _ state: String = "done", title: String = "Sample") -> TaskRecord {
        TaskRecord(id: id, run: "alpha/\(id)", title: title, state: state,
                   started: Date(timeIntervalSince1970: 100), mode: "background",
                   notes: ["note-\(id)"], steps: [Step(id: id, line: "", text: "step-\(id)", status: .done)])
    }

    private func run(_ test: (AppState, HistoryStore) throws -> Void) throws {
        let name = "local.wingpin.history.tests.\(UUID().uuidString)"
        let defaults = try #require(UserDefaults(suiteName: name))
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(name)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: false)
        defer {
            defaults.removePersistentDomain(forName: name)
            try? FileManager.default.removeItem(at: root)
        }
        let store = HistoryStore(file: root.appendingPathComponent("history.json"))
        let state = AppState(store: defaults, memory: MemoryStore(directory: root),
                             rehearsal: true, historyStore: store)
        state.brainSession = "alpha"
        try test(state, store)
    }

    @Test func onlyTerminalStatesCanBeSelected() throws {
        for state in ["active", "queued", "waiting", "unknown", "interrupted", ""] {
            let item = record("1", state)
            #expect(HistoryRemoval(task: item) == nil)
            #expect(HistoryRemoval(tasks: [item], matching: "") == nil)
        }
        #expect(HistoryRemoval(tasks: [], matching: "") == nil)
        let terminal = ["done", "failed", "stopped"].map { record($0, $0) }
        let removal = try #require(HistoryRemoval(tasks: terminal, matching: "   \n"))
        #expect(removal.scope == .all)
        #expect(removal.count == 3)
    }

    @Test func removesOneMatchingCardAndItsContentsAcrossReloads() throws {
        try run { state, store in
            let first = record("first", title: "Same")
            let other = record("other", title: "Same")
            state.tasks = [first, other]
            state.saveHistory()
            let deletion = try #require(HistoryRemoval(task: first))
            #expect(deletion.scope == .single)
            #expect(state.removeHistory(deletion) == .removed)
            #expect(state.tasks == [other])
            #expect(state.recent == [other])
            #expect(store.load() == [other])
            let file = try #require(store.file)
            let content = try String(contentsOf: file, encoding: .utf8)
            #expect(!content.contains("step-first"))
            #expect(!content.contains("note-first"))
            #expect(content.contains("step-other"))
        }
    }

    @Test func anOpenSearchOnlyDeletesItsConfirmedMatches() throws {
        try run { state, store in
            state.tasks = [record("a", title: "Readme"), record("b", "failed", title: "README"),
                           record("c", title: "Design"), record("d", "active", title: "readme")]
            let deletion = try #require(HistoryRemoval(tasks: state.tasks, matching: " ReAdMe \n"))
            #expect(deletion.scope == .matches)
            #expect(deletion.count == 2)
            state.tasks[3].state = "done"
            state.tasks.insert(record("later", title: "readme"), at: 0)
            #expect(state.removeHistory(deletion) == .removed)
            #expect(store.load().map(\.id) == ["later", "c", "d"])
        }
    }

    @Test func clearKeepsActiveQueuedAndUnexpectedStates() throws {
        try run { state, store in
            let keep = [record("a", "active"), record("b", "queued"), record("c", "pending")]
            state.tasks = [record("d"), record("s", "stopped"), record("f", "failed")] + keep
            let deletion = try #require(HistoryRemoval(tasks: state.tasks, matching: ""))
            #expect(state.removeHistory(deletion) == .removed)
            #expect(state.tasks == keep)
            #expect(state.current?.id == "a")
            let bytes = try Data(contentsOf: #require(store.file))
            let disk = try JSONDecoder().decode([TaskRecord].self, from: bytes)
            #expect(disk == keep)
        }
    }

    @Test func confirmationIsAtomicWhenATargetChanges() throws {
        try run { state, store in
            state.tasks = [record("a"), record("b")]
            let deletion = try #require(HistoryRemoval(tasks: state.tasks, matching: ""))
            state.tasks[1].state = "active"
            #expect(state.removeHistory(deletion) == .changed)
            #expect(state.tasks.count == 2)
            state.tasks[1].state = "done"
            state.tasks[1].run = "other/b"
            #expect(state.removeHistory(deletion) == .changed)
            #expect(state.tasks.count == 2)
            let single = try #require(HistoryRemoval(task: state.tasks[0]))
            #expect(state.removeHistory(single) == .removed)
            #expect(state.removeHistory(single) == .changed)
            #expect(store.load() == state.tasks)
        }
    }

    @Test func writeFailureLeavesAllRecordsAvailableForRetry() throws {
        try run { state, store in
            let file = try #require(store.file)
            try FileManager.default.createDirectory(at: file, withIntermediateDirectories: false)
            let item = record("a")
            state.tasks = [item]
            let removal = try #require(HistoryRemoval(task: item))
            #expect(state.removeHistory(removal) == .writeFailed)
            #expect(state.tasks == [item])
            try FileManager.default.removeItem(at: file)
            #expect(state.removeHistory(removal) == .removed)
            #expect(state.tasks.isEmpty && store.load().isEmpty)
            let data = try Data(contentsOf: file)
            #expect(String(decoding: data, as: UTF8.self) == "[]")
        }
    }

    @Test func lateSessionEventsCannotRecreateClearedRecords() throws {
        try run { state, store in
            let event = TaskUpdated(taskID: "1", state: "done", title: "first")
            state.taskUpdated(event)
            let removal = try #require(HistoryRemoval(tasks: state.tasks, matching: ""))
            #expect(state.removeHistory(removal) == .removed)
            state.taskUpdated(event)
            #expect(state.tasks.isEmpty && store.load().isEmpty)
            state.brainSession = "beta"
            state.taskUpdated(TaskUpdated(taskID: "1", state: "done", title: "next"))
            #expect(store.load().map(\.title) == ["next"])
            #expect(state.tasks.first?.run == "beta/1")
        }
    }

    @Test func disconnectedClientCannotRepopulateAnotherSession() throws {
        try run { state, store in
            let old = ClientSession(config: SessionConfig())
            state.session = old
            state.wire(old)
            old.events.task(TaskUpdated(taskID: "1", state: "done", title: "old"))
            let removal = try #require(HistoryRemoval(tasks: state.tasks, matching: ""))
            #expect(state.removeHistory(removal) == .removed)
            let current = ClientSession(config: SessionConfig())
            state.session = current
            state.wire(current)
            state.brainSession = "beta"
            old.events.task(TaskUpdated(taskID: "1", state: "done", title: "late"))
            #expect(store.load().isEmpty)
            current.events.task(TaskUpdated(taskID: "1", state: "done", title: "current"))
            #expect(store.load().map(\.title) == ["current"])
            state.session = nil
        }
    }

    @Test func legacyDismissedRecordsAreStoppedButUnknownStatesAreNot() throws {
        try run { state, store in
            #expect(store.replace(with: [record("x", "dismissed"), record("u", "custom")]))
            state.tasks = store.load()
            #expect(state.tasks.map(\.state) == ["stopped", "custom"])
            state.taskUpdated(TaskUpdated(taskID: "y", state: "dismissed", title: "Archived"))
            #expect(state.tasks.first?.state == "stopped" && state.tasks.first?.ended != nil)
            let deletion = try #require(HistoryRemoval(tasks: state.tasks, matching: ""))
            #expect(state.removeHistory(deletion) == .removed)
            #expect(store.load().map(\.id) == ["u"])
        }
    }

    @Test func olderDuplicateIDsCannotDeleteAnotherRow() throws {
        try run { state, store in
            var a = record("1", title: "First"), b = record("1", title: "Second")
            a.run = nil
            b.run = nil
            #expect(store.replace(with: [a, b]))
            state.tasks = store.load()
            #expect(state.tasks[0].id != state.tasks[1].id)
            let remove = try #require(HistoryRemoval(task: state.tasks[1]))
            #expect(state.removeHistory(remove) == .removed)
            #expect(store.load() == [a])
        }
    }
}
