// C18a Lane 2: source row and multiview tile menus. Menus are pure values; nothing here asserts a SwiftUI view.

import Foundation

extension ShellTests {

    @MainActor
    static var menuSourceCases: [(String, () -> Void)] {
        [
            ("menu-source/states", testSourceMenuStates),
            ("menu-source/tile-order", testTileMenuOrder),
            ("menu-source/actions-match-buttons", testSourceActionsMatchButtons),
            ("menu-source/rename-applies-to-the-same-source", testSourceRenameStaleGuard),
            ("menu-source/remove-from-scene", testRemoveFromScene),
            ("menu-source/remove-confirm-rechecks", testRemoveFromSceneRechecks),
            ("menu-source/sends-nothing-new", testSourceSendsNothingNew),
            ("menu-source/views-go-through-performmenu", testSourceViewsWiring),
            ("menu-source/review1-remove-targets-the-layer-id", testRemoveTargetsLayerId),
            ("menu-source/review1-confirm-sentence-follows-names", testConfirmSentenceFollowsNames),
            ("menu-source/review1-layer-name-matches-the-canvas", testLayerNameMatchesCanvas),
            ("menu-source/review1-grade-never-silent", testGradeNeverSilent),
            ("menu-source/review1-no-untracked-slot-writes", testNoUntrackedSlotWrites),
            ("menu-source/review2-grade-refusal-where-the-operator-is", testGradeRefusalSurface),
            ("menu-source/review2-new-ids-never-repeat", testNewIdsNeverRepeat),
            ("menu-source/review2-one-layer-label", testOneLayerLabel),
            ("menu-source/merge-remove-sentence-per-target-kind", testRemoveSentencePerTargetKind),
            ("menu-source/card-canvas-and-remove-name-alike", testCardCanvasRemoveNameAlike),
            ("menu-source/log-source-descriptor-is-ids-only", testLogSourceDescriptor),
            ("menu-source/log-never-carries-a-guest-name", testLogsCarryNoGuestName),
            ("menu-source/merge-remove-and-duplicate-with-role-layers", testRemoveAndDuplicateWithRoleLayers),
        ]
    }

    @MainActor private static func testSourceMenuStates() {
        let model = sceneEditModel()
        model.openSourceGradeWindow = { _ in }
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
        model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        func shown(_ c: SourceMenuContext) -> [String] { SourceMenu.items(c).map(\.shownTitle) }
        let dana = SourceMenu.context(model, slot: model.slots[0])
        expectEqual(dana.sourceId, "zoom:101", "canonical id, never input-N"); expectEqual(dana.audioChannel, "101", "its strip")
        expectEqual(shown(dana), ["Edit source…", "Send to Preview", "Rename", "Grade…", "Audio…", "ISO record"], "assigned Zoom guest")
        expectEqual(SourceMenu.items(dana).map(\.action), [.edit(EditLink(kind: .source, id: "zoom:101")), .sourcePreview(slot: 1, sourceKey: "zoom:101"),
            .sourceRename(slot: 1), .sourceGrade(slot: 1), .edit(EditLink(kind: .audio, id: "101")), .sourceIso(slot: 1, sourceKey: "zoom:101", on: true)], "actions")
        let camera = SourceMenu.context(model, slot: model.slots[1])
        expectEqual(shown(camera)[4], "Audio… — Audio for this source isn't on the mixer yet", "no strip yet")
        let empty = SourceMenu.context(model, slot: model.slots[2])
        expectEqual(shown(empty), ["Edit source… — No source assigned", "Send to Preview — No source assigned",
            "Rename — Assign a source first", "Grade… — Assign a source first",
            "Audio… — Audio for this source isn't on the mixer yet", "ISO record — This source has no ISO"], "unassigned input 3")
        model.toggleSlotIso(1)
        expect(SourceMenu.items(SourceMenu.context(model, slot: model.slots[0])).last?.checked == true, "ISO tick follows the selection")
        let inScene = SourceMenu.context(model, slot: model.slots[0], sceneId: "s1", layerIndex: 0)
        expectEqual(Array(shown(inScene).suffix(2)), ["", "Remove from scene…"], "scene items")
        expect(SourceMenu.items(inScene).last?.confirm == true, "Remove from scene… confirms")
        var onAir = inScene; onAir.sceneOnProgram = true
        expectEqual(shown(onAir).last, "Remove from scene… — On air: the scene is on Program", "Windows refusal")
        var rule = SourceMenuContext(sourceId: nil, name: "Active speaker", slot: nil, assigned: false, isoAvailable: false, isoOn: false,
                                     audioChannel: nil, noSourceReason: "Follows a role or live rule")
        expectEqual(Array(shown(rule).prefix(2)), ["Edit source… — Follows a role or live rule", "Send to Preview — Follows a role or live rule"], "rule layer")
        rule.sourceId = "zoom:777"; rule.noSourceReason = nil
        expectEqual(shown(rule)[1], "Send to Preview — Not on a Show Input", "a source no slot holds")
    }

