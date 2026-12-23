import AppKit
import ArchiveCore

/// Reads the target app's element table (`ax.elements`) with the same walk
/// `ax.query` uses (`AXSearch`), and re-reads one element before acting.
///
/// Privacy: only the app the capture is bound to (pid plus start time) is
/// read, never another app; password fields and what is under them are never
/// listed; elements whose top-left is not on the frame are skipped.
public enum ElementReader {
    /// Roles the model acts on directly (listed first).
    static let actionable: Set<String> = AXNode.textRoles.union(AXNode.pressRoles).union(["AXCell", "AXRow"])

    public static func snapshot(_ n: AXNode) -> ElementSnapshot? {
        let role = n.role
        guard !role.isEmpty, let f = n.frame else { return nil }  // gone, or not on screen
        let name = [n.title, n.label, n.string("AXPlaceholderValue") ?? "", n.identifier].joined(separator: "\u{1F}")
        return ElementSnapshot(role: role, name: name, frame: [Double(f.minX), Double(f.minY), Double(f.width), Double(f.height)],
                               enabled: n.enabled, pid: n.pid)
    }

    /// The numbered table for one frame: actionable and enabled first, at most `limit`.
    public static func table(of app: NSRunningApplication?, mapping: Mapping?, limit: Int = ElementOrdering.defaultLimit,
                             window: CGRect? = nil, visible: [CGRect]? = nil)
        -> (entries: [ElementEntry<AXNode>], truncated: Bool)
    {
        (try? checkedTable(of: app, mapping: mapping, limit: limit, window: window, visible: visible)) ?? ([], true)
    }

    static func checkedTable(of app: NSRunningApplication?, mapping: Mapping?, limit: Int = ElementOrdering.defaultLimit,
                             window: CGRect? = nil, visible: [CGRect]? = nil)
        throws -> (entries: [ElementEntry<AXNode>], truncated: Bool)
    {
        let audit = window.map { _ in AXSearch.TableAudit() }
        let (_, found) = try AXSearch.collect(of: app, mapping: mapping, limit: limit * 3, maxNodes: 4000,
                                             window: window, audit: audit)
        let entries: [ElementEntry<AXNode>] = try found.compactMap { node, info in
            try audit?.check()
            guard let snap = snapshot(node) else {
                if audit != nil { throw AXSearch.TableFailure.incomplete }
                return nil
            }
            if let visible {
                guard let center = snap.center,
                      visible.contains(where: { $0.contains(CGPoint(x:center.x, y:center.y)) }) else { return nil }
            }
            // The 80 ms inspection timeout belongs to this read only. Native
            // button animations can exceed it even when AXPress succeeds.
            // Restore the process default on this handle, never globally.
            if audit != nil, AXUIElementSetMessagingTimeout(node.element, 0) != .success {
                throw AXSearch.TableFailure.incomplete
            }
            return ElementEntry(info: info, actionable: actionable.contains(info.role), snapshot: snap, ref: node)
        }
        try audit?.check()
        let (numbered, cut) = ElementOrdering.numbered(entries, limit: limit)
        return (numbered, cut || found.count >= limit * 3)
    }
}
