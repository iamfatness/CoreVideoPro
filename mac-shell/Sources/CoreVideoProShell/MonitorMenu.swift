// C18a Lane 5: the Program / Preview right-click menu. Which layer is under the pointer is decided
// by a pure hit test over the scene's own layers (never the wire routes: a role or follow-speaker
// layer resolves to a participant id there, so its rule cannot be read back), in the order the
// compositor draws them, topmost first. The menu is a pure value over a context read from the model
// when the menu opens (the AppKit host builds it in `menu(for:)`), and every item that promised
// something (a layer, a tick, a Preview) is re-checked by `performMenu` at the click.

import CoreGraphics
import Foundation

/// The Studio multiview's picture inside the area it is given. The core composites the multiview at the canvas the
/// Mac configures (1920x1080, AppModel's multiview payload) and `SurfaceView` draws it aspect-fit (`.resizeAspect`), so
/// in any area that is not 16:9 the picture has bars. The surface, the tile chrome (labels, tally borders) and the
/// monitor menu hosts are all laid out in this ONE rect, so what the operator sees under the pointer is what the
/// chrome and the hit test think is there. Computed by SwiftUI layout on a size change, never per frame.
enum MultiviewGeometry {
    static let canvasAspect = 1920.0 / 1080.0

    /// The aspect-fit picture rect inside `container` (container coordinates, top-left origin).
    static func pictureRect(container: CGSize, aspect: Double = canvasAspect) -> CGRect {
        guard container.width > 0, container.height > 0, aspect > 0, aspect.isFinite else { return .zero }
        let width = min(Double(container.width), Double(container.height) * aspect)
        let height = width / aspect
        return CGRect(x: (Double(container.width) - width) / 2, y: (Double(container.height) - height) / 2,
                      width: width, height: height)
    }

    /// A tile's frame (the core's canvas-normalised rect) inside the picture rect.
    static func tileFrame(_ tile: MultiviewTile, in picture: CGRect) -> CGRect {
        CGRect(x: picture.minX + tile.x * picture.width, y: picture.minY + tile.y * picture.height,
               width: tile.w * picture.width, height: tile.h * picture.height)
    }
}

/// A rect in canvas-normalised coordinates (0...1, top-left origin), the space scene layers use.
struct MonitorRect: Equatable {
    var x: Double, y: Double, w: Double, h: Double

    func contains(x px: Double, y py: Double) -> Bool {
        px >= x && px <= x + w && py >= y && py <= y + h
    }
}

enum SceneHitTest {
    /// The canvas aspect when the model has no usable size (the core's 1920x1080 default).
    static let defaultCanvasAspect = 16.0 / 9.0

    /// A point normalised to the monitor view (0...1, top-left origin) to a point on the canvas. The picture is
    /// the canvas aspect-fit inside the view (SurfaceView draws with `.resizeAspect`): a wider view is pillarboxed, a
    /// taller one letterboxed. Nil in a bar, outside the view, or for an unusable aspect. Normalised coordinates
    /// carry no pixel scale, so a Retina display changes nothing here (PointerMenuPolicy.normalised works in points).
    static func contentPoint(nx: Double, ny: Double, viewAspect: Double,
                             canvasAspect: Double = defaultCanvasAspect) -> (x: Double, y: Double)? {
        guard viewAspect.isFinite, viewAspect > 0, canvasAspect.isFinite, canvasAspect > 0,
              nx.isFinite, ny.isFinite, (0...1).contains(nx), (0...1).contains(ny) else { return nil }
        var x = nx, y = ny
        if viewAspect > canvasAspect {
            let width = canvasAspect / viewAspect
            x = (nx - (1 - width) / 2) / width
        } else if viewAspect < canvasAspect {
            let height = viewAspect / canvasAspect
            y = (ny - (1 - height) / 2) / height
        }
        let tolerance = 1e-9
        guard x >= -tolerance, x <= 1 + tolerance, y >= -tolerance, y <= 1 + tolerance else { return nil }
        return (min(max(x, 0), 1), min(max(y, 0), 1))
    }