    @MainActor private static func testTileMenuOrder() {
        let model = sceneEditModel(); model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.openSourceGradeWindow = { _ in }
        let tile = MultiviewTile(id: "zoom:101", label: "Dana", role: "source", tally: "none", activeSpeaker: false, x: 0, y: 0.5, w: 0.25, h: 0.25)
        let items = SourceMenu.tileItems(SourceMenu.context(model, tile: tile))
        expectEqual(items.map(\.title), ["Send to Preview (one-up)", "Edit source…", "Audio…", "", "Rename", "Grade…", "ISO record"], "tile order")
        expectEqual(items.first?.action, .sourcePreview(slot: 1, sourceKey: "zoom:101"), "same action as a click on the tile")
        expectEqual(MenuSafety.violations(items), [], "safety")
    }

    // ── Task 9: actions ──────────────────────────────────────────────────────

    @MainActor private static func sourceModel() -> AppModel {
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        return model
    }

    @MainActor private static func sourceItem(_ model: AppModel, _ title: String, slot: Int = 1) -> MenuItemModel {
        let item = SourceMenu.items(SourceMenu.context(model, slot: model.slots[slot - 1])).first { $0.title == title }
        expect(item != nil, "menu has \(title)")
        return item ?? .separator
    }

    @MainActor private static func testSourceActionsMatchButtons() {
        let model = sourceModel()
        model.performMenu(sourceItem(model, "Send to Preview"))
        expect(AppModel.isSoloScene(model.previewSceneId), "Preview is a one-up scene")
        expectEqual(model.routedSourceIds(model.previewSceneId), ["zoom:101"], "its route binds participant 101")
        let button = sourceModel(); button.previewMultiviewSlot(1)
        expectEqual(model.buildRoutes(for: model.previewSceneId).count, button.buildRoutes(for: button.previewSceneId).count, "same route as the tile click")
        expectEqual(model.programSceneId, "s2", "a cue never Takes")

        model.performMenu(sourceItem(model, "ISO record"))
        expect(model.isoSelectedSourceIds.contains("zoom:101"), "ISO on")
        model.performMenu(sourceItem(model, "ISO record"))
        expect(!model.isoSelectedSourceIds.contains("zoom:101"), "ISO off again")

        model.performMenu(sourceItem(model, "Rename"))
        expectEqual(model.sourceRenameRequest, 1, "Rename asks for the in-window bubble")
        expectEqual(model.applySourceRename(slot: 1, expectedKey: "zoom:101", name: "Host"), true, "applied")
        expectEqual(model.slots[0].name, "Host", "setSlotName")
        expectEqual(model.sourceRenameRequest, nil, "request cleared")

        var opened: [String] = []
        model.openSourceGradeWindow = { opened.append($0) }
        model.performMenu(sourceItem(model, "Grade…"))
        expectEqual(opened.count, 1, "the grade window was opened once")
        expect(model.editNavigator.returnPoint == nil, "Grade… takes no return point")

        let before = model.previewSceneId
        model.performMenu(.on("Send to Preview", .sourcePreview(slot: 3, sourceKey: "zoom:101")))
        expectEqual(model.previewSceneId, before, "an unassigned slot leaves Preview alone")
        model.performMenu(.off("Send to Preview", .sourcePreview(slot: 1, sourceKey: "zoom:101"), "Already on Preview"))
        expectEqual(model.previewSceneId, before, "a dimmed item does nothing")

        var count = 0
        let saved = MainWindowTracker.openMain
        MainWindowTracker.openMain = { count += 1 }
        model.dispatchMenu(.sourceRename(slot: 1), window: PopoutWindow.multiview)
        MainWindowTracker.openMain = saved
        expectEqual(count, 1, "a Rename asked in a pop-out brings the console, where the bubble is drawn")
    }

