import Darwin
import Foundation
import Testing
@testable import ArchiveClient
@testable import ArchiveCore

/// 每个子进程拥有独立的 HOME 和应用目录，即使模拟应用崩溃，也不会覆盖真实 MCP 地址。
struct NativeHubFixture {
    let home = URL(fileURLWithPath: "/private/tmp/ecu-\(UUID().uuidString)", isDirectory: true)
    let brain = BrainProcess()

    init(executable: String = BrainProcessTests.hubPath) throws {
        let fm = FileManager.default
        try fm.createDirectory(at: home, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        do {
            let bundle = home.appendingPathComponent("Fixture.app")
            let bin = bundle.appendingPathComponent("Contents/MacOS")
            try fm.createDirectory(at: bin, withIntermediateDirectories: true)
            try fm.createSymbolicLink(atPath: bin.appendingPathComponent("ecu-hub").path, withDestinationPath: executable)
            brain.bundlePath = bundle.path
            brain.logURL = home.appendingPathComponent("test.log")
            brain.baseEnvironment = ["HOME": home.path, "CFFIXED_USER_HOME": home.path, "PATH": "/usr/bin:/bin"]
        } catch {
            try? fm.removeItem(at: home)
            throw error
        }
    }

    func close() {
        brain.stop()
        try? FileManager.default.removeItem(at: home)
    }
}

@Suite(.serialized) struct BrainProcessTests {
    static let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
        .deletingLastPathComponent().deletingLastPathComponent().path
    static let hubPath = root + "/cpp/build/ecu-hub"
    static let syntheticKey = "sk-or-v1-synthetic-\(UUID().uuidString)"

    @Test func nativeToolsPreserveNotesAndRecognizeTheSettingsArguments() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        func notes(_ args: [String]) throws -> AppNotes.Answer {
            let command = try BrainLaunch.tool(bundlePath: fixture.brain.bundlePath, arguments: args)
            let runner = UpdateCheck.Runner(executable: command.executable, environment: fixture.brain.baseEnvironment)
            let data = try #require(runner.run(command.arguments, timeout: 5))
            return try #require(AppNotes.parse(data))
        }
        let file = fixture.home.appendingPathComponent(".ex-c-use/app-notes.json")
        let empty = try notes(AppNotes.listArguments)
        #expect(empty.ok && empty.apps.isEmpty)
        for document in [#"{"访达":["保留原备注"]}"#, #"{"version":1,"apps":{"访达":["保留原备注"]}}"#] {
            let original = Data(document.utf8)
            try original.write(to: file)
            let before = try notes(AppNotes.listArguments)
            #expect(before.apps == ["访达": ["保留原备注"]])
            #expect(try Data(contentsOf: file) == original)
            let add = AppNotes.addArguments(app: "--config", note: "--json")
            for _ in 0..<2 {
                let result = try notes(add)
                #expect(result.ok && result.apps == ["访达": ["保留原备注"], "--config": ["--json"]])
            }
            let after = try notes(AppNotes.removeArguments(app: "--config"))
            #expect(after.ok && after.apps == before.apps)
            let stored = try notes(AppNotes.listArguments)
            #expect(stored == before)
        }
        for document in [#"{"version":2,"apps":{}}"#, "{", #"{"apps":null}"#] {
            let original = Data(document.utf8)
            try original.write(to: file)
            let result = try notes(AppNotes.addArguments(app: "访达", note: "不应写入"))
            #expect(!result.ok && result.error != nil)
            #expect(try Data(contentsOf: file) == original)
        }
    }

    func scratchLog(_ name: String) -> URL {
        FileManager.default.temporaryDirectory.appendingPathComponent("ex_c_use-test-\(name)-\(UUID().uuidString).log")
    }

    func freePort() -> Int {
        for _ in 0..<20 {
            let p = Int.random(in: 20000...40000)
            if !BrainProcess.listening(host: "127.0.0.1", port: p) { return p }
        }
        return 28765
    }

    /// `ensure` calls back on the main queue; wait for it from any thread.
    func ensure(_ b: BrainProcess, url: String, spec: String, keys: @escaping () -> [String: String]) -> BrainProcess.Outcome {
        let lock = NSLock()
        var out: BrainProcess.Outcome?
        b.ensure(brainURL: url, providerSpec: spec, keys: keys) { o in lock.withLock { out = o } }
        let deadline = Date().addingTimeInterval(30)
        while lock.withLock({ out }) == nil, Date() < deadline {
            if Thread.isMainThread { RunLoop.main.run(until: Date().addingTimeInterval(0.05)) } else { Thread.sleep(forTimeInterval: 0.02) }
        }
        return lock.withLock { out } ?? .failed("timeout")
    }

