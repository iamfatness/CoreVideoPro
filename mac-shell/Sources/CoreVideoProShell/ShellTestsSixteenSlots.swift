// Show Inputs hold 16 sources on the Mac too (owner ruling 2026-11-13, #1041;
// docs/reference/show-input-capacity.md). Windows took it in #1268; these tests
// pin the Mac side: 16 slots, auto-assign stops at Pro's 10-feed Zoom budget,
// slots 11-16 work end to end, and a show saved with 10 slots loads unchanged.
// Its own file so parallel Mac branches extending ShellTests.swift do not collide.

import AppKit
import Foundation
import SwiftUI

extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var sixteenSlotCases: [(String, () -> Void)] {
        [
            ("slots16/sixteen-slots-everywhere", testTheMacHasSixteenShowInputSlots),
            ("slots16/auto-assign-stops-at-zoom-budget", testAutoAssignStopsAtProsZoomVideoBudget),
            ("slots16/hand-assigned-zoom-counts", testHandAssignedZoomSlotsCountTowardTheAutoAssignBudget),
            ("slots16/operator-may-place-zoom-past-budget", testTheOperatorMayPlaceAZoomGuestInAnySlot),
            ("slots16/slot-16-control-api", testSlotsElevenToSixteenWorkThroughTheControlApi),
            ("slots16/slot-16-multiview-and-iso", testSlotSixteenReachesTheMultiviewAndIso),
            ("slots16/scene-route-to-slot-16", testASceneRouteCanPointAtSlotSixteen),
            ("slots16/ten-slot-show-loads-unchanged", testATenSlotSavedShowLoadsUnchanged),
            ("slots16/multiview-count-migration", testASavedTenTileWallMovesToSixteenOnce),
            ("slots16/source-sheet-cell-for-slot-16", testTheSourceSheetGivesSlotSixteenItsCell),
        ]
    }

    /// The count lives in one place and every per-slot store follows it.
    @MainActor
    static func testTheMacHasSixteenShowInputSlots() {
        expectEqual(ShowInputAssignmentLaw.slotCount, 16, "Show Inputs hold 16 (owner ruling 2026-11-13)")
        let model = AppModel()
        expectEqual(model.slots.map(\.id), Array(1...16), "the model starts with slots 1-16, in order")
        expect(model.slots.allSatisfy { $0.kind == "unassigned" }, "all empty")
        expectEqual(SourceRowFactsProjection().slotIds, Array(1...16), "row facts cover every slot")
        expectEqual(model.multiviewTileCount, 16, "a fresh wall shows every input (Windows default 16)")
        expectEqual(ShowInputAssignmentLaw.maxAutoAssignedZoomSlots, 10,
                    "auto-assign stops at Pro's Zoom video budget")
        expectEqual(ShowInputAssignmentLaw.maxAutoAssignedZoomSlots, ZoomSourceBudget.maxVideoSubscriptions,
                    "the auto-assign cap IS the video budget, never a second number")
    }

    /// Port of ShowInputRosterServiceTests.SyncZoomParticipantSlots_AutoAssignStopsAtProZoomBudget.
    @MainActor
    static func testAutoAssignStopsAtProsZoomVideoBudget() {
        let model = AppModel()
        let guests = (0..<20).map { "p\($0)" }
        model.applyZoomForTesting(lawRoster(guests, revision: 1))
        expectEqual(model.slots.filter { $0.kind == "zoom" }.map(\.id), Array(1...10), "Zoom guests fill slots 1-10")
        expectEqual(model.slots.prefix(10).map(\.sourceId), Array(guests.prefix(10)), "in roster order")
        expect(model.slots.dropFirst(10).allSatisfy { $0.kind == "unassigned" },
               "slots 11-16 stay free for Edge / NDI / SRT / local sources")
        // A guest leaving frees budget: the next NEWCOMER fills it; a guest seen before does not.
        model.applyZoomForTesting(lawRoster(guests.filter { $0 != "p2" } + ["late"], revision: 2))
        expectEqual(zoomSlot(model, holding: "late"), 3, "a newcomer takes the freed slot once the budget allows")
        expectEqual(zoomSlot(model, holding: "p10"), nil, "a guest already seen is never auto-placed later")
        expectEqual(model.slots.filter { $0.kind == "zoom" }.count, 10, "still at the budget")
        // The toggle ("assign everyone now") also stops at the budget.
        model.setAutoAssignInputs(false); model.setAutoAssignInputs(true)
        expectEqual(model.slots.filter { $0.kind == "zoom" }.count, 10, "reapply stops at 10 too")
    }

    /// Port of SyncZoomParticipantSlots_HandAssignedZoomSlotsCountTowardTheAutoAssignBudget.
    @MainActor
    static func testHandAssignedZoomSlotsCountTowardTheAutoAssignBudget() {
        let model = AppModel()
        model.setAutoAssignInputs(false)
        let hands = (0..<9).map { "hand-\($0)" }
        model.applyZoomForTesting(lawRoster(hands, revision: 1))
        for (offset, id) in hands.enumerated() {
            model.assignSlot(16 - offset, kind: "zoom", sourceId: id, name: "Guest \(id)")   // slots 16..8
        }
        model.setAutoAssignInputs(true)
        model.applyZoomForTesting(lawRoster(hands + ["new-1", "new-2"], revision: 2))
        expectEqual(model.slots.filter { $0.kind == "zoom" }.count, 10, "9 by hand + 1 auto = the budget")
        expectEqual(zoomSlot(model, holding: "new-1"), 1, "the first newcomer takes slot 1")
        expectEqual(zoomSlot(model, holding: "new-2"), nil, "the second is over the budget")
        expectEqual(model.slots[1].kind, "unassigned", "slot 2 stays free")
    }

    /// Windows: "the operator may always place a Zoom guest in any slot". The cap binds
    /// AUTO-assign only, and the budget's own label covers a guest without video.
    @MainActor
    static func testTheOperatorMayPlaceAZoomGuestInAnySlot() {
        let model = AppModel()
        let guests = (0..<11).map { "p\($0)" }
        model.applyZoomForTesting(lawRoster(guests, revision: 1))
        expectEqual(zoomSlot(model, holding: "p10"), nil, "the eleventh guest is outside the auto-assign budget")
        model.assignSlot(16, kind: "zoom", sourceId: "p10", name: "Guest p10")
        model.applyZoomForTesting(lawRoster(guests + ["late"], revision: 2))
        expectEqual(model.slots.prefix(10).map(\.sourceId), Array(guests.prefix(10)), "the first ten keep their slots")
        expectEqual(zoomSlot(model, holding: "p10"), 16, "the eleventh guest stays in the hand-assigned slot")
        expectEqual(zoomSlot(model, holding: "late"), nil, "manual placement does not raise the auto-assign cap")
        expectEqual(model.slots.filter { $0.kind == "zoom" }.count, 11, "ten automatic placements and one manual")
    }

    @MainActor
    static func testSlotsElevenToSixteenWorkThroughTheControlApi() {
        let model = inputsModel()
        let s = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        expectEqual(invoke(s, "input.assign", [17, "zoom:p-1"]), .fail("Show Input slot 17 is out of range (1-16)."),
                    "slot 17 is out of range")
        expectEqual(invoke(s, "input.assign", [0, "zoom:p-1"]), .fail("Show Input slot 0 is out of range (1-16)."),
                    "slot 0 names the new range")
        expectEqual(invoke(s, "input.assign", [11, "zoom:p-2"]), .success, "assign slot 11")
        expectEqual(model.slots[10].sourceId, "p-2", "slot 11 holds the guest")
        expectEqual(invoke(s, "input.assign", [16, "capture:cam1"]), .success, "assign slot 16")
        expectEqual(model.slots[15].kind, "capture", "slot 16 holds the camera")
        expectEqual(invoke(s, "input.name", [16, "Edge 2"]), .success, "rename slot 16")
        expectEqual(model.slots[15].name, "Edge 2", "renamed")
        expectEqual(invoke(s, "input.inShow.set", [16, false]), .success, "slot 16 out of the show")
        expectEqual(model.slots[15].inShow, false, "out")
        expectEqual(invoke(s, "input.inShow.set", [16, true]), .success, "and back")
        let state = AppModelControlSurface.state(model).dictionary
        let inputs = state["inputs"] as? [[String: Any]] ?? []
        expectEqual(inputs.count, 16, "/state lists 16 inputs")
        expectEqual(inputs.last?["slot"] as? Int, 16, "the last is slot 16")
        expectEqual(inputs.last?["name"] as? String, "Edge 2", "with its name")
        let osc = ControlOscFeedback.encode(state).map(\.address)
        expect(osc.contains { $0.hasSuffix("input/16/name") }, "OSC feedback carries slot 16")
    }

    @MainActor
    static func testSlotSixteenReachesTheMultiviewAndIso() {
        let model = AppModel()
        model.assignSlot(16, kind: "capture", sourceId: "edge-ndi", name: "Edge 2")
        model.assignSlot(12, kind: "zoom", sourceId: "42", name: "Guest")
        let payloads = AppModel.multiviewSourcePayloads(model.slots)
        expectEqual(payloads.compactMap { $0["slot"] as? Int }, [11, 15], "0-based slots 11 and 15 reach the wall")
        expectEqual(payloads.last?["sourceId"] as? String, "capture:edge-ndi", "slot 16's source")
        model.toggleSlotIso(16)
        expect(model.slots[15].iso, "slot 16 arms its ISO")
        model.setSlotName(slotId: 16, "Edge two")
        expectEqual(model.slots[15].name, "Edge two", "the inspector renames slot 16")
        model.swapMultiviewSlots(16, 1)
        expectEqual(model.slots.map(\.id), Array(1...16), "a swap with slot 16 keeps the numbering")
        expectEqual(model.slots[0].sourceId, "edge-ndi", "slot 1 now carries the Edge feed")
    }

    /// scene.route.set / scene.cueWithRoutes accept slot 16 (the Refuse's known slots are the model's).
    @MainActor
    static func testASceneRouteCanPointAtSlotSixteen() {
        let model = sceneRoutesModel()
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        expectEqual(invoke(surface, "scene.route.set", ["two-up", "two-up-layer-0", 16]), .appliedPreview("two-up"),
                    "a route may point at slot 16")
        expectEqual(model.scenes.first { $0.id == "two-up" }?.layers.first?.slotId, 16, "layer 0 now reads slot 16")
        expectEqual(invoke(surface, "scene.cueWithRoutes", ["two-up", #"{"two-up-layer-1":12}"#]), .appliedPreview("two-up"),
                    "cueWithRoutes takes slot 12")
    }

    /// A prefs file written by a 10-slot build: the JSON as that build wrote it (no `version`
    /// beyond 1, records for slots 1-10 only). Assignments come back by slot number, slots
    /// 11-16 start empty, and a record for slot 16 (written by this build) is restored too.
    @MainActor
    static func testATenSlotSavedShowLoadsUnchanged() {
        let records = (1...10).map { id -> String in
            #"{"slotId":\#(id),"kind":"capture","sourceId":"cam-\#(id)","name":"Cam \#(id)","inShow":\#(id % 2 == 0)}"#
        }
        let json = #"{"version":1,"multiviewTileCount":6,"showInputSlots":[\#(records.joined(separator: ","))]}"#
        guard let saved = try? JSONDecoder().decode(ShellPrefs.self, from: Data(json.utf8)) else {
            expect(false, "a 10-slot prefs file decodes"); return
        }
        let model = AppModel()
        model.applyRestoredPrefs(saved)
        expectEqual(model.slots.count, 16, "16 slots after the restore")
        expectEqual(model.slots.prefix(10).map(\.sourceId), (1...10).map { "cam-\($0)" }, "slots 1-10 as saved")
        expectEqual(model.slots.prefix(10).map(\.inShow), (1...10).map { $0 % 2 == 0 }, "in-show as saved")
        expectEqual(model.slots.prefix(10).map(\.name), (1...10).map { "Cam \($0)" }, "names as saved")
        expect(model.slots.dropFirst(10).allSatisfy { $0.kind == "unassigned" }, "slots 11-16 start empty")
        expectEqual(model.multiviewTileCount, 6, "a saved count other than 10 is kept")

        var later = ShellPrefs()
        later.showInputSlots = [PersistedSlot(slotId: 16, kind: "capture", sourceId: "edge", name: "Edge", inShow: true)]
        let next = AppModel()
        next.applyRestoredPrefs(later)
        expectEqual(next.slots[15].sourceId, "edge", "a slot-16 record restores")
        expectEqual(next.currentPrefs().showInputSlots?.map(\.slotId), [16], "and saves back as slot 16")
    }

    /// Windows preferences v18: a saved count of exactly 10 was the old maximum ("every
    /// input on the wall") and moves once to 16; any other count, and a 10 saved by a
    /// 16-slot build, is kept.
    @MainActor
    static func testASavedTenTileWallMovesToSixteenOnce() {
        func restored(_ json: String) -> Int? {
            guard let prefs = try? JSONDecoder().decode(ShellPrefs.self, from: Data(json.utf8)) else { return nil }
            let model = AppModel()
            model.applyRestoredPrefs(prefs)
            return model.multiviewTileCount
        }
        expectEqual(restored(#"{"multiviewTileCount":10}"#), 16, "an older file's 10 (no version) moves to 16")
        expectEqual(restored(#"{"version":1,"multiviewTileCount":10}"#), 16, "v1's 10 moves to 16")
        expectEqual(restored(#"{"version":1,"multiviewTileCount":9}"#), 9, "any other count is kept")
        expectEqual(restored(#"{"version":2,"multiviewTileCount":10}"#), 10, "a 10 chosen on a 16-slot build is kept")
        expectEqual(ShellPrefs.currentVersion, 2, "this build writes v2")
        expectEqual(AppModel().currentPrefs().version, ShellPrefs.currentVersion, "and saves it")
    }

    /// The core's sheet is 4x4 for 16 slots (SourceSheetPlan.h); the shell reads the grid
    /// from the node, so slot 16 is cell (3, 3). An older 5x2 core has no cell past 10.
    @MainActor
    static func testTheSourceSheetGivesSlotSixteenItsCell() {
        var slot = ShowInputSlot(id: 16)
        slot.kind = "capture"; slot.sourceId = "edge"; slot.inShow = true
        var facts = SourceRowFacts(); facts.signal = "LIVE"
        let sheet = SourceSheetState(surfaceId: 9, columns: 4, rows: 4,
                                     cells: [15: SheetCell(slot: 15, sourceId: "capture:edge", state: "live")])
        expectEqual(SourceThumbnailPolicy.resolve(slot: slot, facts: facts, sheet: sheet),
                    .cell(surfaceId: 9, column: 3, row: 3, columns: 4, rows: 4), "slot 16 is the last cell")
        let older = SourceSheetState(surfaceId: 9, columns: 5, rows: 2, cells: [:])
        expectEqual(SourceThumbnailPolicy.resolve(slot: slot, facts: facts, sheet: older),
                    .placeholder(SourceThumbnailPolicy.waiting), "an older 5x2 core: slot 16 waits, never a wrong cell")
    }
}