    @MainActor private static func testSourceRenameStaleGuard() {
        let model = sourceModel()
        model.sourceRenameRequest = 1
        expectEqual(model.applySourceRename(slot: 1, expectedKey: "zoom:999", name: "Host"), false, "a different source now holds the slot")
        expectEqual(model.slots[0].name, "Dana", "nothing renamed")
        model.sourceRenameRequest = 3
        expectEqual(model.applySourceRename(slot: 3, expectedKey: nil, name: "Host"), false, "an unassigned slot is never named")
        expectEqual(model.slots[2].name, "", "still blank")
        expectEqual(model.sourceRenameRequest, nil, "the request is cleared either way")
        var lines: [String] = []
        model.slotWriteObserverForTesting = { lines.append($0) }
        model.assignSlot(4, kind: "capture", sourceId: "cam-b", name: "Cam B")
        expect(lines.allSatisfy { !$0.contains("UNTRACKED") }, "assignments stay logged with a reason")
    }

    @MainActor private static func layerModel() -> (AppModel, [String]) {
        let model = sceneEditModel()
        model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
        model.addLayer(to: "s1")
        return (model, model.scenes[0].layers.map(\.id))
    }

    @MainActor private static func removeItem(_ model: AppModel, index: Int, scene: String = "s1") -> MenuItemModel {
        SourceMenu.items(SourceMenu.context(model, slot: model.slots[1], sceneId: scene, layerIndex: index)).last ?? .separator
    }

    @MainActor private static func testRemoveFromScene() {
        let (model, ids) = layerModel()
        expectEqual(ids.count, 2, "two layers")
        let syncs = model.sceneSyncRequestCount, preview = model.previewSceneId
        model.performMenu(removeItem(model, index: 0))
        expect(model.pendingConfirm?.sentence.hasPrefix("Remove ") == true && model.pendingConfirm?.sentence.hasSuffix(" from Intro?") == true,
               "asks first: \(model.pendingConfirm?.sentence ?? "")")
        expectEqual(model.pendingConfirm?.anchor, "layer:s1:0", "anchor")
        expectEqual(model.scenes[0].layers.count, 2, "still two layers")
        expectEqual(model.sceneSyncRequestCount, syncs, "asking sends nothing")
        model.confirmPending()
        expectEqual(model.scenes[0].layers.map(\.id), [ids[1]], "the layer at index 0 went; the other stayed")
        expectEqual(model.previewSceneId, preview, "Preview untouched")
        expectEqual(model.programSceneId, "s2", "no Take")
        expect(model.scenes[0].layers.first?.slotId == nil, "nothing was bound in its place")

        let air = sceneEditModel()
        expectEqual(air.removeSourceFromScene(sceneId: "s2", layerIndex: 0), "On air: the scene is on Program", "refused on Program")
        expectEqual(air.scenes[1].layers.count, 0, "unchanged")

        let preset = sceneEditModel()
        expectEqual(preset.removeSourceFromScene(sceneId: "s3", layerIndex: 1), nil, "preset scene")
        expectEqual(preset.scenes[2].layers.count, 1, "one layer left")
        if let rect = AppModel.layoutRects["pip"]?.first, let layer = preset.scenes[2].layers.first {
            expect(layer.x == rect.0 && layer.y == rect.1 && layer.width == rect.2 && layer.height == rect.3, "it is the first cell's rect")
        } else { expect(false, "pip preset has cells") }
        expectEqual(preset.removeSourceFromScene(sceneId: "s3", layerIndex: 9), nil, "out of range removes nothing")
        expectEqual(preset.scenes[2].layers.count, 1, "still one")
    }

    @MainActor private static func testRemoveFromSceneRechecks() {
        let (model, ids) = layerModel()
        model.performMenu(removeItem(model, index: 0))
        model.programSceneId = "s1"
        expectEqual(model.pendingConfirm, nil, "the scene went to Program: the confirm drops")
        model.dispatchMenu(.sourceRemoveFromScene(sceneId: "s1", layerIndex: 0), window: "main")
        expectEqual(model.scenes[0].layers.map(\.id), ids, "and the dispatcher refuses at the moment of confirming")
        expectEqual(model.studioCommandStatus, "On air: the scene is on Program", "with the refusal")

        let (other, otherIds) = layerModel()
        other.performMenu(removeItem(other, index: 0))
        other.removeLayer(sceneId: "s1", layerId: otherIds[0])
        expectEqual(other.pendingConfirm, nil, "the layer changed under the sentence: the confirm drops")
        expectEqual(other.scenes[0].layers.map(\.id), [otherIds[1]], "only the operator's own removal happened")
    }