    func ensure(_ b: BrainProcess, port: Int, spec: String, keys: @escaping () -> [String: String]) -> BrainProcess.Outcome {
        ensure(b, url: "ws://127.0.0.1:\(port)/v1/session", spec: spec, keys: keys)
    }

    /// argv of a running process (KERN_PROCARGS2), what `ps` shows.
    func arguments(of pid: pid_t) -> [String] {
        var mib = [CTL_KERN, KERN_PROCARGS2, pid]
        var size = 0
        guard sysctl(&mib, 3, nil, &size, nil, 0) == 0 else { return [] }
        var buf = [UInt8](repeating: 0, count: size)
        guard sysctl(&mib, 3, &buf, &size, nil, 0) == 0, size > 4 else { return [] }
        let argc = Int(buf.withUnsafeBytes { $0.load(as: Int32.self) })
        let parts = buf[4..<size].split(separator: 0, omittingEmptySubsequences: true).map { String(decoding: $0, as: UTF8.self) }
        return Array(parts.dropFirst().prefix(argc))  // drop the exec path
    }

    /// A TCP listener standing in for a brain someone else started.
    func foreignListener(port: Int) -> Int32 {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(port).bigEndian)
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        _ = withUnsafePointer(to: &addr) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) } }
        listen(fd, 4)
        return fd
    }

    @Test func childReadinessWakesTheLauncher() throws {
        let wake = DispatchSemaphore(value: 0)
        let readiness = try #require(BrainStartupReadiness(wake: wake))
        defer { readiness.close() }
        #expect(!readiness.signalled)
        try Data().write(to: readiness.marker)
        #expect(wake.wait(timeout: .now() + 2) == .success)
        #expect(readiness.signalled)
    }

    @Test
    func localSpeechStartsTheNativeHubWithItsLanguage() throws {
        let fm = FileManager.default
        let home = URL(fileURLWithPath: "/private/tmp/ecu-\(UUID().uuidString)")
        let bundle = home.appendingPathComponent("Ex C-use.app")
        let macOS = bundle.appendingPathComponent("Contents/MacOS")
        try fm.createDirectory(at: macOS, withIntermediateDirectories: true,
                               attributes: [.posixPermissions: 0o700])
        defer { try? fm.removeItem(at: home) }
        let hub = macOS.appendingPathComponent("ecu-hub")
        try fm.createSymbolicLink(atPath: hub.path, withDestinationPath: Self.root + "/cpp/build/ecu-hub")
        let brain = BrainProcess()
        brain.bundlePath = bundle.path
        brain.baseEnvironment = ["HOME": home.path, "PATH": "/usr/bin:/bin"]
        brain.logURL = home.appendingPathComponent("test.log")
        defer { brain.stop() }
        for voice in [BrainLaunch.Voice(language: "en", model: "parakeet:v3"),
                      BrainLaunch.Voice(local: true, language: "zh")] {
            let args = voice.serveArguments
            try #require(args.contains("--stt"))
            let outcome = brain.start(host: "127.0.0.1", port: freePort(), providerSpec: "fake:demo",
                                      arguments: args, keys: [:])
            try #require(outcome == .started, "\(brain.logTail())")
            #expect(brain.lastCommand?.executable == hub.path)
            #expect(brain.lastCommand?.arguments.suffix(args.count) == args[...])
            brain.stop()
        }
    }

    @MainActor
    @Test
    func automaticNativeSessionPostsToBothRoutesInOneTask() async throws {
        let fm = FileManager.default
        let home = URL(fileURLWithPath: "/private/tmp/ecu-\(UUID().uuidString)")
        let bundle = home.appendingPathComponent("Fixture.app")
        let macOS = bundle.appendingPathComponent("Contents/MacOS")
        let tools = home.appendingPathComponent(".local/bin")
        for dir in [macOS, tools] {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true,
                                   attributes: [.posixPermissions: 0o700])
        }
        defer { try? fm.removeItem(at: home) }
        let hub = macOS.appendingPathComponent("ecu-hub")
        let executable = ProcessInfo.processInfo.environment["ECU_TEST_AUTO_HUB"] ?? Self.root + "/cpp/build/ecu-hub"
        try fm.createSymbolicLink(atPath: hub.path, withDestinationPath: executable)
        // First candidate of the local CLI harness. No cloud credentials or
        // third-party processes, and the prompt is never saved.
        let fixture = tools.appendingPathComponent("claude")
        try """
        #!/bin/sh
        case "$*" in
          *"drive move 20 30"*) printf '%s\\n' 'done "已核对"' ;;
          *"drive press"*) printf '%s\\n' 'background press a' 'drive move 20 30' 'press b' ;;
          *) printf '%s\\n' 'note "自动协商失败"' ;;
        esac
        """.write(to: fixture, atomically: true, encoding: .utf8)
        try fm.setAttributes([.posixPermissions: 0o700], ofItemAtPath: fixture.path)
        try #require(fm.isExecutableFile(atPath: fixture.path))
        let brain = BrainProcess()
        brain.bundlePath = bundle.path
        brain.baseEnvironment = ["HOME": home.path, "PATH": "/usr/bin:/bin"]
        brain.logURL = home.appendingPathComponent("test.log")
        defer { brain.stop() }
        let port = freePort()
        let outcome = brain.start(host: "127.0.0.1", port: port, providerSpec: "claude-code:fixture",
                                  arguments: ["--socket", home.appendingPathComponent("c.sock").path], keys: [:])
        try #require(outcome == .started, "\(brain.logTail())")
        var cfg = SessionConfig()
        cfg.brainURL = try #require(URL(string: "ws://127.0.0.1:\(port)/v1/session"))
        let owner = try #require(brain.ownerToken(for: cfg.brainURL))
        cfg.ownerToken = owner
        cfg.mode = .background
        cfg.driveConsent = true
        cfg.automaticInput = true
        cfg.inputTap = false
        cfg.captureEnabled = false
        cfg.blankFrames = true
        cfg.captureMode = .app
        cfg.targetApp = "local.ex-c-use.synthetic-test-target"
        let recording = RecordingPoster()
        let s = ClientSession(config: cfg, recording: recording)
        defer { s.close() }
        let fake = ProcessIdentity(pid: 812349, startSec: 1, startUsec: 0)
        s.executor.boundTarget = { fake }
        s.executor.targetAlive = { $0 == fake }
        s.executor.preferAX = false
        s.takeoverAvailable = { true }
        var routes: [InputMode] = []
        var lines: [String] = []
        var starts = 0
        var end: String?
        s.events.inputMode = { routes.append($0) }
        s.events.commandDone = { c, out in
            #expect(out.ok, "\(out.error ?? c.line)")
            lines.append(c.line)
        }
        s.events.executionStarted = { starts += 1 }
        s.events.task = { t in if t.state != "active" { end = t.state } }
        // Install the real wire handlers without starting a system input tap.
        s.connection.onOpen = { [weak s] in s?.opened() }
        s.connection.onEvent = { [weak s] event in s?.handle(event) }
        s.connection.connect()
        for _ in 0..<300 where s.sessionID == nil { try await Task.sleep(for: .milliseconds(10)) }
        try #require(s.automaticInputEnabled, "\(brain.logTail())")
        s.sendText("执行测试步骤")
        for _ in 0..<600 where end == nil { try await Task.sleep(for: .milliseconds(10)) }
        #expect(end == "done" && starts == 1 && !s.isExecuting)
        #expect(routes == [.drive, .background])
        #expect(lines == ["press a", "move 20 30", "press b"])
        let targets = recording.log.map { $0.1 }
        #expect(targets.first == .process(fake.pid) && targets.last == .process(fake.pid))
        #expect(targets.contains(.system) && targets.filter { $0 == .process(fake.pid) }.count == 4)
        #expect(s.executor.mode == .background && s.executor.held.isEmpty)
    }

    @Test func everyConfiguredProviderCanUseTheNativeHub() {
        for provider in BrainLaunch.providers {
            #expect(BrainProcess.supportsNativeHub(provider.vendor + ":" + provider.defaultModel))
        }
        let b = BrainProcess()
        #expect(b.start(host: "127.0.0.1", port: freePort(), providerSpec: "unknown:test", keys: [:])
            == .failed("当前内置服务不支持所选模型提供方，请在设置中更换。"))
        #expect(b.lastCommand == nil && !b.running)
    }

    @Test func notInstalledSaysWhatToRun() {
        let b = BrainProcess()
        b.bundlePath = "/nonexistent/app/build/Ex C-use.app"
        b.logURL = scratchLog("missing")
        #expect(b.start(host: "127.0.0.1", port: freePort(), providerSpec: "fake:demo", keys: [:])
            == .failed(BrainLaunch.notInstalledMessage))
        #expect(!b.running)
    }

    @Test func brainThatExitsIsExplained() throws {
        let fixture = try NativeHubFixture(executable: "/usr/bin/false")
        defer { fixture.close() }
        let b = fixture.brain
        b.startTimeout = 5
        guard case .failed(let why) = b.start(host: "127.0.0.1", port: freePort(), providerSpec: "fake:demo", keys: [:]) else {
            Issue.record("expected a failure")
            return
        }
        #expect(why.contains("brain.log") || why.hasPrefix("本地服务已停止"))
        #expect(!b.running)
    }

    @Test func userRunBrainGetsNoKeys() {
        let b = BrainProcess()
        b.isArchiveBrain = { _, _ in true }  // a Ex C-use brain someone else started
        b.logURL = scratchLog("foreign")
        let port = freePort()
        let fd = foreignListener(port: port)
        defer { close(fd) }
        var asked = false
        #expect(ensure(b, port: port, spec: "openrouter:x/y", keys: { asked = true; return ["OPENROUTER_API_KEY": Self.syntheticKey] })
            == .alreadyRunning)
        #expect(!asked, "the Keychain must not even be read for a brain we did not start")
        #expect(!b.running && b.process == nil)
        // A remote brain: same.
        #expect(ensure(b, url: "wss://brain.example.com/v1/session", spec: "openrouter:x/y",
                       keys: { asked = true; return [:] }) == .alreadyRunning)
        #expect(!asked && b.process == nil)
    }

    // MARK: Only a real Ex C-use brain on the port

    /// A port whose next one is free too, for the moved-brain tests.
    func freePortPair() -> Int {
        for _ in 0..<40 {
            let p = Int.random(in: 20000...40000)
            if !BrainProcess.listening(host: "127.0.0.1", port: p), !BrainProcess.listening(host: "127.0.0.1", port: p + 1) {
                return p
            }
        }
        return 28765
    }

    @Test func theNextFreePortIsTheFirstFreeOneAfterTheURLsPort() {
        #expect(BrainProcess.nextFreePort(after: 18765, count: 10) { _ in true } == 18766)
        #expect(BrainProcess.nextFreePort(after: 18765, count: 10) { $0 >= 18770 } == 18770)
        #expect(BrainProcess.nextFreePort(after: 18765, count: 10) { $0 == 8776 } == nil, "never past the tenth")
        #expect(BrainProcess.nextFreePort(after: 65535, count: 10) { _ in true } == nil)
        #expect(BrainProcess.fallbackPorts == 10)
        let why = BrainLaunch.portsTakenMessage(port: 18765, count: 10)
        #expect(why.contains("Port 18765 and the next 10") && why.contains("lsof -nP -iTCP:18765") && why.contains("Settings > Brain"))
    }

    @Test func aPlainListenerOrNothingIsNotAArchiveBrain() {
        let port = freePort()
        #expect(!BrainProcess.probe(host: "127.0.0.1", port: port), "nothing listens")
        let fd = foreignListener(port: port)
        defer { close(fd) }
        let start = Date()
        #expect(!BrainProcess.probe(host: "127.0.0.1", port: port), "accepts TCP, never answers the WebSocket")
        #expect(Date().timeIntervalSince(start) < 2.5, "the check is capped")
    }

    @Test func anotherProgramOnThePortIsNotUsedAndAllPortsTakenSaysSo() {
        let b = BrainProcess()
        b.logURL = scratchLog("taken")
        b.bundlePath = "/nonexistent/app/build/Ex C-use.app"
        b.isArchiveBrain = { _, _ in false }
        let port = freePortPair()
        let fd = foreignListener(port: port)
        defer { close(fd) }
        // Not a Ex C-use brain: never .alreadyRunning; ours is started next to
        // it (here the brain is not installed, so the start says so).
        #expect(ensure(b, port: port, spec: "fake:demo", keys: { [:] }) == .failed(BrainLaunch.notInstalledMessage))
        #expect(b.lastCommand == nil)
    }

    @Test func aProgramOnThePortMovesOurBrainToTheNextPort() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePortPair()
        let fd = foreignListener(port: port)  // Docker Desktop on the brain's port (public #1048)
        defer { close(fd) }
        var asked = 0
        let url = "ws://127.0.0.1:\(port)/v1/session"
        #expect(ensure(b, url: url, spec: "fake:demo", keys: { asked += 1; return [:] }) == .started, "log: \(b.logTail())")
        #expect(b.listeningPort == port + 1)
        #expect(asked == 1, "our own brain gets its keys")
        // The session goes to where our brain listens, with our proof.
        let asked18765 = try #require(URL(string: url))
        let own = try #require(b.ownerConnection(for: asked18765))
        #expect(own.url.absoluteString == "ws://127.0.0.1:\(port + 1)/v1/session")
        #expect(b.movedNote?.contains("端口 \(port) 已被其他程序占用") == true)
        #expect(b.movedNote?.contains("使用端口 \(port + 1)") == true)
        // Our brain answers the check; the other program never did.
        #expect(BrainProcess.probe(host: "127.0.0.1", port: port + 1))
        #expect(!BrainProcess.probe(host: "127.0.0.1", port: port))
        // Asked again for the same URL: the same brain, not a third port.
        let pid = b.process?.processIdentifier
        #expect(ensure(b, url: url, spec: "fake:demo", keys: { [:] }) == .started)
        #expect(b.process?.processIdentifier == pid && b.listeningPort == port + 1)
        b.stop()
        #expect(b.listeningPort == nil && b.movedNote == nil)
    }

    /// The user picks another port in Settings > Brain while our brain runs
    /// on the port it moved to: that brain is not the one for the new URL
    /// (no owner token there), so it stops and ours starts on the new port.
    @Test func aNewBrainPortWhileOurMovedBrainRunsStartsItThere() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePortPair()
        let fd = foreignListener(port: port)
        defer { close(fd) }
        #expect(ensure(b, url: "ws://127.0.0.1:\(port)/v1/session", spec: "fake:demo", keys: { [:] }) == .started,
                "log: \(b.logTail())")
        #expect(b.listeningPort == port + 1)
        var other = freePort()
        while other == port || other == port + 1 { other = freePort() }
        let newURL = "ws://127.0.0.1:\(other)/v1/session"
        #expect(ensure(b, url: newURL, spec: "fake:demo", keys: { [:] }) == .started, "log: \(b.logTail())")
        #expect(b.listeningPort == other)
        let asked = try #require(URL(string: newURL))
        let own = try #require(b.ownerConnection(for: asked))
        #expect(own.url.absoluteString == newURL)
        #expect(b.movedNote == nil)
        b.stop()
    }

    @Test func aBrainSomeoneElseStartedIsRecognisedAndGetsNoKeys() throws {
        let other = try NativeHubFixture()
        defer { other.close() }
        let theirs = other.brain
        let port = freePort()
        #expect(theirs.start(host: "127.0.0.1", port: port, providerSpec: "fake:demo", keys: [:]) == .started)
        #expect(BrainProcess.probe(host: "127.0.0.1", port: port))
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        var asked = false
        #expect(ensure(b, port: port, spec: "fake:demo", keys: { asked = true; return [:] }) == .alreadyRunning)
        #expect(!asked && !b.running)
    }

    @Test func startsTheRepoBrainAndStopsIt() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePort()
        let out = b.start(host: "127.0.0.1", port: port, providerSpec: "fake:demo", keys: ["OPENAI_API_KEY": ""])
        #expect(out == .started, "log: \(b.logTail())")
        #expect(b.running && b.spec == "fake:demo")
        #expect(BrainProcess.listening(host: "127.0.0.1", port: port))
        #expect(b.lastCommand?.arguments.suffix(2) == ["--app-provider", "fake:demo"])
        #expect(b.lastCommand?.executable == b.bundlePath + "/Contents/MacOS/ecu-hub")
        let folder = fixture.home.appendingPathComponent(".ex-c-use")
        let marker = folder.appendingPathComponent("app-endpoint")
        let socket = folder.appendingPathComponent("control-\(port).sock")
        let inode = try #require(FileManager.default.attributesOfItem(atPath: socket.path)[.systemFileNumber] as? NSNumber)
        #expect(try String(contentsOf: marker, encoding: .utf8) == "\(port) \(inode)")
        #expect(b.baseEnvironment["HOME"] != ProcessInfo.processInfo.environment["HOME"])
        b.stop()
        #expect(!b.running)
        #expect(!FileManager.default.fileExists(atPath: marker.path))
        #expect(!FileManager.default.fileExists(atPath: socket.path))
        Thread.sleep(forTimeInterval: 0.3)
        #expect(!BrainProcess.listening(host: "127.0.0.1", port: port))
    }

    @Test func keychainKeyReachesTheChildOnly() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePort()
        // The injected reader stands in for the Keychain.
        let reader: (String) -> String? = { $0 == "OPENROUTER_API_KEY" ? Self.syntheticKey : nil }
        let accounts = BrainLaunch.brainKeyAccounts(provider: "OpenRouter", liveProvider: LiveProviders.appDefault)
        let out = ensure(b, port: port, spec: "openrouter:google/gemini-3.1-flash-lite",
                         keys: { KeychainStore.keys(for: accounts, read: reader) })
        #expect(out == .started, "log: \(b.logTail())")
        let pid = try #require(b.process?.processIdentifier)
        let log = b.logTail()
        let received = b.process?.environment?["OPENROUTER_API_KEY"] == Self.syntheticKey
        #expect(received)
        #expect(b.baseEnvironment["OPENROUTER_API_KEY"] == nil)
        #expect(b.process?.environment?["EX_C_USE_APP_KEYS"] == "OPENROUTER_API_KEY")
        // Never in the log, never in ps-visible arguments.
        #expect(!log.contains(Self.syntheticKey))
        let argv = arguments(of: pid)
        #expect(argv.contains("serve") && !argv.joined(separator: " ").contains(Self.syntheticKey), "argv: \(argv)")
        let attrs = try FileManager.default.attributesOfItem(atPath: b.logURL.path)
        #expect((attrs[.posixPermissions] as? Int) == 0o600)
        b.stop()
    }

    @Test func ownerTokenGoesOnlyToTheBrainWeStarted() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePort()
        #expect(b.start(host: "127.0.0.1", port: port, providerSpec: "fake:demo", keys: [:]) == .started,
                "log: \(b.logTail())")
        let ours = try #require(URL(string: "ws://127.0.0.1:\(port)/v1/session"))
        let token = try #require(b.ownerToken(for: ours))
        #expect(token.count == 64)
        #expect(b.ownerToken(for: try #require(URL(string: "ws://localhost:\(port)/v1/session"))) == token)
        // The session goes to the literal address the brain bound, never a
        // name that could resolve to another listener (such as one on [::1]).
        let named = try #require(URL(string: "ws://localhost:\(port)/v1/session"))
        let own = try #require(b.ownerConnection(for: named))
        #expect(own.url.absoluteString == "ws://127.0.0.1:\(port)/v1/session" && own.token == token)
        let remote = try #require(URL(string: "ws://brain.example.com:\(port)/v1/session"))
        #expect(b.ownerConnection(for: remote) == nil)
        // Never for a remote brain or another port, never in argv or the log.
        #expect(b.ownerToken(for: try #require(URL(string: "ws://brain.example.com:\(port)/v1/session"))) == nil)
        #expect(b.ownerToken(for: try #require(URL(string: "ws://127.0.0.1:\(port + 1)/v1/session"))) == nil)
        let pid = try #require(b.process?.processIdentifier)
        #expect(!arguments(of: pid).joined(separator: " ").contains(token))
        #expect(!b.logTail().contains(token))
        b.stop()
        #expect(b.ownerToken(for: ours) == nil)  // the next brain gets a new one
    }

    @Test func changedKeyRestartsOurBrain() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePort()
        var key = "sk-or-v1-first-\(UUID().uuidString)"
        #expect(ensure(b, port: port, spec: "fake:demo", keys: { ["OPENROUTER_API_KEY": key] }) == .started)
        let first = try #require(b.process?.processIdentifier)
        #expect(ensure(b, port: port, spec: "fake:demo", keys: { ["OPENROUTER_API_KEY": key] }) == .started)
        #expect(b.process?.processIdentifier == first, "same key, same brain")
        key = "sk-or-v1-second-\(UUID().uuidString)"
        #expect(ensure(b, port: port, spec: "fake:demo", keys: { ["OPENROUTER_API_KEY": key] }) == .started)
        #expect(b.process?.processIdentifier != first, "a new key restarts the brain")
        b.stop()
    }

    @Test func voiceSettingsReachTheBrainAndRestartIt() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePort()
        let url = "ws://127.0.0.1:\(port)/v1/session"
        func go(_ v: BrainLaunch.Voice) -> BrainProcess.Outcome {
            let lock = NSLock()
            var out: BrainProcess.Outcome?
            b.ensure(brainURL: url, providerSpec: "fake:demo", arguments: v.serveArguments, keys: { [:] }) { o in
                lock.withLock { out = o }
            }
            let deadline = Date().addingTimeInterval(30)
            while lock.withLock({ out }) == nil, Date() < deadline {
                if Thread.isMainThread { RunLoop.main.run(until: Date().addingTimeInterval(0.05)) } else { Thread.sleep(forTimeInterval: 0.02) }
            }
            return lock.withLock { out } ?? .failed("timeout")
        }
        #expect(go(BrainLaunch.Voice(local: true, language: "es")) == .started, "log: \(b.logTail())")
        let first = try #require(b.process?.processIdentifier)
        let argv = arguments(of: first)
        #expect(Array(argv.suffix(4)) == ["--stt", "whisper-local", "--stt-language", "es"], "argv: \(argv)")
        #expect(b.lastCommand?.executable == b.bundlePath + "/Contents/MacOS/ecu-hub")
        #expect(go(BrainLaunch.Voice(local: true, language: "es")) == .started)
        #expect(b.process?.processIdentifier == first, "same settings, same brain")
        #expect(go(BrainLaunch.Voice(local: false, language: "es")) == .started)
        #expect(b.process?.processIdentifier != first, "a voice change restarts the brain")
        #expect(b.args == ["--stt-language", "es"])
        b.stop()
    }

    @Test func brainExitsWhenTheAppGoesAway() throws {
        let fixture = try NativeHubFixture()
        defer { fixture.close() }
        let b = fixture.brain
        let port = freePort()
        #expect(b.start(host: "127.0.0.1", port: port, providerSpec: "fake:demo", keys: [:]) == .started)
        let p = try #require(b.process)
        let marker = fixture.home.appendingPathComponent(".ex-c-use/app-endpoint")
        let socket = fixture.home.appendingPathComponent(".ex-c-use/control-\(port).sock")
        try #require(FileManager.default.fileExists(atPath: marker.path))
        b.simulateAppExit()  // what a crash or force quit does to the pipe
        let deadline = Date().addingTimeInterval(5)
        while p.isRunning, Date() < deadline { Thread.sleep(forTimeInterval: 0.05) }
        #expect(!p.isRunning, "an orphaned brain would keep stale keys and block the port")
        #expect(!FileManager.default.fileExists(atPath: marker.path))
        #expect(!FileManager.default.fileExists(atPath: socket.path))
        b.stop()
    }
}

