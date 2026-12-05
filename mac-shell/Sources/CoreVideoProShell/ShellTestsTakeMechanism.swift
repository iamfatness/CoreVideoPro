// #1341 round 3: the class closed at the MECHANISM, not caller by caller.
//
// The rule: a cue never changes Program; only a Take does; a Take the core refused or that failed must never end
// up on air. The mechanism (AppModel.rollBackTake, pushScenes, takeEnded): a failed, refused or abandoned Take
// ALWAYS restores the Program pointer and the pre-Take Program scene; only the operator's newer Preview choice and
// newer media selection survive; every scene sync is held while a Take is busy, so no sync can carry the attempted
// scene as Program. These tests prove it as an invariant over both Take kinds x every failure mode x every action
// kind attempted meanwhile, with the action kinds built from the exhaustive lists (MenuAction, the control
// dispatcher's supported ids): a new action does not compile, or fails the test, until it is classified here.

import Combine
import Foundation

extension ShellTests {
    @MainActor
    static var takeMechanismCases: [(String, () -> Void)] {
        [
            ("take-mechanism/a-failed-ordinary-take-never-reaches-air", testFailedOrdinaryTakeNeverReachesAir),
            ("take-mechanism/a-failed-layout-take-never-reaches-air", testFailedLayoutTakeNeverReachesAir),
            ("take-mechanism/every-action-is-classified", testEveryActionIsClassified),
            ("take-mechanism/scene-syncs-are-held-for-any-busy-take", testSceneSyncsHeldForAnyBusyTake),
            ("take-mechanism/preview-is-held-for-the-whole-layout-take", testPreviewHeldForWholeLayoutTake),
            ("take-mechanism/a-one-up-recued-mid-take-is-moved-not-put-on-air", testOneUpRecuedMidTake),
            ("take-mechanism/abandon-take", testAbandonTake),
            ("take-mechanism/editors-stay-open-and-lock", testEditorsStayOpenAndLock),
            ("take-mechanism/no-dimming-for-a-take-shorter-than-the-threshold", testNoDimmingForAShortTake),
            ("take-mechanism/the-lock-sentence-clears-when-the-take-ends", testLockSentenceClears),
            ("take-mechanism/every-scene-write-goes-through-the-guard", testEverySceneWriteIsGuarded),
            ("take-mechanism/remote-cues-wait-out-an-ordinary-take", testRemoteCuesWaitOutAnOrdinaryTake),
            ("take-mechanism/remote-cues-refuse-a-pending-layout-take", testRemoteCuesRefusePendingLayoutTake),
            ("take-mechanism/volt-take-answers-the-busy-reason", testVoltTakeAnswersBusyReason),
            ("take-mechanism/an-unknown-outcome-is-asked-never-guessed", testUnknownOutcomeIsAskedNeverGuessed),
            ("take-mechanism/restart-ignores-a-suspended-outcome-answer", testRestartIgnoresSuspendedOutcomeAnswer),
            ("take-mechanism/reconnect-sync-precedes-the-replacement-take", testReconnectSyncPrecedesReplacementTake),
            ("take-mechanism/queued-abandon-keeps-the-confirmed-id", testQueuedAbandonKeepsConfirmedId),
            ("take-mechanism/empty-layout-snapshot-is-inconclusive", testEmptyLayoutSnapshotIsInconclusive),
            ("take-mechanism/sources-assignment-is-held-only-for-scene-output", testUnconfirmedTakeShowsHeldAssignment),
            ("take-mechanism/remote-calls-keep-their-arrival-order", testRemoteCallsKeepArrivalOrder),
            ("take-mechanism/volt-cue-answers-the-busy-reason", testVoltCueAnswersBusyReason),
            ("take-mechanism/abandon-take-asks-first", testAbandonTakeAsksFirst),
        ]
    }

    // ── fixtures ─────────────────────────────────────────────────────────────

    /// A core whose answer to the TAKE batch is scripted (held, then an error of the test's choosing); every other
    /// request succeeds, so the reconcile sync after a failed Take is seen as the core would see it.
    final class FailingTakeCore: @unchecked Sendable {
        private let lock = NSLock()
        private var _bodies: [[String: Any]] = []
        private var _hold = false, _applyThenFail = false, _silent = false, _dead = false, _diesWithTake = false
        private var _takeError: Error?
        private var _program = ""
        private func get<T>(_ read: () -> T) -> T { lock.lock(); defer { lock.unlock() }; return read() }
        var bodies: [[String: Any]] { lock.lock(); defer { lock.unlock() }; return _bodies }
        var hold: Bool { get { get { _hold } } set { lock.lock(); _hold = newValue; lock.unlock() } }
        var takeError: Error? { get { get { _takeError } } set { lock.lock(); _takeError = newValue; lock.unlock() } }
        /// The Take batch is APPLIED, then its reply is lost (the request still fails with `takeError`).
        var applyThenFail: Bool { get { get { _applyThenFail } } set { lock.lock(); _applyThenFail = newValue; lock.unlock() } }
        /// A stalled core: every later request (a probe, a plain sync) times out unanswered and unapplied.
        var silent: Bool { get { get { _silent } } set { lock.lock(); _silent = newValue; lock.unlock() } }
        /// The process is gone: nothing can be written.
        var dead: Bool { get { get { _dead } } set { lock.lock(); _dead = newValue; lock.unlock() } }
        /// The core exits while the Take is out.
        var diesWithTake: Bool { get { get { _diesWithTake } } set { lock.lock(); _diesWithTake = newValue; lock.unlock() } }
        /// The scene the core itself has on Program: what it last APPLIED (also set by the test for a late apply).
        var program: String { get { get { _program } } set { lock.lock(); _program = newValue; lock.unlock() } }
        func reset() { lock.lock(); _bodies = []; lock.unlock() }

        static func isTake(_ body: [String: Any]) -> Bool {
            ((body["commands"] as? [[String: Any]]) ?? []).contains { $0["type"] as? String == "begin-take-transition" }
        }
        private func apply(_ body: [String: Any]) {
            let graph = ((body["commands"] as? [[String: Any]]) ?? []).first { $0["type"] as? String == "load-scene-graph" }
            if let scene = graph?["sceneId"] as? String { program = scene }
        }

        func handle(_ body: [String: Any]) async throws -> [String: Any] {
            lock.lock(); _bodies.append(body); lock.unlock()
            if dead { throw BridgeError.notRunning }
            guard Self.isTake(body) else {
                if silent { throw BridgeError.timeout }
                apply(body)
                return ["ok": true, "snapshot": ["sceneId": program]]
            }
            while hold { try? await Task.sleep(nanoseconds: 2_000_000) }
            if applyThenFail { apply(body) }
            if diesWithTake { dead = true }
            if let takeError { throw takeError }
            apply(body)
            return ["ok": true, "snapshot": ["sceneId": program]]
        }

        /// Every scene graph the core was sent OUTSIDE a Take batch: what a plain sync would put on Program.
        var plainProgramGraphs: [String] {
            bodies.filter { !Self.isTake($0) }.compactMap { body in
                let graphs = ((body["commands"] as? [[String: Any]]) ?? []).filter { $0["type"] as? String == "load-scene-graph" }
                return graphs.isEmpty ? nil : ShellTests.wire(graphs)
            }
        }
    }

    static func wire(_ commands: [[String: Any]]) -> String {
        guard let data = try? JSONSerialization.data(withJSONObject: commands, options: [.sortedKeys]) else { return "<unserialisable>" }
        return String(decoding: data, as: UTF8.self)
    }

    /// The Program scene graph the shell would sync (`load-scene-graph`: scene id, routes incl. overlays,
    /// background, Tiles), byte for byte.
    @MainActor
    static func programGraph(_ model: AppModel) -> String {
        wire(model.sceneSyncCommandsForTests().filter { $0["type"] as? String == "load-scene-graph" })
    }

    /// cueModel (Program s2 "Panel" two-up preset, Preview s1 "Intro" with a slot layer and a background, off-air
    /// s3 with layer L9) plus a staged Volt clip, a source on Input 5, clip playback, instant debounce timers.
    @MainActor
    static func mechanismModel(_ core: FailingTakeCore) -> AppModel {
        let model = cueModel()
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
        stageVoltFile("clip-1.mp4")
        model.refreshMediaBin()
        model.mediaAssets += cueModel().mediaAssets.filter { asset in !model.mediaAssets.contains { $0.id == asset.id } }
        if let index = model.scenes.firstIndex(where: { $0.id == "s3" }) { model.scenes[index].layers = [SceneLayer(id: "L9", slotId: 4)] }
        model.selectedAssetId = "logo"
        model.assignSlot(5, kind: "zoom", sourceId: "105", name: "Guest five")
        // The guest on Input 5 is in the meeting, so a slot-health pass (any bin refresh runs one) changes nothing.
        model.roster = [RosterParticipant.forTests(id: "105", name: "Guest five")]
        model.timerSleepForTesting = { _ in }
        model.quitRequestForTesting = { body, _ in try await core.handle(body) }
        model.status = .connected(renderer: "test")
        settle()
        core.reset()
        core.program = model.programSceneId
        return model
    }

    static func settle(_ turns: Int = 6) { for _ in 0..<turns { RunLoop.main.run(until: Date().addingTimeInterval(0.005)) } }

    // ── the actions attempted while a Take is busy ───────────────────────────

    /// What an attempt leaves for the test to wait for (a remote call that waits out the Take, a menu Take's Task)
    /// and what it legitimately changed besides Preview.
    @MainActor
    final class Meanwhile {
        var waits: [() -> Bool] = []
        /// The operator picked another media asset: the newer selection survives a rollback by design.
        var mediaSelectionChanged = false
        var results: [String: ControlInvokeResult] = [:]

        /// Fires a control call WITHOUT waiting (a cue behind an ordinary Take waits for the Take to end).
        func fire(_ surface: AppModelControlSurface, _ id: String, _ args: [Any?]) {
            let done = Box<Bool>()
            Task { @MainActor in
                self.results[id] = await surface.invoke(id, args)
                done.value = true
            }
            waits.append { done.value == true }
        }
    }

    struct Attempt {
        let label: String
        /// Where Preview ends after a failed ORDINARY Take when the attempt is a remote cue that lands behind it.
        var remotePreview: String? = nil
        let run: @MainActor (AppModel, AppModelControlSurface, Meanwhile) -> Void
    }

    /// How an action is treated by the invariant test. Every MenuAction case and every control action id has one.
    enum TakeInvariantClass: Equatable {
        /// Attempted while the Take is busy.
        case attempted
        /// Not attempted, with the reason: it writes neither a scene nor a bus pointer.
        case unrelated(String)
        /// Not attempted: it re-seats a LIVE source (a Show Input slot), which shows at once on whatever scene is on
        /// Program before, during and after a Take, by design. Not a scene or bus write; outside this invariant.
        case liveSource
    }

