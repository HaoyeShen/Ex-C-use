import AppKit
import ApplicationServices
import ArchiveCore
import CryptoKit

extension WireCommand {
    // A partial or unknown guard must never demote to an ordinary type/press.
    var needsAddressGuard: Bool { browser_guard != nil || browser_url != nil }

    var forLocalCallback: WireCommand {
        guard needsAddressGuard else { return self }
        return WireCommand(cmdID: cmd_id, line: browser_guard == "submit" ? "按下回车" : "填写网址",
                           frameSeq: frame_seq, mode: mode)
    }
}

/// Two separately authorized commands. Only an acknowledged fill can leave a
/// single-use reference to a particular native address bar for a later Return.
enum BrowserAddressGuard {
    static let capability = "browser.address-guard"
    static var stale: ExecOutcome {
        ExecOutcome(ok: false, error: "stale_target", via: "none", observed: ["guard_reason": "address_unverified"])
    }

    /// Once a built-in task opted into the guard it cannot fall back to
    /// unverified typing, paste or submission, even on another frame.
    static func unguardedRetry(_ cmd: WireCommand) -> Bool {
        guard !cmd.needsAddressGuard, let command = CommandParser.parse(cmd.line)?.command else { return false }
        switch command {
        case .type, .typeElement: return true
        case .press(let keys): return keys.contains("return") || keys.contains("v")
        case .hold(let key): return key == "return" || key == "v"
        default: return false
        }
    }

    static func eligible(_ config: SessionConfig) -> Bool {
        config.mode == .background && config.isPrivate && config.captureEnabled && !config.blankFrames &&
        config.autoConfirm != true && config.ownerToken?.isEmpty == false &&
        BrainLaunch.localEndpoint(config.brainURL.absoluteString) != nil &&
        (config.capture.targetApp == nil || config.capture.targetApp == config.targetApp)
    }

    // Capture starts after the handshake. Pin the candidate now and require
    // the actual capture to be bound to exactly that process before any input.
    static func candidate(_ config: SessionConfig) -> ProcessIdentity? {
        guard eligible(config), let target = config.targetApp, !target.isEmpty,
              AXPermission.trusted, ScreenCapturer.hasPermission,
              let app = ScreenCapturer.targetProcess(target), !app.isTerminated,
              let bundle = app.bundleIdentifier, SecureFieldMask.chromiumBrowsers.contains(bundle)
        else { return nil }
        return ProcessIdentity.of(app.processIdentifier)
    }

    enum Action: String { case fill, submit }
    struct Request {
        let action: Action
        let url: String
        let seq: UInt32

