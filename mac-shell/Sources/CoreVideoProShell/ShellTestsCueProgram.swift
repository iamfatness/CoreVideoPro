// #1335: a cue never changes Program; only a Take does. The media-bin cue (cueSelectedInPreview) and the
// control API's scene.cueWithRoutes / scene.route.set (applyPreviewRoutes) both wrote a scene's layers; with
// the target scene on Program (Preview == Program after a scene removal, or a remote naming the on-air
// scene) that cut the change straight to air. Both now refuse while the target is on Program or a Take is in
// flight, and change nothing: Program's route payload is byte-identical, no layer moves, nothing is synced.

import Foundation

extension ShellTests {
    @MainActor
    static var cueProgramCases: [(String, () -> Void)] {
        [
            ("cue-program/media-cue-refused-when-preview-is-program", testMediaCueRefusedWhenPreviewIsProgram),
            ("cue-program/media-cue-refused-during-a-take", testMediaCueRefusedDuringTake),
            ("cue-program/media-cue-still-works-off-program", testMediaCueStillWorksOffProgram),
            ("cue-program/routes-cue-refused-on-the-program-scene", testRoutesCueRefusedOnProgramScene),
            ("cue-program/routes-cue-refused-during-a-take", testRoutesCueRefusedDuringTake),
            ("cue-program/routes-cue-still-works-off-program", testRoutesCueStillWorksOffProgram),
            ("cue-program/apply-preview-routes-refuses-the-program-scene", testApplyPreviewRoutesRefusesProgramScene),
            ("cue-program/volt-cue-uses-the-shared-guard", testVoltCueUsesSharedGuard),
        ]
    }

    // ── fixtures ─────────────────────────────────────────────────────────────

    /// Everything a refused cue must leave alone, captured in one value.
    struct CueProgramState: Equatable {
        var programWire: String
        var programSceneId: String
        var previewSceneId: String
        /// Each scene's id, layout, background and Tiles flag (SceneDef is not Equatable) ...
        var sceneKeys: [String]
        /// ... and its layers (slots, media, rects): the fields a cue could write.
        var layers: [[SceneLayer]]
        var syncs: Int
    }

    @MainActor
    static func cueProgramState(_ model: AppModel) -> CueProgramState {
        CueProgramState(programWire: programWire(model), programSceneId: model.programSceneId,
                        previewSceneId: model.previewSceneId,
                        sceneKeys: model.scenes.map { "\($0.id)|\($0.layout)|\($0.backgroundAssetId)|\($0.tiles != nil)" },
                        layers: model.scenes.map(\.layers), syncs: model.sceneSyncRequestCount)
    }

    /// cueModel (Preview s1 "Intro" with one slot layer, Program s2 "Panel", a two-up preset with no edited
    /// layers) with clip playback available, wired to a fake core so a Take can be held in flight.
    @MainActor
    static func cueProgramModel(_ core: FakeTakeCore) -> AppModel {
        let model = cueModel()
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
        model.quitRequestForTesting = { body, _ in try await core.handle(body) }
        model.status = .connected(renderer: "test")
        return model
    }

