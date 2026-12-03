// C18a: the AppModel side of Edit… and Back. A thin adapter over calls that already
// exist; it sends no Take (the host protocol has none). Cueing a scene is the same
// selectPreviewScene the rail uses, so Program is never touched.

import SwiftUI

@MainActor
extension AppModel: EditNavigationHost {
    var activeTab: StudioTab {
        get { selectedTab }
        set { selectedTab = newValue }
    }

    func cueScene(_ id: String) { selectPreviewScene(id) }

    func sceneExists(_ id: String) -> Bool { scenes.contains { $0.id == id } }

    func sceneName(_ id: String) -> String { scenes.first { $0.id == id }?.name ?? id }

    /// The slot whose source key is this canonical id; never an unassigned slot.
    func slotHolding(_ sourceId: String) -> Int? {
        slots.first { $0.kind != "unassigned" && $0.sourceKey == sourceId }?.id
    }

    func audioChannel(_ id: String) -> String? { strips.contains { $0.id == id } ? id : nil }

    /// Selects the row and opens its inspector; a filter that would hide the row is cleared first.
    func revealSource(slot slotId: Int) {
        if let slot = slots.first(where: { $0.id == slotId }) {
            let type = SourceType.of(kind: slot.kind, sourceId: slot.sourceId,
                                     vendor: captureDevices.first { $0.id == slot.sourceId }?.vendor,
                                     media: mediaAssets)
            if !sourcesWorkspace.matches(slotId: slot.id, displayName: slot.name,
                                         sourceLabel: type.pickerPrefix + slot.name, type: type) {
                sourcesWorkspace.query = ""
                sourcesWorkspace.category = "All sources"
            }
        }
        sourcesWorkspace.inspect(slotId)
    }

    func revealAudio(channel: String) { selectAudioStrip(channel) }

    var mixerPopoutOpen: Bool { mixerPopoutOpenForTesting?() ?? mixerPopoutVisible }

    func bringMixerForward() {
        if let seam = bringMixerForwardForTesting { seam(); return }
        NSApp.windows.first { $0.title == "Audio Mixer" && $0.isVisible }?.makeKeyAndOrderFront(nil)
    }

    func bringConsoleForward() { MainWindowTracker.bringForward() }

    func setStatus(_ text: String) { studioCommandStatus = text }

    /// Edit… from a menu or link; `window` is "main" or the pop-out the menu was opened in.
    func openEdit(_ link: EditLink, window: String) {
        editNavigator.open(link, fromPopout: window != "main")
    }

    func goBack() { editNavigator.back() }
}

/// Shown only while there is somewhere to go back to.
struct BackButton: View {
    @EnvironmentObject var model: AppModel

    var body: some View { BackButtonBody(navigator: model.editNavigator) }
}

private struct BackButtonBody: View {
    @EnvironmentObject var model: AppModel
    @ObservedObject var navigator: EditNavigator

    var body: some View {
        if navigator.canGoBack {
            Button { model.goBack() } label: {
                HStack(spacing: 4) {
                    Image(systemName: "chevron.left").font(.system(size: 10, weight: .semibold))   // design-lint: allow
                    Text(navigator.backLabel).font(.grotesk(11, .semibold))
                }
            }
            .buttonStyle(GhostButtonStyle())
            .accessibilityLabel(navigator.backLabel)
        }
    }
}
