import ArchiveClient
import ArchiveCore
import Combine
import Foundation

/// The cache belongs to one app state, never to UserDefaults. Account changes
/// fence late results even if a network transport ignores cancellation.
final class ModelCatalogStore: ObservableObject {
    typealias Source = ProviderModelCatalog.Source
    typealias Item = ProviderModelCatalog.Item
    typealias Failure = ProviderModelCatalog.Failure
    typealias Load = @Sendable (Source) async throws -> [Item]

    struct Entry {
        var items: [Item] = []
        var loading = false
        var failure: Failure?
        var loaded = false

        func visible(live: Bool) -> [Item] {
            items.filter { live ? $0.liveSpec != nil : $0.forPlanning }
        }
    }

    @Published private(set) var entries: [Source: Entry] = [:]
    private var requests: [Source: Task<Void, Never>] = [:]
    private var generations: [Source: UUID] = [:]
    private let load: Load

    init(load: @escaping Load = { source in
        // Never block SwiftUI on the login keychain or copy credentials into
        // published state. This closure is invoked only by a model-list action.
        try Task.checkCancellation()
        guard let key = KeychainStore.read(account: source.account), !key.isEmpty else {
            throw Failure.noCredential
        }
        try Task.checkCancellation()
        return try await ProviderModelCatalog.load(source: source, key: key)
    }) {
        self.load = load
    }

    deinit { for task in requests.values { task.cancel() } }

    @MainActor func invalidate(account: String) {
        for source in entries.keys.filter({ $0.account == account }) {
            generations[source] = nil
            requests.removeValue(forKey: source)?.cancel()
            entries[source] = nil
        }
    }

    @discardableResult
    @MainActor func refresh(_ source: Source, manual: Bool = false) -> Task<Void, Never>? {
        let previous = entries[source]
        // Custom servers can have separate credentials and privacy rules.
        // Name the destination in the UI and let the user request it there.
        guard manual || (!source.custom && previous == nil) else { return nil }
        if let task = requests[source] { return task }
        let token = UUID()
        generations[source] = token
        var loading = previous ?? Entry()
        loading.loading = true
        loading.failure = nil
        entries[source] = loading
        let load = self.load
        let task = Task { @MainActor [weak self] in
            let result: Result<[Item], Failure>
            do { result = .success(try await load(source)) }
            catch let e as Failure { result = .failure(e) }
            catch { result = .failure(.network) }
            guard let self, self.generations[source] == token else { return }
            self.requests[source] = nil
            self.generations[source] = nil
            guard !Task.isCancelled else { self.entries[source] = previous; return }
            switch result {
            case .success(let values):
                self.entries[source] = Entry(items: values, loaded: true)
            case .failure(let error):
                let retain = error == .network || error == .timeout || error == .rateLimited || error == .unavailable
                self.entries[source] = Entry(items: retain ? previous?.items ?? [] : [], failure: error)
            }
        }
        requests[source] = task
        return task
    }
}
