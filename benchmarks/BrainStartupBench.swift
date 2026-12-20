import ArchiveCore
import Foundation

/// Link with BrainProcess.swift and the Release ArchiveCore objects from the
/// same build. Pass a matching application bundle and a sample count.
@main struct BrainStartupBench {
    static func main() async throws {
        let args = CommandLine.arguments
        guard args.count == 3, let samples = Int(args[2]), samples > 0 else {
            throw CocoaError(.fileReadInvalidFileName)
        }
        let bundle = URL(fileURLWithPath: args[1]).standardizedFileURL
        let scratch = URL(fileURLWithPath: "/tmp/cuab-" + UUID().uuidString.prefix(8), isDirectory: true)
        let files = FileManager.default
        try files.createDirectory(at: scratch, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        defer { try? files.removeItem(at: scratch) }

        for sample in 1...samples {
            let home = scratch.appendingPathComponent(String(sample), isDirectory: true)
            try files.createDirectory(at: home, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
            let brain = BrainProcess()
            brain.install = BrainLaunch.Install()
            brain.bundlePath = bundle.path
            brain.logURL = home.appendingPathComponent("brain.log")
            brain.baseEnvironment = ["PATH": "/usr/bin:/bin", "HOME": home.path, "CFFIXED_USER_HOME": home.path]
            brain.startTimeout = 5
            guard let port = (0..<50).lazy.map({ _ in Int.random(in: 20000...48000) })
                .first(where: { !BrainProcess.listening(host: "127.0.0.1", port: $0) }) else {
                throw CocoaError(.fileWriteUnknown)
            }

            let start = DispatchTime.now().uptimeNanoseconds
            let outcome = await withCheckedContinuation { result in
                brain.ensure(brainURL: "ws://127.0.0.1:\(port)/v1/session", providerSpec: "archive-external:external",
                             keys: { [:] }, done: { result.resume(returning: $0) })
            }
            let elapsed = Double(DispatchTime.now().uptimeNanoseconds - start) / 1e6
            defer { brain.stop() }
            let endpoint = home.appendingPathComponent(".ex-c-use/app-endpoint")
            let complete = outcome == .started && brain.listeningPort == port && files.fileExists(atPath: endpoint.path)
            print("\(sample)," + String(format: "%.4f", elapsed) + (complete ? ",1" : ",0"))
            if !complete {
                FileHandle.standardError.write(Data("Startup sample \(sample) failed: \(outcome)\n".utf8))
            }
        }
    }
}
