// C18a: the one dispatcher. A MenuAction becomes a call to an action that already exists;
// no menu has a path of its own to the core. This file adds no new command: a Take is
// the one Take entry (`take()`), a removal is `deleteScene`, a cue is `selectPreviewScene`.
// A menu is rebuilt from the model each time it opens, and the pending confirm is
// shell-only, so a core respawn needs no re-arm.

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
        // The state the item promised, never a toggle: a strip changed elsewhere since the menu opened is not flipped back.
        case .audioMute(let id, let on): editStrip(id) { $0.muted = on }      // the operator's mute; never sourceMuted
        case .audioSolo(let id, let on): editStrip(id) { $0.solo = on }
        case .audioRoute(let channel, let bus, let on):
            // Only an existing strip and bus; the same send calls the matrix uses, so no path avoids a strip.
            guard strips.contains(where: { $0.id == channel }), buses.contains(where: { $0.id == bus }) else { return }
            let routed = sendGain(source: channel, bus: bus) != nil
            if on, !routed { selectOrRouteSend(source: channel, bus: bus) }
            else if !on, routed { removeSend(source: channel, bus: bus) }
        case .audioLipSync(let id):
            guard strips.contains(where: { $0.id == id }) else { return }
            selectAudioStrip(id)
            // Asked now, not when the menu opened: it opens only for a guest that can be adjusted.
            guestLipSyncPopoverOpen = guestAvSync.canAdjust
        default: break
        }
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
