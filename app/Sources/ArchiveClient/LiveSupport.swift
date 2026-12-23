import AVFoundation
import AppKit
import ArchiveCore

extension AXNode: ContextNode {}

/// Answers `ax.query`: the actionable elements of the target app (or, only
/// in a session without a target, the frontmost app) with their frames in
/// screenshot pixels. The brain matches spoken targets ("the search field",
/// "the second result") against these before it pays for a grounding model.
public enum AXSearch {
    static let roles: Set<String> = AXNode.textRoles.union(AXNode.pressRoles).union([
        "AXStaticText", "AXCell", "AXRow", "AXImage", "AXLink", "AXDisclosureTriangle",
    ])

    /// The app AX may read. With a target set, only that target: the process
    /// instance the capture is bound to (pid plus start time) when there is
    /// one, else the target by name, bundle id or pid; nil when it is not
    /// running. Never another app then, not even the frontmost one. Only a
    /// session without a target falls back to the frontmost app.
    public static func app(target: String?, bound: ProcessIdentity? = nil) -> NSRunningApplication? {
        if let t = target {
            if let b = bound {
                guard ProcessIdentity.stillBound(b, current: ProcessIdentity.of(b.pid)) else { return nil }
                return NSRunningApplication(processIdentifier: b.pid)
            }
            return ScreenCapturer.targetProcess(t)
        }
        let own = ProcessInfo.processInfo.processIdentifier
        if let f = Apps.frontmost, f.processIdentifier != own { return f }
        return nil
    }

    /// Password fields (NSSecureTextField reports role AXTextField with
    /// subrole AXSecureTextField) are never listed, so their values never leave.
    public static func isSecure(role: String, subrole: String) -> Bool {
        ElementContext.isSecure(role: role, subrole: subrole)
    }

    /// The role the brain sees. A search field is a text field with subrole
    /// AXSearchField and is reported as AXSearchField: the safety gate lets
    /// Return there search without asking, and never trusts a field's label
    /// for that ("Email address" is a form field).
    public static func reportedRole(role: String, subrole: String) -> String {
        role == "AXTextField" && subrole == "AXSearchField" ? "AXSearchField" : role
    }

    public static func elements(of a: NSRunningApplication?, mapping: Mapping?, limit: Int = 300, maxNodes: Int = 4000) -> (String?, [AXElementInfo]) {
        guard let (name, found) = try? collect(of: a, mapping: mapping, limit: limit, maxNodes: maxNodes) else { return (nil, []) }
        return (name, found.map(\.1))
    }

    /// A native table is an atomic, window-scoped snapshot. A protected or
    /// incomplete walk must not yield even the ordinary controls seen earlier.
    /// This does not hold the independently masked video stream.
    enum TableFailure: String, Error {
        case protected = "secure_field: 控件列表含受保护的输入框，已停止返回。"
        case incomplete = "native_table_incomplete: 无法完整核验控件列表，已停止返回。"
        case unavailable = "window_accessibility_unavailable"
    }

    struct TableAudit {
        // Leave time for frame validation and the reply inside the Hub's 240 ms.
        let deadline: Double
        init(deadline: Double = ProcessInfo.processInfo.systemUptime + 0.18) { self.deadline = deadline }

        func check(pending: Int = 0, remaining: Int = 0) throws {
            guard ProcessInfo.processInfo.systemUptime < deadline, pending <= remaining else {
                throw TableFailure.incomplete
            }
        }

