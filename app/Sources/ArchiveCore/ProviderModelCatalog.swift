import Foundation

/// The provider catalog is independent of inference, model selection and the
/// speech locale. Only an authenticated GET is sent, never a screen or a task.
public enum ProviderModelCatalog {
    public struct Source: Hashable, Sendable {
        public let provider: String
        public let account: String
        public let endpoint: URL
        public let custom: Bool

        /// Resolve the selected account only. Never fall through to the first
        /// provider when a new provider name or an unsupported CLI is encountered.
        public init(provider: String, baseURL: String? = nil) throws {
            guard let account = BrainLaunch.providers.first(where: { $0.name == provider })?.keyAccount,
                  let route = KeyCheck.route(provider) else { throw Failure.unsupported }
            var base = (baseURL ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
            while base.last == "/" { base.removeLast() }
            if base.isEmpty {
                guard baseURL?.isEmpty != false else { throw Failure.address }
                base = route.base
            }
            if provider == "Anthropic", !base.hasSuffix("/v1") { base += "/v1" }
            guard KeyCheck.brainAllows(baseURL: base),
                  var components = URLComponents(string: base, encodingInvalidCharacters: false),
                  components.query == nil, components.fragment == nil,
                  components.user == nil, components.password == nil,
                  let host = components.host, !host.isEmpty,
                  components.port.map({ (1...65535).contains($0) }) ?? true,
                  !components.path.contains("\\"), !components.path.split(separator: "/").contains("..")
            else { throw Failure.address }
            custom = base != route.base
            let suffix = provider == "OpenRouter" && !custom ? "/models/user" : "/models"
            components.percentEncodedPath += suffix
            guard let endpoint = components.url else { throw Failure.address }
            self.provider = provider
            self.account = account
            self.endpoint = endpoint
        }

        /// Match the native Hub's explicit overrides. Never contact the default
        /// service as a fallback for an invalid or unavailable custom endpoint.
        public static func configured(provider: String, environment: [String: String],
                                      configText: String?) throws -> Source {
            guard let vendor = KeyCheck.vendor(provider: provider) else { throw Failure.unsupported }
            let vendorKey = vendor.uppercased() + "_BASE_URL"
            let base = [environment["EX_C_USE_BASE_URL"], environment[vendorKey],
                        Disclosure.baseURL(vendor: vendor, env: environment, configText: configText)]
                .compactMap { $0 }.first { !$0.isEmpty }
            return try Source(provider: provider, baseURL: base)
        }

        func request(key: String, cursor: String? = nil) throws -> URLRequest {
            let secret = key.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !secret.isEmpty, secret.utf8.allSatisfy({ (33...126).contains($0) }),
                  let route = KeyCheck.route(provider) else { throw Failure.noCredential }
            guard var parts = URLComponents(url: endpoint, resolvingAgainstBaseURL: false) else {
                throw Failure.address
            }
            var params: [URLQueryItem] = []
            if provider == "Gemini" { params.append(.init(name: "pageSize", value: "200")) }
            if provider == "Anthropic" { params.append(.init(name: "limit", value: "100")) }
            if let cursor {
                let name = provider == "Gemini" ? "pageToken" : provider == "Anthropic" ? "after_id" : "after"
                params.append(.init(name: name, value: cursor))
            }
            if !params.isEmpty {
                parts.queryItems = params
                // A '+' in an opaque token is a literal character, not a space.
                parts.percentEncodedQuery = parts.percentEncodedQuery?.replacingOccurrences(of: "+", with: "%2B")
            }
            guard let url = parts.url else { throw Failure.address }
            var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 10)
            request.httpMethod = "GET"
            request.httpShouldHandleCookies = false
            request.setValue("application/json", forHTTPHeaderField: "Accept")
            for (header, value) in route.headers(secret) { request.setValue(value, forHTTPHeaderField: header) }
            return request
        }
    }

    /// Resolve all supported sources using a single configuration snapshot.
    /// An invalid override disables that account alone, without fallback.
    public static func sources(environment: [String: String], configText: String?) -> [String: Source] {
        var resolved = [String: Source]()
        for provider in BrainLaunch.providers where provider.keyAccount != nil {
            if let source = try? Source.configured(provider: provider.name, environment: environment, configText: configText) {
                resolved[source.account] = source
            }
        }
        return resolved
    }