    /// The layer under the point: `rects` in the order the compositor draws them (index 0 at the bottom; nil for a
    /// layer that is not drawn), so the LAST one containing the point is the one on top. Anything in `occluders` is
    /// drawn above every layer (the logo bug): a point on it names no layer, rather than the one hidden under it.
    static func topmostIndex(rects: [MonitorRect?], occluders: [MonitorRect], x: Double, y: Double) -> Int? {
        if occluders.contains(where: { $0.contains(x: x, y: y) }) { return nil }
        return rects.indices.reversed().first { rects[$0]?.contains(x: x, y: y) == true }
    }
}

/// One layer a scene shows (or a one-up cue's source), with the menu context for it.
struct SceneSourceEntry: Equatable {
    /// The layer's stable id; nil for a one-up cue (it has no scene layer and cannot be removed).
    let layerId: String?
    let rect: MonitorRect
    /// False for a layer that renders nothing (a still that left the bin, an unassigned slot, a screen share nobody
    /// shares and the core does not hold, a role nobody holds, an unsupported target, opacity 0): listed under
    /// "Sources in this scene" so it can be fixed or removed, but never the hit, so it cannot hide the visible layer
    /// beneath it.
    let drawn: Bool
    /// `AppModel.layerSourceName`, the one function that names a layer.
    let title: String
    let context: SourceMenuContext
}

enum SceneSources {
    /// The scene's layers, or the preset cells it shows when it has none (`seedLayers`, the cells `buildRoutes`
    /// fills). Reading never seeds.
    @MainActor
    static func layers(_ model: AppModel, sceneId: String) -> [SceneLayer] {
        guard let scene = model.scenes.first(where: { $0.id == sceneId }) else { return [] }
        if !scene.layers.isEmpty { return scene.layers }
        return AppModel.seedLayers(sceneId: sceneId, layout: scene.layout, inShow: model.inShowSlots)
    }

    /// What a scene shows, in draw order. A Tiles scene: none (the wall owns it). A one-up cue: the source captured at
    /// cue time, full frame, not removable. Otherwise one entry per layer: a slot layer carries that slot's source
    /// menu; an unassigned slot dims itself; a layer that follows the active speaker, a role, a share or an unknown
    /// rule names no source ("Follows a role or live rule"); an overlay still is not a Show Input.
    @MainActor
    static func entries(_ model: AppModel, sceneId: String, window: String = "main") -> [SceneSourceEntry] {
        if model.isTilesScene(sceneId) { return [] }
        if AppModel.isSoloScene(sceneId) {
            guard let cued = model.soloCueByScene[sceneId], cued.kind != "unassigned" else { return [] }
            let title = LayerTarget.resolve(.slot(cued.id), slotNumber: 0, slots: [cued], roster: model.roster,
                                            roles: model.productionRoles.byParticipant).label
            return [SceneSourceEntry(layerId: nil, rect: MonitorRect(x: 0, y: 0, w: 1, h: 1), drawn: true, title: title,
                                     context: SourceMenu.context(model, slot: cued, window: window))]
        }
        guard model.scenes.contains(where: { $0.id == sceneId }) else { return [] }
        let onProgram = sceneId == model.programSceneId
        return layers(model, sceneId: sceneId).enumerated().map { index, layer in
            var context: SourceMenuContext
            let title = model.layerSourceName(layer)
            let drawn = layer.opacity > 0 && rendersPicture(model, layer: layer, index: index, sceneId: sceneId)
            if layer.mediaAssetId != nil {
                context = SourceMenuContext(sourceId: nil, name: title, slot: nil, assigned: false, isoAvailable: false,
                                            isoOn: false, audioChannel: nil, noSourceReason: SourceMenu.notOnShowInputReason)
            } else if case .slot(let slotId) = layer.target {
                if let slot = model.slots.first(where: { $0.id == slotId }) {
                    context = SourceMenu.context(model, slot: slot, window: window)
                } else {
                    context = SourceMenuContext(sourceId: nil, name: title, slot: nil, assigned: false, isoAvailable: false,
                                                isoOn: false, audioChannel: nil, noSourceReason: SourceMenu.noSourceReason)
                }
            } else {
                let reason = layer.target == .screenShare ? SourceMenu.shareLayerReason : SourceMenu.ruleLayerReason
                context = SourceMenuContext(sourceId: nil, name: title, slot: nil, assigned: false, isoAvailable: false,
                                            isoOn: false, audioChannel: nil, noSourceReason: reason)
            }
            context.sceneId = sceneId
            context.layerIndex = index
            context.sceneOnProgram = onProgram
            context.layerId = layer.id
            context.layerSource = AppModel.layerLogSource(layer.target, mediaAssetId: layer.mediaAssetId)
            return SceneSourceEntry(layerId: layer.id, rect: MonitorRect(x: layer.x, y: layer.y, w: layer.width, h: layer.height),
                                    drawn: drawn, title: title, context: context)
        }
    }

