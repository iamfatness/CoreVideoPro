// C18a: the one dispatcher. A MenuAction becomes a call to an action that already exists;
// no menu has a path of its own to the core. This file adds no new command: a Take is
// the one Take entry (`take()`), a removal is `deleteScene`, a cue is `selectPreviewScene`.
// A menu is rebuilt from the model each time it opens, and the pending confirm is
// shell-only, so a core respawn needs no re-arm.

import AppKit
import Foundation

enum MenuConfirmCopy {
    /// "Remove the scene <name>?" (new Mac sentence, owner to read before merge).
    @MainActor
    static func sentence(for action: MenuAction, model: AppModel) -> String {
        switch action {
        case .sceneRemove(let id): return sceneSentence(name: model.sceneName(id))
        default: return ""
        }
    }

    static func sceneSentence(name: String) -> String { "Remove the scene \(name)?" }

    /// Pure: is this pending confirm no longer true of the show? (Its scene is gone, on air, or renamed.)
    static func isStale(_ pending: PendingConfirm, scenes: [(id: String, name: String)], programSceneId: String) -> Bool {
        guard case .sceneRemove(let id) = pending.action else { return false }
        guard let scene = scenes.first(where: { $0.id == id }), id != programSceneId else { return true }
        return pending.sentence != sceneSentence(name: scene.name)
    }

    static func anchor(for action: MenuAction) -> String {
        switch action {
        case .sceneRemove(let id): return "scene:\(id)"
        default: return ""
        }
    }
}

@MainActor
extension AppModel {
    static let sceneQueueFailure = "That scene could not be queued on Preview, so nothing was taken."
    static let takeUnavailable = "Take is not available right now."
    static let takeNotConfirmed = "Take was not confirmed by the media core."

    /// A dimmed item or one without an action does nothing. An item that removes asks first,
    /// in the window it was opened in; everything else dispatches at once.
    func performMenu(_ item: MenuItemModel, window: String = "main", anchor: String? = nil) {
        guard item.enabled, !item.isSeparator, let action = item.action else { return }
        if item.confirm {
            requestConfirm(PendingConfirm(anchor: anchor ?? MenuConfirmCopy.anchor(for: action), window: window,
                                          sentence: MenuConfirmCopy.sentence(for: action, model: self), action: action))
        } else {
            dispatchMenu(action, window: window)
        }
    }

    /// The one switch over MenuAction. A case whose lane has not landed does nothing (and says nothing).
    func dispatchMenu(_ action: MenuAction, window: String) {
        switch action {
        case .edit(let link): openEdit(link, window: window)
        case .back: goBack()
        case .sceneCue(let id):
            guard sceneExists(id) else { return }
            selectPreviewScene(id)
        case .sceneTake(let id): Task { @MainActor in _ = await self.takeScene(id) }
        case .sceneRename(let id): sceneRenameRequest = id
        case .sceneDuplicate(let id): duplicateScene(id)
        case .sceneRemove(let id):
            // Re-checked here, not trusted from when the menu opened.
            if let refusal = deleteScene(id) { studioCommandStatus = refusal }
        case .take:
            // Re-checked at the click: a menu built a moment ago may be stale. Never queues behind a Take in flight.
            guard canTake else { return }
            if let takeForTesting { takeForTesting() } else { Task { @MainActor in _ = await self.take() } }
        case .fadeToBlack:
            guard fadeToBlackRefusal == nil else { return }
            Task { @MainActor in await self.toggleProgramBlackout() }
        case .selectTab(let tab):
            guard tab != .comms || CommsGate.enabled else { return }
            selectedTab = tab
        case .multiviewLayout(let mode):
            guard MenuBarModel.layouts.contains(where: { $0.mode == mode }) else { return }
            configureMultiviewer(mode: mode)
        case .toggleRecording: toggleRecording()
        case .toggleStreaming: toggleStreaming()
        case .openWindow(let id): openWindowById?(id)
        default: break
        }
    }

    /// "<name> was not run. Press it again from the Studio tab." (new Mac sentence, owner to read.)
    static func menuSelectionRefused(_ name: String) -> String { TakeStatusText.menuRefused(name) }