    /// Starts a Take and holds it at the core, so `takeInFlight` is true until `core.hold = false`.
    @MainActor
    static func holdTake(_ model: AppModel, _ core: FakeTakeCore) -> TakeBox {
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 3)
        expect(model.takeInFlight, "precondition: a Take is in flight")
        return box
    }

    @MainActor
    static func releaseTake(_ core: FakeTakeCore, _ box: TakeBox) {
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
    }

    // ── media-bin cue ────────────────────────────────────────────────────────

    @MainActor
    private static func testMediaCueRefusedWhenPreviewIsProgram() {
        let model = cueProgramModel(FakeTakeCore())
        model.previewSceneId = model.programSceneId          // s2 on both buses (e.g. after a scene removal)
        for asset in ["clip", "logo"] {
            model.selectedAssetId = asset
            model.mediaStatus = ""
            let before = cueProgramState(model)
            expectEqual(model.cueRefusalReason, AppModel.cueOnProgramRefusal, "\(asset): the control is dimmed with the reason")
            expect(!model.canCueSelectedMedia, "\(asset): Cue is disabled")
            expectEqual(model.cueSelectedInPreview(), AppModel.cueOnProgramRefusal, "\(asset): re-checked at the click, refused")
            expectEqual(model.mediaStatus, AppModel.cueOnProgramRefusal, "\(asset): said on the media status line")
            let after = cueProgramState(model)
            expectEqual(after.programWire, before.programWire, "\(asset): Program's route payload is byte-identical")
            expectEqual(after.layers, before.layers, "\(asset): no scene's layers changed (the preset was not seeded)")
            expectEqual(after, before, "\(asset): nothing moved and nothing was synced")
        }
    }

    @MainActor
    private static func testMediaCueRefusedDuringTake() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)                    // Preview s1, Program s2
        model.selectedAssetId = "logo"
        expect(model.canCueSelectedMedia, "precondition: the cue is allowed before the Take")
        let box = holdTake(model, core)                       // locally: Program s1, Preview s2 (the rollback's Program)
        model.mediaStatus = ""
        let before = cueProgramState(model)
        expectEqual(model.cueRefusalReason, AppModel.takeRunning, "dimmed while the Take runs")
        expectEqual(model.cueSelectedInPreview(), AppModel.takeRunning, "refused at the click")
        expectEqual(model.mediaStatus, AppModel.takeRunning, "said on the media status line")
        let after = cueProgramState(model)
        expectEqual(after.programWire, before.programWire, "Program's route payload is byte-identical")
        expectEqual(after, before, "no layer, bus or sync changed under the Take")
        releaseTake(core, box)
        expect(model.cueRefusalReason != AppModel.takeRunning, "the reason clears when the Take finishes")
    }

    @MainActor
    private static func testMediaCueStillWorksOffProgram() {
        let model = cueProgramModel(FakeTakeCore())          // Preview s1 != Program s2
        model.selectedAssetId = "logo"
        let before = cueProgramState(model)
        expect(model.cueRefusalReason == nil, "allowed")
        expectEqual(model.cueSelectedInPreview(), "Logo cued in Preview; Take to show it on Program", "cued")
        expectEqual(model.scenes[0].layers.last?.mediaAssetId, "logo", "the layer landed on the Preview scene")
        expectEqual(programWire(model), before.programWire, "Program's route payload is byte-identical")
        expectEqual(model.scenes[1].layers, before.layers[1], "the Program scene is untouched")
        expectEqual(model.sceneSyncRequestCount, before.syncs + 1, "one scene sync")
    }

    // ── control API: scene.cueWithRoutes / scene.route.set ──────────────────

    @MainActor
    private static func testRoutesCueRefusedOnProgramScene() {
        let model = sceneRoutesModel()                        // Program s2 ("two-up" preset), Preview s1, plus "two-up"
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let expected = ControlInvokeResult.fail(AppModelControlSurface.cueOnProgramRefusal("s2"))
        let calls: [(String, [Any?])] = [
            ("scene.cueWithRoutes", ["s2", #"{"s2-layer-0":3}"#]),
            ("scene.cueWithRoutes", ["s2", #"{"s2-layer-1":null}"#]),
            ("scene.route.set", ["s2", "s2-layer-0", 3]),
        ]
        for (action, args) in calls {
            let before = cueProgramState(model)
            expectEqual(invoke(surface, action, args), expected, "\(action) \(args): a refusal result")
            let after = cueProgramState(model)
            expectEqual(after.programWire, before.programWire, "\(action): Program's route payload is byte-identical")
            expectEqual(after.layers, before.layers, "\(action): no layer changed, no media cleared, nothing seeded")
            expectEqual(after, before, "\(action): Preview did not move and nothing was synced")
        }
        // Preview == Program: the same refusal (the scene named is on Program either way).
        model.previewSceneId = "s2"
        let before = cueProgramState(model)
        expectEqual(invoke(surface, "scene.route.set", ["s2", "s2-layer-0", 3]), expected, "Preview == Program: refused")
        expectEqual(cueProgramState(model), before, "Preview == Program: nothing changed")
        // A malformed request still answers its own validation error first.
        expectEqual(invoke(surface, "scene.route.set", ["s2", "nope", 3]), .fail("Unknown route 'nope' on scene 's2'."),
                    "validation runs before the on-air refusal")
    }

    @MainActor
    private static func testRoutesCueRefusedDuringTake() {
        let core = FakeTakeCore()
        let model = takeModel(core)                           // Program s2, Preview s1
        model.scenes.append(SceneDef(id: "two-up", name: "Side by side", layout: "two-up"))
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let box = holdTake(model, core)                       // locally: Program s1, Preview s2
        // Off-air "two-up", the rollback's Program s2 and the attempted Program s1: all refused while it runs.
        let calls: [(String, [Any?])] = [
            ("scene.route.set", ["two-up", "two-up-layer-0", 3]),
            ("scene.cueWithRoutes", ["s2", #"{"s2-layer-0":3}"#]),
            ("scene.cueWithRoutes", ["s1", #"{"s1-layer-0":4}"#]),
        ]
        for (action, args) in calls {
            let before = cueProgramState(model)
            expectEqual(invoke(surface, action, args), .fail(AppModel.takeRunning), "\(action) \(args): refused during the Take")
            let after = cueProgramState(model)
            expectEqual(after.programWire, before.programWire, "\(action): Program's route payload is byte-identical")
            expectEqual(after, before, "\(action): nothing moved and nothing was synced")
        }
        releaseTake(core, box)
    }

    @MainActor
    private static func testRoutesCueStillWorksOffProgram() {
        let model = sceneRoutesModel()
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let before = cueProgramState(model)
        expectEqual(invoke(surface, "scene.route.set", ["two-up", "two-up-layer-0", 3]), .appliedPreview("two-up"), "applied")
        expectEqual(model.previewSceneId, "two-up", "Preview is the scene")
        expectEqual(model.scenes.first { $0.id == "two-up" }?.layers.first?.slotId, 3, "the off-air layer was written")
        expectEqual(programWire(model), before.programWire, "Program's route payload is byte-identical")
        expectEqual(model.sceneSyncRequestCount, before.syncs + 1, "one scene sync")
    }

    @MainActor
    private static func testApplyPreviewRoutesRefusesProgramScene() {
        // The mutator itself refuses, so no future caller can skip the guard.
        let model = sceneRoutesModel()
        let before = cueProgramState(model)
        expect(!model.applyPreviewRoutes(sceneId: "s2", routes: SceneRouteMap([("s2-layer-0", 3)])), "Program scene: false")
        expectEqual(cueProgramState(model), before, "nothing seeded, written or synced")
    }

    @MainActor
    private static func testVoltCueUsesSharedGuard() {
        expectEqual(sceneEditModel().cueProgramRefusal(editing: "s3"), nil, "no Take, not Program: allowed")
        let model = sceneEditModel()                          // Program s2
        expectEqual(model.cueProgramRefusal(editing: "s2"), .onProgram, "the Program scene")
        expectEqual(model.cueProgramRefusal(editing: "s1"), nil, "an off-air scene")
        let volt = sourceFile("VoltRundown.swift") ?? ""
        expect(volt.contains("cueProgramRefusal(editing: sceneId)"), "the Volt cue asks the same guard")
    }
}
