import Foundation

/// Interface language only. Model prompts, speech locales, command tokens and
/// stored provider identifiers are deliberately independent of this preference.
public enum ECUInterfaceLanguage: String, CaseIterable, Identifiable, Sendable {
    case system
    case zhHans = "zh-Hans"
    case english = "en"

    public var id: String { rawValue }

    public init(stored: String?) {
        self = stored.flatMap(Self.init(rawValue:)) ?? .system
    }

    public func resolved(preferredLanguages: [String] = Locale.preferredLanguages) -> Self {
        guard self == .system else { return self }
        // Use the user's preferred UI language, not the region or keyboard.
        // Both Chinese scripts use our Simplified Chinese translation.
        let tag = preferredLanguages.lazy.map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .first { !$0.isEmpty } ?? "en"
        let code = tag.lowercased().split { $0 == "-" || $0 == "_" }.first
        switch code {
        case "zh", "yue", "cmn": return .zhHans
        default: return .english
        }
    }

    /// Keep autonyms recognizable even if the user chose the wrong language.
    public var title: String {
        switch self {
        case .system: return ECUL10n.choose("跟随系统", "System Default")
        case .zhHans: return "简体中文"
        case .english: return "English"
        }
    }
}

/// Localize only known interface strings. Never pass user content, model
/// output, application/window titles, command identifiers or secrets to text().
public enum ECUL10n {
    private final class State: @unchecked Sendable {
        let lock = NSLock()
        // Non-UI processes and isolated tests start in the legacy language.
        var resolved = ECUInterfaceLanguage.zhHans
    }
    private static let state = State()
    @TaskLocal private static var overrideLanguage: ECUInterfaceLanguage?

    public static let didChange = Notification.Name("local.ex-c-use.interfaceLanguageDidChange")

    public static var language: ECUInterfaceLanguage {
        overrideLanguage ?? state.lock.withLock { state.resolved }
    }
    public static var isEnglish: Bool { language == .english }
    public static var locale: Locale { Locale(identifier: language.rawValue) }

    /// Publish after releasing the lock. Observers can query the new language
    /// synchronously without deadlocking or seeing half-updated dictionaries.
    @discardableResult
    public static func set(_ preference: ECUInterfaceLanguage,
                           preferredLanguages: [String] = Locale.preferredLanguages) -> Bool {
        let next = preference.resolved(preferredLanguages: preferredLanguages)
        let changed = state.lock.withLock {
            guard state.resolved != next else { return false }
            state.resolved = next
            return true
        }
        if changed { NotificationCenter.default.post(name: didChange, object: nil) }
        return changed
    }

    /// A preview or test may render the other language without changing other
    /// sessions, writing a preference or notifying production views.
    public static func withLanguage<T>(_ preference: ECUInterfaceLanguage,
                                       perform work: () throws -> T) rethrows -> T {
        try $overrideLanguage.withValue(preference.resolved(), operation: work)
    }

    public static func text(_ source: String) -> String {
        guard isEnglish else { return source }
        return hubEnglish[source] ?? appEnglish[source] ?? clientEnglish[source] ?? source
    }

    public static func choose(_ zh: @autoclosure () -> String, _ en: @autoclosure () -> String) -> String {
        isEnglish ? en() : zh()
    }
}