    /// THE classification of every MenuAction. Exhaustive, no `default:`: a new case does not compile until it is
    /// classified here (and given a successor in `menuActionAfter`, which is what puts it in the attempted list).
    static func takeInvariantClass(_ action: MenuAction) -> TakeInvariantClass {
        switch action {
        case .edit, .sceneCue, .sceneTake, .sceneRename, .sceneDuplicate, .sceneRemove, .shareCue, .sourcePreview,
             .sourceRemoveFromScene, .take, .editLayoutHere, .selectTab, .back, .multiviewLayout, .sourceRename:
            return .attempted
        case .sourceIso: return .unrelated("arms an ISO recording")
        case .sourceGrade: return .unrelated("opens the grade editor window")
        case .audioMute, .audioSolo, .audioRoute, .audioLipSync: return .unrelated("audio console only")
        case .fadeToBlack: return .unrelated("the core's blackout, not a scene or a bus")
        case .recording, .streaming: return .unrelated("an output, not a scene or a bus")
        case .openWindow: return .unrelated("opens a window")
        case .abandonTake: return .attempted
        }
    }

    /// One sample per MenuAction case, as a chain: nil -> the first, each case -> the next, the last -> nil.
    /// Exhaustive, no `default:`: a new case does not compile until it has an arm, and it joins the list when an
    /// existing arm returns it.
    static func menuActionAfter(_ action: MenuAction?, sourceKey: String) -> MenuAction? {
        guard let action else { return .edit(EditLink(kind: .scene, id: "s3")) }
        switch action {
        case .edit: return .sceneCue("s3")
        case .sceneCue: return .sceneTake("s3")
        case .sceneTake: return .sceneRename("s3")
        case .sceneRename: return .sceneDuplicate("s3")
        case .sceneDuplicate: return .sceneRemove("s2")
        case .sceneRemove: return .shareCue(sceneId: "s3")
        case .shareCue: return .sourcePreview(slot: 5, sourceKey: sourceKey)
        case .sourcePreview: return .sourceRename(slot: 5)
        case .sourceRename: return .sourceGrade(slot: 5)
        case .sourceGrade: return .sourceIso(slot: 5, sourceKey: sourceKey, on: true)
        case .sourceIso: return .sourceRemoveFromScene(sceneId: "s2", layerIndex: 0)
        case .sourceRemoveFromScene: return .audioMute("x", on: true)
        case .audioMute: return .audioSolo("x", on: true)
        case .audioSolo: return .audioRoute(channel: "x", bus: "y", on: true)
        case .audioRoute: return .audioLipSync("x")
        case .audioLipSync: return .take
        case .take: return .fadeToBlack
        case .fadeToBlack: return .editLayoutHere
        case .editLayoutHere: return .multiviewLayout("grid")
        case .multiviewLayout: return .selectTab(.scenes)
        case .selectTab: return .back
        case .back: return .recording(on: true)
        case .recording: return .streaming(on: true)
        case .streaming: return .openWindow("mixer")
        case .openWindow: return .abandonTake("not-the-waiting-take")
        case .abandonTake: return nil
        }
    }

    static func menuActionSamples(sourceKey: String) -> [MenuAction] {
        var out: [MenuAction] = []
        var next = menuActionAfter(nil, sourceKey: sourceKey)
        while let action = next, out.count < 200 { out.append(action); next = menuActionAfter(action, sourceKey: sourceKey) }
        return out
    }

