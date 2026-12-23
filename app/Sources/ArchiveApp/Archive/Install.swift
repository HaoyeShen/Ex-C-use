import ArchiveCore
import AppKit
import Darwin
import Foundation
import SwiftUI

struct SwapError:LocalizedError {
    let detail:String
    init(_ detail:String) {self.detail=detail}
    var errorDescription:String? {detail}
}

/// Stages a self-contained copy on the same volume, then exclusively renames.
/// The program does not replace existing apps, quit them, or request elevation.
struct ArchiveInstall {
    static let target=URL(fileURLWithPath:"/Applications/Wingpin.app",isDirectory:true)
    static let identifier="local.ex-c-use"
    static var atDestination:Bool {Bundle.main.bundleURL.standardizedFileURL.path == target.path}
    static var installed:Bool {FileManager.default.fileExists(atPath:target.path)}

    @discardableResult static func run(_ url:URL, _ args:[String]) throws -> Int32 {
        let p=Process()
        p.executableURL=url
        p.arguments=args
        p.standardOutput=FileHandle.nullDevice
        p.standardInput=FileHandle.nullDevice
        p.standardError=FileHandle.nullDevice
        try p.run()
        p.waitUntilExit()
        return p.terminationStatus
    }

    static func verify(_ url:URL) throws {
        let info=url.appendingPathComponent("Contents/Info.plist")
        let metadata = try PropertyListSerialization.propertyList(from:Data(contentsOf:info),format:nil) as? [String:Any]
        let main=url.appendingPathComponent("Contents/MacOS/Wingpin")
        guard metadata?["CFBundleIdentifier"] as? String == identifier,
              metadata?["CFBundleExecutable"] as? String == "Wingpin",
              url.resolvingSymlinksInPath().path == url.standardizedFileURL.path,
              main.resolvingSymlinksInPath().path == main.path,
              try run(URL(fileURLWithPath:"/usr/bin/codesign"),["--verify","--deep","--strict",url.path]) == 0
        else { throw SwapError(ECUL10n.text("应用校验未通过。已保留已有文件。")) }
    }

    static func copy(source:URL,to destination:URL) throws {
        let fm=FileManager.default
        guard !fm.fileExists(atPath:destination.path) else {throw SwapError(ECUL10n.text("已有同名应用，未覆盖。"))}
        try verify(source)
        let folder=destination.deletingLastPathComponent()
        let tmp=folder.appendingPathComponent(".archive-\(UUID().uuidString)")
        try fm.createDirectory(at:tmp,withIntermediateDirectories:false,attributes:[.posixPermissions:0o700])
        defer {try? fm.removeItem(at:tmp)}
        let stage=tmp.appendingPathComponent("Wingpin.app",isDirectory:true)
        try fm.copyItem(at:source,to:stage)
        try verify(stage)
        guard renamex_np(stage.path,destination.path,UInt32(RENAME_EXCL)) == 0 else {
            throw SwapError(ECUL10n.text("未能写入「应用程序」。可以选择直接运行。"))
        }
    }

    static func connect(_ app:URL,testing:Bool) throws {
        let connector = app.appendingPathComponent("Contents/MacOS/ecu-connect")
        let status = try run(connector, [testing ? "--rehearse" : "--connect"])
        guard status == 0 else {
            throw SwapError(status == 4 ? ECUL10n.text("已安装，未找到 Codex 配置。取消勾选可直接打开。") :
                                ECUL10n.text("已安装，Codex 配置有冲突或无法写入。取消勾选可直接打开。"))
        }
    }

    static func launch(_ app:URL, options:[String]=[]) throws {
        if let existing=NSRunningApplication.runningApplications(withBundleIdentifier:identifier).first(where:{
            $0.processIdentifier != ProcessInfo.processInfo.processIdentifier && $0.bundleURL?.path == app.path
        }) {
            existing.activate(options:[])
            return
        }
        guard try run(URL(fileURLWithPath:"/usr/bin/open"),["-n",app.path,"--args","--archive-run"]+options) == 0 else {
            throw SwapError(ECUL10n.text("启动失败。请在访达中打开 Wingpin。"))
        }
    }

    static func rehearsal(at folder:URL) throws {
        let fm=FileManager.default
        let scratch=folder.appendingPathComponent("test-"+UUID().uuidString)
        try fm.createDirectory(at:scratch,withIntermediateDirectories:false)
        defer {try? fm.removeItem(at:scratch)}
        let dest=scratch.appendingPathComponent("Wingpin.app")
        try copy(source:Bundle.main.bundleURL,to:dest)
        try verify(dest)
        print(ECUL10n.text("应用副本签名校验通过。"))
        try connect(dest,testing:true)
        print(ECUL10n.text("七种客户端配置的临时接入与回滚演练通过。"))
        var refused=false
        do {try copy(source:Bundle.main.bundleURL,to:dest)} catch {refused=true}
        guard refused else {throw SwapError(ECUL10n.text("已有应用未受到覆盖保护。"))}
        try verify(dest)
        print(ECUL10n.text("确认保留已有应用。"))
    }
}