        private static func validLink(_ text: String) -> Bool {
            guard text.utf8.count <= 1024, text.hasPrefix("https://") || text.hasPrefix("http://"),
                  text.utf8.allSatisfy({ (33...126).contains($0) }),
                  !text.contains(where: { #"@<>\"'"#.contains($0) }),
                  let decoded = text.removingPercentEncoding,
                  decoded.rangeOfCharacter(from: .controlCharacters) == nil,
                  let parts = URLComponents(string: text, encodingInvalidCharacters: false),
                  parts.user == nil, parts.password == nil, let host = parts.percentEncodedHost,
                  let first = host.first, first.isLetter || first.isNumber, !host.contains("%"),
                  parts.port.map({ (1...65535).contains($0) }) ?? true else { return false }
            return true
        }

        init?(_ cmd: WireCommand) {
            guard let raw = cmd.browser_guard, let action = Action(rawValue: raw),
                  let url = cmd.browser_url, Self.validLink(url),
                  cmd.mode == "background", let seq = cmd.frame_seq, seq > 0,
                  cmd.video_epoch == nil, cmd.cue == nil, cmd.target == nil, cmd.element == nil,
                  cmd.image == nil, cmd.ax_only != true, cmd.drag_hz == nil,
                  cmd.line.rangeOfCharacter(from: .newlines) == nil,
                  let command = CommandParser.parse(cmd.line)?.command else { return nil }
            switch (action, command) {
            case (.fill, .type(let text)) where text.utf8.elementsEqual(url.utf8): break
            case (.submit, .press(let keys)) where keys == ["return"]: break
            default: return nil
            }
            self.action = action
            self.url = url
            self.seq = seq
        }
    }

    static func matches(_ event: CommandsEvent, task: String) -> Bool {
        guard !task.isEmpty, event.turn == "task:" + task, event.control_active == false,
              event.cmds.count == 1, var cmd = event.cmds.first else { return false }
        if let seq = event.frame_seq, let local = cmd.frame_seq, seq != local { return false }
        cmd.frame_seq = cmd.frame_seq ?? event.frame_seq
        return Request(cmd) != nil
    }

    struct Bar {
        let number: CGWindowID
        let bounds: CGRect
        let window: CFTypeRef
        let element: CFTypeRef

        func matches(_ other: Bar) -> Bool {
            number == other.number && bounds == other.bounds && CFEqual(window, other.window) &&
                CFEqual(element, other.element)
        }
    }

    struct Pending {
        let task: String
        let process: ProcessIdentity
        let seq: UInt32
        let bar: Bar
        let digest: SHA256.Digest

        init(task: String, process: ProcessIdentity, fill: Request, bar: Bar) {
            self.task = task
            self.process = process
            seq = fill.seq
            self.bar = bar
            digest = SHA256.hash(data: Data(fill.url.utf8))
        }

        func permits(_ submit: Request, task: String, process: ProcessIdentity) -> Bool {
            submit.action == .submit && self.task == task && self.process == process && submit.seq > seq &&
                digest == SHA256.hash(data: Data(submit.url.utf8))
        }
    }

    struct Focus {
        let bar: Bar
        let field: Executor.AXTextField
        let stillFocused: () -> Bool

        func accepts(_ request: Request) -> Bool {
            guard !field.isSecure, stillFocused(), let value = field.readValue(), let range = field.readRange() else {
                return false
            }
            switch request.action {
            case .fill:
                // A failed Cmd+L must not append to, or clobber, a partial edit.
                return range == NSRange(location: 0, length: value.utf16.count)
            case .submit:
                // Reject autocompleted suffixes, suggestions and normalized URLs.
                return range.length == 0 && (0...value.utf16.count).contains(range.location) &&
                    value.utf8.elementsEqual(request.url.utf8)
            }
        }
    }

    // Chromium may publish IDS_ACCNAME_LOCATION as AXTitle or AXDescription
    // without a dedicated AXIdentifier. Neither alone establishes provenance.
    static func nativeBar(role: String, subrole: String?, identifier: String?, name: String?,
                          ancestors: [String]) -> Bool {
        guard role == "AXTextField", subrole == nil || subrole == "AXSearchField",
              ancestors.last == "AXWindow", ancestors.count <= 12,
              ancestors.dropLast().allSatisfy({ $0 == "AXGroup" || $0 == "AXToolbar" }),
              ancestors.filter({ $0 == "AXToolbar" }).count == 1 else { return false }
        if let identifier, !identifier.isEmpty {
            return ["kOmniboxElementId", "OmniboxViewViews", "omnibox"].contains(identifier)
        }
        return ["Address and search bar", "地址和搜索栏", "網址與搜尋列"].contains(name ?? "")
    }
}

extension BrowserAddressGuard {
    /// The AX app, field, owning window and entire parent chain must be
    /// native to the bound process. Do not ask for a text value until then.
    static func probe(_ process: ProcessIdentity, mapping: Mapping) -> Focus? {
        let deadline = ProcessInfo.processInfo.systemUptime + 0.120
        func timely() -> Bool { ProcessInfo.processInfo.systemUptime < deadline }
        func prepare(_ element: AXUIElement) -> Bool {
            timely() && AXNode(element).pid == process.pid &&
                AXUIElementSetMessagingTimeout(element, 0.020) == .success
        }
        func optional(_ element: AXUIElement, _ key: String, _ result: inout String?) -> Bool {
            switch SecureFieldMask.string(element, key) {
            case .value(let s): result = s; return true
            case .absent: result = nil; return true
            case .failed: return false
            }
        }
        let app = AXUIElementCreateApplication(process.pid)
        var subrole: String?, identifier: String?, name: String?
        guard prepare(app),
              case .value(let window) = SecureFieldMask.element(app, kAXFocusedWindowAttribute), prepare(window),
              case .value("AXWindow") = SecureFieldMask.string(window, kAXRoleAttribute),
              case .value("AXStandardWindow") = SecureFieldMask.string(window, kAXSubroleAttribute),
              case .value(let bounds) = SecureFieldMask.frame(window),
              case .value(let element) = SecureFieldMask.element(app, kAXFocusedUIElementAttribute), prepare(element),
              case .value(let owner) = SecureFieldMask.element(element, kAXWindowAttribute), CFEqual(owner, window),
              case .value("AXTextField") = SecureFieldMask.string(element, kAXRoleAttribute),
              optional(element, kAXSubroleAttribute, &subrole),
              subrole == nil || subrole == "AXSearchField",
              optional(element, kAXIdentifierAttribute, &identifier),
              optional(element, kAXDescriptionAttribute, &name),
              name?.isEmpty == false || optional(element, kAXTitleAttribute, &name),
              case .value(let fieldBounds) = SecureFieldMask.frame(element),
              fieldBounds.width > 0, fieldBounds.height > 0, bounds.contains(fieldBounds)
        else { return nil }
        var ancestors = [String]()
        var node = element
        for _ in 0..<12 {
            guard case .value(let parent) = SecureFieldMask.element(node, kAXParentAttribute),
                  prepare(parent), !CFEqual(parent, node) else { return nil }
            if CFEqual(parent, window) {
                ancestors.append("AXWindow")
                break
            }
            var parentSubrole: String?
            guard case .value(let role) = SecureFieldMask.string(parent, kAXRoleAttribute),
                  role == "AXGroup" || role == "AXToolbar",
                  optional(parent, kAXSubroleAttribute, &parentSubrole), parentSubrole == nil
            else { return nil }
            ancestors.append(role)
            node = parent
        }
        guard nativeBar(role: "AXTextField", subrole: subrole, identifier: identifier,
                        name: name, ancestors: ancestors), timely() else { return nil }
        let center = CGPoint(x: fieldBounds.midX, y: fieldBounds.midY)
        let matches = NativeWindows.snapshot(mapping: mapping, privateMode: true, bound: process).filter {
            $0.identity == process && NativeWindows.sameFrame($0.frame, bounds) &&
                $0.visible.contains { $0.contains(center) }
        }
        guard matches.count == 1, let number = matches.first?.info.id, timely() else { return nil }
        let bar = Bar(number: number, bounds: bounds, window: window, element: element)
        let target = AXNode(element)
        func noSelectedSuggestion() -> Bool {
            var selected: CFTypeRef?
            switch AXUIElementCopyAttributeValue(element, kAXSelectedChildrenAttribute as CFString, &selected) {
            case .attributeUnsupported, .noValue: return true
            case .success: return (selected as? [AXUIElement])?.isEmpty == true
            default: return false
            }
        }
        return Focus(bar: bar, field: Executor.AXTextField(target)) {
            var currentSubrole: String?
            guard timely(), target.attr(kAXEnabledAttribute) as? Bool == true,
                  case .value("AXTextField") = SecureFieldMask.string(element, kAXRoleAttribute),
                  optional(element, kAXSubroleAttribute, &currentSubrole), currentSubrole == subrole,
                  target.attr(kAXFocusedAttribute) as? Bool == true, noSelectedSuggestion(),
                  case .value(let current) = SecureFieldMask.element(app, kAXFocusedWindowAttribute),
                  CFEqual(current, window), case .value(bounds) = SecureFieldMask.frame(window),
                  case .value(let focused) = SecureFieldMask.element(app, kAXFocusedUIElementAttribute),
                  CFEqual(focused, element), timely() else { return false }
            return true
        }
    }
}