    /// THE classification of every control action the dispatcher supports (`supportedActionIds`): the sample args
    /// it is attempted with, or why it is not attempted. `testEveryActionIsClassified` fails on an id without a row.
    static let controlActionClasses: [String: (TakeInvariantClass, [Any?])] = [
        "scene.select": (.attempted, ["s3"]),
        "scene.cueWithRoutes": (.attempted, ["s3", #"{"L9":2}"#]),
        "scene.route.set": (.attempted, ["s3", "L9", 2]),
        "scene.restoreStarters": (.attempted, []),
        "scene.list": (.attempted, []),
        "transport.take": (.attempted, []),
        "transport.transition.set": (.attempted, ["cut"]),
        "media.rundown.load": (.attempted, ["clip-1"]),
        "media.rundown.preview": (.attempted, ["clip-1", "s3", "L9"]),
        "media.rundown.take": (.attempted, ["clip-1", "s3", "L9"]),
        "input.assign": (.liveSource, []), "input.unassign": (.liveSource, []), "input.name": (.liveSource, []),
        "input.inShow.set": (.liveSource, []), "automation.autoAssignInputs.set": (.liveSource, []),
        "source.capture.online.set": (.liveSource, []), "source.dropout.set": (.liveSource, []),
        "transport.ftb.toggle": (.unrelated("the core's blackout"), []), "transport.ftb.set": (.unrelated("the core's blackout"), []),
        "transport.record.toggle": (.unrelated("output"), []), "transport.record.set": (.unrelated("output"), []),
        "transport.stream.toggle": (.unrelated("output"), []), "transport.stream.set": (.unrelated("output"), []),
        "transport.stream.rtmp.configure": (.unrelated("output"), []), "transport.stream.srt.configure": (.unrelated("output"), []),
        "transport.ndi.set": (.unrelated("output"), []), "transport.ndi.toggle": (.unrelated("output"), []),
        "transport.virtualcam.toggle": (.unrelated("output"), []), "transport.virtualcam.set": (.unrelated("output"), []),
        "transport.virtualcam.mirror.set": (.unrelated("output"), []), "transport.virtualcam.name.set": (.unrelated("output"), []),
        "transport.engine.toggle": (.unrelated("engine power"), []), "transport.engine.set": (.unrelated("engine power"), []),
        "zoom.join": (.unrelated("meeting session"), []), "zoom.leave": (.unrelated("meeting session"), []),
        "graphics.lowerThird.toggle": (.unrelated("graphics instance"), []), "graphics.lowerThird.set": (.unrelated("graphics instance"), []),
        "automation.captions.set": (.unrelated("captions"), []),
        "multiview.layout.set": (.unrelated("multiviewer"), []), "multiview.tileCount.set": (.unrelated("multiviewer"), []),
        "multiview.showLabels.set": (.unrelated("multiviewer"), []), "multiview.showTally.set": (.unrelated("multiviewer"), []),
        "multiview.showMeters.set": (.unrelated("multiviewer"), []), "multiview.showClock.set": (.unrelated("multiviewer"), []),
        "audio.mastering.set": (.unrelated("audio"), []), "audio.mastering.target": (.unrelated("audio"), []),
        "audio.vst.scan": (.unrelated("audio"), []), "audio.monitor.set": (.unrelated("audio"), []),
        "audio.monitor.volume": (.unrelated("audio"), []), "audio.route.set": (.unrelated("audio"), []),
        "audio.masterLimiter.set": (.unrelated("audio"), []), "audio.zoomMode.set": (.unrelated("audio"), []),
    ]

    /// Where Preview lands when a remote cue runs BEHIND a failed ordinary Take (Program is back on s2).
    static let remoteCuePreview: [String: String] = [
        "scene.select": "s3", "scene.cueWithRoutes": "s3", "scene.route.set": "s3", "media.rundown.preview": "s3",
    ]

    /// Every action kind: the MenuAction samples, the control actions, and the writers that are neither (model
    /// calls behind buttons, automation, the roster, share start/stop, a raw write that skips every guard).
    @MainActor
    static func takeInvariantAttempts(sourceKey: String) -> [Attempt] {
        var out: [Attempt] = []
        for action in menuActionSamples(sourceKey: sourceKey) where takeInvariantClass(action) == .attempted {
            out.append(Attempt(label: "menu \(action)") { model, _, _ in
                model.dispatchMenu(action, window: "main")   // a menu Take runs in a Task: the tests wait for it
            })
        }
        for (id, row) in controlActionClasses.sorted(by: { $0.key < $1.key }) where row.0 == .attempted {
            out.append(Attempt(label: "control \(id)", remotePreview: remoteCuePreview[id]) { _, surface, meanwhile in
                meanwhile.fire(surface, id, row.1)
                // media.rundown.load re-reads the bin from disk, which drops this fixture's in-memory assets
                // (the selection with them): the media-selection half of the payload is not compared for it.
                if id == "media.rundown.load" { meanwhile.mediaSelectionChanged = true }
            })
        }
        let direct: [(String, @MainActor (AppModel, Meanwhile) -> Void)] = [
            ("rail click", { m, _ in m.selectPreviewScene("s3") }),
            ("multiview tile click", { m, _ in m.previewMultiviewSlot(5) }),
            ("duplicate scene", { m, _ in m.duplicateScene("s3") }),
            ("new scene", { m, _ in m.newScene(layout: "pip") }),
            ("new Tiles scene", { m, _ in m.newTilesScene() }),
            ("edit Tiles", { m, _ in m.editTiles("s3") }),
            ("delete the scene in Preview", { m, _ in _ = m.deleteScene(m.previewSceneId) }),
            ("delete an off-air scene", { m, _ in _ = m.deleteScene("s3") }),
            ("rename the scene in Preview", { m, _ in _ = m.renameScene(m.previewSceneId, to: "Renamed mid-Take") }),
            ("restore starter scenes", { m, _ in m.restoreStarterScenes() }),
            ("media cue", { m, _ in m.cueSelectedInPreview() }),
            ("background picker", { m, _ in m.setPreviewBackground(assetId: pickerBackground) }),
            ("background by scene id (both buses)", { m, _ in
                m.setSceneBackground(sceneId: m.previewSceneId, assetId: pickerBackground)
                m.setSceneBackground(sceneId: m.programSceneId, assetId: pickerBackground) }),
            ("layer edits on both buses", { m, _ in
                for id in [m.previewSceneId, m.programSceneId] {
                    m.ensureLayers(for: id); m.addLayer(to: id); m.resetLayers(for: id)
                    m.updateLayer(sceneId: id, layerId: "\(id)-layer-0") { $0.x = 0.4 }
                    m.moveLayer(sceneId: id, layerId: "\(id)-layer-0", forward: true)
                    m.removeLayer(sceneId: id, layerId: "\(id)-layer-0")
                    _ = m.removeSourceFromScene(sceneId: id, layerIndex: 0)
                } }),
            ("Edit layout + Add overlay", { m, _ in
                m.toggleStudioLayoutEditing(); _ = m.addOverlayLayer(placement: "top-right", source: .activeSpeaker) }),
            ("Tiles settings", { m, _ in _ = try? m.updateTiles { $0.autoFill.toggle() } }),
            ("apply preview routes (the mutator itself)", { m, _ in
                _ = m.applyPreviewRoutes(sceneId: "s2", routes: SceneRouteMap([("s2-layer-0", 3)]))
                _ = m.applyPreviewRoutes(sceneId: "s3", routes: SceneRouteMap([("L9", 3)])) }),
            ("Volt retarget (the mutator itself)", { m, _ in m.retargetLayerToVoltClip(sceneId: m.previewSceneId, layerIndex: 0, clipId: "clip") }),
            ("share cue", { m, _ in m.cueScreenShareScene(promisedSceneId: "s3") }),
            ("Shot Layout scene select", { m, _ in _ = m.graphics.selectPreviewScene("s3") }),
            ("automation: auto-direct / Magic Scene cue", { m, _ in m.selectPreviewScene("s3", automation: true); m.runMagicScene() }),
            ("roster change", { m, _ in m.roster.append(RosterParticipant.forTests(id: "901", name: "Newcomer")); m.syncScenes() }),
            ("share start then stop", { m, _ in
                let guests = m.roster
                m.roster = guests + [RosterParticipant.forTests(id: "902", name: "Sharer", sharingScreen: true)]
                m.syncScenes()
                m.roster = guests + [RosterParticipant.forTests(id: "902", name: "Sharer")]
                m.syncScenes() }),
            ("a plain scene sync (any caller)", { m, _ in m.syncScenes() }),
            ("newer media selection", { m, meanwhile in m.selectMediaAsset("clip"); meanwhile.mediaSelectionChanged = true }),
            ("a raw scene write that skips every guard", { m, _ in
                // The pre-Take Program scene: after the swap it is the scene in Preview (or still Program).
                for id in ["s2"] {
                    if let index = m.scenes.firstIndex(where: { $0.id == id }) {
                        m.scenes[index].layers = [SceneLayer(id: "rogue", slotId: 9)]
                        m.scenes[index].backgroundAssetId = pickerBackground
                    }
                }
                m.scenes.removeAll { $0.id == "s2" } }),
        ]
        out += direct.map { label, run in Attempt(label: label) { model, _, meanwhile in run(model, meanwhile) } }
        return out
    }

    @MainActor
    private static func testEveryActionIsClassified() {
        let supported = AppModelControlSurface.supportedActionIds
        expectEqual(supported.subtracting(controlActionClasses.keys).sorted(), [],
                    "every control action the dispatcher supports is classified for the Take invariant")
        expectEqual(Set(controlActionClasses.keys).subtracting(supported).sorted(), [], "and no row names an action that is gone")
        let samples = menuActionSamples(sourceKey: "zoom:105")
        expectEqual(samples.count, 26, "one sample per MenuAction case (the chain reaches its end)")
        expectEqual(Set(samples.map { String(describing: $0).prefix { $0 != "(" } }).count, samples.count,
                    "each sample is a different case")
        let attempted = takeInvariantAttempts(sourceKey: "zoom:105")
        expect(attempted.count >= 50, "the invariant runs \(attempted.count) action kinds")
        // The writers the acceptance names, each present by label.
        for needed in ["menu sceneCue", "menu sourcePreview", "menu sceneDuplicate", "control scene.select", "control scene.cueWithRoutes",
                       "control scene.route.set", "control media.rundown.preview", "rail click", "multiview tile click", "new scene",
                       "automation", "roster change", "share start then stop", "a raw scene write"] {
            expect(attempted.contains { $0.label.hasPrefix(needed) }, "attempted: \(needed)")
        }
    }

    // ── the invariant, ordinary Take ─────────────────────────────────────────

    struct SyntheticCoreError: Error, LocalizedError { var errorDescription: String? { "synthetic core error" } }

    @MainActor
    private static func testFailedOrdinaryTakeNeverReachesAir() {
        // refused / error result, timeout, another error, and the core going away mid-Take (then a new generation).
        // "timeout" and "error" here are a core that did NOT apply the Take and still answers: asked, it says so.
        // The unknown outcomes (applied and reply lost, applied late, never answers) are the next test.
        let modes: [(String, Error, Bool)] = [
            ("refused", BridgeError.remote("native rejected scene"), false),
            ("timeout, not applied", BridgeError.timeout, false),
            ("error, not applied", SyntheticCoreError(), false),
            ("core respawn mid-Take", BridgeError.processExited, true),
        ]
        var runs = 0
        for (mode, error, respawn) in modes {
            let probe = mechanismModel(FailingTakeCore())
            let sourceKey = probe.slots.first { $0.id == 5 }?.sourceKey ?? ""
            for attempt in takeInvariantAttempts(sourceKey: sourceKey) {
                let core = FailingTakeCore()
                let model = mechanismModel(core)               // Program s2, Preview s1
                let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
                let label = "ordinary Take, \(mode), \(attempt.label)"
                let graphBefore = programGraph(model), payloadBefore = programPayload(model)
                core.hold = true
                core.takeError = error
                core.diesWithTake = respawn
                let box = runTake(model, wait: false)
                spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
                expectEqual(model.programSceneId, "s1", "\(label): precondition, the local buses swapped")
                let meanwhile = Meanwhile()
                attempt.run(model, surface, meanwhile)
                settle()
                let previewDuring = model.previewSceneId
                expectEqual(core.plainProgramGraphs, [], "\(label): no plain scene sync leaves while the Take is busy")
                core.hold = false
                spin(until: { box.result != nil }, limit: 3)
                spin(until: { meanwhile.waits.allSatisfy { $0() } && !model.takeInFlight }, limit: 3)
                if respawn {
                    // The core is gone and cannot be asked: the Take is UNCONFIRMED and busy, nothing is guessed.
                    expectEqual(box.result, .failed(AppModel.takeUnconfirmedStatus), "\(label): unconfirmed while the core is gone")
                    expectEqual(core.plainProgramGraphs, [], "\(label): and no scene sync was attempted meanwhile")
                    // The new core generation: its handshake resolves the Take and re-arms the scenes. The real
                    // handshake runs once (it starts the model's timers); the others run the two calls it makes.
                    core.dead = false; core.program = ""
                    if attempt.label == "rail click" { model.onConnected() }
                    else { model.resolveTakeAfterCoreRestart(); model.syncScenes() }
                } else {
                    guard case .failed(let text)? = box.result, text.hasPrefix("Take was not confirmed; previous local Program restored") else {
                        expect(false, "\(label): the Take failed with the restored sentence (\(String(describing: box.result)))")
                        continue
                    }
                }
                spin(until: { !core.plainProgramGraphs.isEmpty }, limit: 2)
                settle()
                // Program = the pre-Take Program, exactly.
                expectEqual(model.programSceneId, "s2", "\(label): Program is the pre-Take Program")
                expectEqual(programGraph(model), graphBefore, "\(label): Program's whole scene graph is identical to before the Take")
                if !meanwhile.mediaSelectionChanged {
                    expectEqual(programPayload(model), payloadBefore, "\(label): and so is the media selection it rides with")
                }
                // Preview = the operator's newer choice if they made one, else the pre-Take Preview.
                // (A remote cue behind a Take that ended unconfirmed is refused, so it moves nothing.)
                let expectedPreview = (respawn ? nil : attempt.remotePreview) ?? (previewDuring != "s2" ? previewDuring : "s1")
                expectEqual(model.previewSceneId, expectedPreview, "\(label): Preview is the newer choice, else the pre-Take Preview")
                expect(model.sceneExists(model.previewSceneId), "\(label): Preview names a scene that exists")
                // No sync that follows a failed Take carries a Program change.
                let received = core.plainProgramGraphs
                expect(!received.isEmpty, "\(label): the core was re-synced after the failure")
                expect(received.allSatisfy { $0 == graphBefore },
                       "\(label): every scene sync the core received carries the pre-Take Program (\(received.filter { $0 != graphBefore }.count) did not)")
                expect(!model.takeInFlight && model.takeBusyRefusal == nil, "\(label): nothing is left busy")
                expectEqual(core.program, "s2", "\(label): the core's own Program is the pre-Take scene")
                runs += 1
            }
        }
        expect(runs >= 200, "the ordinary matrix ran (\(runs) combinations)")
    }

    // ── the invariant, guarded Shot Layout Take ──────────────────────────────

    /// guardedTakeApp plus the same extras as mechanismModel; the layout Take is NOT sent yet.
    @MainActor
    static func layoutTakeModel(script: [String]) -> (AppModel, GuardedTakeCore) {
        let (model, core) = guardedTakeApp(script: script)
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
        stageVoltFile("clip-1.mp4")
        model.refreshMediaBin()
        model.mediaAssets += cueModel().mediaAssets.filter { asset in !model.mediaAssets.contains { $0.id == asset.id } }
        if let index = model.scenes.firstIndex(where: { $0.id == "s3" }) { model.scenes[index].layers = [SceneLayer(id: "L9", slotId: 4)] }
        model.selectedAssetId = "logo"
        model.assignSlot(5, kind: "zoom", sourceId: "105", name: "Guest five")
        // The guest on Input 5 is in the meeting, so a slot-health pass (any bin refresh runs one) changes nothing.
        model.roster = [RosterParticipant.forTests(id: "105", name: "Guest five")]
        settle()
        model.lastSnapshot = ["sceneId": "s2", "previewScene": ["sceneId": "s1", "revision": 7]]
        if let prepared = model.graphics.playout.preparedLayout {
            model.graphics.playout.preparedLayout = GraphicsPreparedLayout(
                layout: prepared.layout, coreEpoch: prepared.coreEpoch, attemptId: prepared.attemptId,
                cues: prepared.cues, previewStamp: model.layoutPreviewStamp())
        }
        core.bodies = []
        return (model, core)
    }

    @MainActor
    static func plainProgramGraphs(_ core: GuardedTakeCore) -> [String] {
        core.bodies.filter(GuardedTakeCore.isOrdinarySync).compactMap { body in
            let graphs = (body["commands"] as? [JSONObject] ?? []).filter { $0["type"] as? String == "load-scene-graph" }
            return graphs.isEmpty ? nil : wire(graphs)
        }
    }

    enum LayoutFailure: String, CaseIterable {
        /// The action lands WHILE the Take is being resolved (in flight); the core then refuses it.
        case refusedWhileResolving = "refused while resolving"
        /// The Take times out and waits; the action lands then; Check Take: refused.
        case refusedAfterWaiting = "refused after waiting"
        /// Never a receipt: the operator abandons it and the core is still on the previous Program.
        case timeoutThenAbandoned = "timeout, then abandoned"
        /// The core errors on every request: the operator abandons it and the core does not answer.
        case errorThenAbandoned = "core error, then abandoned"
        /// Check Take sees another core epoch.
        case respawnSeenByCheckTake = "core respawn seen by Check Take"
        /// The new core generation's handshake arrives while the Take waits.
        case respawnHandshake = "core respawn handshake"
    }

    @MainActor
    private static func testFailedLayoutTakeNeverReachesAir() {
        let probe = layoutTakeModel(script: ["warming"]).0
        let sourceKey = probe.slots.first { $0.id == 5 }?.sourceKey ?? ""
        var runs = 0
        for failure in LayoutFailure.allCases {
            for attempt in takeInvariantAttempts(sourceKey: sourceKey) {
                let label = "layout Take, \(failure.rawValue), \(attempt.label)"
                let resolving = failure == .refusedWhileResolving
                let (model, core) = layoutTakeModel(script: resolving ? ["warming", "warming", "refused:layout-scene-changed", "none"] : ["warming"])
                let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
                let graphBefore = programGraph(model), payloadBefore = programPayload(model)
                let meanwhile = Meanwhile()
                var previewDuring = ""
                var sentWhileBusy: [String] = []
                if resolving {
                    let rounds = Box<Int>(), during = Box<String>(), sent = Box<[String]>()
                    model.timerSleepForTesting = { [weak model] ns in
                        guard ns == AppModel.guardedTakeRoundDelayNs, let model else { return }
                        rounds.value = (rounds.value ?? 0) + 1
                        guard rounds.value == 1 else { return }
                        await MainActor.run { attempt.run(model, surface, meanwhile) }
                        for _ in 0..<20 { await Task.yield() }
                        await MainActor.run {
                            during.value = model.previewSceneId
                            sent.value = plainProgramGraphs(core)
                        }
                    }
                    let box = runTake(model)
                    // The core refuses it (or, when the attempt's own requests used up the scripted receipt, never
                    // confirms it): either way the Take failed.
                    if case .failed? = box.result {} else { expect(false, "\(label): the Take failed (\(String(describing: box.result)))") }
                    previewDuring = during.value ?? "<the attempt never ran>"
                    sentWhileBusy = sent.value ?? []
                } else {
                    expectEqual(runTake(model).result,
                                .failed("Shot Layout Take is awaiting confirmation. Retry Take to check the same operation."),
                                "\(label): precondition, the Take awaits confirmation")
                    expect(model.pendingGuardedTake != nil && model.guardedTakeTimedOut, "\(label): precondition, pending and timed out")
                    attempt.run(model, surface, meanwhile)
                    settle()
                    spin(until: { meanwhile.waits.allSatisfy { $0() } && !model.takeInFlight }, limit: 3)
                    settle()
                    spin(until: { !model.takeInFlight }, limit: 3)
                    previewDuring = model.previewSceneId
                    sentWhileBusy = plainProgramGraphs(core)
                    guard model.pendingGuardedTake != nil else {
                        expect(false, "\(label): the attempt must not resolve the Take by itself")
                        continue
                    }
                    switch failure {
                    case .refusedAfterWaiting:
                        core.script = ["refused:layout-scene-changed", "none"]
                        expectEqual(runTake(model).result, .failed("Shot Layout Take refused. layout-scene-changed"), "\(label): refused")
                    case .timeoutThenAbandoned:
                        core.script = ["warming"]; core.programSceneId = "s2"
                        expectEqual(abandon(model), AppModel.abandonedNothingChanged, "\(label): abandoned, the core on the previous Program")
                    case .errorThenAbandoned:
                        core.script = ["throw"]
                        expectEqual(abandon(model), AppModel.abandonedCoreSilent, "\(label): abandoned, the core silent")
                        core.script = ["none"]
                    case .respawnSeenByCheckTake:
                        core.script = ["epoch:epoch-2"]
                        expectEqual(runTake(model).result, .failed("Core restarted. Cue the Shot Layout again."), "\(label): core restarted")
                    case .respawnHandshake:
                        core.script = ["none"]
                        model.resolveTakeAfterCoreRestart()   // what onConnected runs on a new generation
                        spin(until: { model.pendingGuardedTake == nil }, limit: 3)
                        model.syncScenes()                               // and its scene sync
                    case .refusedWhileResolving: break
                    }
                }
                spin(until: { meanwhile.waits.allSatisfy { $0() } && !model.takeInFlight }, limit: 3)
                spin(until: { !plainProgramGraphs(core).isEmpty }, limit: 2)
                settle()
                expectEqual(previewDuring, "s2", "\(label): Preview was held for the whole layout Take")
                expectEqual(sentWhileBusy, [], "\(label): no plain scene sync left while the Take was busy")
                expect(model.pendingGuardedTake == nil && !model.takeInFlight, "\(label): the Take is over")
                expectEqual(model.programSceneId, "s2", "\(label): Program is the pre-Take Program")
                expectEqual(programGraph(model), graphBefore, "\(label): Program's whole scene graph is identical to before the Take")
                if !meanwhile.mediaSelectionChanged {
                    expectEqual(programPayload(model), payloadBefore, "\(label): and so is the media selection it rides with")
                }
                expectEqual(model.previewSceneId, "s1", "\(label): Preview is the pre-Take Preview (nothing could move it)")
                let received = plainProgramGraphs(core)
                expect(!received.isEmpty, "\(label): the core was re-synced after the failure")
                expect(received.allSatisfy { $0 == graphBefore },
                       "\(label): every scene sync the core received carries the pre-Take Program (\(received.filter { $0 != graphBefore }.count) did not)")
                runs += 1
            }
        }
        expect(runs >= 300, "the layout matrix ran (\(runs) combinations)")
    }

    @MainActor
    static func abandon(_ model: AppModel) -> String? {
        let box = Box<String>()
        Task { @MainActor in box.value = await model.abandonGuardedTake() }
        spin(until: { box.value != nil }, limit: 3)
        return box.value
    }

    // ── the hold ─────────────────────────────────────────────────────────────

    @MainActor
    private static func testSceneSyncsHeldForAnyBusyTake() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)                       // Program s2, Preview s1
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
        model.selectPreviewScene("s3")                         // the operator cues the next scene mid-Take
        settle(12)
        expectEqual(core.bodies.count, 1, "only the Take batch has left: the cue's sync is held, not sent as a plain cut")
        expect(model.owedSceneSync, "one sync is owed")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        expectEqual(box.result, .success, "the Take succeeds")
        spin(until: { core.bodies.count >= 2 }, limit: 2)
        settle()
        let owed = core.bodies.filter { !FailingTakeCore.isTake($0) }
        expectEqual(owed.count, 1, "exactly one owed sync follows the Take")
        let commands = owed.first?["commands"] as? [[String: Any]] ?? []
        expectEqual(commands.first { $0["type"] as? String == "load-scene-graph" }?["sceneId"] as? String, "s1", "carrying the taken Program")
        expectEqual(commands.first { $0["type"] as? String == "set-preview-scene" }?["sceneId"] as? String, "s3", "and the newer Preview")
        expect(!model.owedSceneSync, "nothing is owed any more")
    }

