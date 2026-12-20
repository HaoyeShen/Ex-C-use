// swift-tools-version: 6.0
// Ex C-use macOS client. Builds with Command Line Tools only (no Xcode):
//   swift build && swift test
import Foundation
import PackageDescription

let v5: [SwiftSetting] = [.swiftLanguageMode(.v5)]

// With Command Line Tools only, swift-testing's Testing.framework lives outside
// the default search path. Add it only when xcode-select points at Command Line
// Tools and the framework is present (no-op under full Xcode).
let cltFrameworks = "/Library/Developer/CommandLineTools/Library/Developer/Frameworks"
func selectedDeveloperDir() -> String? {
    let task = Process()
    task.executableURL = URL(fileURLWithPath: "/usr/bin/xcode-select")
    task.arguments = ["-p"]
    let pipe = Pipe()
    task.standardOutput = pipe
    task.standardError = FileHandle.nullDevice
    do {
        try task.run()
    } catch {
        return nil
    }
    let data = pipe.fileHandleForReading.readDataToEndOfFile()
    task.waitUntilExit()
    guard task.terminationStatus == 0, let path = String(data: data, encoding: .utf8) else { return nil }
    return URL(fileURLWithPath: path.trimmingCharacters(in: .whitespacesAndNewlines)).resolvingSymlinksInPath().path
}
let cltDeveloperDir = URL(fileURLWithPath: "/Library/Developer/CommandLineTools").resolvingSymlinksInPath().path
let hasCLTTesting = selectedDeveloperDir() == cltDeveloperDir
    && FileManager.default.fileExists(atPath: cltFrameworks + "/Testing.framework")
// The CLT copy of _Testing_Foundation ships without a module, so the
// Testing+Foundation cross-import overlay is turned off.
let testSwift: [SwiftSetting] = v5 + (hasCLTTesting
    ? [.unsafeFlags(["-F", cltFrameworks, "-Xfrontend", "-disable-cross-import-overlays"])] : [])
let testLink: [LinkerSetting] = hasCLTTesting ? [.unsafeFlags(["-F", cltFrameworks, "-Xlinker", "-rpath", "-Xlinker", cltFrameworks])] : []

let nativeWebRTC = ProcessInfo.processInfo.environment["EX_C_USE_WEBRTC"] == "1"
let webrtcTargets: [Target] = nativeWebRTC ? [
    .binaryTarget(name: "WebRTC", path: ".tools/WebRTC.xcframework"),
    .target(name: "ECUWebRTC", dependencies: ["WebRTC"], cxxSettings: [.unsafeFlags(["-fobjc-arc"])],
            linkerSettings: [.linkedFramework("CoreVideo")]),
] : []
let clientDependencies: [Target.Dependency] = ["ArchiveCore", "ECUNative"] +
    (nativeWebRTC ? ["ECUWebRTC"] : [])

let package = Package(
    name: "ExCUse",
    platforms: [.macOS(.v14)],
    products: [
        .library(name: "ArchiveCore", targets: ["ArchiveCore"]),
        .library(name: "ArchiveClient", targets: ["ArchiveClient"]),
        .executable(name: "ArchiveApp", targets: ["ArchiveApp"]),
        .executable(name: "ecu-client", targets: ["ecu-client"]),
        .executable(name: "FixtureApp", targets: ["FixtureApp"]),
    ],
    targets: [
        // Pure Foundation: protocol, parser, mapping, event planning, kill switch.
        .target(name: "ECUNative", cxxSettings: [.unsafeFlags(["-ffp-contract=off"])]),
        .target(name: "ArchiveCore", dependencies: ["ECUNative"], swiftSettings: v5),
        // macOS frameworks: capture, audio, executor, input tap, overlay, session.
        .target(
            name: "ArchiveClient",
            dependencies: clientDependencies,
            swiftSettings: v5,
            linkerSettings: [
                .linkedFramework("ScreenCaptureKit"),
                .linkedFramework("AVFoundation"),
                .linkedFramework("Speech"),
                .linkedFramework("ApplicationServices"),
                .linkedFramework("AppKit"),
                .linkedFramework("Carbon"),
                .linkedFramework("CoreAudio"),
                .linkedFramework("AudioToolbox"),
                .linkedFramework("ServiceManagement"),
            ]
        ),
        .executableTarget(
            name: "ArchiveApp",
            dependencies: ["ArchiveCore", "ArchiveClient"],
            swiftSettings: v5,
            linkerSettings: [.linkedFramework("Carbon"), .linkedFramework("Security")]
        ),
        .executableTarget(name: "ecu-client", dependencies: ["ArchiveCore", "ArchiveClient"], swiftSettings: v5),
        .executableTarget(name: "FixtureApp", swiftSettings: v5),
        .testTarget(name: "ArchiveAppTests", dependencies: ["ArchiveApp"], swiftSettings: testSwift, linkerSettings: testLink),
        .testTarget(name: "ArchiveCoreTests", dependencies: ["ArchiveCore"], swiftSettings: testSwift, linkerSettings: testLink),
        .testTarget(
            name: "ArchiveClientTests", dependencies: ["ArchiveCore", "ArchiveClient"],
            swiftSettings: testSwift, linkerSettings: testLink),
    ] + webrtcTargets,
    cxxLanguageStandard: .cxx20
)
