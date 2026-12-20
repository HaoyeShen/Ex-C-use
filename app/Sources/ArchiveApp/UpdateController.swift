import Foundation

enum UpdateController {
    static var profile: URL {
        if let p = ProcessInfo.processInfo.environment["EX_C_USE_UPDATE_PROFILE"], p.hasPrefix("/") {
            return URL(fileURLWithPath: p)
        }
        return FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Ex C-use")
    }

}