    @MainActor
    private static func testPreviewHeldForWholeLayoutTake() {
        // C1: while the layout Take is BEING RESOLVED (in flight), not only once it waits.
        let (model, core) = layoutTakeModel(script: ["warming", "warming", "warming", "committed"])
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let seen = Box<[String]>(), remote = Box<ControlInvokeResult>(), rounds = Box<Int>()
        seen.value = []
        model.autoStatus = "Queued s1 on preview"              // a stale automation status
        model.timerSleepForTesting = { [weak model] ns in
            guard ns == AppModel.guardedTakeRoundDelayNs, let model else { return }
            rounds.value = (rounds.value ?? 0) + 1
            guard rounds.value == 1 else { return }
            await MainActor.run {
                expect(model.takeInFlight && model.pendingGuardedTake != nil, "precondition: the layout Take is being resolved")
                expectEqual(model.previewMoveRefusal, AppModel.takeAwaitingConfirmation, "Preview is held while resolving")
                model.selectPreviewScene("s3"); seen.value?.append(model.previewSceneId)
                model.previewMultiviewSlot(5); seen.value?.append(model.previewSceneId)
                model.duplicateScene("s3"); seen.value?.append(model.previewSceneId)
                model.newScene(layout: "pip"); seen.value?.append(model.previewSceneId)
                expectEqual(model.studioCommandStatus, AppModel.takeAwaitingConfirmation, "the operator is told why")
                model.selectPreviewScene("s3", automation: true); seen.value?.append(model.previewSceneId)
                expectEqual(model.autoStatus, AppModel.automationHeldStatus, "automation's status says held, not a stale status")
            }
            remote.value = await surface.invoke("scene.select", ["s3"])
            await MainActor.run { seen.value?.append(model.previewSceneId) }
        }
        expectEqual(runTake(model).result, .success, "the layout Take commits")
        expectEqual(seen.value ?? [], Array(repeating: "s2", count: 6), "nothing moved Preview while the Take was being resolved")
        expectEqual(remote.value, .fail(AppModelControlSurface.remoteGuardedTakePending), "scene.select: refused with the API sentence")
        expectEqual(model.scenes.count, 3, "no scene was created by a held duplicate / new")
        expectEqual(plainProgramGraphs(core).filter { !$0.contains("\"sceneId\":\"s1\"") }, [], "no sync carried anything but the committed Program")
        expectEqual(AppModel.automationHeldStatus, "Held — a Shot Layout Take is awaiting confirmation", "the held sentence")
    }

    @MainActor
    private static func testOneUpRecuedMidTake() {
        // Program is one-up A (source 11). A Take of s2 is in flight; the operator clicks another tile: the cue
        // lands on solo A (the id that is not the ATTEMPTED Program), which is still on air in the core.
        let core = FailingTakeCore()
        let model = cueModel()
        for (index, pid) in ["11", "22", "33"].enumerated() {
            model.slots[index].kind = "zoom"; model.slots[index].sourceId = pid; model.slots[index].name = "Guest \(pid)"
        }
        model.timerSleepForTesting = { _ in }
        model.quitRequestForTesting = { body, _ in try await core.handle(body) }
        model.status = .connected(renderer: "test")
        model.previewMultiviewSlot(1)
        expectEqual(runTake(model).result, .success, "precondition: one-up A (11) is on Program")
        settle(); core.reset()
        let graphBefore = programGraph(model)
        expectEqual(model.previewSceneId, "s2", "precondition: s2 in Preview")
        core.hold = true; core.takeError = BridgeError.remote("gone")
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
        model.previewMultiviewSlot(2)                          // re-points solo A to 22 locally
        expectEqual(model.previewSceneId, AppModel.soloSceneA, "the mid-Take cue reuses solo A")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        spin(until: { !core.plainProgramGraphs.isEmpty }, limit: 2)
        expectEqual(model.programSceneId, AppModel.soloSceneA, "Program is back on one-up A")
        expectEqual(soloParticipant(model, AppModel.soloSceneA), "11", "still showing the source that was Taken")
        expectEqual(programGraph(model), graphBefore, "Program's whole scene graph is identical to before the Take")
        expectEqual(model.previewSceneId, AppModel.soloSceneB, "the newer cue moved to the other one-up, in Preview")
        expectEqual(soloParticipant(model, AppModel.soloSceneB), "22", "showing the source the operator chose")
        expect(core.plainProgramGraphs.allSatisfy { $0 == graphBefore }, "and the core was sent nothing else as Program")
    }

    // ── Abandon Take (I3) ────────────────────────────────────────────────────