        /// Reuse the masker's distinction between an absent optional AX
        /// attribute and a timed-out, malformed or otherwise failed read.
        func inspect<Node>(_ role: SecureFieldMask.AXRead<String>, _ subrole: SecureFieldMask.AXRead<String>,
                           children: @autoclosure () -> SecureFieldMask.AXRead<[Node]>) throws -> (String, String, [Node]) {
            try check()
            guard case .value(let kind) = role, !kind.isEmpty, kind != "AXUnknown" else {
                throw TableFailure.incomplete
            }
            let sub: String
            switch subrole {
            case .value(let s): sub = s
            case .absent: sub = ""
            case .failed: throw TableFailure.incomplete
            }
            guard !AXSearch.isSecure(role: kind, subrole: sub) else { throw TableFailure.protected }
            switch children() {
            case .value(let items):
                guard !items.isEmpty || (kind != "AXWebArea" && kind != "AXWindow") else { throw TableFailure.incomplete }
                return (kind, sub, items)
            case .absent where AXNode.textRoles.contains(kind) || AXNode.pressRoles.contains(kind) ||
                               kind == "AXStaticText" || kind == "AXImage":
                return (kind, sub, [])
            default: throw TableFailure.incomplete
            }
        }

        /// Batch only classification and geometry. Never fetch a field's
        /// title, value, or descendants before checking role and subrole.
        func read(_ element: AXUIElement) throws -> (String, String, [AXUIElement], CGRect?) {
            let ax = SecureFieldMask.liveAX
            ax.setTimeout(element)
            let names = [kAXRoleAttribute, kAXSubroleAttribute, kAXPositionAttribute, kAXSizeAttribute]
            var raw: CFArray?
            guard AXUIElementCopyMultipleAttributeValues(element, names as CFArray, [], &raw) == .success,
                  let row = raw as? [AnyObject], row.count == names.count, let role = row[0] as? String else {
                throw TableFailure.incomplete
            }
            let subrole: SecureFieldMask.AXRead<String>
            if let s = row[1] as? String {
                subrole = .value(s)
            } else if CFGetTypeID(row[1]) == AXValueGetTypeID() {
                var code = AXError.failure
                guard AXValueGetValue(row[1] as! AXValue, .axError, &code) else { throw TableFailure.incomplete }
                subrole = .init(code, nil)
            } else if CFGetTypeID(row[1]) == CFNullGetTypeID() {
                // CFNull gives no error class. Require a conclusive single read.
                subrole = ax.subrole(element)
            } else {
                throw TableFailure.incomplete
            }
            let (kind, sub, children) = try inspect(.value(role), subrole, children: ax.children(element))
            var point = CGPoint.zero, size = CGSize.zero
            guard CFGetTypeID(row[2]) == AXValueGetTypeID(), CFGetTypeID(row[3]) == AXValueGetTypeID(),
                  AXValueGetValue(row[2] as! AXValue, .cgPoint, &point),
                  AXValueGetValue(row[3] as! AXValue, .cgSize, &size) else { return (kind, sub, children, nil) }
            return (kind, sub, children, CGRect(origin: point, size: size))
        }

        func window(in app: AXNode, matching frame: CGRect) throws -> AXNode {
            try check()
            SecureFieldMask.liveAX.setTimeout(app.element)
            var raw: CFTypeRef?
            guard AXUIElementCopyAttributeValue(app.element, kAXWindowsAttribute as CFString, &raw) == .success,
                  let list = raw as? [AXUIElement] else { throw TableFailure.incomplete }
            var match: AXNode?
            for element in list {
                try check()
                SecureFieldMask.liveAX.setTimeout(element)
                guard case .value(let candidate) = SecureFieldMask.frame(element) else { throw TableFailure.incomplete }
                if NativeWindows.sameFrame(candidate, frame) {
                    guard match == nil else { throw TableFailure.incomplete }
                    match = AXNode(element)
                }
            }
            try check()
            guard let match else { throw TableFailure.unavailable }
            return match
        }
    }

