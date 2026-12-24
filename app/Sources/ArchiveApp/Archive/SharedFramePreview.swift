import AppKit
import ArchiveClient
import ArchiveCore
import ImageIO
import SwiftUI

/// Main-queue state for one dashboard. The only input is the post-mask JPEG
/// which the active session has already passed to its media connection. No
/// screen API, persistent cache, additional upload, or speculative AX probe.
final class SharedFramePreview: ObservableObject {
    static let maxEdge = 432
    static let interval = 0.25
    static let maximumAge = 2.5
    @Published private(set) var image: CGImage?
    private var viewers: Set<UUID> = []
    private var generation: UInt64 = 0
    private var lastRequest = -Double.infinity
    private var published: UInt64 = 0
    private var decoding = false
    private var expiry: DispatchWorkItem?
    private let queue = DispatchQueue(label: "wingpin.preview.thumbnail", qos: .utility,
                                      autoreleaseFrequency: .workItem)
    var visible: Bool { !viewers.isEmpty }

    func setVisible(_ visible: Bool, id: UUID) {
        if visible { viewers.insert(id) }
        else if viewers.remove(id) != nil && viewers.isEmpty { clear() }
    }

    func clear() {
        generation &+= 1
        lastRequest = -.infinity
        expiry?.cancel()
        expiry = nil
        if image != nil { image = nil }
    }

    static func matches(mode: CaptureMode, target: String?, config: SessionConfig, windows: Int?) -> Bool {
        guard config.captureEnabled, !config.blankFrames, config.captureMode == mode else { return false }
        switch mode {
        case .app:
            guard let target, !target.isEmpty else { return false }
            return config.isPrivate && config.targetApp == target && (windows ?? 0) > 0
        case .screen:
            return !config.isPrivate && config.targetApp == nil && windows == nil
        }
    }

    static func downsample(_ jpeg: Data) -> CGImage? {
        guard let source = CGImageSourceCreateWithData(jpeg as CFData, [kCGImageSourceShouldCache: false] as CFDictionary),
              CGImageSourceGetStatus(source) == .statusComplete,
              CGImageSourceGetType(source) as String? == "public.jpeg" else { return nil }
        let options: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageAlways: true,
            kCGImageSourceThumbnailMaxPixelSize: maxEdge,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceShouldCacheImmediately: true
        ]
        return CGImageSourceCreateThumbnailAtIndex(source, 0, options as CFDictionary)
    }

    /// Drop intermediate frames under load. A privacy hold, stop, changed
    /// scope or last viewer disappearing invalidates even a decode in flight.
    func receive(_ jpeg: Data, age: Double, stillAllowed: @escaping () -> Bool) {
        guard visible else { return }
        guard age.isFinite, age >= 0, age < Self.maximumAge else { clear(); return }
        let now = ProcessInfo.processInfo.systemUptime
        guard !decoding, now - lastRequest >= Self.interval else { return }
        decoding = true
        lastRequest = now
        let token = generation
        queue.async { [weak self] in
            let small = Self.downsample(jpeg)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.decoding = false
                guard token == self.generation, self.visible else { return }
                let left = Self.maximumAge - age - (ProcessInfo.processInfo.systemUptime - now)
                guard left > 0, stillAllowed(), let small else { self.clear(); return }
                self.expiry?.cancel()
                self.published &+= 1
                let frameID = self.published
                let clear = DispatchWorkItem { [weak self] in
                    guard let self, self.generation == token, self.published == frameID else { return }
                    self.clear()
                }
                self.expiry = clear
                DispatchQueue.main.asyncAfter(deadline: .now() + left, execute: clear)
                self.image = small
            }
        }
    }
}

private struct PreviewVisibility: NSViewRepresentable {
    let preview: SharedFramePreview
    final class Watch: WingpinWindowVisibility {
        let id = UUID()
        weak var preview: SharedFramePreview?
    }

    func makeNSView(context: Context) -> Watch {
        let watch = Watch()
        watch.visibilityChanged = { [weak watch] visible in
            if let watch { watch.preview?.setVisible(visible, id: watch.id) }
        }
        return watch
    }

    func updateNSView(_ view: Watch, context: Context) {
        if view.preview !== preview {
            view.preview?.setVisible(false, id: view.id)
            view.preview = preview
            preview.setVisible(view.isShowing, id: view.id)
        }
        view.refresh()
    }

    static func dismantleNSView(_ view: Watch, coordinator: ()) {
        view.preview?.setVisible(false, id: view.id)
        view.preview = nil
    }
}

struct SharedFrameTile: View {
    @ObservedObject var preview: SharedFramePreview
    let target: String
    let appOnly: Bool
    let available: Bool
    private var symbol: String { appOnly ? "macwindow" : "display" }

    var body: some View {
        ZStack(alignment: .leading) {
            if available, let image = preview.image {
                let shape = RoundedRectangle(cornerRadius: 11, style: .continuous)
                ZStack(alignment: .bottomLeading) {
                    Color.black.opacity(0.40)
                    Image(decorative: image, scale: 2, orientation: .up)
                        .resizable().interpolation(.medium).scaledToFit()
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                    Label(target, systemImage: symbol)
                        .font(.system(size: 12.5, weight: .semibold))
                        .lineLimit(1).truncationMode(.middle).foregroundStyle(.white)
                        .padding(.horizontal, 8).padding(.vertical, 4)
                        .background(.black.opacity(0.67), in: Capsule()).padding(6)
                }
                .clipShape(shape)
                .overlay { shape.strokeBorder(.white.opacity(0.30), lineWidth: 1) }
                .privacySensitive()
            } else {
                HStack(spacing: 9) {
                    Image(systemName: symbol).font(.system(size: 23, weight: .medium))
                        .foregroundStyle(SettingsPalette.accent)
                    Text(verbatim: target).font(.system(size: 24, weight: .bold))
                        .lineLimit(1).minimumScaleFactor(0.74).truncationMode(.middle)
                }
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .leading)
        .background { PreviewVisibility(preview: preview) }
        .transaction { $0.animation = nil }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(Text(verbatim: target))
    }
}