    @MainActor
    private static func testAbandonTake() {
        let waiting = AppModel.TakeResult.failed("Shot Layout Take is awaiting confirmation. Retry Take to check the same operation.")
        // Not offered before the first timeout; the lockout it exists for.
        do {
            let (model, _) = layoutTakeModel(script: ["warming"])
            expect(!model.canAbandonTake, "nothing to abandon before a Take")
            expectEqual(abandon(model), AppModel.abandonUnavailable, "no pending Take: says so")
            expectEqual(runTake(model).result, waiting, "the layout Take waits")
            expect(model.canAbandonTake, "offered once the Take has waited past its first timeout")
            expectEqual(runTake(model).result, waiting, "Check Take only loops while the core never answers")
            expectEqual(model.deleteScene("s3"), AppModel.takeAwaitingConfirmation, "and everything else stays refused (the lockout)")
        }
        // 1. The core is on the previous Program: full rollback.
        do {
            let (model, core) = layoutTakeModel(script: ["warming"])
            let graphBefore = programGraph(model)
            _ = runTake(model)
            core.programSceneId = "s2"
            expectEqual(abandon(model), AppModel.abandonedNothingChanged, "the sentence says nothing changed on air")
            expectEqual(model.takeStatus, AppModel.abandonedNothingChanged, "on the footer every tab draws")
            expectEqual(model.studioCommandStatus, AppModel.abandonedNothingChanged, "and on the Studio line")
            expect(model.pendingGuardedTake == nil && !model.canAbandonTake && model.takeBusyRefusal == nil, "the Take is over")
            expectEqual([model.programSceneId, model.previewSceneId], ["s2", "s1"], "both buses are back")
            expectEqual(programGraph(model), graphBefore, "Program's scene graph is identical to before the Take")
            spin(until: { !plainProgramGraphs(core).isEmpty }, limit: 2)
            expect(plainProgramGraphs(core).allSatisfy { $0 == graphBefore }, "the core is sent the pre-Take Program only")
            expect(model.deleteScene("s3") == nil, "the operator can work again")
        }
        // 2. The core is on the attempted scene: the Take happened, adopt it.
        do {
            let (model, core) = layoutTakeModel(script: ["warming"])
            _ = runTake(model)
            core.programSceneId = "s1"; core.script = ["none"]
            expectEqual(abandon(model), AppModel.abandonedTakeHappened, "the sentence says the scene stays on Program")
            expectEqual(model.takeStatus, AppModel.abandonedTakeHappened, "on the footer")
            expect(model.pendingGuardedTake == nil && model.takeBusyRefusal == nil, "the Take is over")
            expectEqual([model.programSceneId, model.previewSceneId], ["s1", "s2"], "the shell adopts the core's Program")
            model.syncScenes(); spin(until: { !plainProgramGraphs(core).isEmpty }, limit: 2)
            expect(plainProgramGraphs(core).allSatisfy { $0.contains("\"sceneId\":\"s1\"") }, "and syncs s1 as Program, never a cut back")
        }
        // 3. The core does not answer: roll back here; the next core generation is synced from that.
        do {
            let (model, core) = layoutTakeModel(script: ["warming"])
            let graphBefore = programGraph(model)
            _ = runTake(model)
            core.script = ["throw"]
            expectEqual(abandon(model), AppModel.abandonedCoreSilent, "the sentence says the core will be re-synced when it returns")
            expectEqual(model.takeStatus, AppModel.abandonedCoreSilent, "on the footer")
            expect(model.pendingGuardedTake == nil && model.takeBusyRefusal == nil, "the Take is over")
            expectEqual([model.programSceneId, model.previewSceneId], ["s2", "s1"], "rolled back locally")
            expectEqual(programGraph(model), graphBefore, "Program's scene graph is identical to before the Take")
            core.script = ["none"]; settle(); core.bodies = []
            model.onConnected()                                // the core returns: a new generation
            spin(until: { !plainProgramGraphs(core).isEmpty }, limit: 3)
            expect(!plainProgramGraphs(core).isEmpty && plainProgramGraphs(core).allSatisfy { $0 == graphBefore },
                   "the returning core is synced with the pre-Take Program")
        }
        for sentence in [AppModel.abandonedNothingChanged, AppModel.abandonedTakeHappened, AppModel.abandonedCoreSilent] {
            expect(sentence.hasPrefix("Take abandoned. ") && !sentence.contains("receipt") && !sentence.contains("epoch"),
                   "a plain sentence: \(sentence)")
        }
    }

    // ── the editors stay open and lock (I4) ──────────────────────────────────

    @MainActor
    private static func testEditorsStayOpenAndLock() {
        // A Tiles wall on Program, an ordinary scene in Preview, both editors' state set up before the Take.
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        model.scenes.append(SceneDef(id: "wall", name: "Wall", layout: AppModel.tilesLayout, tiles: TilesSettings()))
        model.programSceneId = "wall"; model.previewSceneId = "s1"
        model.selectedTab = .scenes
        model.sceneEditLockShowDelayNs = 0                     // this test is about the lock, not its delay
        expectEqual(model.sceneEditTargetId, "s1", "precondition: the Scenes tab edits s1")
        model.toggleStudioLayoutEditing()
        expect(model.studioLayoutEditing, "precondition: the in-place layout editor is open")
        settle(); core.reset()

        // The display target is a function of the two buses only: a twin model on the same buses, with no Take.
        func twinTargets(program: String, preview: String) -> [String?] {
            let twin = cueModel()
            twin.scenes = model.scenes
            twin.programSceneId = program; twin.previewSceneId = preview
            return [twin.sceneEditTargetId, twin.tilesEditTargetId]
        }
        var targets: [String?] = []
        let watch = model.objectWillChange.sink { _ in
            DispatchQueue.main.async { targets.append(model.sceneEditTargetId) }
        }
        core.hold = true
        let box = runTake(model, wait: false)                  // locally: Program s1, Preview wall (still on air)
        spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
        settle()
        expectEqual(model.sceneEditTargetId, "wall", "during the Take the editors show the scene in Preview, never \"No scene\"")
        expectEqual(model.tilesEditTargetId, "wall", "the Tiles workspace is mounted on the wall, not torn down")
        expectEqual([model.sceneEditTargetId, model.tilesEditTargetId], twinTargets(program: "s1", preview: "wall"),
                    "the display target does not depend on the Take being busy")
        expect(model.studioLayoutEditing, "the in-place layout editor stays open")
        expectEqual(model.sceneEditLock, AppModel.takeRunning, "the lock is on")
        expectEqual(model.sceneEditLockShown, AppModel.takeRunning, "and shown (controls dim in place, with the reason)")
        expectEqual(model.previewBackgroundShownRefusal, AppModel.takeRunning, "the background picker dims with the reason")
        // Every write is refused AT THE WRITE, the wall's included.
        let wallBefore = model.scenes.first { $0.id == "wall" }?.tiles
        model.studioCommandStatus = ""
        expect((try? model.updateTiles { $0.autoFill.toggle() }) == nil, "a Tiles setting is refused")
        expectEqual(model.studioCommandStatus, AppModel.takeRunning, "with the Take's sentence, not \"queue a Tiles scene\"")
        expectEqual(model.scenes.first { $0.id == "wall" }?.tiles, wallBefore, "the wall is unchanged")
        for write in [{ model.setSceneBackground(sceneId: "wall", assetId: pickerBackground) },
                      { model.addLayer(to: "s1") }, { _ = model.addOverlayLayer(placement: "top-right", source: .activeSpeaker) },
                      { model.setPreviewBackground(assetId: pickerBackground) }] as [() -> Void] {
            let before = cueProgramState(model)
            write()
            expectEqual(cueProgramState(model).layers, before.layers, "a write under the lock changes no layer")
            expectEqual(cueProgramState(model).sceneKeys, before.sceneKeys, "and no background")
        }
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        settle()
        watch.cancel()
        expectEqual(box.result, .success, "the Take succeeds")
        expectEqual(model.sceneEditTargetId, "wall", "after the Take the target is the same scene: one change per Take (the swap)")
        expectEqual(model.tilesEditTargetId, "wall", "the Tiles workspace identity is unchanged from the swap to the end of the Take")
        expect(model.studioLayoutEditing, "the layout editor is still open")
        expect(!targets.contains(nil), "at no published change during the Take was there no edit target")
        expectEqual(Set(targets.compactMap { $0 }).subtracting(["s1", "wall"]).count, 0, "only the swap changed it")
        expect(model.sceneEditLock == nil && model.sceneEditLockShown == nil, "the lock is released and no longer shown")
        expect((try? model.updateTiles { $0.autoFill.toggle() }) != nil, "and the wall can be edited again")

        // A FAILED Take: the target returns to the pre-Take scene, and nothing was nil in between.
        let failing = FailingTakeCore()
        let second = mechanismModel(failing)                   // Program s2, Preview s1
        failing.hold = true; failing.takeError = BridgeError.timeout
        let failed = runTake(second, wait: false)
        spin(until: { second.takeInFlight && !failing.bodies.isEmpty }, limit: 2)
        expectEqual(second.sceneEditTargetId, "s2", "during the Take: the scene in Preview")
        failing.hold = false
        spin(until: { failed.result != nil }, limit: 3)
        expectEqual(second.sceneEditTargetId, "s1", "after the rollback: the pre-Take edit target")

        // The decision itself: no busy term (the regression this replaces returned nil while busy).
        expect(model.sceneEditTargetRefusal == nil, "an open target has no refusal")
        expectEqual(MonitorMenu.layoutEditReason(second, window: "main"), nil, "Edit layout is offered again")
    }

