// C18a Lane 2: source row and multiview tile menus. Menus are pure values; nothing here asserts a SwiftUI view.

import Foundation

extension ShellTests {

    @MainActor
    static var menuSourceCases: [(String, () -> Void)] {
        [
            ("menu-source/states", testSourceMenuStates),
            ("menu-source/tile-order", testTileMenuOrder),
        ]
    }

    @MainActor private static func testSourceMenuStates() {
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
        model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        func shown(_ c: SourceMenuContext) -> [String] { SourceMenu.items(c).map(\.shownTitle) }
        let dana = SourceMenu.context(model, slot: model.slots[0])
        expectEqual(dana.sourceId, "zoom:101", "canonical id, never input-N"); expectEqual(dana.audioChannel, "101", "its strip")
        expectEqual(shown(dana), ["Edit source…", "Send to Preview", "Rename", "Grade…", "Audio…", "ISO record"], "assigned Zoom guest")
        expectEqual(SourceMenu.items(dana).map(\.action), [.edit(EditLink(kind: .source, id: "zoom:101")), .sourcePreview(slot: 1),
            .sourceRename(slot: 1), .sourceGrade(slot: 1), .edit(EditLink(kind: .audio, id: "101")), .sourceIso(slot: 1)], "actions")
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
        let tile = MultiviewTile(id: "zoom:101", label: "Dana", role: "source", tally: "none", activeSpeaker: false, x: 0, y: 0.5, w: 0.25, h: 0.25)
        let items = SourceMenu.tileItems(SourceMenu.context(model, tile: tile))
        expectEqual(items.map(\.title), ["Send to Preview (one-up)", "Edit source…", "Audio…", "", "Rename", "Grade…", "ISO record"], "tile order")
        expectEqual(items.first?.action, .sourcePreview(slot: 1), "same action as a click on the tile")
        expectEqual(MenuSafety.violations(items), [], "safety")
    }
}
