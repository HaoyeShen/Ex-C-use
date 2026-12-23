import AppKit
import Combine
import Foundation
import ArchiveCore
import ArchiveClient

struct HarnessEntry: Codable, Identifiable, Equatable {
    let id: String
    let title: String
    let icon: String
    let planner: String
    let variant: String
    let state: String
    let hasSkill: Bool
    /// GUI process state is independent from the MCP handshake. CLI-only
    /// adapters do not have a GUI lifecycle to report.
    var applicationRunning: Bool? = nil
    static let adapters: Set<String> = [
        "codex", "codex-key", "claude", "claude-code", "deepseek", "antigravity", "gemini", "vscode"
    ]
    var isClient: Bool { Self.adapters.contains(id) && state != "unsupported" }
    var clientDetail: String {
        var parts = variant.isEmpty ? [] : [ECUL10n.text(variant)]
        if let applicationRunning {
            parts.append(applicationRunning ? ECUL10n.choose("运行中", "Running") :
                            ECUL10n.choose("未运行", "Not running"))
        }
        return parts.joined(separator: " · ")
    }
    var buttonLabel: String {
        if ECUL10n.isEnglish && !installed && state != "partial" && !ArchiveInstall.installed {
            return "Set up"
        }
        return toolLabel
    }
    var installed: Bool { ["configured","loaded"].contains(state) }
    var running: Bool { state == "loaded" }
    var canRegister: Bool { isClient && ["available", "unknown", "partial", "configured", "loaded"].contains(state) }
    var supportsModel: Bool { !planner.isEmpty && BrainLaunch.providers.contains { $0.name == planner } }
    var toolLabel: String {
        switch state {
        case "loaded": return ECUL10n.text("已加载")
        case "configured": return ECUL10n.text("待重载")
        case "conflict": return ECUL10n.text("配置冲突")
        case "partial": return ECUL10n.text("补全技能")
        case "unsupported": return id == "togedoc" ? ECUL10n.text("未开放接口") : "—"
        default: return ArchiveInstall.installed ? ECUL10n.text("接入") : ECUL10n.text("安装并接入")
        }
    }
}

enum HarnessIO {
    static func inspect(at application: URL) throws -> [HarnessEntry] {
        let task = Process()
        task.executableURL = application.appendingPathComponent("Contents/MacOS/ecu-connect")
        task.arguments = ["--inventory"]
        let pipe = Pipe()
        task.standardInput = FileHandle.nullDevice
        task.standardError = FileHandle.nullDevice
        task.standardOutput = pipe
        try task.run()
        // --inventory only reads local metadata. A stalled probe must not
        // permanently occupy the scan slot or hang the settings window.
        let deadline = DispatchWorkItem { if task.isRunning { task.terminate() } }
        DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + 4, execute: deadline)
        defer { deadline.cancel() }
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        task.waitUntilExit()
        guard task.terminationStatus == 0 else { throw SwapError(ECUL10n.text("无法读取本机应用列表")) }
        let entries = try JSONDecoder().decode([HarnessEntry].self, from: data)
        return withApplicationStatus(entries) { path in
            let url = URL(fileURLWithPath: path).standardizedFileURL
            guard let id = Bundle(url: url)?.bundleIdentifier else { return nil }
            return NSRunningApplication.runningApplications(withBundleIdentifier: id).contains {
                !$0.isTerminated && $0.bundleURL?.standardizedFileURL == url
            }
        }
    }

    static func withApplicationStatus(_ entries: [HarnessEntry], running: (String) -> Bool?) -> [HarnessEntry] {
        var seen = Set<String>()
        return entries.compactMap { entry in
            // Local model discovery also feeds the provider picker, never the
            // client list. Unknown apps don't acquire a connect action.
            guard entry.isClient || (entry.id == "ollama" && entry.planner == "Local"),
                  seen.insert(entry.id).inserted else { return nil }
            var row = entry
            if entry.isClient && !entry.icon.isEmpty && !(entry.id == "claude-code" && entry.variant == "CLI") {
                row.applicationRunning = running(entry.icon)
            }
            return row
        }
    }

    static func change(_ id:String, remove:Bool) throws {
        let destination = ArchiveInstall.target
        if !ArchiveInstall.installed {
            guard !remove else { throw SwapError(ECUL10n.text("未找到安装版")) }
            try ArchiveInstall.copy(source:Bundle.main.bundleURL,to:destination)
        }
        try ArchiveInstall.verify(destination)
        let connector = destination.appendingPathComponent("Contents/MacOS/ecu-connect")
        let status = try ArchiveInstall.run(connector, [remove ? "--disconnect" : "--connect", id])
        guard status == 0 else { throw SwapError(ECUL10n.text("连接未更新，请检查同名配置和文件权限。")) }
        let rows = try inspect(at:destination)
        guard let item = rows.first(where:{$0.id == id}), item.installed == !remove else {
            throw SwapError(ECUL10n.text("配置尚未生效，请刷新查看。"))
        }
    }
}