/// Real Keychain round trip on a throwaway service. Opt in with
/// EX_C_USE_KEYCHAIN_TESTS=1 (it writes to the login Keychain, then deletes).
@Suite(.serialized) struct KeychainStoreTests {
    static var enabled: Bool { ProcessInfo.processInfo.environment["EX_C_USE_KEYCHAIN_TESTS"] == "1" }

    @Test(.enabled(if: KeychainStoreTests.enabled)) func roundTripOnATestService() {
        let saved = KeychainStore.service
        KeychainStore.service = "local.ex-c-use.test.\(UUID().uuidString)"
        defer { KeychainStore.service = saved }
        let account = "OPENROUTER_API_KEY"
        #expect(!KeychainStore.has(account: account))
        #expect(KeychainStore.save("sk-or-v1-synthetic-roundtrip", account: account))
        #expect(KeychainStore.has(account: account))
        #expect(KeychainStore.keys(for: [account, "OPENAI_API_KEY"]) == [account: "sk-or-v1-synthetic-roundtrip"])
        #expect(KeychainStore.delete(account: account))
        #expect(!KeychainStore.has(account: account))
    }

    @Test func keysSkipsMissingAndEmpty() {
        let read: (String) -> String? = { ["A": "x", "B": ""][$0] }
        #expect(KeychainStore.keys(for: ["A", "B", "C"], read: read) == ["A": "x"])
    }
}
