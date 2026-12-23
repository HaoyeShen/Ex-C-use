import AppKit
import ArchiveClient
import ArchiveCore
import SwiftUI

final class AzureDelegate:NSObject,NSApplicationDelegate,NSWindowDelegate {
    var window:NSWindow!
    let swap=SwapModel()
    private var statusItem: NSStatusItem?
    private let brand = BrandAppearance()
    @objc private func showPreview() {
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps:true)
    }
    @objc private func showConnections() { swap.showConnections() }
    @objc private func openMenuBarItem() {
        guard let button = statusItem?.button else { return }
        if let event=NSApp.currentEvent, event.type == .rightMouseUp || event.modifierFlags.contains(.control) {
            let menu = NSMenu()
            for (title,selector) in [(ECUL10n.text("光标预览"),#selector(showPreview)),(ECUL10n.text("接入与设置…"),#selector(showConnections))] {
                let item = menu.addItem(withTitle:title,action:selector,keyEquivalent:"")
                item.target = self
            }
            menu.addItem(.separator())
            menu.addItem(withTitle:ECUL10n.text("退出 Wingpin"),action:#selector(NSApplication.terminate(_:)),keyEquivalent:"q")
            menu.popUp(positioning:nil,at:NSPoint(x:0,y:button.bounds.height+4),in:button)
        } else if swap.console?.isVisible == true {
            swap.console?.orderOut(nil)
        } else {
            swap.showConsole()
            NSApp.activate(ignoringOtherApps:true)
        }
    }
    func applicationDidFinishLaunching(_ notification:Notification) {
        let appMenu = NSMenu()
        let root = NSMenuItem()
        root.submenu = appMenu
        let menu = NSMenu()
        menu.addItem(root)
        appMenu.addItem(withTitle:ECUL10n.text("隐藏预览"),action:#selector(NSApplication.hide(_:)),keyEquivalent:"h")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle:ECUL10n.text("退出预览"),action:#selector(NSApplication.terminate(_:)),keyEquivalent:"q")
        let windowMenu = NSMenu(title:ECUL10n.text("窗口"))
        let sub = NSMenuItem(title:ECUL10n.text("窗口"),action:nil,keyEquivalent:"")
        sub.submenu=windowMenu
        menu.addItem(sub)
        windowMenu.addItem(withTitle:ECUL10n.text("最小化"),action:#selector(NSWindow.performMiniaturize(_:)),keyEquivalent:"m")
        windowMenu.addItem(withTitle:ECUL10n.text("关闭"),action:#selector(NSWindow.performClose(_:)),keyEquivalent:"w")
        NSApp.mainMenu = menu
        let item = NSStatusBar.system.statusItem(withLength:NSStatusItem.squareLength)
        brand.start(button: item.button)
        item.button?.target = self
        item.button?.action = #selector(openMenuBarItem)
        item.button?.sendAction(on:[.leftMouseUp,.rightMouseUp])
        item.button?.toolTip = ECUL10n.text("Wingpin · 预览")
        item.button?.setAccessibilityLabel("Wingpin")
        statusItem = item
        window=Self.makeWindow(swap:swap)
        window.delegate=self
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps:true)
    }
    static func makeWindow(swap:SwapModel)->NSWindow {
        let w=NSWindow(contentRect:.init(origin:.zero,size:Metrics.window),
                       styleMask:[.titled,.closable,.miniaturizable,.fullSizeContentView],backing:.buffered,defer:false)
        w.title = ECUL10n.text("Wingpin · 蔚蓝光标")
        w.titlebarAppearsTransparent=true
        w.titleVisibility = .hidden
        w.isReleasedWhenClosed=false
        w.backgroundColor = .white
        w.appearance=NSAppearance(named:.aqua)
        let host=NSHostingView(rootView:Studio(swap:swap))
        host.sizingOptions=[]
        swap.window=w
        w.contentView=host
        w.setContentSize(Metrics.window)
        w.center()
        return w
    }
    func windowShouldClose(_ sender:NSWindow)->Bool { !swap.busy }
    func applicationShouldTerminate(_ sender:NSApplication)->NSApplication.TerminateReply {
        swap.busy ? .terminateCancel : .terminateNow
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender:NSApplication)->Bool {true}
}

@MainActor func save<V:View>(_ view:V,_ size:CGSize,_ scale:Double,_ url:URL) throws {
    guard let cg=DrawShots.render(view,size:size,scale:scale) else {throw SwapError("Render failed")}
    try DrawShots.writePNG(cg,to:url)
}

@MainActor func cachedRender<V:View>(_ view:V,size:CGSize,url:URL) throws {
    let host=NSHostingView(rootView:view)
    let w=NSWindow(contentRect:.init(origin:.zero,size:size),styleMask:.borderless,backing:.buffered,defer:false)
    w.appearance=NSAppearance(named:.aqua)
    w.contentView=host
    w.setContentSize(size)
    host.layoutSubtreeIfNeeded()
    host.displayIfNeeded()
    guard let bitmap=host.bitmapImageRepForCachingDisplay(in:host.bounds) else {throw SwapError("cache failed")}
    host.cacheDisplay(in:host.bounds,to:bitmap)
    guard let cg=bitmap.cgImage else {throw SwapError("bitmap failed")}
    try DrawShots.writePNG(cg,to:url)
    w.orderOut(nil)
}

@MainActor func artifacts(_ command:String,_ dest:URL) throws {
    switch command {
    case "--hub","--controls","--access-preview","--models":
        let swap=SwapModel()
        let rows:[HarnessEntry]
        if let file=ProcessInfo.processInfo.environment["ECU_SAMPLE_INVENTORY"] {
            rows=try JSONDecoder().decode([HarnessEntry].self,from:Data(contentsOf:URL(fileURLWithPath:file)))
        } else {
            rows=(try? HarnessIO.inspect(at:Bundle.main.bundleURL)) ?? []
        }
        let kind = command=="--hub" ? "settings" : command=="--controls" ? "controls" : command=="--models" ? "model":"access"
        let hub=ArchiveHub(state:swap.sample.model,kind:kind,swap:swap,links:HarnessInventory(snapshot:rows))
        try cachedRender(hub,size:ArchiveHub.size,url:dest)
    case "--status-preview":
        let size=CGSize(width:572,height:320)
        try save(StatusPreview(still:true).frame(width:size.width,height:size.height),size,2,dest)
    case "--trail":
        let time = 2.333
        let art=ZStack {Sky(dark:true); AnimatedArt(frame:Demo.replay(time,reduced:false))}
        try save(art,Metrics.canvas,2,dest)
    case "--banner":
        let size = CGSize(width:572,height:306)
        let view = ZStack(alignment:.top) {
            Sky(dark:true).frame(width:572,height:440).offset(y:-54)
            VStack(spacing:23) {
                ControlBanner(phase:0.8)
                ControlBanner(phase:0.8,expanded:true,
                              plan:.init(action:ECUL10n.text("按下 CMD + F"),intent:ECUL10n.text("查找本周的课程安排"),
                                         client:"Codex",index:1,total:3,next:ECUL10n.text("输入 4 个字符")),
                              target:ECUL10n.text("备忘录"))
            }.padding(.top,27)
        }.frame(width:size.width,height:size.height,alignment:.top).clipped()
        try save(view,size,2,dest)
    case "--render":
        try save(Studio(swap:SwapModel(),still:0.347),Metrics.window,2,dest)
    case "--console","--dark-console":
        let demo=ConsoleSample()
        let view=PopoverView(state:demo.model,sample:demo)
        let host=NSHostingView(rootView:view)
        let size=host.fittingSize
        let w=NSWindow(contentRect:.init(origin:.zero,size:size),styleMask:.borderless,backing:.buffered,defer:false)
        w.isOpaque = false
        w.backgroundColor = .clear
        w.appearance=NSAppearance(named:command=="--console" ? .aqua:.darkAqua)
        w.contentView=host
        w.setContentSize(size)
        host.layoutSubtreeIfNeeded()
        host.displayIfNeeded()
        guard let bitmap=host.bitmapImageRepForCachingDisplay(in:host.bounds) else {throw SwapError("cache failed")}
        host.cacheDisplay(in:host.bounds,to:bitmap)
        guard let cg=bitmap.cgImage else {throw SwapError("bitmap failed")}
        try DrawShots.writePNG(cg,to:dest)
        w.orderOut(nil)
    case "--icon", "--icon-dark":
        let variant: BrandIcon = command == "--icon" ? .light : .dark
        guard let image = variant.render() else { throw SwapError("无法绘制应用图标") }
        try DrawShots.writePNG(image, to: dest)
    case "--icon-assets":
        try BrandIcon.exportLayers(to: dest)
    case "--frames":
        let frames = 144
        try FileManager.default.createDirectory(at:dest,withIntermediateDirectories:true)
        let size=Metrics.canvas
        guard let img=DrawShots.render(Sky(dark:true),size:size,scale:2) else {throw SwapError("Sky failed")}
        for i in 0..<frames {
            try autoreleasepool {
                let time=Double(i)/30.0+0.347
                let layout=ZStack {
                    Image(decorative:img,scale:2)
                    AnimatedArt(frame:Demo.replay(time,reduced:false))
                }
                try save(layout,size,1.5,dest.appendingPathComponent(String(format:"%03d.png",i)))
            }
        }
    default:throw SwapError("Unknown output format")
    }
}

enum ArchivePreview {
    static func handles(_ args:[String])->Bool {
        if args.contains("--preview") || (args.count == 3 && ["--hub","--controls","--models","--access-preview","--status-preview","--trail","--banner","--render","--icon","--icon-dark","--icon-assets","--frames","--verify-install","--console","--dark-console"].contains(args[1])) {return true}
        guard Bundle.main.bundleIdentifier == "local.ex-c-use" else {return false}
        return !args.contains("--archive-run") && !ArchiveInstall.atDestination
    }
    static func run(_ args:[String]) {
        if args.count == 3 && args[1] != "--preview" && args[1].hasPrefix("--") {
            do {
                let url=URL(fileURLWithPath:args[2])
                if args[1] == "--verify-install" {try ArchiveInstall.rehearsal(at:url)}
                else { try MainActor.assumeIsolated { try artifacts(args[1],url) } }
            } catch {
                FileHandle.standardError.write(Data((error.localizedDescription+"\\n").utf8))
                exit(1)
            }
            return
        }
        let delegate=AzureDelegate()
        let app = NSApplication.shared
        app.setActivationPolicy(.regular)
        app.delegate=delegate
        withExtendedLifetime(delegate) {app.run()}
    }
}