    /// Whether `buildRoutes` binds this layer to something with pixels: blank routes (an unassigned slot, a role with
    /// no holder, an unknown target) and a missing still render nothing. A layer that follows the active speaker shows
    /// whoever is speaking, so it counts as drawn. A screen-share layer (C03) is drawn while someone shares (the core
    /// binds the live share key) or while the core HOLDS the last share picture for this scene (its Program scene,
    /// `screenShare.heldSceneId`); with nobody sharing and no hold it is blank.
    @MainActor
    static func rendersPicture(_ model: AppModel, layer: SceneLayer, index: Int, sceneId: String) -> Bool {
        if let asset = layer.mediaAssetId { return model.mediaAssets.contains { $0.id == asset } }
        switch layer.target {
        case .activeSpeaker: return true
        case .slot(let id):
            // #1460: a layer on the Zoom screen share input draws like the share mode.
            if ZoomScreenShareInput.isShareLayer(layer.target, slots: model.slots) {
                return model.currentSharer != nil || model.screenShareHoldsScene(sceneId)
            }
            return model.slots.contains { $0.id == id && $0.kind != "unassigned" }
        case .role:
            return LayerTarget.resolve(layer.target, slotNumber: index + 1, slots: model.slots, roster: model.roster,
                                       roles: model.productionRoles.byParticipant).participantId != nil
        case .screenShare: return model.currentSharer != nil || model.screenShareHoldsScene(sceneId)
        case .unsupported: return false
        }
    }

    /// What is drawn above every layer of this scene: the logo bug, on every scene `buildRoutes` adds it to.
    @MainActor
    static func occluders(_ model: AppModel, sceneId: String) -> [MonitorRect] {
        guard let bug = model.logoBug, !AppModel.isSoloScene(sceneId), !model.isTilesScene(sceneId),
              model.scenes.contains(where: { $0.id == sceneId }) else { return [] }
        let rect = MediaBin.bugRect(naturalWidth: bug.naturalWidth, naturalHeight: bug.naturalHeight)
        return [MonitorRect(x: rect.x, y: rect.y, w: rect.w, h: rect.h)]
    }
}

/// Items a pop-out cannot do. The pop-outs have no confirm host (only the console draws the in-window confirm), and
/// the layout editor is drawn in the console's multiview, so these are dimmed there with the reason.
enum PopoutMenuRule {
    /// New Mac sentence (owner to read).
    static let consoleOnlyReason = "Do this from the console window"

    static func apply(_ items: [MenuItemModel], window: String) -> [MenuItemModel] {
        guard window != "main" else { return items }
        return items.map { item in
            var item = item
            if let children = item.children { item.children = apply(children, window: window) }
            if item.confirm, item.enabled { item.enabled = false; item.reason = consoleOnlyReason }
            return item
        }
    }
}

struct MonitorMenuContext: Equatable {
    var isProgram: Bool
    var window: String
    var sceneId: String
    var takeReason: String?
    var takePromise: MenuPromise
    var blackout: Bool
    var fadeToBlackReason: String?
    var editReason: String?
    var layoutEditing: Bool
    var layoutEditReason: String?
    var hit: SceneSourceEntry?
    var sources: [SceneSourceEntry]
    var layoutMode: String
}

enum MonitorMenu {
    /// New Mac sentences (owner to read).
    static let oneUpReason = "Manual one-up has no layout to edit."
    static let noPreviewReason = "No scene on Preview."