final class SwapModel:ObservableObject {
    @Published var connect=true
    @Published var installed=ArchiveInstall.installed
    @Published var busy=false
    @Published var message:String?
    @Published var failed=false
    let inside=ArchiveInstall.atDestination || CommandLine.arguments.contains("--archive-run")
    weak var window:NSWindow?
    var console:NSPanel?
    var connections:NSWindow?
    var pendingPlanner:String?
    lazy var sample:ConsoleSample = {
        let s=ConsoleSample()
        s.model.gameMode = AppState.savedGameMode(in: AppState.store)
        s.model.provider="MCP"
        s.model.model="external"
        s.model.captureMode = .app
        return s
    }()
    func showConnections(_ kind:String="settings") {
        if let connections, connections.isVisible || connections.isMiniaturized {
            AppWindows.navigate(to: kind, in: connections)
            connections.makeKeyAndOrderFront(nil)
            return
        }
        let panel = AppWindows.make(kind, state: inside ? AppState.shared : sample.model, swap: inside ? nil : self)
        panel.isReleasedWhenClosed=false
        panel.center()
        panel.makeKeyAndOrderFront(nil)
        connections=panel
    }

    func showConsole() {
        if let console {console.makeKeyAndOrderFront(nil);return}
        let size=NSSize(width:360,height:448)
        let sheet=NSPanel(contentRect:NSRect(origin:.zero,size:size),styleMask:[.titled,.closable],backing:.buffered,defer:false)
        sheet.title=ECUL10n.text("控制台预览 · 仅模拟")
        PopoverView.hideTitlebarButtons(in: sheet)
        sheet.isOpaque=false
        sheet.backgroundColor = .clear
        sheet.isReleasedWhenClosed=false
        sheet.appearance=NSAppearance(named:.aqua)
        sample.model.hideCommandBox = { [weak sheet] in sheet?.close() }
        let content = PopoverView(state:sample.model,openSettings:{[weak self] in self?.showConnections()},
                                  openHistory:{[weak self] in self?.showConnections("history")},sample:sample)
        let controller=content.makeController()
        sheet.contentViewController=controller
        sheet.setContentSize(controller.preferredContentSize)
        if let w=window {
            sheet.setFrameTopLeftPoint(.init(x:w.frame.minX+92,y:w.frame.maxY-42))
        } else {sheet.center()}
        sheet.makeKeyAndOrderFront(nil)
        console=sheet
        sample.finishDemo(after:2.7)
    }
    func change() {
        if inside { window?.performClose(nil);return }
        start(install:true)
    }
    func openHere() {start(install:false)}
    func launchInstalled() {start(install:true,skipDefault:true)}
    private func start(install:Bool,skipDefault:Bool=false) {
        guard !busy else {return}
        failed=false
        message=nil
        busy=true
        let wantsConnection=connect && !skipDefault
        let prefs=sample.model
        let options=[
            "--archive-glow", prefs.edgeGlow ? "on":"off",
            "--archive-trail", prefs.cursorTrail ? "on":"off",
            "--archive-tip", prefs.showBuddy ? "on":"off",
            "--archive-game-mode", prefs.gameMode ? "on":"off",
            "--archive-spark", prefs.sparkLevel.rawValue
        ] + (pendingPlanner.map{["--archive-planner",$0]} ?? [])
        DispatchQueue.global(qos:.userInitiated).async {
            do {
                let source=Bundle.main.bundleURL
                if install {
                    let destination=ArchiveInstall.target
                    if !ArchiveInstall.installed {try ArchiveInstall.copy(source:source,to:destination)}
                    try ArchiveInstall.verify(destination)
                    if wantsConnection {try ArchiveInstall.connect(destination,testing:false)}
                    try ArchiveInstall.launch(destination,options:options)
                } else {
                    try ArchiveInstall.launch(source,options:options)
                }
                DispatchQueue.main.async {
                    self.busy=false
                    NSApp.terminate(nil)
                }
            } catch {
                let note=(error as? SwapError)?.detail ?? ECUL10n.text("安装失败，请检查应用目录的写入权限。")
                DispatchQueue.main.async {
                    self.busy=false
                    self.installed=ArchiveInstall.installed
                    self.failed=true
                    self.message=note
                }
            }
        }
    }
}