    @MainActor private static func testSourceSendsNothingNew() {
        let a = FakeTakeCore(), b = FakeTakeCore()
        let viaMenu = takeModel(a); viaMenu.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        let viaButton = takeModel(b); viaButton.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        viaMenu.performMenu(sourceItem(viaMenu, "Send to Preview"))
        viaButton.previewMultiviewSlot(1)
        spin(until: { !a.bodies.isEmpty && !b.bodies.isEmpty }, limit: 3)
        func types(_ core: FakeTakeCore) -> [String] { core.bodies.indices.flatMap { core.types($0) } }
        expect(!types(a).isEmpty, "the cue syncs scenes")
        expectEqual(types(a), types(b), "the menu sends exactly what the tile click sends")
        expect(!types(a).contains("take") && !types(a).contains("take-scene"), "and no Take")
    }

    /// Views only build the context, call the builder, and hand the items to performMenu.
    @MainActor private static func testSourceViewsWiring() {
        let row = functionBody(named: "struct SourcesTableRow: View {", in: "SourcesTable.swift") ?? ""
        expect(row.contains("SourceMenu.items(") && row.contains("model.performMenu("), "the row builds and performs through the model")
        expect(!row.contains("dispatchMenu"), "never straight to the dispatcher")
        let canvas = functionBody(named: "struct MultiviewerCanvas: View {", in: "ShellApp.swift") ?? ""
        expect(canvas.contains("SourceMenu.tileItems(") && canvas.contains("model.performMenu("), "the tile builds and performs through the model")
        expect(canvas.contains("PopoutWindow.multiview") && !canvas.contains("dispatchMenu"), "pop-out asks in its own window id")
        expect(canvas.contains("DragGesture(minimumDistance: 8") && canvas.contains("model.previewMultiviewSlot(slot)"), "tap and drag untouched")
        let shell = sourceFile("ShellApp.swift") ?? ""
        expectEqual(shell.components(separatedBy: ".confirmHost(").count - 1, 1, "only the console window hosts the confirm")
    }

    // ── Review round 1 ───────────────────────────────────────────────────────

    /// s1 with layers [slot 2, slot-less A, slot-less B]; returns their ids.
    @MainActor private static func twoSlotlessModel() -> (AppModel, [String]) {
        let model = sceneEditModel()
        model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
        model.addLayer(to: "s1"); model.addLayer(to: "s1")
        return (model, model.scenes[0].layers.map(\.id))
    }

    @MainActor private static func testRemoveTargetsLayerId() {
        let (gone, ids) = twoSlotlessModel()
        expectEqual(ids.count, 3, "three layers")
        gone.performMenu(removeItem(gone, index: 1))
        expectEqual(gone.pendingConfirm?.target, ids[1], "the pending confirm holds the layer's id")
        gone.removeLayer(sceneId: "s1", layerId: ids[1])      // deleted elsewhere; the other slot-less layer shifts into position 1
        expectEqual(gone.pendingConfirm, nil, "the confirm drops when its layer is gone")
        gone.confirmPending()
        expectEqual(gone.scenes[0].layers.map(\.id), [ids[0], ids[2]], "Confirm removes nothing else")

        let (moved, mids) = twoSlotlessModel()
        moved.performMenu(removeItem(moved, index: 1))
        moved.moveLayer(sceneId: "s1", layerId: mids[1], forward: true)   // now at position 2
        expect(moved.pendingConfirm != nil, "a reorder keeps the confirm")
        expectEqual(moved.pendingConfirm?.anchor, "layer:s1:2", "and points at the new position")
        moved.confirmPending()
        expectEqual(moved.scenes[0].layers.map(\.id), [mids[0], mids[2]], "the same layer is removed")
    }

