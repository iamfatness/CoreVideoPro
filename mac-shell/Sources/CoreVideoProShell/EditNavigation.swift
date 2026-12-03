// C18a: Edit… and Back. A port of Windows EditNavigationService with its rules 1, 3, 4
// and 5; rule 6 (the Set & Forget pause) is not carried: Mac scene automation is off.
// The host protocol has no Take, so neither Edit… nor Back can change Program by
// construction. Everything here is shell-only state: no command is sent by this type.

import Foundation

@MainActor
protocol EditNavigationHost: AnyObject {
    var activeTab: StudioTab { get set }
    var audioSurface: String { get set }
    var previewSceneId: String { get }
    var programSceneId: String { get }
    func cueScene(_ id: String)
    func sceneExists(_ id: String) -> Bool
    func sceneName(_ id: String) -> String
    func slotHolding(_ sourceId: String) -> Int?
    func audioChannel(_ id: String) -> String?
    func revealSource(slot: Int)
    func revealAudio(channel: String)
    var mixerPopoutOpen: Bool { get }
    func bringMixerForward()
    func bringConsoleForward()
    func setStatus(_ text: String)
}

struct EditReturnPoint: Equatable {
    let tab: StudioTab
    let audioSurface: String
    let previewSceneId: String
    var sceneCuedByEdit: String?
    /// Kept and always false: the Set & Forget pause rule is not carried on the Mac.
    var resumeAutomation = false
}

@MainActor
final class EditNavigator: ObservableObject {
    static let graphicsRefusal = "Graphics editing links open when the graphics rail arrives."
    static let nothingToGoBack = "Nothing to go back to."

    private unowned let host: EditNavigationHost
    @Published private(set) var returnPoint: EditReturnPoint?
    private var jumpTarget: StudioTab?
    private var navigating = false

    init(host: EditNavigationHost) { self.host = host }

    var canGoBack: Bool { returnPoint != nil }
    var backLabel: String { returnPoint.map { "Back to \($0.tab.navLabel)" } ?? "" }

    static func landingTab(_ kind: EditTargetKind) -> StudioTab? {
        switch kind {
        case .source: return .sources
        case .scene: return .scenes
        case .audio: return .audio
        case .graphicRow, .design: return nil
        }
    }

    private func refuse(_ text: String) -> String {
        host.setStatus(text)
        return text
    }

    private func moveTab(_ tab: StudioTab) {
        guard host.activeTab != tab else { return }
        navigating = true
        host.activeTab = tab
        navigating = false
    }

    /// nil = done, else the refusal (also sent to the host's status line). A refusal moves
    /// nothing and keeps any return point already held.
    @discardableResult
    func open(_ link: EditLink, fromPopout: Bool = false) -> String? {
        guard let landing = Self.landingTab(link.kind) else { return refuse(Self.graphicsRefusal) }
        var slot = 0, channel = ""
        switch link.kind {
        case .scene:
            guard host.sceneExists(link.id) else { return refuse("No scene '\(link.id)'.") }
            // The Scenes tab edits Preview only. Windows cues the on-air scene to Preview instead.
            if link.id == host.programSceneId {
                return refuse("\(host.sceneName(link.id)) is on Program. Program is never edited directly.")
            }
        case .source:
            guard let held = host.slotHolding(link.id) else { return refuse("No Show Input holds '\(link.id)'.") }
            slot = held
        case .audio:
            guard let found = host.audioChannel(link.id) else { return refuse("No audio channel '\(link.id)'.") }
            channel = found
        case .graphicRow, .design:
            return refuse(Self.graphicsRefusal)
        }

        // An open mixer window takes the channel where it is: no tab change, no return point.
        if link.kind == .audio, host.mixerPopoutOpen {
            host.revealAudio(channel: channel)
            host.bringMixerForward()
            return nil
        }

        if fromPopout { host.bringConsoleForward() }
        // A return point is captured only when the tab will change and none is held.
        if returnPoint == nil, host.activeTab != landing {
            returnPoint = EditReturnPoint(tab: host.activeTab, audioSurface: host.audioSurface,
                                          previewSceneId: host.previewSceneId)
        }
        if returnPoint != nil { jumpTarget = landing }

        switch link.kind {
        case .scene:
            moveTab(landing)
            if host.previewSceneId != link.id {
                // Recorded only when Preview is still what the point saved or an earlier jump cued.
                if var point = returnPoint,
                   host.previewSceneId == point.previewSceneId || host.previewSceneId == point.sceneCuedByEdit {
                    point.sceneCuedByEdit = link.id
                    returnPoint = point
                }
                host.cueScene(link.id)
            }
        case .source:
            moveTab(landing)
            host.revealSource(slot: slot)
        case .audio:
            if host.audioSurface != "SHOW" { host.audioSurface = "SHOW" }
            moveTab(landing)
            host.revealAudio(channel: channel)
        case .graphicRow, .design:
            break
        }
        return nil
    }

    @discardableResult
    func back() -> String? {
        guard let point = returnPoint else { return refuse(Self.nothingToGoBack) }
        returnPoint = nil
        jumpTarget = nil
        if host.audioSurface != point.audioSurface { host.audioSurface = point.audioSurface }
        moveTab(point.tab)
        // Re-cue the saved Preview only while Preview is still what the jump cued.
        if let cued = point.sceneCuedByEdit, host.previewSceneId == cued,
           point.previewSceneId != cued, host.sceneExists(point.previewSceneId) {
            host.cueScene(point.previewSceneId)
        }
        return nil
    }

    /// Only the jump's target keeps the return point. Any other tab chosen by hand drops it, and so does reaching
    /// the return tab itself (the operator is already home, so Back would only re-cue an old Preview).
    func tabChanged(to tab: StudioTab) {
        guard !navigating, returnPoint != nil else { return }
        if tab != jumpTarget {
            returnPoint = nil
            jumpTarget = nil
        }
    }
}