final class HarnessInventory: ObservableObject {
    @Published private(set) var rows:[HarnessEntry] = []
    @Published private(set) var scanning = false
    @Published private(set) var busy: String?
    @Published var note: String?
    @Published var failed = false
    private let source: URL
    private let frozen: Bool
    typealias Scan = (URL) throws -> [HarnessEntry]
    private let inspect: Scan
    private(set) var inFlight = false
    private var pending = false
    private var version = 0
    var clients: [HarnessEntry] { rows.filter(\.isClient) }
    @Published private(set) var scanFailed = false
    private var dismiss: DispatchWorkItem?
    static let shared = HarnessInventory()

    init(source: URL = Bundle.main.bundleURL, snapshot: [HarnessEntry]? = nil,
         inspect: @escaping Scan = HarnessIO.inspect(at:)) {
        self.source = source
        self.inspect = inspect
        frozen = snapshot != nil
        if let snapshot { rows = snapshot }
    }

    func message(_ text:String, problem:Bool = false) {
        dismiss?.cancel()
        note = text
        failed = problem
        let remove = DispatchWorkItem { [weak self] in self?.note = nil }
        dismiss = remove
        DispatchQueue.main.asyncAfter(deadline:.now() + 5,execute:remove)
    }

    /// Admission is serialized on the main queue. Ticks never build a queue.
    /// A burst of app-launch notifications requests at most one follow-up.
    func refresh(quiet: Bool = false, afterCurrent: Bool = false) {
        guard !frozen, busy == nil else { return }
        guard !inFlight else {
            pending = pending || afterCurrent || !quiet
            return
        }
        inFlight = true
        version &+= 1
        let (stamp, url, scan) = (version, source, inspect)
        if !quiet { scanning = true }
        DispatchQueue.global(qos: quiet ? .utility : .userInitiated).async {
            let data = try? scan(url)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.inFlight = false
                if self.version == stamp {
                    if self.scanning { self.scanning = false }
                    if let data {
                        if self.scanFailed { self.scanFailed = false }
                        if self.rows != data { self.rows = data }
                    } else {
                        if !self.scanFailed { self.scanFailed = true }
                        if !quiet { self.message(ECUL10n.text("暂时无法读取本机应用"), problem: true) }
                    }
                }
                if self.pending {
                    self.pending = false
                    self.refresh(quiet: true)
                }
            }
        }
    }

    func change(_ item:HarnessEntry, swap:SwapModel?) {
        guard busy == nil, !frozen, !scanFailed, item.canRegister, rows.contains(item) else { return }
        let remove = item.installed
        let shouldLaunch = !ArchiveInstall.atDestination && !remove && swap?.inside != true
        version &+= 1
        pending = false
        scanning = false
        busy = item.id
        swap?.busy = true
        DispatchQueue.global(qos:.userInitiated).async {
            let failure: String?
            do {
                try HarnessIO.change(item.id,remove:remove)
                failure = nil
            } catch { failure = (error as? SwapError)?.detail ?? ECUL10n.text("无法更新连接，请检查应用程序目录的权限。") }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.busy = nil
                swap?.busy = false
                swap?.installed = ArchiveInstall.installed
                if let failure { self.message(failure,problem:true) }
                else {
                    self.message(remove ? ECUL10n.choose("已移除连接，请重启 \(item.title)", "Disconnected. Restart \(item.title).") : ECUL10n.choose("配置完成，请重启 \(item.title) 或刷新工具", "Connected. Restart \(item.title) or refresh its tools."))
                    if shouldLaunch {
                        swap?.launchInstalled()
                    }
                }
                self.refresh()
            }
        }
    }
}