    static func items(_ c: MonitorMenuContext) -> [MenuItemModel] {
        var take: MenuItemModel = c.takeReason.map { .off("Take", .take, $0) } ?? .on("Take", .take)
        take.promise = c.takePromise
        var ftb: MenuItemModel = c.fadeToBlackReason.map { .off("Fade to black", .fadeToBlack, $0) } ?? .on("Fade to black", .fadeToBlack)
        ftb.checked = c.blackout
        ftb.promise = .toggled(c.blackout)
        let editAction = MenuAction.edit(EditLink(kind: .scene, id: c.sceneId))
        let edit: MenuItemModel = c.editReason.map { .off("Edit current scene…", editAction, $0) } ?? .on("Edit current scene…", editAction)
        var out = [take, ftb, edit]
        if !c.isProgram {
            var layout: MenuItemModel = c.layoutEditReason.map { .off("Edit layout here", .editLayoutHere, $0) }
                ?? .on("Edit layout here", .editLayoutHere)
            layout.checked = c.layoutEditing
            layout.promise = .toggled(c.layoutEditing)
            out.append(layout)
        }
        out.append(.separator)
        if let hit = c.hit { out.append(.submenu(hit.title, SourceMenu.items(hit.context), emptyReason: "")) }
        out.append(.submenu("Sources in this scene",
                            c.sources.map { .submenu($0.title, SourceMenu.items($0.context), emptyReason: "") },
                            emptyReason: "No sources"))
        out.append(.separator)
        out.append(.submenu("Multiview layout", layoutItems(mode: c.layoutMode), emptyReason: ""))
        return PopoutMenuRule.apply(out, window: c.window)
    }

    /// `point` is normalised to the monitor view (top-left origin), nil when the menu was not opened at a point
    /// (VoiceOver, the keyboard): then no source is named for the pointer.
    @MainActor
    static func context(_ model: AppModel, isProgram: Bool, point: (x: Double, y: Double)?, viewAspect: Double,
                        window: String = "main") -> MonitorMenuContext {
        let sceneId = isProgram ? model.programSceneId : model.previewSceneId
        let sources = SceneSources.entries(model, sceneId: sceneId, window: window)
        var hit: SceneSourceEntry?
        if let point, let content = SceneHitTest.contentPoint(nx: point.x, ny: point.y, viewAspect: viewAspect,
                                                               canvasAspect: model.canvasAspect),
           let index = SceneHitTest.topmostIndex(rects: sources.map { $0.drawn ? $0.rect : nil },
                                                 occluders: SceneSources.occluders(model, sceneId: sceneId),
                                                 x: content.x, y: content.y) {
            hit = sources[index]
        }
        let solo = AppModel.isSoloScene(model.previewSceneId) ? model.soloCueByScene[model.previewSceneId]?.sourceKey : nil
        return MonitorMenuContext(
            isProgram: isProgram, window: window, sceneId: sceneId,
            takeReason: model.takeBlockedReason,
            takePromise: .preview(sceneId: model.previewSceneId, sourceKey: solo),
            blackout: model.programBlackout, fadeToBlackReason: model.fadeToBlackRefusal,
            editReason: editReason(model, sceneId: sceneId, isProgram: isProgram),
            layoutEditing: model.studioLayoutEditing,
            layoutEditReason: layoutEditReason(model, window: window),
            hit: hit, sources: sources, layoutMode: model.multiviewLayoutMode)
    }

    /// Why "Edit current scene…" cannot open this bus's scene: Program is never edited (the Mac edits Preview
    /// only), a one-up cue has no scene to edit, and an empty bus has nothing.
    @MainActor
    static func editReason(_ model: AppModel, sceneId: String, isProgram: Bool) -> String? {
        if sceneId == model.programSceneId, model.sceneExists(sceneId) { return SceneMenu.onProgramEditReason }
        if AppModel.isSoloScene(sceneId) { return oneUpReason }
        if !model.sceneExists(sceneId) { return isProgram ? AppModel.takeNoProgram : noPreviewReason }
        return nil
    }

    /// Why the in-place layout editor cannot open. Never dimmed while it is open (the item closes it).
    @MainActor
    static func layoutEditReason(_ model: AppModel, window: String) -> String? {
        if window != "main" { return PopoutMenuRule.consoleOnlyReason }
        if model.studioLayoutEditing { return nil }
        if let busy = model.takeBusyRefusal { return busy }   // #1340: the edit target is closed while a Take is busy
        guard let target = model.sceneEditTargetId else {
            return AppModel.isSoloScene(model.previewSceneId) ? oneUpReason : noPreviewReason
        }
        return model.isTilesScene(target) ? AppModel.tilesLayersRefusal : nil
    }

