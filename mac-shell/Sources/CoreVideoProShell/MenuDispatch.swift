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
        case .sceneRemove(let id): return "Remove the scene \(model.sceneName(id))?"
        default: return ""
        }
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
        default: break
        }
    }

    /// Cue, then Take, as one gesture (port of Windows SceneMenuActions.TakeSceneAsync). Returns the
    /// status it set, nil when the Take went through.
    func takeScene(_ sceneId: String) async -> String? {
        func fail(_ text: String) -> String { studioCommandStatus = text; return text }
        guard sceneExists(sceneId) else { return fail(Self.sceneQueueFailure) }
        selectPreviewScene(sceneId)
        guard previewSceneId == sceneId else { return fail(Self.sceneQueueFailure) }
        guard canTake else { return fail(Self.takeUnavailable) }
        if case .failed(let text) = await take() { return fail(text.isEmpty ? Self.takeNotConfirmed : text) }
        return nil
    }
}