    @MainActor
    private static func testNoDimmingForAShortTake() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        model.roster.append(RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true))
        if let index = model.scenes.firstIndex(where: { $0.id == "s3" }) { model.scenes[index].layers = [SceneLayer(id: "s3-share", target: .screenShare)] }
        settle(); core.reset()
        expectEqual(model.sceneEditLockShowDelayNs, 250_000_000, "the threshold is about 250 ms")
        var published: [String?] = []
        let watch = model.$sceneEditLockShown.dropFirst().sink { published.append($0) }
        expect(MenuBarModel.shareStripItem(model)?.enabled == true, "precondition: the share strip is live")
        // An ordinary cut: the Take is over long before the threshold.
        expectEqual(runTake(model).result, .success, "a quick Take")
        spin(until: { false }, limit: 0.4)                     // well past the threshold
        expectEqual(published.compactMap { $0 }, [], "no dimmed state was ever published for a Take shorter than the threshold")
        // A Take that lasts: the lock is decided at once, shown only after the threshold.
        model.selectPreviewScene("s2"); settle()
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 2)
        expectEqual(model.sceneEditLock, AppModel.takeRunning, "the lock is on at once (writes are refused)")
        expect(model.sceneEditLockShown == nil, "but nothing is dimmed yet")
        expect(MenuBarModel.shareStripItem(model)?.enabled == true, "the share strip does not flash dimmed")
        expect(model.previewBackgroundShownRefusal == nil, "nor the background picker")
        expectEqual(model.cueShownRefusal == AppModel.takeRunning, false, "nor Cue in Preview")
        expectEqual(model.cueScreenShareScene(promisedSceneId: "s3"), AppModel.takeRunning, "the click is still refused")
        spin(until: { model.sceneEditLockShown != nil }, limit: 2)
        expectEqual(model.sceneEditLockShown, AppModel.takeRunning, "past the threshold the reason is shown")
        expectEqual(MenuBarModel.shareStripItem(model)?.reason, AppModel.takeRunning, "the share strip dims with the reason")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        settle()
        expect(model.sceneEditLockShown == nil, "released with the Take")
        expectEqual(published.compactMap { $0 }, [AppModel.takeRunning], "published once, for the long Take only")
        watch.cancel()
    }

    @MainActor
    private static func testLockSentenceClears() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 2)
        model.addLayer(to: model.previewSceneId)               // refused: writes the sentence on both lines
        expectEqual(model.studioCommandStatus, AppModel.takeRunning, "precondition: the refusal is on the Studio line")
        expectEqual(model.sceneEditMessage, AppModel.takeRunning, "and on the Scenes line")
        model.cueSelectedInPreview()
        expectEqual(model.mediaStatus, AppModel.takeRunning, "and on the Media line")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        expectEqual(model.studioCommandStatus, "", "the Studio line is cleared when the lock releases")
        expectEqual(model.sceneEditMessage, "", "the Scenes line too")
        expectEqual(model.mediaStatus, "", "and the Media line")
        // Never over a failure message: a line that says something else is left alone.
        model.selectPreviewScene("s2"); settle()
        core.hold = true; core.takeError = BridgeError.timeout
        let failing = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 2)
        model.addLayer(to: model.previewSceneId)
        model.sceneEditMessage = "Closing removed"            // something newer is on that line
        core.hold = false
        spin(until: { failing.result != nil }, limit: 3)
        expectEqual(model.sceneEditMessage, "Closing removed", "a different message is not cleared")
        expect(model.takeStatus.hasPrefix("Take was not confirmed"), "the Take's failure message stands")
        expectEqual(model.studioCommandStatus, "", "the stale lock sentence is gone")
    }

    @MainActor
    private static func testEverySceneWriteIsGuarded() {
        // 1. Structural, from the sources: outside the one entry point, nothing writes a scene's layers,
        // background or Tiles settings in place.
        let folder = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent()
        let files = (try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []
        let production = files.filter { $0.hasSuffix(".swift") && !$0.hasPrefix("ShellTests") && !$0.hasPrefix("ControlApiTests") && !$0.contains(".generated") }
        expect(production.count > 50, "the sources were found (\(production.count) files)")
        var offenders: [String] = []
        let mutation = try? NSRegularExpression(pattern: #"\bscenes\[[^\]]*\](\.(layers|backgroundAssetId|tiles)\b[^\n=]*?)?\s*((?<![!<>=])=(?!=)|\+=|\.append\(|\.remove|\.insert\(|\.swapAt\()"#)
        for name in production.sorted() {
            guard let text = try? String(contentsOf: folder.appendingPathComponent(name), encoding: .utf8) else { continue }
            for (number, line) in text.components(separatedBy: "\n").enumerated() {
                let code = line.components(separatedBy: "//").first ?? line
                guard let mutation, mutation.firstMatch(in: code, range: NSRange(code.startIndex..., in: code)) != nil else { continue }
                if name == "TilesAudioSourceLatch.swift" { continue }   // its own private `scenes` (audio latch), not the model's
                offenders.append("\(name):\(number + 1): \(code.trimmingCharacters(in: .whitespaces))")
            }
        }
        // The two whole-scene restores (the rollback and the backstop) are the only in-place assignments left.
        let allowed = offenders.filter { $0.hasPrefix("AppModel.swift:") && $0.hasSuffix("scenes[index] = restored") }
        expectEqual(allowed.count, 2, "the rollback and the backstop restore a whole scene")
        expectEqual(offenders.filter { !allowed.contains($0) }, [], "no other code writes a scene's content in place: it goes through editScene")

        // 2. Behavioural: the entry point refuses, and the backstop puts back a write that skipped it.
        let core = FailingTakeCore()
        let model = mechanismModel(core)                       // Program s2, Preview s1
        expect(!model.editScene("s2", { $0.backgroundAssetId = pickerBackground }), "editScene refuses the Program scene")
        expect(model.editScene("s1", { $0.backgroundAssetId = "bg-asset" }), "and runs for an off-air scene")
        let graphBefore = programGraph(model)
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 2)
        for id in ["s1", "s2", "s3"] {
            expect(!model.editScene(id, { $0.layers = [] }), "editScene refuses \(id) while the Take is busy")
        }
        if let index = model.scenes.firstIndex(where: { $0.id == "s2" }) { model.scenes[index].layers = [SceneLayer(id: "rogue", slotId: 9)] }
        expectEqual(model.scenes.first { $0.id == "s2" }?.layers.map(\.id), [], "a raw write to the scene still on air is put back")
        model.scenes.removeAll { $0.id == "s2" }
        expect(model.sceneExists("s2"), "and it cannot leave the scene list")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        expectEqual(box.result, .success, "the Take succeeds")
        model.selectPreviewScene("s3"); settle()
        expectEqual(runTake(model).result, .success, "back to s3 on Program, s1 in Preview")
        _ = graphBefore
        expect(model.editScene("s2", { $0.backgroundAssetId = pickerBackground }), "once off air and not busy, s2 can be edited")
    }

    // ── the remote contract (I5) ─────────────────────────────────────────────

    @MainActor
    private static func testRemoteCuesWaitOutAnOrdinaryTake() {
        // A Companion "Take, then cue next" macro: the cue arrives while the Take's request is still out.
        let calls: [(String, [Any?], String)] = [
            ("scene.select", ["s3"], "s3"),
            ("scene.cueWithRoutes", ["s3", #"{"L9":2}"#], "s3"),
            ("scene.route.set", ["s3", "L9", 2], "s3"),
            ("media.rundown.preview", ["clip-1", "s3", "L9"], "s3"),
        ]
        for (action, args, scene) in calls {
            let core = FailingTakeCore()
            let model = mechanismModel(core)                   // Program s2, Preview s1
            let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
            core.hold = true
            let box = runTake(model, wait: false)
            spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
            let meanwhile = Meanwhile()
            meanwhile.fire(surface, action, args)
            spin(until: { false }, limit: 0.15)
            expect(meanwhile.results[action] == nil, "\(action): no answer yet, it waits for the Take")
            expectEqual(model.previewSceneId, "s2", "\(action): and nothing has moved")
            core.hold = false
            spin(until: { box.result != nil && meanwhile.results[action] != nil }, limit: 3)
            expectEqual(box.result, .success, "\(action): the Take succeeds")
            expectEqual(meanwhile.results[action], .appliedPreview(scene), "\(action): then the cue is applied")
            expectEqual([model.programSceneId, model.previewSceneId], ["s1", scene], "\(action): on the buses the Take left")
        }
        // Bounded: a Take that outlasts the wait gets an answer for an API caller, and nothing changes.
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        model.ordinaryTakeWaitLimitNs = 100_000_000
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
        for (action, args, _) in calls.prefix(3) {
            let before = cueProgramState(model)
            expectEqual(invoke(surface, action, args), .fail(AppModelControlSurface.remoteTakeStillRunning), "\(action): bounded, then refused")
            expectEqual(cueProgramState(model), before, "\(action): nothing changed")
        }
        expectEqual(invoke(surface, "scene.route.set", ["s3", "nope", 2]), .fail("Unknown route 'nope' on scene 's3'."),
                    "a malformed request keeps its own answer, without waiting")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        expectEqual(model.ordinaryTakeWaitLimitNs > 0, true, "the wait is bounded")
        expectEqual(AppModel().ordinaryTakeWaitLimitNs, 6_500_000_000, "by the Take's own 6 s request timeout plus a margin")
    }

    @MainActor
    private static func testRemoteCuesRefusePendingLayoutTake() {
        let (model, _) = layoutTakeModel(script: ["warming"])
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        _ = runTake(model)
        expect(model.pendingGuardedTake != nil, "precondition: a layout Take is pending")
        let pending = AppModelControlSurface.remoteGuardedTakePending
        for (action, args) in [("scene.select", ["s3"]), ("scene.cueWithRoutes", ["s3", #"{"L9":2}"#]),
                               ("scene.route.set", ["s3", "L9", 2]), ("media.rundown.take", ["clip-1", "s3", "L9"])] as [(String, [Any?])] {
            let before = cueProgramState(model)
            expectEqual(invoke(surface, action, args), .fail(pending), "\(action): refused with the API sentence, at once")
            expectEqual(cueProgramState(model), before, "\(action): nothing changed")
        }
        expect(!pending.contains("Press Check Take"), "no operator instruction in an API answer")
        expect(pending.contains("awaiting confirmation") && pending.contains("transport.take"), "it says the state and what to send")
        expectEqual(invoke(surface, "scene.select", ["nope"]), .fail("Unknown scene 'nope'."), "an unknown scene keeps its own answer")
    }

    @MainActor
    private static func testVoltTakeAnswersBusyReason() {
        let notCued = ControlInvokeResult.fail("The staged Volt clip must be cued on Preview before Take.")
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        expectEqual(invoke(surface, "media.rundown.take", ["clip-1", "s3", "L9"]), notCued, "precondition: not busy, not cued")
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 2)
        expectEqual(model.checkVoltRundownPreview("clip-1", scene: "s3", route: "L9"), AppModelControlSurface.remoteTakeStillRunning,
                    "readiness: a Take in flight is the reason, not \"must be cued on Preview\"")
        expectEqual(invoke(surface, "media.rundown.take", ["clip-1", "s3", "L9"]), .fail(AppModelControlSurface.remoteTakeStillRunning),
                    "media.rundown.take answers the busy reason")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        expectEqual(invoke(surface, "media.rundown.take", ["clip-1", "s3", "L9"]), notCued, "after the Take: the cue sentence again")
    }

    // ── an ordinary Take whose outcome is unknown ────────────────────────────

    enum UnknownOutcome: String, CaseIterable {
        case appliedReplyLost = "core applied it, reply lost"
        case appliedLate = "core applies it late after the timeout"
        case neverAnswers = "core never answers"
    }

    /// The Take's request times out. The shell may not guess: (a) no sync carrying a Program change leaves before
    /// the outcome is known, (b) the core's final Program is what the core itself applied or the pre-Take scene,
    /// never a third thing, and the shell agrees with it, (c) a Take the core applied is never cut back.
    @MainActor
    private static func testUnknownOutcomeIsAskedNeverGuessed() {
        let probe = mechanismModel(FailingTakeCore())
        let sourceKey = probe.slots.first { $0.id == 5 }?.sourceKey ?? ""
        var runs = 0
        for outcome in UnknownOutcome.allCases {
            for attempt in takeInvariantAttempts(sourceKey: sourceKey) {
                let core = FailingTakeCore()
                let model = mechanismModel(core)               // Program s2, Preview s1
                let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
                let label = "unknown outcome, \(outcome.rawValue), \(attempt.label)"
                let graphBefore = programGraph(model)
                func cutBacks() -> [String] { core.plainProgramGraphs.filter { $0.contains("\"sceneId\":\"s2\"") } }
                core.hold = true
                core.takeError = BridgeError.timeout
                core.applyThenFail = outcome == .appliedReplyLost
                let box = runTake(model, wait: false)
                spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
                let meanwhile = Meanwhile()
                attempt.run(model, surface, meanwhile)
                settle()
                core.silent = outcome != .appliedReplyLost     // a stalled core does not answer the question either
                core.hold = false
                spin(until: { box.result != nil }, limit: 3)
                spin(until: { meanwhile.waits.allSatisfy { $0() } && !model.takeInFlight }, limit: 3)
                settle()
                switch outcome {
                case .appliedReplyLost:
                    expectEqual(box.result, .success, "\(label): the core is asked, it took the scene: the Take is adopted")
                    expectEqual(model.takeStatus, AppModel.takeConfirmedLate, "\(label): and the status says so plainly")
                case .appliedLate, .neverAnswers:
                    expectEqual(box.result, .failed(AppModel.takeUnconfirmedStatus), "\(label): no answer: unconfirmed, not failed")
                    expectEqual(model.takeBusyRefusal, AppModel.takeUnconfirmedBusy, "\(label): edits and Preview stay held")
                    expect(model.unconfirmedTake != nil && model.canAbandonTake && model.canTake, "\(label): Check Take and Abandon Take are offered")
                    expectEqual(model.takeButtonTitle, "Check Take", "\(label): the Take button checks")
                    expectEqual(core.plainProgramGraphs, [], "\(label): (a) no scene sync at all leaves while the outcome is unknown")
                    expectEqual(model.deleteScene("s3"), AppModel.takeUnconfirmedBusy, "\(label): a scene edit is refused meanwhile")
                    model.syncScenes(); settle()
                    expectEqual(core.plainProgramGraphs, [], "\(label): (a) nor when something asks for a sync")
                    if outcome == .appliedLate {
                        core.program = "s1"; core.silent = false          // the stalled core gets to the Take now
                        expectEqual(runTake(model).result, .success, "\(label): Check Take: the core took it, adopted")
                        expectEqual(model.takeStatus, AppModel.takeConfirmedLate, "\(label): confirmed late")
                    } else {
                        expectEqual(runTake(model).result, .failed(AppModel.takeUnconfirmedStatus), "\(label): Check Take: still no answer")
                        expectEqual(core.plainProgramGraphs, [], "\(label): (a) still nothing sent")
                        expectEqual(core.program, "s2", "\(label): (b) the core is where it was")
                        expectEqual(abandon(model), AppModel.abandonedCoreSilent, "\(label): the operator abandons it, the core silent")
                        core.silent = false
                    }
                }
                spin(until: { meanwhile.waits.allSatisfy { $0() } && !model.takeInFlight }, limit: 3)
                model.syncScenes()
                spin(until: { !core.plainProgramGraphs.isEmpty }, limit: 2)
                settle()
                expect(model.unconfirmedTake == nil && model.takeBusyRefusal == nil, "\(label): nothing is left busy")
                if outcome == .neverAnswers {
                    expectEqual(model.programSceneId, "s2", "\(label): rolled back by the operator's Abandon")
                    expectEqual(programGraph(model), graphBefore, "\(label): to the pre-Take Program exactly")
                    expect(core.plainProgramGraphs.allSatisfy { $0 == graphBefore }, "\(label): and only that was ever sent")
                } else {
                    expectEqual(model.programSceneId, "s1", "\(label): the shell holds the scene the core took")
                    expectEqual(cutBacks(), [], "\(label): (c) no sync cut Program back after the core applied the Take")
                }
                expect(["s1", "s2"].contains(core.program), "\(label): (b) the core's Program is the taken or the pre-Take scene, never a third")
                expectEqual(core.program, model.programSceneId, "\(label): (b) and the shell agrees with the core")
                runs += 1
            }
        }
        expect(runs >= 150, "the unknown-outcome matrix ran (\(runs) combinations)")
        expect(!AppModel.takeFailureIsDefinite(BridgeError.timeout) && !AppModel.takeFailureIsDefinite(BridgeError.processExited)
               && !AppModel.takeFailureIsDefinite(SyntheticCoreError()), "a timeout, a core exit and an unclassified error are unknown")
        expect(AppModel.takeFailureIsDefinite(BridgeError.remote("no")) && AppModel.takeFailureIsDefinite(BridgeError.notRunning),
               "the core's own refusal and a request never written are definite")
    }

    @MainActor
    private static func testRestartIgnoresSuspendedOutcomeAnswer() {
        enum Operation { case initial, check, abandon }
        let cases: [(guarded: Bool, operation: Operation)] =
            [(false, .initial), (false, .check), (false, .abandon), (true, .check), (true, .abandon)]
        for (guarded, operation) in cases {
            let label = "\(guarded ? "layout" : "ordinary") Take \(operation)"
            let ordinary = FailingTakeCore()
            let (model, layout) = guarded ? layoutTakeModel(script: ["warming"]) : (mechanismModel(ordinary), GuardedTakeCore())
            defer { model.stopTimersForTesting() }
            let originalGraph = programGraph(model)
            let fullSyncCount = model.sceneSyncCommandsForTests().count
            guard let request = model.quitRequestForTesting else { expect(false, "\(label): request seam"); continue }
            ordinary.takeError = BridgeError.timeout
            if operation != .initial {
                ordinary.silent = true
                _ = runTake(model)
                expect(model.takeAwaitsOutcome, "\(label): Take is waiting before the check or abandon")
            }
            var answer: CheckedContinuation<JSONObject, Never>?
            var holdAnswer = true
            model.quitRequestForTesting = { body, timeout in
                let isOutcome = body["type"] as? String == "media-core-sync" && (body["commands"] as? [JSONObject])?.isEmpty == true
                if isOutcome && holdAnswer {
                    holdAnswer = false
                    return await withCheckedContinuation { answer = $0 }
                }
                return try await request(body, timeout)
            }
            let result = TakeBox()
            Task { @MainActor in
                if operation == .abandon { result.result = .failed(await model.abandonGuardedTake()) }
                else { result.result = await model.take() }
            }
            spin(until: { answer != nil }, limit: 2)
            holdAnswer = false
            guard let late = answer else { expect(false, "\(label): the outcome request is suspended"); continue }
            answer = nil
            let lateSnapshot: JSONObject = ["sceneId": "s1", "graphics": [
                "coreEpoch": layout.graphics.node["coreEpoch"] as? String ?? "",
                "layoutTakeReceipts": [["operationId": layout.operationId, "disposition": "committed"]],
            ]]
            var replacementSync: [[JSONObject]] = []
            model.quitRequestForTesting = { body, _ in
                if let commands = body["commands"] as? [JSONObject],
                   commands.contains(where: { $0["type"] as? String == "load-scene-graph" }) {
                    replacementSync.append(commands)
                }
                return ["ok": true]
            }
            model.onConnected()
            spin(until: { !replacementSync.isEmpty }, limit: 2)
            expectEqual(model.programSceneId, "s2", "\(label): restart restores Program while the old answer is still out")
            expect(!model.takeInFlight && !model.takeAwaitsOutcome, "\(label): restart clears the old Take")
            expectEqual(replacementSync.last?.count, fullSyncCount, "\(label): new core receives the full scene sync")
            expectEqual(replacementSync.last.map { wire($0.filter { $0["type"] as? String == "load-scene-graph" }) },
                        originalGraph, "\(label): replacement Program is exactly the pre-Take graph")
            let status = guarded ? AppModel.guardedTakeRestarted : AppModel.ordinaryTakeRestarted
            expectEqual(model.takeStatus, status, "\(label): reports restart before the answer returns")
            late.resume(returning: ["snapshot": lateSnapshot])
            spin(until: { result.result != nil && !model.takeInFlight }, limit: 2)
            expectEqual(result.result, .failed(status), "\(label): suspended operation returns the restart outcome")
            expectEqual(model.takeStatus, status, "\(label): the late answer cannot replace the restart status")
            expectEqual(model.programSceneId, "s2", "\(label): the old answer cannot change Program")
        }
    }

    @MainActor
    private static func testReconnectSyncPrecedesReplacementTake() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        defer { model.stopTimersForTesting() }
        let preTakeGraph = programGraph(model)
        core.takeError = BridgeError.timeout
        var oldAnswer: CheckedContinuation<JSONObject, Never>?
        var restoredAnswer: CheckedContinuation<JSONObject, Never>?
        var newTakeAnswer: CheckedContinuation<JSONObject, Never>?
        var restoredBatch: [JSONObject]?
        var transitionCount = 0
        var holdOld = true, holdReplacement = true
        model.quitRequestForTesting = { body, _ in
            let isQuestion = body["type"] as? String == "media-core-sync" && (body["commands"] as? [JSONObject])?.isEmpty == true
            if holdOld, isQuestion {
                return await withCheckedContinuation { oldAnswer = $0 }
            }
            return try await core.handle(body)
        }
        let oldTake = runTake(model, wait: false)
        spin(until: { oldAnswer != nil }, limit: 2)
        holdOld = false
        guard let old = oldAnswer else { expect(false, "initial outcome request is waiting"); return }
        defer {
            oldAnswer?.resume(returning: [:])
            restoredAnswer?.resume(returning: [:])
            newTakeAnswer?.resume(returning: [:])
        }

        model.quitRequestForTesting = { body, _ in
            guard let commands = body["commands"] as? [JSONObject] else { return ["ok": true] }
            if FailingTakeCore.isTake(body) {
                transitionCount += 1
                if holdReplacement { return await withCheckedContinuation { newTakeAnswer = $0 } }
            } else if restoredBatch == nil && commands.contains(where: { $0["type"] as? String == "load-scene-graph" }) {
                restoredBatch = commands
                if holdReplacement { return await withCheckedContinuation { restoredAnswer = $0 } }
            }
            return ["ok": true]
        }
        model.onConnected()
        let replacement = runTake(model, wait: false)
        spin(until: { restoredAnswer != nil || newTakeAnswer != nil }, limit: 2)
        expectEqual(transitionCount, 0, "the replacement Take waits for its generation's restored sync")
        expect(restoredBatch?.contains(where: { $0["type"] as? String == "set-preview-scene" }) == true,
               "the reconnect sync carries both buses")
        expectEqual(restoredBatch.map { wire($0.filter { $0["type"] as? String == "load-scene-graph" }) },
                    preTakeGraph, "the first batch to the replacement core restores Program")
        restoredAnswer?.resume(returning: ["ok": true])
        restoredAnswer = nil
        spin(until: { newTakeAnswer != nil }, limit: 2)
        holdReplacement = false
        expectEqual(transitionCount, 1, "the new Take goes out once after the restore")
        expect(model.takeInFlight, "the replacement Take is still in flight before the old reply")
        old.resume(returning: ["snapshot": ["sceneId": "s1"]])
        oldAnswer = nil
        spin(until: { oldTake.result != nil }, limit: 2)
        expectEqual(oldTake.result, .failed(AppModel.ordinaryTakeRestarted), "the old reply is fenced")
        expect(model.takeInFlight && replacement.result == nil, "the old task cannot release the replacement Take")
        newTakeAnswer?.resume(returning: ["ok": true])
        newTakeAnswer = nil
        spin(until: { replacement.result != nil }, limit: 2)
        expectEqual(replacement.result, .success, "the new Take owns its own outcome")
        expectEqual(model.takeStatus, TakeStatusText.programUpdated, "only the new result updates the footer")
    }

    @MainActor
    private static func testQueuedAbandonKeepsConfirmedId() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        core.takeError = BridgeError.timeout
        core.silent = true
        _ = runTake(model)
        guard let first = model.unconfirmedTake else { expect(false, "requires a waiting Take"); return }
        let successor = TakeAttempt(guarded: first.guarded, keepProgram: first.keepProgram,
                                    previousProgram: first.previousProgram, previousPreview: first.previousPreview,
                                    taken: first.taken, expectedPreview: first.expectedPreview,
                                    programScene: first.programScene, programSoloCue: first.programSoloCue,
                                    mediaBeforeTake: first.mediaBeforeTake, mediaAfterTake: first.mediaAfterTake,
                                    attemptedProgramRoutes: first.attemptedProgramRoutes)
        let requestCount = core.bodies.count
        model.requestAbandonTake()
        model.confirmPending()
        model.unconfirmedTake = successor
        settle()
        expectEqual(model.unconfirmedTake?.id, successor.id, "the queued confirmation does not abandon the successor")
        expectEqual(core.bodies.count, requestCount, "the stale confirmation sends no outcome query")
    }

    @MainActor
    private static func testEmptyLayoutSnapshotIsInconclusive() {
        let (model, _) = layoutTakeModel(script: ["warming"])
        _ = runTake(model)
        let request = model.quitRequestForTesting
        model.quitRequestForTesting = { body, timeout in
            if body["type"] as? String == "media-core-sync", (body["commands"] as? [JSONObject])?.isEmpty == true {
                return ["snapshot": ["graphics": ["coreEpoch": "epoch-1"]]]
            }
            return try await request?(body, timeout) ?? [:]
        }
        expectEqual(abandon(model), AppModel.abandonedCoreSilent, "a snapshot with no Program or receipt does not confirm the output")
        expectEqual(model.programSceneId, "s2", "an inconclusive abandon restores local Program")
    }

    @MainActor
    private static func testUnconfirmedTakeShowsHeldAssignment() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        core.takeError = BridgeError.timeout
        core.silent = true
        _ = runTake(model)
        model.assignSlot(5, kind: "zoom", sourceId: "106", name: "Guest six")
        expectEqual(model.slots.first { $0.id == 5 }?.sourceId, "106", "Sources assignment is applied")
        expect(model.sourcesStatus.contains("held"), "Sources says the scene output sync is held")
        expect(core.plainProgramGraphs.isEmpty, "the allowed assignment does not send a scene sync yet")
        core.silent = false
        _ = runTake(model)
        expect(model.sourcesStatus.isEmpty, "the held Sources notice clears when the Take settles")
        spin(until: { !core.plainProgramGraphs.isEmpty }, limit: 2)
        expect(core.plainProgramGraphs.last?.contains("\"participantId\":\"106\"") == true,
               "the owed scene sync uses the assigned source")
    }

    // ── remote calls keep their arrival order ────────────────────────────────

    @MainActor
    private static func testRemoteCallsKeepArrivalOrder() {
        func heldTake() -> (AppModel, FailingTakeCore, AppModelControlSurface, TakeBox) {
            let core = FailingTakeCore()
            let model = mechanismModel(core)                   // Program s2, Preview s1
            model.scenes.append(SceneDef(id: "two-up", name: "Side by side", layout: "two-up"))
            core.hold = true
            let box = runTake(model, wait: false)
            spin(until: { model.takeInFlight && !core.bodies.isEmpty }, limit: 2)
            return (model, core, AppModelControlSurface(model: model, box: model.controlSnapshotBox), box)
        }
        // "Take, cue next, Take" sent as one burst: the second Take must run AFTER the cue, never refuse and never
        // run in the gap before it (which would swap the old Program back to air).
        do {
            let (model, core, surface, box) = heldTake()
            let order = Box<[String]>(); order.value = []
            let results = Box<[String: ControlInvokeResult]>(); results.value = [:]
            for (name, id, args) in [("cue", "scene.select", ["s3"]), ("take", "transport.take", [])] as [(String, String, [Any?])] {
                Task { @MainActor in
                    let result = await surface.invoke(id, args)
                    order.value?.append(name); results.value?[name] = result
                }
                settle(2)
            }
            expectEqual(order.value ?? [], [], "both wait while the first Take is out")
            core.hold = false
            spin(until: { box.result != nil && order.value?.count == 2 }, limit: 3)
            expectEqual(order.value ?? [], ["cue", "take"], "the cue applies first, then the remote Take")
            expectEqual(results.value?["cue"], .appliedPreview("s3"), "the cue was applied")
            expectEqual(results.value?["take"], .success, "the remote Take ran behind it")
            expectEqual([model.programSceneId, model.previewSceneId], ["s3", "s1"], "s3 is on Program: the macro did what it says")
            expectEqual(core.program, "s3", "and at the core")
        }
        // Two cues behind one Take apply in the order they arrived, whichever way round, at any release moment.
        for first in ["s3", "two-up"] {
            let second = first == "s3" ? "two-up" : "s3"
            for delayMs in [0, 3, 7, 11, 16, 23] {
                let (model, core, surface, box) = heldTake()
                let order = Box<[String]>(); order.value = []
                for scene in [first, second] {
                    Task { @MainActor in
                        _ = await surface.invoke("scene.select", [scene])
                        order.value?.append(scene)
                    }
                    spin(until: { false }, limit: 0.004)
                }
                spin(until: { false }, limit: Double(delayMs) / 1000)
                core.hold = false
                spin(until: { box.result != nil && order.value?.count == 2 }, limit: 3)
                expectEqual(order.value ?? [], [first, second], "\(first) then \(second), released after \(delayMs) ms: arrival order")
                expectEqual(model.previewSceneId, second, "\(first) then \(second): the later cue is the one left in Preview")
            }
        }
        // Bounded, as before: a waiter past the limit leaves the queue and answers the busy reason.
        let (model, core, surface, box) = heldTake()
        model.ordinaryTakeWaitLimitNs = 80_000_000
        expectEqual(invoke(surface, "scene.select", ["s3"]), .fail(AppModelControlSurface.remoteTakeStillRunning), "bounded")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        expectEqual(invoke(surface, "scene.select", ["s3"]), .appliedPreview("s3"), "and the queue is not left blocked")
    }

    // ── media.rundown.preview answers the busy reason ────────────────────────

    @MainActor
    private static func testVoltCueAnswersBusyReason() {
        let core = FailingTakeCore()
        let model = mechanismModel(core)
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        model.ordinaryTakeWaitLimitNs = 80_000_000
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 2)
        expectEqual(invoke(surface, "media.rundown.preview", ["clip-1", "s3", "L9"]), .fail(AppModelControlSurface.remoteTakeStillRunning),
                    "after the bounded wait: the busy reason, not \"must be off Program\"")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
        let (pending, _) = layoutTakeModel(script: ["warming"])
        let pendingSurface = AppModelControlSurface(model: pending, box: pending.controlSnapshotBox)
        _ = runTake(pending)
        expectEqual(invoke(pendingSurface, "media.rundown.preview", ["clip-1", "s3", "L9"]), .fail(AppModelControlSurface.remoteGuardedTakePending),
                    "a pending layout Take: its own sentence")
        expectEqual(invoke(surface, "media.rundown.preview", ["clip-1", model.programSceneId, ""]),
                    .fail("The clip scene must be off Program before cueing another clip."), "the Program scene keeps Windows' sentence")
        let unconfirmed = AppModelControlSurface.remoteTakeUnconfirmed
        expect(unconfirmed.contains("unconfirmed") && unconfirmed.contains("transport.take") && !unconfirmed.contains("Press"),
               "the unconfirmed sentence is written for an API caller")
    }

    // ── Abandon Take asks first (destructive-action rule) ────────────────────

    @MainActor
    private static func testAbandonTakeAsksFirst() {
        let (model, core) = layoutTakeModel(script: ["warming"])
        model.requestAbandonTake()
        expect(model.pendingConfirm == nil, "inert before there is a Take to abandon")
        _ = runTake(model)                                     // waits past its first timeout
        expect(model.canAbandonTake, "precondition: Abandon is offered")
        let takeId = model.waitingTakeId ?? ""
        model.requestAbandonTake()
        expectEqual(model.pendingConfirm?.sentence, AppModel.abandonConfirmSentence, "the click asks, in the main window")
        expectEqual(model.pendingConfirm?.window, "main", "in the main window")
        expectEqual(model.pendingConfirm?.action, .abandonTake(takeId), "holding the waiting Take by its id")
        expect(model.pendingGuardedTake != nil, "and abandons nothing yet")
        expect(MenuActionRules.rule(.abandonTake(takeId)).confirms && MenuActionRules.rule(.abandonTake(takeId)).refusesRepeat,
               "it is classified as an action that asks first and never repeats")
        let abandonAction = MenuAction.abandonTake(takeId)
        expect(MenuActionRules.rule(abandonAction).changesOnAir, "abandoning can affect what is on air")
        expect(!MenuKeyGate.allows(abandonAction, invocation: .keyEquivalent, isRepeat: false, tab: .studio,
                                   consoleIsKeyWindow: true, textEntryFocus: false, quitPromptVisible: false),
               "even a fresh shortcut from Studio cannot abandon a Take")
        expect(AppModel.abandonConfirmSentence.contains("Program may be cut back when the core returns"),
               "confirmation warns of a cutback when the core returns")
        let sentence = AppModel.abandonConfirmSentence
        expect(sentence.contains("asked which scene is on Program") && sentence.contains("stays on Program") && sentence.contains("previous Program is restored"),
               "the sentence says what is checked and both outcomes")
        model.cancelConfirm()
        expect(model.pendingGuardedTake != nil && model.pendingConfirm == nil, "Cancel leaves the Take waiting")
        // Confirmed: it runs, once, for that Take.
        model.requestAbandonTake()
        core.programSceneId = "s2"
        model.confirmPending()
        spin(until: { model.pendingGuardedTake == nil }, limit: 3)
        expectEqual(model.takeStatus, AppModel.abandonedNothingChanged, "confirmed: abandoned, with its sentence")
        // Re-checked at the confirm: a Take that resolved meanwhile is not abandoned, and the confirm is dropped.
        let (second, secondCore) = layoutTakeModel(script: ["warming"])
        _ = runTake(second)
        second.requestAbandonTake()
        expect(second.pendingConfirm != nil, "precondition: asked")
        secondCore.script = ["committed"]
        expectEqual(runTake(second).result, .success, "Check Take confirms it meanwhile")
        expect(second.pendingConfirm == nil, "the stale confirm is dropped")
        second.selectedTab = .studio
        second.takeStatus = ""
        second.dispatchMenu(.abandonTake("an-older-take"), window: "main", origin: .menuBar)
        settle()
        expectEqual(second.takeStatus, AppModel.abandonTakeGone, "a confirm for a Take that is gone does nothing and says so")
        expectEqual(second.programSceneId, "s1", "Program is untouched")
        // The same for an unconfirmed ordinary Take.
        let silent = FailingTakeCore()
        let third = mechanismModel(silent)
        silent.takeError = BridgeError.timeout; silent.silent = true
        _ = runTake(third)
        third.requestAbandonTake()
        expectEqual(third.pendingConfirm?.action, third.unconfirmedTake.map { .abandonTake($0.id) }, "an unconfirmed Take is held by its attempt id")
        silent.silent = false
        third.confirmPending()
        spin(until: { third.unconfirmedTake == nil }, limit: 3)
        expectEqual(third.takeStatus, AppModel.abandonedNothingChanged, "the core answers the previous Program: nothing changed on air")
        expectEqual(third.programSceneId, "s2", "rolled back")
    }
}
