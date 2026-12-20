import ArchiveCore
import Testing
@testable import ArchiveApp

/// Regression (#759): onboarding's Configure manually list was its own
/// hard-coded copy and left out DeepSeek, so a built-in key provider could not
/// be set up there and its key and model fields never showed.

@MainActor
@Test func everyKeyProviderCanBeConfiguredManuallyInOnboarding() {
    let offered = Set(ArchiveHub.manualProviders.map(\.name))
    for provider in BrainLaunch.providers where provider.keyAccount != nil {
        #expect(offered.contains(provider.name), "\(provider.name) is missing from Configure manually")
    }
}

@MainActor
@Test func configureManuallyOffersDeepSeek() {
    #expect(ArchiveHub.manualProviders.contains { $0.name == "DeepSeek" && $0.defaultModel != "" })
}

@MainActor
@Test func everyManualChoiceIsAKnownProvider() {
    let known = Set(BrainLaunch.providers.map(\.name))
    for choice in ArchiveHub.manualProviders {
        #expect(known.contains(choice.name), "\(choice.name) is not in BrainLaunch.providers")
    }
}