    @MainActor private static func testConfirmSentenceFollowsNames() {
        let (model, ids) = twoSlotlessModel()
        model.performMenu(removeItem(model, index: 0))
        // C03 review round 1 ruling: a Remove sentence names the LAYER, never reads as removing a guest.
        expectEqual(model.pendingConfirm?.sentence, "Remove the Input 2 layer from Intro?", "asked")
        model.setSlotName(slotId: 2, "Cam")
        expectEqual(model.pendingConfirm?.sentence, "Remove the Input 2 layer from Intro?", "a slot rename does not change the layer's name")
        _ = model.renameScene("s1", to: "Opener")
        expectEqual(model.pendingConfirm?.sentence, "Remove the Input 2 layer from Opener?", "a scene rename refreshes the sentence")
        model.confirmPending()
        expectEqual(model.scenes[0].layers.map(\.id), [ids[1], ids[2]], "Confirm removes the targeted layer")
    }

    /// One naming function (layerSourceName) with PR #1302's labels: "Input <n> · <name>", "Input <n> · not assigned", "Active speaker" only for a layer that follows the speaker.
    @MainActor private static func testLayerNameMatchesCanvas() {
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.assignSlot(4, kind: "capture", sourceId: "cam-d", name: "")
        model.slots[3].name = ""
        func name(_ slot: Int?) -> String { model.layerSourceName(SceneLayer(id: "x", slotId: slot, x: 0, y: 0, width: 1, height: 1)) }
        expectEqual(name(nil), "Active speaker", "no slot")
        expectEqual(name(1), "Input 1 · Dana", "named slot")
        expectEqual(name(4), "Input 4", "nameless slot")
        expectEqual(name(3), "Input 3 · not assigned", "an unassigned slot names its input, never \"Active speaker\"")
    }

    @MainActor private static func testGradeNeverSilent() {
        let model = sourceModel()
        let dimmed = sourceItem(model, "Grade…")
        expect(!dimmed.enabled && dimmed.reason == SourceMenu.gradeNotReadyReason, "no opener registered: dimmed with a reason")
        model.dispatchMenu(.sourceGrade(slot: 1), window: "main")
        expectEqual(model.studioCommandStatus, SourceMenu.gradeNotReadyReason, "and a direct call says so on the status line")
        model.studioCommandStatus = ""
        var opened = 0
        model.openSourceGradeWindow = { _ in opened += 1 }
        expect(sourceItem(model, "Grade…").enabled, "registered: enabled")
        model.dispatchMenu(.sourceGrade(slot: 3), window: "main")     // nothing assigned there: the editor refuses
        expectEqual(opened, 0, "no window opened")
        expect(!model.studioCommandStatus.isEmpty && model.studioCommandStatus == model.gradeNotice, "the refusal reaches the Studio status line")
    }

    @MainActor private static func testNoUntrackedSlotWrites() {
        let model = sourceModel()
        var lines: [String] = []
        model.slotWriteObserverForTesting = { lines.append($0) }
        model.performMenu(sourceItem(model, "Send to Preview"))
        model.performMenu(sourceItem(model, "ISO record"))
        model.performMenu(sourceItem(model, "ISO record"))
        expect(lines.allSatisfy { !$0.contains("UNTRACKED") }, "no UNTRACKED slot-write line: \(lines)")
        model.assignSlot(5, kind: "capture", sourceId: "cam-e", name: "Cam E")
        expect(!lines.isEmpty && lines.allSatisfy { !$0.contains("UNTRACKED") }, "the observer is live and assignments are tracked")
    }

    // ── Review round 2 ───────────────────────────────────────────────────────

    @MainActor private static func testGradeRefusalSurface() {
        expectEqual(SourceMenu.gradeNoticeSurface(window: "main", tab: .sources), .gradeNotice, "Sources rows show the grade notice")
        expectEqual(SourceMenu.gradeNoticeSurface(window: "main", tab: .studio), .studioStatus, "the Studio tab shows the status line")
        expectEqual(SourceMenu.gradeNoticeSurface(window: PopoutWindow.multiview, tab: .sources), .none, "the pop-out draws neither")
        func fresh() -> AppModel { let m = sourceModel(); m.openSourceGradeWindow = { _ in }; return m }
        let sources = fresh(); sources.selectedTab = .sources
        sources.dispatchMenu(.sourceGrade(slot: 3), window: "main")
        expect(!sources.gradeNotice.isEmpty && sources.studioCommandStatus.isEmpty, "Sources: gradeNotice only")
        let studio = fresh(); studio.selectedTab = .studio
        studio.dispatchMenu(.sourceGrade(slot: 3), window: "main")
        expect(!studio.studioCommandStatus.isEmpty, "Studio: the status line")
        let notReady = sourceModel(); notReady.selectedTab = .sources
        notReady.dispatchMenu(.sourceGrade(slot: 1), window: "main")
        expectEqual(notReady.gradeNotice, SourceMenu.gradeNotReadyReason, "not ready on Sources goes to the grade notice")
        let tile = MultiviewTile(id: "zoom:101", label: "Dana", role: "source", tally: "none", activeSpeaker: false, x: 0, y: 0, w: 0.2, h: 0.2)
        let popout = fresh()
        let item = SourceMenu.tileItems(SourceMenu.context(popout, tile: tile, window: PopoutWindow.multiview)).first { $0.title == "Grade…" }
        expect(item?.enabled == false && item?.reason == SourceMenu.gradePopoutReason, "the pop-out dims Grade… with a reason rather than refuse silently")
        let main = SourceMenu.tileItems(SourceMenu.context(popout, tile: tile)).first { $0.title == "Grade…" }
        expect(main?.enabled == true, "the console's tile keeps it")
    }