    public enum Failure: Error, Equatable, Sendable {
        case unsupported, address, noCredential, unauthorized, rateLimited, unavailable
        case invalidData, tooLarge, redirected, network, timeout

        public var message: String {
            switch self {
            case .unsupported: return ECUL10n.choose("这个来源不提供模型列表。", "No catalog for this provider.")
            case .address: return ECUL10n.choose("服务地址无效或不安全，未发送密钥。", "Unsafe or invalid address. No key was sent.")
            case .noCredential: return ECUL10n.choose("请先保存有效的密钥。", "Save a valid key first.")
            case .unauthorized: return ECUL10n.choose("无法读取列表，请检查密钥和访问权限。", "Check the key and its permission to list models.")
            case .rateLimited: return ECUL10n.choose("请求过于频繁，请稍后刷新。", "Rate limited. Refresh later.")
            case .unavailable: return ECUL10n.choose("服务暂未提供列表，可手动填写模型。", "Catalog unavailable. You can enter a model manually.")
            case .invalidData: return ECUL10n.choose("列表格式异常，请手动填写或重试。", "Invalid catalog. Enter a model or retry.")
            case .tooLarge: return ECUL10n.choose("列表超出读取上限，可手动填写模型。", "Catalog too large. Enter a model manually.")
            case .redirected: return ECUL10n.choose("已阻止重定向，请检查服务地址。", "Redirect blocked. Check the service address.")
            case .network: return ECUL10n.choose("网络连接失败，可稍后刷新。", "Could not connect. Refresh later.")
            case .timeout: return ECUL10n.choose("读取列表超时，请刷新重试。", "Request timed out. Refresh to retry.")
            }
        }
    }

    public struct Item: Hashable, Identifiable, Sendable {
        public let id: String
        public let liveSpec: String?
        public let acceptsImages: Bool?
        public let forPlanning: Bool
    }

    private static let byteLimit = 8 * 1024 * 1024
    private static let pageLimit = 20
    private static let countLimit = 5_000

    private static func isID(_ id: String) -> Bool {
        guard (1...256).contains(id.utf8.count), let first = id.utf8.first,
              (48...57).contains(first) || (65...90).contains(first) || (97...122).contains(first),
              !id.contains(".."), !id.contains("//") else { return false }
        return id.utf8.allSatisfy { n in
            (48...57).contains(n) || (65...90).contains(n) || (97...122).contains(n) ||
                [45, 46, 47, 58, 95, 43, 64].contains(n)  // - . / : _ + @
        }
    }

    private static func item(_ row: [String: Any], source: Source) -> Item? {
        let gemini = source.provider == "Gemini"
        guard var id = (gemini ? row["name"] : row["id"]) as? String else { return nil }
        if gemini, id.hasPrefix("models/") { id.removeFirst(7) }
        guard isID(id) else { return nil }
        let name = id.lowercased()
        let methods = (row["supportedGenerationMethods"] as? [String] ?? []).map { $0.lowercased() }
        let modalities = (row["architecture"] as? [String: Any])?["input_modalities"] as? [String]
        var liveSpec: String?
        if source.provider == "OpenAI", (name.hasPrefix("gpt-realtime") || name.contains("-realtime")),
           !name.contains("transcribe"), !name.contains("translate") {
            liveSpec = "openai-realtime:" + id
        } else if gemini, methods.contains("bidigeneratecontent") || name.contains("-live-") || name.contains("native-audio") {
            liveSpec = (name.contains("duplex") ? "gemini-duplex:" : "gemini-live:") + id
        }
        let chat = gemini && !methods.isEmpty ? methods.contains("generatecontent") : liveSpec == nil
        return Item(id: id, liveSpec: liveSpec, acceptsImages: modalities?.contains("image"), forPlanning: chat)
    }

    private static func page(_ data: Data, source: Source) throws -> (items: [Item], next: String?) {
        let gemini = source.provider == "Gemini"
        guard let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let rows = root[gemini ? "models" : "data"] as? [[String: Any]] else {
            throw Failure.invalidData
        }
        guard rows.count <= countLimit else { throw Failure.tooLarge }
        let items = rows.compactMap { item($0, source: source) }
        if !rows.isEmpty && items.isEmpty { throw Failure.invalidData }
        let next: String?
        if gemini {
            next = root["nextPageToken"] as? String
        } else if root["has_more"] as? Bool == true {
            guard let last = root["last_id"] as? String, isID(last) else { throw Failure.invalidData }
            next = last
        } else {
            next = nil
        }
        if let next, next.utf8.count > 2048 || !next.utf8.allSatisfy({ (33...126).contains($0) }) {
            throw Failure.invalidData
        }
        return (items, next?.isEmpty == true ? nil : next)
    }

