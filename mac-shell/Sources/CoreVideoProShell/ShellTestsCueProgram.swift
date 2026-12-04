// #1335: a cue never changes Program; only a Take does. The media-bin cue (cueSelectedInPreview), the control
// API's scene.cueWithRoutes / scene.route.set (applyPreviewRoutes), the Volt cue and the SuperSource background
// picker each wrote a scene; with the target scene on Program (Preview == Program after a scene removal, a
// remote naming the on-air scene, the picker's Program fallback) or under a busy Take (in flight, or a Shot
// Layout Take awaiting confirmation, whose rollback puts the old Program back on air and sends the held sync)
// that cut the change to air. Each now refuses and changes nothing: the WHOLE Program payload the shell would
// sync is byte-identical, no scene changes, nothing reaches the fake core and no sync is queued.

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
            ("cue-program/volt-cue-refused-during-a-take", testVoltCueRefusedDuringTake),
            ("cue-program/background-picker-never-falls-back-to-program", testBackgroundPickerNeverFallsBackToProgram),
            ("cue-program/background-picker-refused-during-a-take", testBackgroundPickerRefusedDuringTake),
            ("cue-program/background-picker-still-works-off-program", testBackgroundPickerStillWorksOffProgram),
            ("cue-program/pending-layout-take-refuses-every-cue-then-refused", testPendingLayoutTakeRefusesEveryCueThenRefused),
            ("cue-program/pending-layout-take-confirmed-cues-again", testPendingLayoutTakeConfirmedCuesAgain),
            ("cue-program/edit-target-closed-while-a-take-is-busy", testEditTargetClosedWhileTakeBusy),
            ("cue-program/scene-list-while-a-layout-take-awaits", testSceneListWhileLayoutTakeAwaits),
            ("cue-program/menus-dim-while-a-take-is-busy", testMenusDimWhileTakeBusy),
            ("cue-program/a-refused-pending-take-never-reaches-air", testRefusedPendingTakeNeverReachesAir),
            ("cue-program/preview-moves-still-work-off-busy", testPreviewMovesStillWorkWhenNotBusy),
        ]
    }

    // ── fixtures ─────────────────────────────────────────────────────────────

    /// The WHOLE Program payload the shell would sync: the `load-scene-graph` command of the real scene-sync batch
    /// (routes incl. overlay layers, background, Tiles) and the `set-media-playback` selection, byte for byte.
    @MainActor
    static func programPayload(_ model: AppModel) -> String { programWireOf(model.sceneSyncCommandsForTests()) }

    /// The same projection of a batch a core received.
    static func programWireOf(_ commands: [[String: Any]]) -> String {
        let kept = commands.filter { ["load-scene-graph", "set-media-playback"].contains($0["type"] as? String ?? "") }
        guard !kept.isEmpty, let data = try? JSONSerialization.data(withJSONObject: kept, options: [.sortedKeys]) else { return "<none>" }
        return String(decoding: data, as: UTF8.self)
    }

    /// Scene syncs that reached a core (a body carrying a scene graph or a Preview scene).
    static func sceneSyncsSent(_ bodies: [[String: Any]]) -> Int {
        bodies.filter { body in
            ((body["commands"] as? [[String: Any]]) ?? []).contains {
                ["load-scene-graph", "set-preview-scene"].contains($0["type"] as? String ?? "")
            }
        }.count
    }

    /// Everything a refused cue must leave alone, captured in one value.
    struct CueProgramState: Equatable {
        var programPayload: String
        var programSceneId: String
        var previewSceneId: String
        /// Each scene's id, layout, background and Tiles flag (SceneDef is not Equatable) ...
        var sceneKeys: [String]
        /// ... and its layers (slots, media, rects): the fields a cue could write.
        var layers: [[SceneLayer]]
        /// Nothing requested and nothing held for later (a pending layout Take queues the sync as owed).
        var syncRequests: Int
        var owedSync: Bool
    }

    @MainActor
    static func cueProgramState(_ model: AppModel) -> CueProgramState {
        CueProgramState(programPayload: programPayload(model), programSceneId: model.programSceneId,
                        previewSceneId: model.previewSceneId,
                        sceneKeys: model.scenes.map { "\($0.id)|\($0.layout)|\($0.backgroundAssetId)|\($0.tiles != nil)" },
                        layers: model.scenes.map(\.layers), syncRequests: model.sceneSyncRequestCount,
                        owedSync: model.owedSceneSync)
    }

    /// Runs the refused call, lets any (debounced) scene sync fire, then checks nothing changed and nothing
    /// reached the core seam.
    @MainActor
    static func expectRefusedChangesNothing(_ model: AppModel, sent: () -> Int, _ label: String, _ call: () -> Void) {
        let before = cueProgramState(model), sentBefore = sent()
        call()
        for _ in 0..<30 { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }   // past the 120 ms debounce
        let after = cueProgramState(model)
        expectEqual(after.programPayload, before.programPayload, "\(label): the whole Program payload is byte-identical")
        expectEqual(after.layers, before.layers, "\(label): no scene's layers changed (nothing seeded, written or cleared)")
        expectEqual(after, before, "\(label): no bus moved, no background changed, no sync requested or held")
        expectEqual(sent(), sentBefore, "\(label): nothing reached the core")
    }

    /// cueModel (Preview s1 "Intro" with one slot layer and background "bg-asset", Program s2 "Panel", a two-up
    /// preset with no edited layers) with clip playback available, wired to a fake core.
    @MainActor
    static func cueProgramModel(_ core: FakeTakeCore) -> AppModel {
        let model = cueModel()
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
        model.quitRequestForTesting = { body, _ in try await core.handle(body) }
        model.status = .connected(renderer: "test")
        return model
    }

    /// takeModel (Program s2, Preview s1, a fake core) plus an off-air "two-up" scene.
    @MainActor
    static func routesProgramModel(_ core: FakeTakeCore) -> AppModel {
        let model = takeModel(core)
        model.scenes.append(SceneDef(id: "two-up", name: "Side by side", layout: "two-up"))
        return model
    }

    /// Starts a Take and holds it at the core, so `takeInFlight` is true until `releaseTake`.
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

    static let pickerBackground = "logo"   // a still in cueModel's bin

    // ── media-bin cue ────────────────────────────────────────────────────────

    @MainActor
    private static func testMediaCueRefusedWhenPreviewIsProgram() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)
        model.previewSceneId = model.programSceneId          // s2 on both buses (e.g. after a scene removal)
        for asset in ["clip", "logo"] {
            model.selectedAssetId = asset
            model.mediaStatus = ""
            expectEqual(model.cueRefusalReason, AppModel.cueOnProgramRefusal, "\(asset): the control is dimmed with the reason")
            expect(!model.canCueSelectedMedia, "\(asset): Cue is disabled")
            expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, asset) {
                expectEqual(model.cueSelectedInPreview(), AppModel.cueOnProgramRefusal, "\(asset): re-checked at the click, refused")
            }
            expectEqual(model.mediaStatus, AppModel.cueOnProgramRefusal, "\(asset): said on the media status line")
        }
        expectEqual(AppModel.cueOnProgramRefusal,
                    "The scene in Preview is on Program. Duplicate this scene or cue another to Preview first.",
                    "the sentence names the way out on a one-scene show too")
    }

    @MainActor
    private static func testMediaCueRefusedDuringTake() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)                    // Preview s1, Program s2
        model.selectedAssetId = "logo"
        expect(model.canCueSelectedMedia, "precondition: the cue is allowed before the Take")
        let box = holdTake(model, core)                       // locally: Program s1, Preview s2 (the rollback's Program)
        model.mediaStatus = ""
        expectEqual(model.cueRefusalReason, AppModel.takeRunning, "dimmed while the Take runs")
        expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "media cue under a Take") {
            expectEqual(model.cueSelectedInPreview(), AppModel.takeRunning, "refused at the click")
        }
        expectEqual(model.mediaStatus, AppModel.takeRunning, "said on the media status line")
        releaseTake(core, box)
        expect(model.cueRefusalReason != AppModel.takeRunning, "the reason clears when the Take finishes")
    }

    @MainActor
    private static func testMediaCueStillWorksOffProgram() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)                    // Preview s1 != Program s2
        model.selectedAssetId = "logo"
        let before = cueProgramState(model), sentBefore = sceneSyncsSent(core.bodies)
        expect(model.cueRefusalReason == nil, "allowed")
        expectEqual(model.cueSelectedInPreview(), "Logo cued in Preview; Take to show it on Program", "cued")
        expectEqual(model.scenes[0].layers.last?.mediaAssetId, "logo", "the layer landed on the Preview scene")
        expectEqual(programPayload(model), before.programPayload, "the whole Program payload is byte-identical")
        expectEqual(model.scenes[1].layers, before.layers[1], "the Program scene is untouched")
        spin(until: { sceneSyncsSent(core.bodies) > sentBefore }, limit: 2)
        expectEqual(sceneSyncsSent(core.bodies), sentBefore + 1, "one scene sync reached the core")
    }

    // ── control API: scene.cueWithRoutes / scene.route.set ──────────────────

    @MainActor
    private static func testRoutesCueRefusedOnProgramScene() {
        let core = FakeTakeCore()
        let model = routesProgramModel(core)                  // Program s2 ("two-up" preset), Preview s1
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let expected = ControlInvokeResult.fail(AppModelControlSurface.cueOnProgramRefusal("s2"))
        let calls: [(String, [Any?])] = [
            ("scene.cueWithRoutes", ["s2", #"{"s2-layer-0":3}"#]),
            ("scene.cueWithRoutes", ["s2", #"{"s2-layer-1":null}"#]),
            ("scene.route.set", ["s2", "s2-layer-0", 3]),
        ]
        for (action, args) in calls {
            expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "\(action) \(args)") {
                expectEqual(invoke(surface, action, args), expected, "\(action) \(args): a refusal result")
            }
        }
        model.previewSceneId = "s2"                           // Preview == Program: the same refusal
        expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "Preview == Program") {
            expectEqual(invoke(surface, "scene.route.set", ["s2", "s2-layer-0", 3]), expected, "Preview == Program: refused")
        }
        expectEqual(invoke(surface, "scene.route.set", ["s2", "nope", 3]), .fail("Unknown route 'nope' on scene 's2'."),
                    "validation runs before the on-air refusal")
    }

    @MainActor
    private static func testRoutesCueRefusedDuringTake() {
        let core = FakeTakeCore()
        let model = routesProgramModel(core)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let box = holdTake(model, core)                       // locally: Program s1, Preview s2
        // Off-air "two-up", the rollback's Program s2 and the attempted Program s1: all refused while it runs.
        let calls: [(String, [Any?])] = [
            ("scene.route.set", ["two-up", "two-up-layer-0", 3]),
            ("scene.cueWithRoutes", ["s2", #"{"s2-layer-0":3}"#]),
            ("scene.cueWithRoutes", ["s1", #"{"s1-layer-0":4}"#]),
        ]
        for (action, args) in calls {
            expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "\(action) \(args)") {
                expectEqual(invoke(surface, action, args), .fail(AppModel.takeRunning), "\(action) \(args): refused during the Take")
            }
        }
        releaseTake(core, box)
    }

    @MainActor
    private static func testRoutesCueStillWorksOffProgram() {
        let core = FakeTakeCore()
        let model = routesProgramModel(core)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let before = cueProgramState(model), sentBefore = sceneSyncsSent(core.bodies)
        expectEqual(invoke(surface, "scene.route.set", ["two-up", "two-up-layer-0", 3]), .appliedPreview("two-up"), "applied")
        expectEqual(model.previewSceneId, "two-up", "Preview is the scene")
        expectEqual(model.scenes.first { $0.id == "two-up" }?.layers.first?.slotId, 3, "the off-air layer was written")
        expectEqual(programPayload(model), before.programPayload, "the whole Program payload is byte-identical")
        spin(until: { sceneSyncsSent(core.bodies) > sentBefore }, limit: 2)
        expectEqual(sceneSyncsSent(core.bodies), sentBefore + 1, "one scene sync reached the core")
    }

    @MainActor
    private static func testApplyPreviewRoutesRefusesProgramScene() {
        // The mutator itself refuses, so no future caller can skip the guard.
        let core = FakeTakeCore()
        let model = routesProgramModel(core)
        expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "applyPreviewRoutes(s2)") {
            expect(!model.applyPreviewRoutes(sceneId: "s2", routes: SceneRouteMap([("s2-layer-0", 3)])), "Program scene: false")
        }
    }

    // ── Volt cue (media.rundown.preview) ────────────────────────────────────

    @MainActor
    private static func testVoltCueRefusedDuringTake() {
        let (model, core) = voltModel()                       // Program s2, Preview s1 (L1, L2, invisible L3)
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]] as JSONObject)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let volt = ControlInvokeResult.fail("The clip scene must be off Program before cueing another clip.")
        expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "Volt on Program") {
            expectEqual(invoke(surface, "media.rundown.preview", ["clip-1", "s2", ""]), volt, "the Program scene: Windows' text")
        }
        let box = holdTake(model, core)                       // locally: Program s1, Preview s2
        model.scenes[2].layers = [SceneLayer(id: "L9", slotId: 4)]   // off-air s3 with one eligible layer
        expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "Volt under a Take") {
            expectEqual(invoke(surface, "media.rundown.preview", ["clip-1", "s3", "L9"]), volt, "an off-air scene under a Take")
        }
        releaseTake(core, box)
        expectEqual(invoke(surface, "media.rundown.preview", ["clip-1", "s3", "L9"]), .appliedPreview("s3"),
                    "after the Take the same cue lands")
    }

    // ── SuperSource background picker ───────────────────────────────────────

    @MainActor
    private static func testBackgroundPickerNeverFallsBackToProgram() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)                    // Program s2 (no background), Preview s1
        let cases: [(String, String, String)] = [             // (Preview, label, reason)
            ("s2", "Preview == Program", AppModel.cueOnProgramRefusal),
            ("", "Preview empty", AppModel.noPreviewSceneMessage),
            ("mv-solo-a", "a multiview solo in Preview", AppModel.noPreviewSceneMessage),
        ]
        for (preview, label, reason) in cases {
            model.previewSceneId = preview
            model.studioCommandStatus = ""
            expect(model.previewBackgroundSceneId == nil, "\(label): no scene to write (never the Program scene)")
            expectEqual(model.previewBackgroundRefusal, reason, "\(label): the picker is dimmed with the reason")
            expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, label) {
                expectEqual(model.setPreviewBackground(assetId: pickerBackground), reason, "\(label): re-checked at the click")
            }
            expectEqual(model.studioCommandStatus, reason, "\(label): said on the Studio status line")
        }
    }

    @MainActor
    private static func testBackgroundPickerRefusedDuringTake() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)
        let box = holdTake(model, core)                       // locally: Program s1, Preview s2 (the rollback's Program)
        expectEqual(model.previewBackgroundRefusal, AppModel.takeRunning, "dimmed while the Take runs")
        expectRefusedChangesNothing(model, sent: { sceneSyncsSent(core.bodies) }, "picker under a Take") {
            expectEqual(model.setPreviewBackground(assetId: pickerBackground), AppModel.takeRunning, "refused at the click")
        }
        releaseTake(core, box)
    }

    @MainActor
    private static func testBackgroundPickerStillWorksOffProgram() {
        let core = FakeTakeCore()
        let model = cueProgramModel(core)                    // Preview s1, Program s2
        let before = cueProgramState(model), sentBefore = sceneSyncsSent(core.bodies)
        expectEqual(model.previewBackgroundSceneId, "s1", "the picker edits the Preview scene")
        expect(model.previewBackgroundRefusal == nil, "allowed")
        expect(model.setPreviewBackground(assetId: pickerBackground) == nil, "set")
        expectEqual(model.scenes[0].backgroundAssetId, pickerBackground, "on the Preview scene")
        expectEqual(programPayload(model), before.programPayload, "the whole Program payload is byte-identical")
        spin(until: { sceneSyncsSent(core.bodies) > sentBefore }, limit: 2)
        expectEqual(sceneSyncsSent(core.bodies), sentBefore + 1, "one scene sync reached the core")
    }

    // ── a Shot Layout Take awaiting confirmation ────────────────────────────

    /// guardedTakeApp (Program s2, Preview s1, a prepared layout for s1) plus cueModel's bin, a staged Volt clip
    /// and an off-air s3 layer for it; the Take is sent and left awaiting confirmation (warming every round).
    @MainActor
    static func pendingLayoutTakeApp() -> (AppModel, GuardedTakeCore, programBeforeTake: String) {
        let (model, core) = guardedTakeApp(script: ["warming"])
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
        stageVoltFile("clip-1.mp4")
        model.refreshMediaBin()
        model.mediaAssets += cueModel().mediaAssets.filter { asset in !model.mediaAssets.contains { $0.id == asset.id } }
        if let index = model.scenes.firstIndex(where: { $0.id == "s3" }) { model.scenes[index].layers = [SceneLayer(id: "L9", slotId: 4)] }
        model.selectedAssetId = "logo"
        model.assignSlot(5, kind: "zoom", sourceId: "105", name: "Guest five")   // a tile-click / Send to Preview source
        // The setup above re-read a snapshot: restore the core's Preview and re-stamp the prepared layout so the
        // guard still matches (the same values guardedTakeApp used).
        model.lastSnapshot = ["sceneId": "s2", "previewScene": ["sceneId": "s1", "revision": 7]]
        if let prepared = model.graphics.playout.preparedLayout {
            model.graphics.playout.preparedLayout = GraphicsPreparedLayout(
                layout: prepared.layout, coreEpoch: prepared.coreEpoch, attemptId: prepared.attemptId,
                cues: prepared.cues, previewStamp: model.layoutPreviewStamp())
        }
        let programBeforeTake = programPayload(model)
        let waiting = "Shot Layout Take is awaiting confirmation. Retry Take to check the same operation."
        expectEqual(runTake(model).result, .failed(waiting), "precondition: the layout Take awaits confirmation")
        expect(model.pendingGuardedTake != nil && !model.takeInFlight, "precondition: pending, not in flight")
        expectEqual(model.previewSceneId, "s2", "precondition: the old Program (still on air) is now in Preview")
        return (model, core, programBeforeTake)
    }

    @MainActor
    private static func testPendingLayoutTakeRefusesEveryCueThenRefused() {
        let (model, core, programBeforeTake) = pendingLayoutTakeApp()
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let busy = AppModel.takeAwaitingConfirmation
        let sent = { sceneSyncsSent(core.bodies.filter(GuardedTakeCore.isOrdinarySync)) }
        expectEqual(model.cueRefusalReason, busy, "media cue dimmed with the reason")
        expectEqual(model.previewBackgroundRefusal, busy, "background picker dimmed with the reason")
        expectRefusedChangesNothing(model, sent: sent, "media cue, pending") {
            expectEqual(model.cueSelectedInPreview(), busy, "media cue refused")
        }
        expectRefusedChangesNothing(model, sent: sent, "background, pending") {
            expectEqual(model.setPreviewBackground(assetId: pickerBackground), busy, "background refused")
        }
        for (action, args) in [("scene.cueWithRoutes", ["s2", #"{"s2-layer-0":3}"#]), ("scene.route.set", ["s3", "L9", 5])] as [(String, [Any?])] {
            expectRefusedChangesNothing(model, sent: sent, "\(action), pending") {
                expectEqual(invoke(surface, action, args), .fail(busy), "\(action) refused")
            }
        }
        expectRefusedChangesNothing(model, sent: sent, "Volt, pending") {
            expectEqual(invoke(surface, "media.rundown.preview", ["clip-1", "s3", "L9"]),
                        .fail("The clip scene must be off Program before cueing another clip."), "Volt refused (Windows VoltClipTakeBusy)")
        }
        expectRefusedChangesNothing(model, sent: sent, "share cue, pending") {
            expectEqual(model.cueScreenShareScene(promisedSceneId: "s3"), busy, "share cue refused through the same predicate")
        }
        // Check Take: the core refuses. The rollback puts s2 back on Program exactly as it was before the Take.
        core.script = ["refused:layout-scene-changed", "none"]
        expectEqual(runTake(model).result, .failed("Shot Layout Take refused. layout-scene-changed"), "refused")
        expectEqual(model.programSceneId, "s2", "rolled back")
        expectEqual(programPayload(model), programBeforeTake, "Program's whole payload is byte-identical to before the Take")
        spin(until: { !core.bodies.filter(GuardedTakeCore.isOrdinarySync).isEmpty }, limit: 2)
        let held = core.bodies.filter(GuardedTakeCore.isOrdinarySync).last?["commands"] as? [JSONObject] ?? []
        expectEqual(programWireOf(held), programBeforeTake, "and so is what the held sync sent")
    }

    @MainActor
    private static func testPendingLayoutTakeConfirmedCuesAgain() {
        let (model, core, _) = pendingLayoutTakeApp()
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        core.script = ["committed"]
        expectEqual(runTake(model).result, .success, "Check Take: confirmed")
        expect(model.pendingGuardedTake == nil, "no longer pending")
        expectEqual(model.programSceneId, "s1", "s1 is on Program")
        let before = programPayload(model)
        expect(model.cueRefusalReason == nil, "the media cue is allowed again on the off-air Preview (s2)")
        expectEqual(model.cueSelectedInPreview(), "Logo cued in Preview; Take to show it on Program", "cued")
        expectEqual(invoke(surface, "scene.route.set", ["s3", "L9", 5]), .appliedPreview("s3"), "remote cue works again")
        expectEqual(programPayload(model), before, "Program untouched by both cues")
    }

    // ── round 2: the class, closed at its choke points ──────────────────────

    @MainActor
    private static func testEditTargetClosedWhileTakeBusy() {
        // In flight (FakeTakeCore held) and awaiting confirmation (a pending layout Take).
        let core = FakeTakeCore()
        let inFlight = cueProgramModel(core)                  // Preview s1, Program s2
        inFlight.selectedTab = .studio
        let box = holdTake(inFlight, core)                     // locally: Program s1, Preview s2
        let (pending, pendingCore, _) = pendingLayoutTakeApp()
        let runs: [(String, AppModel, String, () -> Int)] = [
            ("in flight", inFlight, AppModel.takeRunning, { sceneSyncsSent(core.bodies) }),
            ("awaiting confirmation", pending, AppModel.takeAwaitingConfirmation,
             { sceneSyncsSent(pendingCore.bodies.filter(GuardedTakeCore.isOrdinarySync)) }),
        ]
        for (label, model, busy, sent) in runs {
            let preview = model.previewSceneId                 // the old Program, still on air in the core
            expect(model.sceneEditTargetId == nil, "\(label): no edit target")
            expectEqual(model.sceneEditTargetRefusal, busy, "\(label): the editors say why")
            expectEqual(MonitorMenu.layoutEditReason(model, window: "main"), busy, "\(label): Edit layout dimmed with the reason")
            let edits: [(String, () -> Void)] = [
                ("Edit layout", { model.toggleStudioLayoutEditing() }),
                ("add layer", { model.addLayer(to: preview) }),
                ("update layer", { model.ensureLayers(for: preview); model.updateLayer(sceneId: preview, layerId: "\(preview)-layer-0") { $0.x = 0.4 } }),
                ("move layer", { model.moveLayer(sceneId: preview, layerId: "\(preview)-layer-0", forward: true) }),
                ("remove layer", { model.removeLayer(sceneId: preview, layerId: "\(preview)-layer-0") }),
                ("reset layers", { model.resetLayers(for: preview) }),
                ("overlay", { _ = model.addOverlayLayer(placement: "top-right", source: .activeSpeaker) }),
                ("remove source", { _ = model.removeSourceFromScene(sceneId: preview, layerIndex: 0) }),
                ("background", { model.setSceneBackground(sceneId: preview, assetId: pickerBackground) }),
                ("Tiles", { _ = try? model.updateTiles { $0.autoFill.toggle() } }),
            ]
            for (name, edit) in edits {
                model.studioCommandStatus = ""
                expectRefusedChangesNothing(model, sent: sent, "\(label): \(name)") { edit() }
                // ensureLayers is silent; Remove from scene returns its sentence to the menu that shows it (checked below).
                if name != "update layer" && name != "remove source" {
                    expect(model.studioCommandStatus == busy || model.studioCommandStatus == SourceMenu.sceneOnProgramReason,
                           "\(label): \(name) says why (\(model.studioCommandStatus))")
                }
            }
            expect(!model.studioLayoutEditing, "\(label): the layout editor did not open")
            expectEqual(model.removeSourceFromScene(sceneId: preview, layerIndex: 0),
                        busy == AppModel.takeRunning ? AppModel.takeRunningRemoveRefusal : busy, "\(label): Remove from scene sentence")
        }
        releaseTake(core, box)
        expect(inFlight.sceneEditTargetId != nil, "the edit target returns when the Take finishes")
    }

    @MainActor
    private static func testSceneListWhileLayoutTakeAwaits() {
        let (model, core, _) = pendingLayoutTakeApp()          // Program s1 (attempted), Preview s2 (still on air)
        let sent = { sceneSyncsSent(core.bodies.filter(GuardedTakeCore.isOrdinarySync)) }
        let busy = AppModel.takeAwaitingConfirmation
        expectEqual(model.sceneRemovalRefusal("s2"), busy, "removing the Preview scene: refused")
        expectEqual(model.sceneRemovalRefusal("s3"), busy, "removing an off-air scene: refused (it changes the rollback's scene list)")
        expectRefusedChangesNothing(model, sent: sent, "delete") { expectEqual(model.deleteScene("s2"), busy, "delete refused") }
        // Rename is metadata only: never synced, never compared by the rollback. It still works.
        expect(model.renameScene("s3", to: "Closing two") == nil, "rename still works")
        // Restore starters only inserts missing scenes: neither bus, nor the rollback's scene ids, move.
        let program = model.programSceneId, preview = model.previewSceneId
        model.restoreStarterScenes()
        expectEqual([model.programSceneId, model.previewSceneId], [program, preview], "restore leaves both buses")
        // Take this scene: refused with the busy sentence, nothing cued.
        let box = Box<String?>()
        Task { @MainActor in box.value = .some(await model.takeScene("s3")) }
        spin(until: { box.value != nil }, limit: 3)
        expectEqual(box.value ?? nil, busy, "Take this scene: refused")
        expectEqual(model.previewSceneId, preview, "nothing was cued")
    }

    @MainActor
    private static func testMenusDimWhileTakeBusy() {
        let (model, _, _) = pendingLayoutTakeApp()
        let busy = AppModel.takeAwaitingConfirmation
        model.roster = [RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)]
        model.scenes[2].layers = [SceneLayer(id: "s3-share", target: .screenShare)]
        let strip = MenuBarModel.shareStripItem(model)
        expect(strip?.enabled == false, "the share strip is dimmed while a Take is busy")
        expectEqual(strip?.reason, busy, "with the reason")
        expectEqual(MenuBarModel.screenShareCue(model).last?.reason, busy, "Scene > Cue screen share scene too")
        let sceneItems = SceneMenu.items(SceneMenu.context(model, sceneId: "s3"))
        for title in ["Cue to Preview", "Take", "Edit scene…", "Duplicate"] {
            let item = sceneItems.first { $0.title == title }
            expect(item?.enabled == false && item?.reason == busy, "rail menu \(title): dimmed with the reason")
        }
        let slot = model.slots.first { $0.id == 5 }!
        let sourceItems = SourceMenu.items(SourceMenu.context(model, slot: slot, sceneId: "s2", layerIndex: 0))
        expect(sourceItems.first { $0.title == "Send to Preview" }?.reason == busy, "Send to Preview: dimmed with the reason")
        expect(sourceItems.first { $0.title == "Remove from scene…" }?.reason == busy, "Remove from scene…: dimmed with the reason")
    }

    /// Whatever is attempted while a layout Take awaits confirmation, a refused Take ends with Program's whole
    /// payload identical to before the Take, locally and in the held sync the core receives.
    @MainActor
    private static func testRefusedPendingTakeNeverReachesAir() {
        typealias Attempt = (AppModel, AppModelControlSurface) -> Void
        let attempts: [(String, Attempt)] = [
            ("rail click / Edit… cue", { m, _ in m.selectPreviewScene("s3"); m.cueScene("s3") }),
            ("menu Cue to Preview", { m, _ in m.dispatchMenu(.sceneCue("s3"), window: "main") }),
            ("multiview tile click", { m, _ in m.previewMultiviewSlot(5) }),
            ("menu Send to Preview", { m, _ in m.dispatchMenu(.sourcePreview(slot: 5, sourceKey: m.slots.first { $0.id == 5 }?.sourceKey ?? ""), window: "main") }),
            ("control scene.select", { m, s in _ = invoke(s, "scene.select", ["s3"]) }),
            ("control scene.cueWithRoutes", { m, s in _ = invoke(s, "scene.cueWithRoutes", ["s3", #"{"L9":2}"#]) }),
            ("control scene.route.set (Preview)", { m, s in _ = invoke(s, "scene.route.set", ["s2", "s2-layer-0", 2]) }),
            ("Volt cue", { m, s in _ = invoke(s, "media.rundown.preview", ["clip-1", "s3", "L9"]) }),
            ("automation (Magic Scene / auto-direct)", { m, _ in m.selectPreviewScene("s3", automation: true) }),
            ("Shot Layout scene select", { m, _ in _ = m.graphics.selectPreviewScene("s3") }),
            ("menu Take this scene", { m, _ in
                let box = Box<String?>(); Task { @MainActor in box.value = .some(await m.takeScene("s3")) }
                spin(until: { box.value != nil }, limit: 3) }),
            ("duplicate", { m, _ in m.duplicateScene("s3"); m.dispatchMenu(.sceneDuplicate("s3"), window: "main") }),
            ("new scene", { m, _ in m.newScene(layout: "pip") }),
            ("new Tiles scene", { m, _ in m.newTilesScene() }),
            ("delete the Preview scene", { m, _ in _ = m.deleteScene("s2") }),
            ("media cue", { m, _ in m.cueSelectedInPreview() }),
            ("background picker", { m, _ in m.setPreviewBackground(assetId: pickerBackground) }),
            ("layer edits on the captured Preview", { m, _ in
                m.addLayer(to: "s2"); m.resetLayers(for: "s2"); m.setSceneBackground(sceneId: "s2", assetId: pickerBackground)
                _ = m.removeSourceFromScene(sceneId: "s2", layerIndex: 0) }),
            ("share cue", { m, _ in m.cueScreenShareScene(promisedSceneId: "s3") }),
        ]
        for (label, attempt) in attempts {
            let (model, core, programBeforeTake) = pendingLayoutTakeApp()
            let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
            let previewBefore = model.previewSceneId
            attempt(model, surface)
            for _ in 0..<10 { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
            expectEqual(model.previewSceneId, previewBefore, "\(label): Preview held while the Take awaits confirmation")
            core.script = ["refused:layout-scene-changed", "none"]
            _ = runTake(model)                                  // Check Take: the core refuses
            expectEqual(model.programSceneId, "s2", "\(label): the refused Take rolled back")
            expectEqual(programPayload(model), programBeforeTake, "\(label): Program's whole payload is as before the Take")
            spin(until: { !core.bodies.filter(GuardedTakeCore.isOrdinarySync).isEmpty }, limit: 2)
            let held = core.bodies.filter(GuardedTakeCore.isOrdinarySync).last?["commands"] as? [JSONObject] ?? []
            expectEqual(programWireOf(held), programBeforeTake, "\(label): and so is what the core received")
        }
    }

    @MainActor
    private static func testPreviewMovesStillWorkWhenNotBusy() {
        // Off a busy Take nothing above is held (the confirmed case is in pending-layout-take-confirmed-cues-again).
        let core = FakeTakeCore()
        let model = cueProgramModel(core)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        expect(model.previewMoveRefusal == nil && model.takeBusyRefusal == nil, "not busy")
        expectEqual(invoke(surface, "scene.select", ["s3"]), .appliedPreview("s3"), "scene.select")
        model.dispatchMenu(.sceneCue("s1"), window: "main")
        expectEqual(model.previewSceneId, "s1", "menu cue")
        model.newScene(layout: "pip")
        expect(model.previewSceneId.hasPrefix("scene-"), "new scene cued")
        expect(model.sceneEditTargetId != nil, "the edit target is open")
        expect(model.deleteScene(model.previewSceneId) == nil, "delete works")
    }
}