    /// Strict traversal only applies to native window tables. Regular search
    /// and Guide retain their original filtered, bounded results.
    static func collect(of a: NSRunningApplication?, mapping: Mapping?, limit: Int, maxNodes: Int,
                        window: CGRect? = nil, audit: TableAudit? = nil) throws -> (String?, [(AXNode, AXElementInfo)]) {
        guard let a, let m = mapping else {
            if window != nil { throw TableFailure.incomplete }
            return (nil, [])
        }
        let root = AXNode.application(pid: a.processIdentifier)
        var out: [(AXNode, AXElementInfo)] = []
        let windows: [AXNode]
        if let window {
            guard let audit else { throw TableFailure.incomplete }
            windows = [try audit.window(in: root, matching: window)]
        } else { windows = root.allWindows }
        // Open menus, popovers, sheets and dialogs are walked first, so the
        // node and element caps never cut them for controls behind them.
        // Only this app's tree: the same root, the same secure-field rule.
        let transient = try transientRoots(root, windows: windows, audit: audit).filter { item in
            try audit?.check()
            guard let window else { return true }
            return belongs(item.node, to: window)
        }
        // Each node with the nearest named ancestor and the dialog text it
        // inherits (ElementContext), for the brain's safety gate, and the
        // open container it sits in (`layer`).
        // The last field is true only for an open container's own entry.
        // The final bit marks a subtree audited for privacy only. In
        // particular, descendants of text fields must never be exposed.
        var stack: [(AXNode, String, String, String?, Bool, Bool)] = windows.map { ($0, "", "", nil, false, false) }
        // An open container starts with the dialog text of the dialog it sits
        // in (a popover in a "Delete account?" dialog window), as it would
        // have had walked from its window: the gate reads it.
        for item in transient.reversed() {
            try audit?.check()
            stack.append((item.node, "", ElementContext.inheritedDialogText(item.node), item.layer, true, false))
        }
        var seen = 0
        while seen < maxNodes, out.count < limit, let (n, ancestor, dialog, inherited, isRoot, auditOnly) = stack.popLast() {
            seen += 1
            try audit?.check()
            // An open container is walked once, from its own entry: not again
            // from its window, nor from a dialog window it sits in (a popover
            // or sheet inside a dialog).
            if !isRoot, transient.contains(where: { CFEqual($0.node.element, n.element) }) { continue }
            let role: String, subrole: String
            var checkedChildren: [AXNode]?
            var checkedFrame: CGRect?
            if let audit {
                guard n.pid == a.processIdentifier else { throw TableFailure.incomplete }
                let (kind, sub, children, frame) = try audit.read(n.element)
                checkedFrame = frame
                try audit.check(pending: stack.count + children.count, remaining: maxNodes - seen)
                role = kind
                subrole = sub
                checkedChildren = children.map(AXNode.init)
                if auditOnly || AXNode.textRoles.contains(role) {
                    stack += children.reversed().map { (AXNode($0), "", "", nil, false, true) }
                    if auditOnly { continue }
                }
            } else {
                role = n.role
                subrole = n.subrole
                if isSecure(role: role, subrole: subrole) { continue }
            }
            let layer = ElementContext.layer(role: role, subrole: subrole) ?? inherited
            lazy var title = n.title
            lazy var label = n.label
            if roles.contains(role), let f = audit == nil ? n.frame : checkedFrame, f.width > 1, f.height > 1,
               let p0 = m.toShot(f.minX, f.minY), let p1 = m.toShot(min(f.maxX, m.display.x + m.display.widthPt - 0.5),
                                                                     min(f.maxY, m.display.y + m.display.heightPt - 0.5))
            {
                let id = n.identifier
                let placeholder = n.string("AXPlaceholderValue") ?? ""
                let help = String((n.string(kAXHelpAttribute) ?? "").prefix(ElementContext.nameLimit))
                let value = String((n.value ?? "").prefix(120))
                let named = !(title.isEmpty && label.isEmpty && id.isEmpty && placeholder.isEmpty && value.isEmpty)
                if named || ElementContext.listsUnnamed(pressable: AXNode.pressRoles.contains(role), help: help, ancestor: ancestor) {
                    let unnamed = title.isEmpty && label.isEmpty && placeholder.isEmpty && help.isEmpty && id.isEmpty
                    out.append((n, AXElementInfo(role: reportedRole(role: role, subrole: subrole), title: title.nilIfEmpty, label: label.nilIfEmpty, placeholder: placeholder.nilIfEmpty,
                                                 id: id.nilIfEmpty, value: value.nilIfEmpty,
                                                 x: p0.x, y: p0.y, w: max(1, p1.x - p0.x), h: max(1, p1.y - p0.y),
                                                 help: help.nilIfEmpty, ancestor: unnamed ? ancestor.nilIfEmpty : nil,
                                                 dialog: dialog.nilIfEmpty, layer: layer)))
                }
            }
            // Text fields and buttons rarely hold more actionable children.
            if !AXNode.textRoles.contains(role), checkedChildren?.isEmpty != true {
                let own = title.isEmpty ? label : title
                let childAncestor = ElementContext.ancestor(role: role, ownName: own, inherited: ancestor)
                let childDialog = ElementContext.isDialog(role: role, subrole: subrole, title: own) ? dialogText(n, title: own) : dialog
                stack.append(contentsOf: (checkedChildren ?? n.children).reversed().map { ($0, childAncestor, childDialog, layer, false, false) })
            }
        }
        try audit?.check(pending: stack.count)
        return (a.localizedName, out)
    }