    /// Hosts, headers and opaque cursors originate from different trust domains.
    /// Only query parameters are taken from a provider response. Never follow
    /// next URLs, show server error bodies, or persist request objects.
    static func collect(source: Source, key: String,
                        send: (URLRequest) async throws -> (Data, Int)) async throws -> [Item] {
        let secret = key.trimmingCharacters(in: .whitespacesAndNewlines)
        let deadline = ContinuousClock.now + .seconds(20)
        var items = [String: Item]()
        var cursors = Set<String>()
        var cursor: String?
        var byteCount = 0
        for _ in 0..<pageLimit {
            try Task.checkCancellation()
            guard ContinuousClock.now < deadline else { throw Failure.timeout }
            let req = try source.request(key: secret, cursor: cursor)
            let (data, status) = try await send(req)
            try Task.checkCancellation()
            guard ContinuousClock.now < deadline else { throw Failure.timeout }
            switch status {
            case 200..<300: break
            case 300..<400: throw Failure.redirected
            case 401, 403: throw Failure.unauthorized
            case 429: throw Failure.rateLimited
            default: throw Failure.unavailable
            }
            byteCount += data.count
            guard byteCount <= byteLimit else { throw Failure.tooLarge }
            let part = try page(data, source: source)
            // Never surface an echoed credential, even on a misconfigured proxy.
            if secret.utf8.count >= 6, part.items.contains(where: { $0.id.contains(secret) }) ||
                part.next?.contains(secret) == true { throw Failure.invalidData }
            for item in part.items { items[item.id] = item }
            guard items.count <= countLimit else { throw Failure.tooLarge }
            guard let next = part.next else {
                return items.values.sorted { a, b in
                    if (a.acceptsImages == true) != (b.acceptsImages == true) { return a.acceptsImages == true }
                    return a.id < b.id
                }
            }
            guard cursors.insert(next).inserted else { throw Failure.invalidData }
            cursor = next
        }
        throw Failure.tooLarge
    }

    private final class NoRedirect: NSObject, URLSessionTaskDelegate {
        func urlSession(_ session: URLSession, task: URLSessionTask,
                        willPerformHTTPRedirection response: HTTPURLResponse,
                        newRequest request: URLRequest,
                        completionHandler: @escaping @Sendable (URLRequest?) -> Void) {
            completionHandler(nil)
        }
    }

    public static func load(source: Source, key: String) async throws -> [Item] {
        let config = URLSessionConfiguration.ephemeral
        config.urlCache = nil
        config.urlCredentialStorage = nil
        config.httpCookieStorage = nil
        config.httpShouldSetCookies = false
        config.timeoutIntervalForRequest = 10
        config.timeoutIntervalForResource = 15
        let session = URLSession(configuration: config, delegate: NoRedirect(), delegateQueue: nil)
        defer { session.invalidateAndCancel() }
        do {
            return try await collect(source: source, key: key) { req in
                let (bytes, response) = try await session.bytes(for: req)
                guard let http = response as? HTTPURLResponse else { throw Failure.invalidData }
                if !(200..<300).contains(http.statusCode) { return (Data(), http.statusCode) }
                guard http.url == req.url else { throw Failure.redirected }
                guard response.expectedContentLength <= byteLimit else { throw Failure.tooLarge }
                var data = Data()
                if response.expectedContentLength > 0 { data.reserveCapacity(Int(response.expectedContentLength)) }
                for try await byte in bytes {
                    if data.count.isMultiple(of: 4096) { try Task.checkCancellation() }
                    guard data.count < byteLimit else { throw Failure.tooLarge }
                    data.append(byte)
                }
                return (data, http.statusCode)
            }
        } catch let error as Failure { throw error }
        catch let error as URLError where error.code == .timedOut { throw Failure.timeout }
        catch is CancellationError { throw CancellationError() }
        catch { throw Failure.network }
    }
}
