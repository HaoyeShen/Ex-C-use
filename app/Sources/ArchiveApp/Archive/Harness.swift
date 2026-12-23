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
    var installed: Bool { ["configured","loaded"].contains(state) }
    var running: Bool { state == "loaded" }
    var canRegister: Bool { state != "unsupported" && state != "conflict" }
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
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        task.waitUntilExit()
        guard task.terminationStatus == 0 else { throw SwapError(ECUL10n.text("无法读取本机应用列表")) }
        return try JSONDecoder().decode([HarnessEntry].self, from:data)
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
    private var version = 0
    private var dismiss: DispatchWorkItem?
    static let shared = HarnessInventory()

    init(source:URL = Bundle.main.bundleURL, snapshot:[HarnessEntry]? = nil) {
        self.source = source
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

    func refresh(quiet:Bool = false) {
        guard !frozen, busy == nil, !scanning else { return }
        version &+= 1
        let (stamp,url) = (version,source)
        if !quiet { scanning = true }
        DispatchQueue.global(qos:.userInitiated).async {
            let data = try? HarnessIO.inspect(at:url)
            DispatchQueue.main.async { [weak self] in
                guard let self, self.version == stamp else { return }
                self.scanning = false
                if let data {
                    if self.rows != data { self.rows = data }
                } else if !quiet { self.message(ECUL10n.text("暂时无法读取本机应用"),problem:true) }
            }
        }
    }

    func change(_ item:HarnessEntry, swap:SwapModel?) {
        guard busy == nil, !frozen, item.canRegister else { return }
        let remove = item.installed
        let shouldLaunch = !ArchiveInstall.atDestination && !remove && swap?.inside != true
        version &+= 1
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