    /// The AX element's own window, resolved before following its parents.
    /// A missing association is not enough to prove the node is in scope.
    static func belongs(_ node: AXNode, to frame: CGRect) -> Bool {
        if node.role == "AXWindow" { return node.frame.map { NativeWindows.sameFrame($0, frame) } == true }
        if let w = node.node(kAXWindowAttribute), let f = w.frame {
            return NativeWindows.sameFrame(f, frame)
        }
        var parent = node.parent
        for _ in 0..<24 {
            guard let n = parent else { break }
            if n.role == "AXWindow" { return n.frame.map { NativeWindows.sameFrame($0, frame) } == true }
            if n.role == "AXApplication" { break }
            parent = n.parent
        }
        return false
    }

    /// The app's open menus, popovers, sheets and dialogs, found cheaply
    /// (a few attribute reads, no tree walk): dialog windows, sheets and
    /// popovers directly in a window, menus and popovers hanging off the
    /// app (context and pop-up menus), the open menu of the menu bar, and
    /// the container the focused element sits in. Closed menus have no
    /// frame and are left out. Never another app: everything comes from `root`.
    static func transientRoots(_ root: AXNode, windows: [AXNode], audit: TableAudit? = nil) throws -> [(node: AXNode, layer: String)] {
        var out: [(node: AXNode, layer: String)] = []
        func add(_ n: AXNode) throws {
            if let audit {
                try audit.check()
                SecureFieldMask.liveAX.setTimeout(n.element)
            }
            guard let layer = ElementContext.layer(role: n.role, subrole: n.subrole) else { return }
            guard let f = n.frame, f.width > 1, f.height > 1 else { return }
            if out.contains(where: { CFEqual($0.node.element, n.element) }) { return }
            out.append((n, layer))
        }
        try root.children.forEach(add)  // context and pop-up menus
        for w in windows {
            try add(w)  // a dialog or alert window
            try w.children.forEach(add)  // its sheet or popover
        }
        // An open menu bar menu hangs off its selected item.
        if let bar = root.node(kAXMenuBarAttribute) {
            for item in bar.children {
                try audit?.check()
                if (item.attr(kAXSelectedAttribute) as? Bool) == true { try item.children.forEach(add) }
            }
        }
        // Focus sits in what just opened (a menu item, a popover's field).
        var p = root.focused
        for _ in 0..<16 {
            guard let n = p else { break }
            try audit?.check()
            let role = n.role
            if ElementContext.layer(role: role, subrole: n.subrole) != nil {
                try add(n)
                break
            }
            if role == "AXApplication" || role == "AXWindow" { break }
            p = n.parent
        }
        return out
    }

