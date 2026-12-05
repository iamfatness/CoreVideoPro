// C18a: the scene right-click menu, a port of Windows SceneMenuBuilder.cs. A pure builder
// over a small context read from the model when the rail row is drawn (not when the menu opens), so a
// menu is never trusted past the click (each action re-checks; Remove… re-checks at confirm time).

import Foundation

struct SceneMenuContext: Equatable {
    let sceneId: String
    let name: String
    let onProgram: Bool
    let onPreview: Bool
    let removalRefusal: String?
    /// #1335: a layout Take awaiting confirmation holds Preview, so Cue, Take, Edit and Duplicate (each cues) dim.
    var previewMoveRefusal: String? = nil
}

enum SceneMenu {
    /// Mac rule: the Scenes tab edits Preview only, never Program.
    static let onProgramEditReason = "On Program. Cue another scene to edit this one."

    static func items(_ c: SceneMenuContext) -> [MenuItemModel] {
        // Titles are Windows SceneMenuBuilder.cs, verbatim.
        func held(_ item: MenuItemModel) -> MenuItemModel {
            guard let reason = c.previewMoveRefusal, item.enabled else { return item }
            return .off(item.title, item.action, reason)
        }
        let cue: MenuItemModel = held(c.onPreview
            ? .off("Cue to Preview", .sceneCue(c.sceneId), "Already on Preview")
            : .on("Cue to Preview", .sceneCue(c.sceneId)))
        let take: MenuItemModel = held(c.onProgram
            ? .off("Take", .sceneTake(c.sceneId), "Already on Program")
            : .on("Take", .sceneTake(c.sceneId)))
        let editAction = MenuAction.edit(EditLink(kind: .scene, id: c.sceneId))
        let edit: MenuItemModel = held(c.onProgram
            ? .off("Edit scene…", editAction, onProgramEditReason)
            : .on("Edit scene…", editAction))
        var remove: MenuItemModel = c.removalRefusal.map { .off("Remove…", .sceneRemove(c.sceneId), $0) }
            ?? .on("Remove…", .sceneRemove(c.sceneId))
        remove.confirm = true
        return [cue, take, edit, .on("Rename", .sceneRename(c.sceneId)), held(.on("Duplicate", .sceneDuplicate(c.sceneId))),
                .separator, remove]
    }

    @MainActor
    static func context(_ model: AppModel, sceneId: String) -> SceneMenuContext {
        SceneMenuContext(sceneId: sceneId, name: model.sceneName(sceneId),
                         onProgram: model.programSceneId == sceneId, onPreview: model.previewSceneId == sceneId,
                         removalRefusal: model.sceneRemovalRefusal(sceneId), previewMoveRefusal: model.previewMoveRefusal)
    }
}
