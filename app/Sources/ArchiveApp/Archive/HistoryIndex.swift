import Foundation

enum HistoryIndex {
    static func searchTerm(_ query: String) -> String {
        query.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    static func filter(_ tasks: [TaskRecord], matching query: String) -> [TaskRecord] {
        let term = searchTerm(query)
        return term.isEmpty ? tasks : tasks.filter { $0.title.localizedCaseInsensitiveContains(term) }
    }

    static func detailTask(from tasks: [TaskRecord], matching query: String, selection: String?) -> TaskRecord? {
        let visible = filter(tasks, matching: query)
        return visible.first { $0.id == selection } ?? visible.first { $0.state != "active" } ?? visible.first
    }

}

extension TaskRecord {
    // Only the terminal states defined by the protocol can be removed. In
    // particular, a new or unknown state must not be treated as finished.
    var canRemoveFromHistory: Bool {
        state == "done" || state == "failed" || state == "stopped"
    }
}

/// An immutable selection captured when the confirmation opens. Do not run
/// the search a second time at acceptance: tasks can arrive or finish meanwhile.
struct HistoryRemoval: Identifiable {
    enum Scope { case single, all, matches }
    enum Outcome: Equatable { case removed, changed, writeFailed }

    private struct Key: Hashable {
        let id: String
        let run: String?
        let started: Date
        init(_ task: TaskRecord) {
            id = task.id
            run = task.run
            started = task.started
        }
    }
    let id = UUID()
    let scope: Scope
    private let keys: Set<Key>
    var count: Int { keys.count }

    init?(task: TaskRecord) {
        guard task.canRemoveFromHistory else { return nil }
        scope = .single
        keys = [Key(task)]
    }

    init?(tasks: [TaskRecord], matching query: String) {
        let matches = HistoryIndex.filter(tasks, matching: query).filter(\.canRemoveFromHistory)
        guard !matches.isEmpty else { return nil }
        scope = HistoryIndex.searchTerm(query).isEmpty ? .all : .matches
        keys = Set(matches.map(Key.init))
    }

    func applying(to tasks: [TaskRecord]) -> (remaining: [TaskRecord], removed: [TaskRecord])? {
        var remaining = [TaskRecord]()
        var removed = [TaskRecord]()
        var pending = keys
        for task in tasks {
            let key = Key(task)
            guard keys.contains(key) else { remaining.append(task); continue }
            guard task.canRemoveFromHistory, pending.remove(key) != nil else { return nil }
            removed.append(task)
        }
        guard pending.isEmpty else { return nil }
        return (remaining, removed)
    }
}