    @MainActor private static func testNewIdsNeverRepeat() {
        let model = sceneEditModel()
        model.addLayer(to: "s1")
        let first = model.scenes[0].layers[1].id
        model.removeLayer(sceneId: "s1", layerId: first)
        model.addLayer(to: "s1")
        expect(model.scenes[0].layers[1].id != first, "add, remove, add in one instant gives a new id")
        model.duplicateScene("s1"); model.duplicateScene("s1")
        let copies = model.scenes.filter { $0.id.contains("-copy-") }.map(\.id)
        expectEqual(Set(copies).count, 2, "two duplicates in one instant have distinct ids")
        expect(model.scenes[0].layers[0].id == "s1-layer-0", "saved ids are untouched")
    }

    @MainActor private static func testOneLayerLabel() {
        let canvas = functionBody(named: "func label(for layer: SceneLayer) -> String {", in: "SceneCanvas.swift") ?? ""
        expect(canvas.contains("layerSourceName(layer)") && !canvas.contains("Active speaker"), "the canvas uses the menu's naming function")
        let model = sceneEditModel()
        model.mediaAssets = [MediaAsset(id: "bug", name: "Bug", kind: "media-video", relativePath: "b.mov", filePath: "/tmp/b.mov", naturalWidth: 1, naturalHeight: 1)]
        model.scenes[0].layers.append(SceneLayer(id: "s1-media", slotId: nil, x: 0, y: 0, width: 1, height: 1, mediaAssetId: "bug"))
        expectEqual(model.layerSourceName(model.scenes[0].layers[1]), "Bug", "a media layer reads its asset")
        model.performMenu(SourceMenu.items(SourceMenu.context(model, slot: model.slots[0], sceneId: "s1", layerIndex: 1)).last ?? .separator)
        expectEqual(model.pendingConfirm?.sentence, "Remove Bug from Intro?", "asked")
        model.mediaAssets = [MediaAsset(id: "bug", name: "Logo", kind: "media-video", relativePath: "b.mov", filePath: "/tmp/b.mov", naturalWidth: 1, naturalHeight: 1)]
        expectEqual(model.pendingConfirm?.sentence, "Remove Logo from Intro?", "a media rename refreshes the sentence")
    }

    @MainActor private static func testRemoveSentencePerTargetKind() {
        let model = sceneEditModel()
        model.scenes[0].layers = [
            SceneLayer(id: "a", target: .role("host"), x: 0, y: 0, width: 1, height: 1),
            SceneLayer(id: "b", target: .screenShare, x: 0, y: 0, width: 1, height: 1),
            SceneLayer(id: "c", target: .unsupported("hologram"), x: 0, y: 0, width: 1, height: 1),
            SceneLayer(id: "d", target: .activeSpeaker, x: 0, y: 0, width: 1, height: 1),
        ]
        func sentence(_ id: String) -> String { model.layerRemoval(sceneId: "s1", layerId: id)?.sentence ?? "" }
        let role = LayerTarget.resolve(.role("host"), slotNumber: 1, slots: model.slots, roster: model.roster,
                                       roles: model.productionRoles.byParticipant).label
        expect(role.contains("not assigned"), "fixture: the role has no holder (\(role))")
        expectEqual(sentence("a"), "Remove the Host layer from Intro?", "role layer (C03 round 1: the layer, not the holder)")
        expectEqual(sentence("b"), "Remove the screen share layer from Intro?", "screen-share layer (C03 round 1)")
        expectEqual(sentence("c"), "Remove the unsupported layer from Intro?", "unsupported layer (C03 round 1)")
        expectEqual(sentence("d"), "Remove the active speaker layer from Intro?", "an active-speaker layer (C03 round 1)")
        for id in ["a", "b", "c"] { expect(!sentence(id).contains("Active speaker"), "layer \(id) is never the active speaker") }
    }

