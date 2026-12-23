import AppKit
import ArchiveClient
import ArchiveCore

/// 通过内置服务读写每个应用的备注，磁盘操作在后台队列完成。
final class AppNotesModel: ObservableObject {
    @Published private(set) var answer = AppNotes.Answer(ok: true, error: nil, app: nil, apps: [:], enabled: true)
    @Published private(set) var error: String?
    @Published private(set) var working = false
    /// The running apps' names, as macOS reports them (localized).
    @Published private(set) var choices: [String] = []
    private let work = DispatchQueue(label: "local.ex-c-use-notes")
    private let appPath: String

    init(appPath: String = Bundle.main.bundleURL.path) {
        self.appPath = appPath
    }

    func refreshChoices() {
        let running = NSWorkspace.shared.runningApplications.map {
            (name: $0.localizedName, regular: $0.activationPolicy == .regular)
        }
        choices = AppNotes.choices(running: running, own: NSRunningApplication.current.localizedName)
    }

    func refresh() { run(AppNotes.listArguments) }
    func add(app: String, note: String, done: @escaping (Bool) -> Void = { _ in }) {
        run(AppNotes.addArguments(app: app, note: note), done: done)
    }
    func remove(app: String) { run(AppNotes.removeArguments(app: app)) }

    private func run(_ arguments: [String], done: @escaping (Bool) -> Void = { _ in }) {
        guard !working else { return }
        guard let cmd = try? BrainLaunch.tool(bundlePath: appPath, arguments: arguments) else {
            error = BrainLaunch.notInstalledMessage
            done(false)
            return
        }
        let runner = UpdateCheck.Runner(executable: cmd.executable)
        working = true
        work.async { [weak self] in
            let got = runner.run(cmd.arguments, timeout: 30).flatMap(AppNotes.parse)
            DispatchQueue.main.async {
                guard let self else { return }
                self.working = false
                if let got {
                    self.answer = got
                    self.error = got.ok ? nil : got.error
                } else {
                    self.error = ECUL10n.text("内置服务没有返回备注，请稍后再试。")
                }
                done(got?.ok == true)
            }
        }
    }
}