    /// Multiview layout: the Settings names, the current one ticked. The View menu shows the same list.
    static func layoutItems(mode: String) -> [MenuItemModel] {
        MenuBarModel.layouts.map { entry in
            var item = MenuItemModel.on(entry.title, .multiviewLayout(entry.mode))
            item.checked = mode == entry.mode
            return item
        }
    }
}

/// What a menu item promised when it was built; `AppModel.menuPromiseHolds` re-checks it at the click.
enum MenuPromise: Equatable {
    /// This layer (by id) of this scene, showing this source (`AppModel.layerLogSource`: ids only, never a name).
    case layer(sceneId: String, layerId: String, source: String)
    /// The tick the item showed (Fade to black, Edit layout here): the click never does the opposite.
    case toggled(Bool)
    /// Preview held this scene (and, for a one-up, this source): Take never takes something the menu did not show.
    case preview(sceneId: String, sourceKey: String?)
    /// The source a slot held (Rename, Grade…): a slot re-seated meanwhile is not acted on.
    case source(slot: Int, sourceKey: String)
}

@MainActor
extension AppModel {
    /// New Mac sentence (owner to read): an item whose promise no longer holds at the click.
    static let menuPromiseChanged = "That changed since the menu opened, so nothing was done. Open the menu again."

    /// The slots a preset fills, in slot order (the same filter `buildRoutes` and `ensureLayers` use).
    var inShowSlots: [ShowInputSlot] { slots.filter { $0.kind != "unassigned" && $0.inShow && !$0.offline } }

    /// The canvas aspect the monitors show (width / height), or 16:9 when the size is unusable.
    var canvasAspect: Double {
        canvasWidth > 0 && canvasHeight > 0 ? Double(canvasWidth) / Double(canvasHeight) : SceneHitTest.defaultCanvasAspect
    }

    /// The editable layers a preset scene shows: one per layout cell, in slot order, a cell past the in-show slots
    /// following the active speaker. Pure: `ensureLayers` stores this, the monitor menu only reads it.
    nonisolated static func seedLayers(sceneId: String, layout: String, inShow: [ShowInputSlot]) -> [SceneLayer] {
        guard let rects = layoutRects[layout] else { return [] }
        return rects.enumerated().map { cell, rect in
            // #1460: a cell on the Zoom screen share input fits (Windows ApplyPreset).
            let share = cell < inShow.count && inShow[cell].kind == ZoomScreenShareInput.kind
            return SceneLayer(id: "\(sceneId)-layer-\(cell)",
                              slotId: cell < inShow.count ? inShow[cell].id : nil,
                              x: rect.0, y: rect.1, width: rect.2, height: rect.3,
                              fitMode: share ? "fit" : "fill")
        }
    }

    /// The log form of a promise: ids and states only, never a name (support bundles carry the log).
    nonisolated static func promiseLog(_ promise: MenuPromise) -> String {
        switch promise {
        case .layer(let sceneId, let layerId, let source): return "layer scene=\(sceneId) layer=\(layerId) source=\(source)"
        case .toggled(let shown): return "toggle shown=\(shown)"
        case .preview(let sceneId, let sourceKey): return "take scene=\(sceneId) source=\(sourceKey ?? "none")"
        case .source(let slot, let sourceKey): return "source slot=\(slot) key=\(sourceKey)"
        }
    }

    /// Does what the item promised still hold? Read only: a preset's layers are compared as they would be seeded.
    func menuPromiseHolds(_ promise: MenuPromise, for action: MenuAction) -> Bool {
        switch promise {
        case .layer(let sceneId, let layerId, let source):
            guard let layer = SceneSources.layers(self, sceneId: sceneId).first(where: { $0.id == layerId }) else { return false }
            return Self.layerLogSource(layer.target, mediaAssetId: layer.mediaAssetId) == source
        case .toggled(let shown):
            switch action {
            case .fadeToBlack: return programBlackout == shown
            case .editLayoutHere: return studioLayoutEditing == shown
            default: return true
            }
        case .preview(let sceneId, let sourceKey):
            guard previewSceneId == sceneId else { return false }
            return Self.isSoloScene(sceneId) ? soloCueByScene[sceneId]?.sourceKey == sourceKey : true
        case .source(let slot, let sourceKey): return slotHolds(slot, sourceKey: sourceKey)
        }
    }
}