    /// Shown on the status line that every tab's footer carries (`takeStatus`), where Take and Fade to black
    /// already report; cleared on the next successful menu action or tab change so it is never stale.
    func clearMenuRefusal() {
        if let text = menuRefusalText, takeStatus == text { takeStatus = "" }
        menuRefusalText = nil
    }

    /// A menu-bar item. What fired it is decided by `MenuInvocationClassifier` from the current event and THIS
    /// item's own shortcut: only that key stroke is a key equivalent and passes the one gate (`MenuKeyGate`) as
    /// such; anything else is a deliberate selection (click, keyboard menu navigation). Take and Fade to black
    /// fail closed when the event is unknown. A held key's repeats never fire Take, Fade to black or anything
    /// else that toggles on-air state. What a refusal shows is `MenuRefusalNotice`'s decision. An explicit
    /// `invocation` overrides the classification.
    func performMenuBar(_ item: MenuItemModel, invocation: MenuInvocation? = nil) {
        guard item.enabled, !item.isSeparator, let action = item.action else { return }
        let event = (currentMenuEventForTesting ?? MenuEventInfo.live)()
        let cls: MenuInvocationClass = invocation.map { $0 == .keyEquivalent ? .keyEquivalent : .selection }
            ?? MenuInvocationClassifier.classify(event: event, shortcut: item.shortcut)
        let how = invocation ?? MenuInvocationClassifier.invocation(cls, action: action)
        let key = menuKeyStateForTesting ?? MenuKeyState.live()
        if let refusal = MenuKeyGate.refusal(action, invocation: how, isRepeat: event?.isRepeat == true, tab: selectedTab,
                                             consoleIsKeyWindow: key.consoleIsKeyWindow, textEntryFocus: key.textEntryFocus,
                                             quitPromptVisible: quitPromptVisible || quitFinishing) {
            if let text = MenuRefusalNotice.text(action: action, refusal: refusal, classification: cls,
                                                 currentStatus: takeStatus, lastNotice: menuRefusalText) {
                takeStatus = text
                menuRefusalText = text
            }
            return
        }
        clearMenuRefusal()
        performMenu(item, window: "main")
    }

    /// The Scenes tab's Delete: the same Remove… item and the same in-window confirm as the rail. A refusal is
    /// shown on the status line, not asked about.
    func requestSceneRemove(_ sceneId: String, window: String = "main") {
        guard sceneExists(sceneId),
              let item = SceneMenu.items(SceneMenu.context(self, sceneId: sceneId))
                .first(where: { $0.action == .sceneRemove(sceneId) }) else { return }
        if item.enabled { performMenu(item, window: window) } else { sceneEditMessage = item.reason ?? "" }
    }

    /// Take availability for a scene that is not on Preview yet; the same terms as `canTake`, asked WITHOUT cueing.
    private func canTakeScene(_ sceneId: String) -> Bool {
        guard !takeInFlight else { return false }
        if pendingGuardedTake != nil { return true }
        return !graphics.playout.layoutPreparing && sceneExists(sceneId) && sceneExists(programSceneId)
            && (graphics.playout.preparedLayout != nil || sceneId != programSceneId)
    }

    /// Cue, then Take, as one gesture (port of Windows SceneMenuActions.TakeSceneAsync). Returns the
    /// status it set, nil when the Take went through.
    func takeScene(_ sceneId: String) async -> String? {
        func fail(_ text: String) -> String { studioCommandStatus = text; return text }
        guard sceneExists(sceneId) else { return fail(Self.sceneQueueFailure) }
        // Asked BEFORE cueing: a cue during a Take in flight would move Preview under that Take's rollback.
        guard canTakeScene(sceneId) else { return fail(Self.takeUnavailable) }
        selectPreviewScene(sceneId)
        guard previewSceneId == sceneId else { return fail(Self.sceneQueueFailure) }
        guard canTake else { return fail(Self.takeUnavailable) }
        if case .failed(let text) = await take() { return fail(text.isEmpty ? Self.takeNotConfirmed : text) }
        return nil
    }
}
