import AppKit
import CoreGraphics
import Foundation
import ArchiveCore

/// A window and the process instance the snapshot was read from. The model
/// only sees `info`. This scope never comes from a model-provided process id.
public struct NativeWindowScope {
    let info: NativeWindowInfo
    let identity: ProcessIdentity
    let frame: CGRect
    let mapping: Mapping
    let visible: [CGRect]
    let privateMode: Bool
}

enum NativeWindows {
    /// Subtract one opaque window from a visible region. Coordinates are
    /// Quartz points. Keeping disjoint pieces also filters fully covered apps.
    static func subtract(_ original: CGRect, _ blocker: CGRect) -> [CGRect] {
        let cut = original.intersection(blocker)
        guard !cut.isNull, cut.width > 0, cut.height > 0 else { return [original] }
        let parts = [
            CGRect(x: original.minX, y: original.minY, width: original.width, height: cut.minY-original.minY),
            CGRect(x: original.minX, y: cut.maxY, width: original.width, height: original.maxY-cut.maxY),
            CGRect(x: original.minX, y: cut.minY, width: cut.minX-original.minX, height: cut.height),
            CGRect(x: cut.maxX, y: cut.minY, width: original.maxX-cut.maxX, height: cut.height),
        ]
        return parts.filter { $0.width > 0 && $0.height > 0 }
    }

    static func sameFrame(_ a: CGRect, _ b: CGRect, tolerance: CGFloat = 3) -> Bool {
        abs(a.minX-b.minX) <= tolerance && abs(a.minY-b.minY) <= tolerance &&
        abs(a.width-b.width) <= tolerance && abs(a.height-b.height) <= tolerance
    }

    /// `rows` are front-to-back and must be the live on-screen window list.
    /// For app-only sharing, only the process bound by capture is considered.
    static func collect(rows: [[String: Any]], mapping: Mapping, privateMode: Bool,
                        bound: ProcessIdentity?, ownPID: pid_t,
                        identity: (pid_t) -> ProcessIdentity?,
                        application: (pid_t) -> (String, String?)?) -> [NativeWindowScope] {
        if privateMode && bound == nil { return [] }
        let area = CGRect(x: mapping.display.x, y: mapping.display.y,
                          width: mapping.display.widthPt, height: mapping.display.heightPt)
        var covered: [CGRect] = []
        var found: [NativeWindowScope] = []
        for row in rows {
            guard let pid = (row[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value,
                  pid > 0, pid != ownPID,
                  let number = (row[kCGWindowNumber as String] as? NSNumber)?.uint32Value, number > 0,
                  let layer = (row[kCGWindowLayer as String] as? NSNumber)?.intValue,
                  layer >= 0, layer <= Int(CGWindowLevelForKey(.floatingWindow)),
                  ((row[kCGWindowAlpha as String] as? NSNumber)?.doubleValue ?? 1) > 0,
                  (row[kCGWindowIsOnscreen as String] as? Bool) != false,
                  let raw = row[kCGWindowBounds as String] as? NSDictionary,
                  let frame = CGRect(dictionaryRepresentation: raw as CFDictionary), frame.width >= 8, frame.height >= 8,
                  let id = identity(pid), !privateMode || id == bound,
                  let (name, bundle) = application(pid), !name.isEmpty else { continue }
            let clipped = frame.intersection(area)
            guard !clipped.isNull, clipped.width > 0, clipped.height > 0 else { continue }
            var pieces = [clipped]
            for blocker in covered {
                pieces = pieces.flatMap { subtract($0, blocker) }
                if pieces.isEmpty { break }
                // Bound pathological window arrangements, refusing to reveal
                // a window when its visible region cannot be established.
                if pieces.count > 256 { pieces = []; break }
            }
            covered.append(clipped)
            guard !pieces.isEmpty else { continue }
            let rect = CaptureSource.maskRects(windows: [(Double(frame.minX), Double(frame.minY),
                Double(frame.width), Double(frame.height))], mapping: mapping).first
            guard let rect else { continue }
            let title = (row[kCGWindowName as String] as? String).map { String($0.prefix(200)) }
            let info = NativeWindowInfo(id: number, app: String(name.prefix(200)), appID: bundle.map { String($0.prefix(255)) },
                                        title: title?.isEmpty == false ? title : nil, bounds: rect)
            found.append(NativeWindowScope(info: info, identity: id, frame: frame, mapping: mapping,
                                           visible: pieces, privateMode: privateMode))
            if found.count >= 128 { break }
        }
        return found
    }

    static func snapshot(mapping: Mapping, privateMode: Bool, bound: ProcessIdentity?) -> [NativeWindowScope] {
        let options: CGWindowListOption = [.optionOnScreenOnly, .excludeDesktopElements]
        guard let rows = CGWindowListCopyWindowInfo(options, kCGNullWindowID) as? [[String: Any]] else { return [] }
        return collect(rows: rows, mapping: mapping, privateMode: privateMode, bound: bound,
                       ownPID: ProcessInfo.processInfo.processIdentifier, identity: ProcessIdentity.of) { pid in
            guard let app = NSRunningApplication(processIdentifier: pid) else { return nil }
            return (app.localizedName ?? app.bundleIdentifier ?? "", app.bundleIdentifier)
        }
    }

    static func revalidate(_ old: NativeWindowScope, privateMode: Bool, bound: ProcessIdentity?) -> NativeWindowScope? {
        guard ProcessIdentity.stillBound(old.identity, current: ProcessIdentity.of(old.identity.pid)) else { return nil }
        return snapshot(mapping: old.mapping, privateMode: privateMode, bound: bound).first {
            sameWindow(old, $0)
        }
    }

    static func sameWindow(_ a: NativeWindowScope, _ b: NativeWindowScope) -> Bool {
        a.info.id == b.info.id && a.identity == b.identity && a.mapping == b.mapping &&
        a.privateMode == b.privateMode && sameFrame(a.frame, b.frame)
    }
}