    /// A dialog's title and the text in it (static texts, a bounded walk,
    /// never under a password field), for the gate: "Delete “Report 12”?
    /// This cannot be undone."
    static func dialogText(_ d: AXNode, title: String, maxNodes: Int = 80) -> String {
        ElementContext.dialogText(of: d, title: title, maxNodes: maxNodes)
    }

    /// The focused element of the app AX may read (`app(target:bound:)`):
    /// its role, name (title, description, placeholder, help, else its
    /// nearest named ancestor) and the dialog around it. Never a value.
    /// Call it off the main thread: an app that hangs answers late.
    public static func focus(of a: NSRunningApplication?) -> (role: String, title: String, context: String)? {
        guard let a else { return nil }
        let root = AXNode.application(pid: a.processIdentifier)
        AXUIElementSetMessagingTimeout(root.element, 0.1)
        guard let f = root.focused else { return nil }
        let role = isSecure(role: f.role, subrole: f.subrole) ? "AXSecureTextField" : reportedRole(role: f.role, subrole: f.subrole)
        var title = ElementContext.name(title: f.title, label: f.label, placeholder: f.string("AXPlaceholderValue") ?? "",
                                        help: f.string(kAXHelpAttribute) ?? "")
        var context = ""
        var p = f.parent
        var depth = 0
        while let n = p, depth < 12, n.role != "AXApplication" {
            depth += 1
            let own = n.title.isEmpty ? n.label : n.title
            if title.isEmpty, n.role != "AXWindow", !own.isEmpty { title = String(own.prefix(ElementContext.nameLimit)) }
            if context.isEmpty, ElementContext.isDialog(role: n.role, subrole: n.subrole, title: own) {
                context = dialogText(n, title: own)
            }
            if !title.isEmpty && !context.isEmpty { break }
            p = n.parent
        }
        return (role, title, context)
    }

    /// The app's on-screen window rectangles in frame pixels (the same
    /// rectangles the capture mask keeps), so the brain can check that a
    /// frame shows nothing outside them.
    public static func windowRects(of a: NSRunningApplication?, mapping: Mapping?) -> [[Int]] {
        guard let a, let m = mapping else { return [] }
        return CaptureSource.maskRects(windows: ScreenCapturer.windowBounds(pid: a.processIdentifier), mapping: m)
    }
}

extension String {
    var nilIfEmpty: String? { isEmpty ? nil : self }
}

/// Plays the live agent's voice (PCM16 24 kHz mono chunks) as it streams in.
public final class VoicePlayer {
    let engine = AVAudioEngine()
    let node = AVAudioPlayerNode()
    let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 24_000, channels: 1, interleaved: false)!
    var started = false
    public var onLevel: ((Double) -> Void)?

    public init() {}

    public func play(_ pcm: Data) {
        let n = pcm.count / 2
        guard n > 0, let buf = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(n)) else { return }
        buf.frameLength = AVAudioFrameCount(n)
        var samples = [Int16](repeating: 0, count: n)
        _ = samples.withUnsafeMutableBytes { pcm.copyBytes(to: $0) }
        let dst = buf.floatChannelData![0]
        for i in 0..<n { dst[i] = Float(Int16(littleEndian: samples[i])) / 32768 }
        onLevel?(AudioLevel.level(samples))
        if !started {
            engine.attach(node)
            engine.connect(node, to: engine.mainMixerNode, format: format)
            do { try engine.start() } catch { return }
            node.play()
            started = true
        }
        node.scheduleBuffer(buf)
    }

    /// Barge-in: drop whatever is still queued.
    public func flush() {
        guard started else { return }
        node.stop()
        node.play()
    }

    public func stop() {
        guard started else { return }
        node.stop()
        engine.stop()
        started = false
    }
}
