import ApplicationServices
import Foundation
import Testing
@testable import ArchiveClient

/// Privacy decisions for native tables, separate from masked video delivery.
@Suite struct NativeTablePrivacyTests {
    typealias Failure = AXSearch.TableFailure
    typealias Strings = SecureFieldMask.AXRead<String>
    typealias Children = SecureFieldMask.AXRead<[Int]>

    @Test func passwordRoleAndSubroleRefuseBeforeReadingAnyChild() {
        let check = AXSearch.TableAudit()
        var read = false
        func children() -> Children { read = true; return .value([1]) }
        for (role, subrole) in [("AXTextField", "AXSecureTextField"), ("AXSecureTextField", "")] {
            #expect(throws: Failure.protected) {
                try check.inspect(.value(role), .value(subrole), children: children())
            }
        }
        #expect(!read)
    }

    @Test func unreadableAttributesOrOpaquePageRejectTheWholeTable() {
        let check = AXSearch.TableAudit()
        let unknown: [(Strings, Strings, Children)] = [
            (.absent, .absent, .value([])),
            (.failed(.apiDisabled), .absent, .value([])),
            (.value(""), .absent, .value([])),
            (.value("AXUnknown"), .absent, .value([])),
            (.value("AXTextField"), .failed(.cannotComplete), .absent),
            (.value("AXButton"), .absent, .failed(.invalidUIElement)),
            (.value("AXWindow"), .absent, .absent),
            (.value("AXWindow"), .absent, .value([])),
            (.value("AXGroup"), .absent, .absent),
            (.value("AXWebArea"), .absent, .value([])),
            (.value("AXWebArea"), .absent, .absent)
        ]
        for (role, subrole, children) in unknown {
            #expect(throws: Failure.incomplete) { try check.inspect(role, subrole, children: children) }
        }
    }

    @Test func ordinaryLeafAndCompleteWindowAreNotRefused() throws {
        let check = AXSearch.TableAudit()
        let (role, subrole, leaf) = try check.inspect(.value("AXButton"), .absent, children: Children.absent)
        #expect(role == "AXButton" && subrole == "" && leaf.isEmpty)
        let (_, _, rows) = try check.inspect(.value("AXWindow"), .value("AXStandardWindow"), children: Children.value([1, 2]))
        #expect(rows == [1, 2])
    }

    @Test func expiredOrPartiallyTraversedTreeIsNotAPartialTable() throws {
        let expired = AXSearch.TableAudit(deadline: ProcessInfo.processInfo.systemUptime - 1)
        #expect(throws: Failure.incomplete) { try expired.check() }
        let valid = AXSearch.TableAudit()
        try valid.check(pending: 4, remaining: 4)
        #expect(throws: Failure.incomplete) { try valid.check(pending: 4, remaining: 3) }
        #expect(throws: Failure.incomplete) { try valid.check(pending: 1) }
    }
}