    @MainActor private static func testRemoveAndDuplicateWithRoleLayers() {
        let model = sceneEditModel()
        var preserved = SceneLayer(id: "keep", target: .unsupported("hologram"), x: 0.1, y: 0.2, width: 0.3, height: 0.4)
        preserved.preservedTarget = LayerTargetTriple(slotId: 2, follow: "hologram", roleId: nil)
        preserved.workspaceAuthored = true
        let role = SceneLayer(id: "gone", target: .role("host"), x: 0, y: 0, width: 1, height: 1)
        model.scenes[0].layers = [preserved, role]
        model.performMenu(SourceMenu.items(SourceMenu.context(model, slot: model.slots[0], sceneId: "s1", layerIndex: 1)).last ?? .separator)
        model.confirmPending()
        expectEqual(model.scenes[0].layers.map(\.id), ["keep"], "removing a layer removes that layer only")
        expect(model.scenes[0].layers[0].preservedTarget == preserved.preservedTarget && model.scenes[0].layers[0].workspaceAuthored,
               "the survivor keeps its preserved triple and authored flag")
        model.scenes[0].layers.append(role)
        model.duplicateScene("s1"); model.duplicateScene("s1")
        let copies = model.scenes.filter { $0.id.contains("-copy-") }
        expectEqual(copies.count, 2, "two duplicates")
        let ids = copies.flatMap { $0.layers.map(\.id) } + model.scenes[0].layers.map(\.id)
        expectEqual(Set(ids).count, ids.count, "every layer id is unique across the copies and the original")
        for c in copies {
            expectEqual(c.layers.map(\.target), model.scenes[0].layers.map(\.target), "targets copied")
            expectEqual(c.layers.map(\.preservedTarget), model.scenes[0].layers.map(\.preservedTarget), "preserved triples copied")
            expectEqual(c.layers.map(\.workspaceAuthored), model.scenes[0].layers.map(\.workspaceAuthored), "authored flags copied")
        }
    }

    @MainActor private static func testLogSourceDescriptor() {
        expectEqual(AppModel.layerLogSource(.slot(3)), "slot:3", "slot")
        expectEqual(AppModel.layerLogSource(.role("host")), "role:host", "role")
        expectEqual(AppModel.layerLogSource(.activeSpeaker, mediaAssetId: "bug"), "media:bug", "media")
        expectEqual(AppModel.layerLogSource(.activeSpeaker), "active-speaker", "active speaker")
        expectEqual(AppModel.layerLogSource(.screenShare), "screen-share", "screen share")
        expectEqual(AppModel.layerLogSource(.unsupported("hologram")), "unsupported:hologram", "unsupported")
    }

