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

    /// Open only while a real, visible, un-minimised mixer window exists right now (a minimised window sends no
    /// disappear event, so the appeared flag alone would stick).
    var mixerPopoutOpen: Bool {
        if let seam = mixerPopoutOpenForTesting { return seam() }
        return MixerPopoutPolicy.isOpen(appeared: mixerPopoutVisible, windows: (NSApp?.windows ?? []).map(MixerWindowState.init))
    }

    func bringMixerForward() {
        if let seam = bringMixerForwardForTesting { seam(); return }
        NSApp?.windows.first { MixerWindowState($0).isLive }?.makeKeyAndOrderFront(nil)
    }

    func bringConsoleForward() { MainWindowTracker.bringForward() }

    func setStatus(_ text: String) { studioCommandStatus = text }

    /// Edit… from a menu or link; `window` is "main" or the pop-out the menu was opened in.
    /// The refusal, or nil when the jump was made. The navigator also writes it to its host status (the Studio
    /// line); a menu routes it through `showMenuRefusal` so it is shown where the menu was used.
    @discardableResult
    func openEdit(_ link: EditLink, window: String) -> String? {
        editNavigator.open(link, fromPopout: window != "main")
    }

    func goBack() { editNavigator.back() }
}

struct MixerWindowState: Equatable {
    var title: String
    var isVisible: Bool
    var isMiniaturized: Bool

    init(title: String, isVisible: Bool, isMiniaturized: Bool) {
        self.title = title
        self.isVisible = isVisible
        self.isMiniaturized = isMiniaturized
    }

    init(_ window: NSWindow) { self.init(title: window.title, isVisible: window.isVisible, isMiniaturized: window.isMiniaturized) }

    var isLive: Bool { title == "Audio Mixer" && isVisible && !isMiniaturized }
}

enum MixerPopoutPolicy {
    static func isOpen(appeared: Bool, windows: [MixerWindowState]) -> Bool { appeared && windows.contains { $0.isLive } }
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
