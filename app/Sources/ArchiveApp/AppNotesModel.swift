import AppKit
import ArchiveClient
import ArchiveCore

/// Settings > Privacy's per-app notes: runs the brain's `notes --json` with its
/// own Python (the bundled one first), off the main thread, and keeps what it
/// answered. The brain stores the notes; this only shows and edits them.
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

    func refresh() { run(["list"]) }
    func add(app: String, note: String, done: @escaping (Bool) -> Void = { _ in }) {
        run(["add", "--", app, note], done: done)
    }
    func remove(app: String) { run(["remove", "--", app]) }

    private func run(_ subArguments: [String], done: @escaping (Bool) -> Void = { _ in }) {
        guard !working else { return }
        let cppHub = appPath + "/Contents/MacOS/ecu-hub"
        let runner: UpdateCheck.Runner
        let runArguments: [String]
        if FileManager.default.isExecutableFile(atPath: cppHub) {
            runner = UpdateCheck.Runner(executable: cppHub, prefix: [])
            runArguments = ["notes", "--json"] + subArguments
        } else {
            let pyArgs = AppNotes.module + subArguments
            guard let cmd = try? BrainLaunch.pythonCommand(
                pyArgs, install: BrainProcess.readInstall(), bundlePath: appPath,
                uvCandidates: BrainProcess.uvCandidates, exists: { FileManager.default.fileExists(atPath: $0) })
            else {
                error = BrainLaunch.notInstalledMessage
                done(false)
                return
            }
            runner = UpdateCheck.Runner(command: cmd)
            runArguments = pyArgs
        }
        working = true
        work.async { [weak self] in
            let got = runner.run(runArguments, timeout: 30).flatMap(AppNotes.parse)
            DispatchQueue.main.async {
                guard let self else { return }
                self.working = false
                if let got {
                    self.answer = got
                    self.error = got.ok ? nil : got.error
                } else {
                    self.error = "The brain did not answer. Try again in a moment."
                }
                done(got?.ok == true)
            }
        }
    }
}