    @MainActor private static func testLogsCarryNoGuestName() {
        let guest = "Zanzibar Quill"
        let model = sceneEditModel()
        model.roster = [RosterParticipant.forTests(id: "7", name: guest)]
        model.assignSlot(2, kind: "zoom", sourceId: "7", name: guest)
        model.setParticipantRole("7", role: "host")
        ShellLog.harnessLines.removeAll()
        _ = model.addOverlayLayer(placement: "bottom-right", source: .role("host"))
        _ = model.addOverlayLayer(placement: "bottom-left", source: .slot(2))
        _ = model.addOverlayLayer(placement: "top-left", source: .activeSpeaker)
        expect(ShellLog.harnessLines.contains { $0.contains("source=role:host") }, "role overlay logs its descriptor")
        expect(ShellLog.harnessLines.contains { $0.contains("source=slot:2") }, "slot overlay logs its descriptor")
        model.setSlotName(slotId: 2, guest + " Jr")
        model.dispatchMenu(.sourcePreview(slot: 2, sourceKey: "zoom:7"), window: "main")
        let last = model.scenes[0].layers.count - 1
        model.performMenu(SourceMenu.items(SourceMenu.context(model, slot: model.slots[1], sceneId: "s1", layerIndex: last)).last ?? .separator)
        model.confirmPending()
        model.setParticipantRole("7", role: nil)
        // Share lane + menus Lane 5 (integration): the guest shares, a screen-share layer is added, the share scene is
        // cued, Program is right-clicked (its Remove is refused on air) and a layer is removed from Preview's menu.
        model.setSharingForTests("7")
        model.applyZoomForTesting(["meetingState": "in_meeting", "rosterRevision": 2,
                                   "participants": [["id": "7", "name": guest, "hasVideo": true, "sharingScreen": true]]])
        model.previewSceneId = "s1"                    // the one-up cue above left Preview on a solo scene
        expect(model.addOverlayLayer(placement: "top-right", source: .screenShare) == nil, "a screen-share layer is added")
        model.previewSceneId = "s3"
        expect(model.currentSharer?.id == "7", "the guest shares (\(model.roster.map(\.id)))")
        expectEqual(model.sharePrompt?.sceneId, "s1", "the share layer made Intro the share scene (\(model.scenes[0].layers.map(\.target)))")
        model.cueScreenShareScene(promisedSceneId: model.sharePrompt?.sceneId)
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("share: cued scene=s1") }, "the cue is logged by scene id")
        let program = MonitorMenu.items(MonitorMenu.context(model, isProgram: true, point: (x: 0.2, y: 0.5), viewAspect: 16.0 / 9.0))
        func flat(_ items: [MenuItemModel]) -> [MenuItemModel] { items.flatMap { [$0] + flat($0.children ?? []) } }
        if var onAir = flat(program).first(where: { $0.title == "Remove from scene…" }) {
            onAir.enabled = true                       // even an enabled copy is refused on air, before anything is seeded
            model.performMenu(onAir, window: "main")
        }
        let preview = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5), viewAspect: 16.0 / 9.0))
        if let remove = flat(preview).first(where: { $0.title == "Remove from scene…" && $0.enabled }) {
            model.performMenu(remove, window: "main")
            model.confirmPending()
        } else {
            expect(false, "Preview's monitor menu offers Remove from scene…")
        }
        expect(!ShellLog.harnessLines.isEmpty, "the scripted sequence logged")
        for line in ShellLog.harnessLines { expect(!line.contains("Zanzibar"), "a log line names the guest: \(line)") }
    }

    @MainActor private static func testCardCanvasRemoveNameAlike() {
        let model = sceneEditModel()
        model.roster = [RosterParticipant.forTests(id: "7", name: "Dana")]
        model.assignSlot(2, kind: "zoom", sourceId: "7", name: "Dana")
        model.setParticipantRole("7", role: "host")
        model.mediaAssets = [MediaAsset(id: "bug", name: "Bug", kind: "media-video", relativePath: "b.mov", filePath: "/tmp/b.mov", naturalWidth: 1, naturalHeight: 1)]
        model.scenes[0].layers = [
            SceneLayer(id: "m", slotId: nil, x: 0, y: 0, width: 1, height: 1, mediaAssetId: "bug"),
            SceneLayer(id: "r", target: .role("host"), x: 0, y: 0, width: 1, height: 1),
            SceneLayer(id: "s", slotId: 2, x: 0, y: 0, width: 1, height: 1),
        ]
        let card = functionBody(named: "var fullCard: some View {", in: "SceneCanvas.swift") ?? ""
        expect(card.contains("Text(model.layerSourceName(layer))") && !card.contains("resolution.label"), "the card Text uses layerSourceName")
        expect(!(sourceFile("SceneCanvas.swift") ?? "").contains("targetLabel"), "the wrapper is gone")
        // C03 review round 1: the card and canvas keep layerSourceName; the Remove sentence names the layer.
        for (id, expected, remove) in [("m", "Bug", "Remove Bug from Intro?"),
                                       ("r", "Host \u{00B7} Dana", "Remove the Host layer from Intro?"),
                                       ("s", "Input 2 \u{00B7} Dana", "Remove the Input 2 layer from Intro?")] {
            let layer = model.scenes[0].layers.first { $0.id == id }!
            expectEqual(model.layerSourceName(layer), expected, "\(id): the name")
            expectEqual(model.layerRemoval(sceneId: "s1", layerId: id)?.sentence, remove, "\(id): Remove sentence")
        }
    }
}
