// C03 PR C: the Mac shell requests and sends the Zoom screen share
// (docs/superpowers/plans/2026-12-03-mac-c03-zoom-screen-share.md, Tasks 9 to 11).
// Its own file (and its own case list) so it does not collide with the PR A file
// ShellTestsLayerTargets.swift; the one shared edit is its name on ShellTests' case line.
//
// FIXTURES. Every core-shaped dictionary below was produced by the real core and the
// real fake engine, not written by hand: native/build-metal (this branch, Release)
// corevideo-native + corevideo-zoom-engine-fake, driven headlessly by a scratch copy of
// scripts/qa/fake-share-smoke.py's launcher (COREVIDEO_FAKE_SHARE_PARTICIPANT_ID=101,
// COREVIDEO_FAKE_SHARE_STOP_MS=4000, FPS pinned at 30) that sent the SHELL'S OWN wire:
// a load-scene-graph "share-scene" with one route {mode: screen-share, audioRole:
// audience, fitMode: fit, no participantId}, set-screen-share-source 101, and a spine
// subscription {kind: screen-share, purpose: program, priority: 5}. The roster entries
// are the `zoom-snapshot` participants; the screenShare nodes are sessionState's
// (native/src/core/CoreStateCapture.cpp:820-826) live, after the stop, and after a
// load-scene-graph of another scene.

import Foundation

extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var layerTargetShareCases: [(String, () -> Void)] {
        [
            // Task 9
            ("share/route-matches-windows-wire", testTheShareRouteMatchesTheWindowsWire),
            ("share/nobody-sharing-route-has-no-source", testANobodySharingRouteHasNoSourceAndNeverFallsBack),
            ("share/subscribed-only-when-routed-and-sharing", testTheShareIsSubscribedOnlyWhenRoutedAndSomeoneShares),
            ("share/payload-before-cameras-no-camera-budget", testTheSharePayloadSitsBeforeTheCamerasAndSpendsNoCameraBudget),
            ("share/model-spine-follows-buses-and-sharer", testTheModelsSpineFollowsTheBusesAndTheSharer),
            ("share/speaker-change-subscribes-nothing-new", testASpeakerChangeChangesNoSubscription),
            ("share/hint-rides-every-scene-sync", testTheShareHintRidesEverySceneSync),
            ("share/sharer-change-resyncs-and-logs-ids", testASharerChangeReachesTheCoreAndLogsIdsOnly),
            ("share/respawn-resends-hint-and-subscription", testACoreRespawnReSendsTheHintAndTheShare),
            ("share/choosing-share-sets-fit", testChoosingScreenShareSetsFit),
            ("share/held-share-says-so", testAHeldShareSaysSo),
            ("share/card-reads-the-cores-hold", testTheCardReadsTheCoresHoldFromTheSnapshot),
            ("share/fake-engine-roster-names-the-sharer", testTheFakeEnginesRosterNamesTheSharer),
            // Task 10
            ("share/prompt-names-sharer-and-first-share-scene", testThePromptNamesTheSharerAndTheFirstShareScene),
            ("share/prompt-without-share-scene-points-at-scenes", testWithNoShareSceneThePromptPointsAtScenes),
            ("share/cue-goes-to-preview-never-takes", testTheCueGoesToPreviewAndNeverTakes),
            ("share/cue-is-rechecked-at-click", testACueIsReCheckedAtTheClick),
            ("share/speaker-slides-starter-two-layers", testTheSpeakerSlidesStarterIsARealTwoLayerScene),
            ("share/speaker-slides-starter-routes", testTheSpeakerSlidesStarterRoutesTheShareAndTheSpeaker),
            ("share/existing-install-gains-starter-by-restore", testAnExistingInstallGainsTheStarterOnlyByRestore),
            ("share/menu-offers-screen-share", testTheMenuNowOffersScreenShare),
            ("share/add-overlay-offers-share-and-fits", testAddOverlayOffersTheShareAndItFits),
            ("share/scene-menu-offers-share-cue", testTheSceneMenuOffersTheShareCue),
            ("share/strip-renders-prompt-and-only-cues", testTheStripRendersThePromptAndCuesOnly),
            // Task 11
            ("share/route-set-slot-replaces-share-or-role", testRouteSetWithASlotReplacesAShareOrRoleTarget),
            ("share/unnamed-share-layer-left-alone", testAnUnnamedShareLayerIsLeftAlone),
            ("share/windows-only-remote-cue", testShareCueIsWindowsOnly),
            // Review round 1
            ("share/r1-menu-cue-rechecked-at-click", testR1TheMenuCueIsReCheckedAtTheClick),
            ("share/r1-strip-cue-refusal-is-shown", testR1AStripCueRefusalIsShown),
            ("share/r1-starter-uses-a-known-layout", testR1TheStarterUsesALayoutOlderBuildsKnow),
            ("share/r1-unknown-layout-never-sends-zero-routes", testR1AnUnknownLayoutNeverSendsAnEmptyRouteList),
            ("share/r1-button-names-the-share-scene", testR1TheButtonNamesTheSceneItCues),
            ("share/r1-strip-shows-why-disabled", testR1TheStripSaysWhyTheButtonIsDimmed),
            ("share/r1-remove-sentence-names-the-layer", testR1TheRemoveSentenceNamesTheLayerNotAPerson),
            ("share/r1-absent-node-keeps-last-hold", testR1AnAbsentScreenShareNodeKeepsTheLastReading),
            ("share/r1-sharer-change-syncs-only-when-shown", testR1ASharerChangeSyncsScenesOnlyWhenAShareIsOnABus),
            ("share/r1-sharer-camera-and-share-subscriptions", testR1TheSharersCameraAndShareAreIndependent),
            // Review round 2
            ("share/r2-every-non-tiles-scene-has-a-route", testR2EveryNonTilesSceneSendsAtLeastOneRoute),
            ("share/r2-blank-route-keeps-the-logo-bug", testR2TheBlankRouteKeepsTheLogoBug),
            ("share/r2-blank-scene-says-why", testR2ABlankSceneSaysWhy),
            ("share/r2-menu-cue-sends-no-take", testR2TheMenuCueSendsNoTakeOnTheWire),
        ]
    }

    // MARK: Fixtures (real core + fake engine output, see the file header)

    /// `zoom-snapshot` participants[] entry for 101 while the fake engine shares.
    static let fakeSharerRosterEntry: JSONObject = [
        "directorExcluded": false, "displayName": "mv1", "isMe": false, "muted": false,
        "persistentId": "", "rawTalking": true, "role": "Guest", "sharingScreen": true,
        "sourceGeneration": 1, "talking": true, "userId": "101", "videoOn": true,
    ]
    /// The same entry after COREVIDEO_FAKE_SHARE_STOP_MS.
    static let fakeStoppedRosterEntry: JSONObject = {
        var e = fakeSharerRosterEntry; e["sharingScreen"] = false; return e
    }()
    /// sessionState.screenShare while 101 shares on Program scene "share-scene".
    static let coreShareLive: JSONObject = [
        "heldFrameAvailable": true, "heldFrameKey": "share:101", "heldSceneId": "share-scene",
        "holding": false, "liveFrameKey": "share:101",
    ]
    /// After the share stopped with "share-scene" still on Program: the hold.
    static let coreShareHeld: JSONObject = [
        "heldFrameAvailable": true, "heldFrameKey": "share:101", "heldSceneId": "share-scene",
        "holding": true, "liveFrameKey": "",
    ]
    /// After Program loaded another scene: released.
    static let coreShareReleased: JSONObject = [
        "heldFrameAvailable": false, "heldFrameKey": "", "heldSceneId": "", "holding": false, "liveFrameKey": "",
    ]

    // MARK: Task 9: the share route, the share subscription and the share hint

    @MainActor static func testTheShareRouteMatchesTheWindowsWire() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare, x: 0.1, y: 0.2, width: 0.5,
                                         height: 0.6, fitMode: "fit", opacity: 0.8)])
        let route = model.buildRoutes(for: "s")[0]
        expectEqual(route["routeId"] as? String, "s-layer-0", "route id")
        expectEqual(route["mode"] as? String, "screen-share", "mode")
        expectEqual(route["audioRole"] as? String, "audience", "audio role")
        expect(route["participantId"] == nil, "the shell names no participant: the core binds the share")
        expect(route["captureDeviceId"] == nil, "no capture id")
        expectEqual(route["fitMode"] as? String, "fit", "share fits")
        expectEqual(route["opacity"] as? Double, 0.8, "opacity")
        expectEqual(route["zIndex"] as? Int, 0, "z index")
        let rect = route["rect"] as? JSONObject
        expectEqual(rect?["x"] as? Double, 0.1, "rect x"); expectEqual(rect?["width"] as? Double, 0.5, "rect w")
        expect(route["workspaceAuthored"] == nil, "a share route is never authored (the duplicate rule ignores it)")
    }

    /// Never invent a source: nobody sharing still sends the share route (so the core can hold
    /// the last picture on Program), with no source id, and never the sharer's camera, the
    /// active speaker or a slot.
    @MainActor static func testANobodySharingRouteHasNoSourceAndNeverFallsBack() {
        let model = AppModel.forShareTests(roster: [("7", "Dana"), ("8", "Jordan")], sharing: nil)
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "8"; slot.name = "Jordan"; slot.inShow = true
        model.slots[0] = slot
        model.multiviewTiles = [MultiviewTile.forShareTests(participantId: "7", activeSpeaker: true)]
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare)])
        let route = model.buildRoutes(for: "s")[0]
        expectEqual(route["mode"] as? String, "screen-share", "still the share route")
        expect(route["participantId"] == nil && route["captureDeviceId"] == nil && route["mediaAssetId"] == nil,
               "no source: blank (or the core's held picture), never a camera, speaker or slot")
        expectEqual(model.buildRoutes(for: "s").count, 1, "the plan stays non-empty: the layer is emitted")
    }

    static func testTheShareIsSubscribedOnlyWhenRoutedAndSomeoneShares() {
        let share: [JSONObject] = [["mode": "screen-share"]]
        let camera: [JSONObject] = [["mode": "fixed", "participantId": "8"]]
        expect(ZoomSourceBudget.shareSubscription(sharerId: nil, programRoutes: share, previewRoutes: []) == nil, "nobody sharing")
        expect(ZoomSourceBudget.shareSubscription(sharerId: "", programRoutes: share, previewRoutes: []) == nil, "an empty id is nobody")
        expect(ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: [], previewRoutes: []) == nil, "not routed")
        expect(ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: camera, previewRoutes: camera) == nil,
               "the sharer's camera on a bus does not request their share")
        expectEqual(ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: [], previewRoutes: share)?.purpose,
                    "preview", "preview only")
        let both = ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: share, previewRoutes: share)
        expectEqual(both?.purpose, "program", "Program first")
        expectEqual(both?.participantId, "8", "the sharer")
    }

    static func testTheSharePayloadSitsBeforeTheCamerasAndSpendsNoCameraBudget() {
        let entries = (1...8).map { ZoomSourceBudget.Entry(participantId: "\($0)", purpose: "program") }
        let payloads = AppModel.spineSubscriptionPayloads(entries, audioParticipantIds: [],
            meetingHasParticipants: true, share: ZoomSourceBudget.ShareSubscription(participantId: "8", purpose: "program"))
        expectEqual(payloads[0]["kind"] as? String, "meeting-audio", "meeting audio first")
        expectEqual(payloads[1]["kind"] as? String, "screen-share", "after meeting-audio")
        expectEqual(payloads[1]["participantId"] as? String, "8", "the sharer")
        expectEqual(payloads[1]["purpose"] as? String, "program", "purpose")
        expectEqual(payloads[1]["priority"] as? Int, 5, "priority 5")
        expectEqual(payloads.filter { $0["kind"] as? String == "participant-video" }.count, 8, "all eight cameras stay")
        expectEqual(payloads.filter { $0["kind"] as? String == "screen-share" }.count, 1, "exactly one share")
        let none = AppModel.spineSubscriptionPayloads(entries, audioParticipantIds: [], meetingHasParticipants: true)
        expect(!none.contains { $0["kind"] as? String == "screen-share" }, "no share by default")
    }

    /// The model's real spine path (spineSourceInput -> spineParts), from Program and Preview.
    @MainActor static func testTheModelsSpineFollowsTheBusesAndTheSharer() {
        let model = AppModel.forShareTests(roster: [("7", "Dana"), ("8", "Jordan")], sharing: "8")
        model.setLayers("share", [SceneLayer(id: "share-layer-0", target: .screenShare)])
        model.setLayers("cam", [SceneLayer(id: "cam-layer-0", target: .activeSpeaker)])
        func shares() -> [JSONObject] { model.resolveSpineSubscriptions().filter { $0["kind"] as? String == "screen-share" } }
        model.programSceneId = "cam"; model.previewSceneId = "cam"
        expectEqual(shares().count, 0, "no share layer on either bus: nothing requested")
        model.previewSceneId = "share"
        expectEqual(shares().map { $0["purpose"] as? String ?? "" }, ["preview"], "a cued share scene requests it")
        model.programSceneId = "share"; model.previewSceneId = "cam"
        expectEqual(shares().map { $0["participantId"] as? String ?? "" }, ["8"], "on Program: the sharer's share")
        expectEqual(shares().first?["purpose"] as? String, "program", "Program purpose")
        model.setSharingForTests(nil)
        expectEqual(shares().count, 0, "the share ended: no subscription (the core holds the picture itself)")
        model.setSharingForTests("7")
        expectEqual(shares().first?["participantId"] as? String, "7", "a new sharer")
        expect(!model.resolveSpineSubscriptions().contains {
            $0["kind"] as? String == "participant-video" && $0["participantId"] as? String == "7"
        }, "the sharer's camera is not subscribed: no route names them (sharing adds only the share)")
    }

    /// A speaker change re-subscribes nothing: the share depends only on the sharer and the buses.
    @MainActor static func testASpeakerChangeChangesNoSubscription() {
        let model = AppModel.forShareTests(roster: [("7", "Dana"), ("8", "Jordan")], sharing: "8")
        model.setLayers("share", [SceneLayer(id: "share-layer-0", target: .screenShare),
                                  SceneLayer(id: "share-layer-1", target: .activeSpeaker)])
        model.programSceneId = "share"; model.previewSceneId = "share"
        let before = model.resolveSpineSubscriptions().map(NSDictionary.init)
        model.roster[0].talking = true
        model.multiviewTiles = [MultiviewTile.forShareTests(participantId: "7", activeSpeaker: true)]
        let after = model.resolveSpineSubscriptions().map(NSDictionary.init)
        expectEqual(after, before, "the subscription set is identical across a speaker change")
    }

    @MainActor static func testTheShareHintRidesEverySceneSync() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare)])
        model.programSceneId = "s"
        for _ in 0..<2 {
            let hint = model.sceneSyncCommandsForTests().first { $0["type"] as? String == "set-screen-share-source" }
            expectEqual(hint?["participantId"] as? String, "8", "sent on every sync, not once")
        }
        model.setSharingForTests(nil)
        for _ in 0..<2 {
            let cleared = model.sceneSyncCommandsForTests().first { $0["type"] as? String == "set-screen-share-source" }
            expectEqual(cleared?["participantId"] as? String, "", "the clear rides every sync until one is delivered")
        }
        let never = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: nil)
        never.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare)])
        never.programSceneId = "s"
        expect(!never.sceneSyncCommandsForTests().contains { $0["type"] as? String == "set-screen-share-source" },
               "nobody ever shared: no hint (a fresh core already has \"\")")
        model.setSharingForTests("8")
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "8"; slot.name = "Jordan"; slot.inShow = true
        model.slots[0] = slot
        let types = model.sceneSyncCommandsForTests().map { $0["type"] as? String ?? "" }
        let hintAt = types.firstIndex(of: "set-screen-share-source") ?? -1
        expect(hintAt > (types.firstIndex(of: "load-scene-graph") ?? 99), "after the scene graph: \(types)")
        expect(types.contains("set-source-policy") && types.suffix(from: hintAt + 1).allSatisfy { $0 == "set-source-policy" }
               || !types.contains("set-source-policy"), "source policies stay last: \(types)")
    }

    // A share model on a real (fake) core path: Program s2 carries a share layer.
    @MainActor private static func shareCoreModel() -> (AppModel, FakeTakeCore, ManualTimers, ShareSpineBox) {
        let core = FakeTakeCore()
        let model = takeModel(core)
        let timers = ManualTimers()
        model.timerSleepForTesting = { await timers.sleep($0) }
        model.setAutoAssignInputs(false)
        model.setLayers("s2", [SceneLayer(id: "s2-layer-0", target: .screenShare)])   // Program scene
        let spine = ShareSpineBox()
        model.spineRequestForTesting = { body in spine.append(body); return ["ok": true] }
        return (model, core, timers, spine)
    }

    final class ShareSpineBox: @unchecked Sendable {
        private let lock = NSLock()
        private var _bodies: [JSONObject] = []
        var bodies: [JSONObject] { lock.lock(); defer { lock.unlock() }; return _bodies }
        func append(_ b: JSONObject) { lock.lock(); _bodies.append(b); lock.unlock() }
        var shareSubscriptions: [[JSONObject]] {
            bodies.filter { $0["type"] as? String == "zoom-media-spine-sync" }.map {
                (($0["spinePayload"] as? JSONObject)?["subscriptions"] as? [JSONObject] ?? [])
                    .filter { $0["kind"] as? String == "screen-share" }
            }
        }
    }

    private static func shareHints(_ core: FakeTakeCore, after count: Int) -> [String] {
        core.bodies.dropFirst(count).flatMap { ($0["commands"] as? [JSONObject]) ?? [] }
            .filter { $0["type"] as? String == "set-screen-share-source" }
            .compactMap { $0["participantId"] as? String }
    }

    @MainActor private static func flushUntil(_ timers: ManualTimers, _ condition: () -> Bool) {
        spin(until: { timers.fireAll(); return condition() }, limit: 2)
    }

    private static func sharePeople(sharing: String?) -> JSONObject {
        var entries: [JSONObject] = [fakeStoppedRosterEntry]
        entries[0]["userId"] = "101"
        var other = fakeStoppedRosterEntry; other["userId"] = "102"; other["displayName"] = "mv2"
        entries.append(other)
        for i in entries.indices where entries[i]["userId"] as? String == sharing { entries[i]["sharingScreen"] = true }
        return ["meetingState": "in_meeting", "participants": entries]
    }

    @MainActor static func testASharerChangeReachesTheCoreAndLogsIdsOnly() {
        let (model, core, timers, spine) = shareCoreModel()
        model.applyZoomForTesting(sharePeople(sharing: nil))
        model.syncScenes()
        flushUntil(timers) { !core.bodies.isEmpty }
        expect(!core.bodies.isEmpty, "a scene sync was sent")
        expect(shareHints(core, after: 0).isEmpty, "nobody has shared: the batch is exactly as before C03 (no hint)")
        var sent = core.bodies.count
        ShellLog.clearHarnessLines()
        model.applyZoomForTesting(sharePeople(sharing: "101"))
        flushUntil(timers) { shareHints(core, after: sent).contains("101") && spine.shareSubscriptions.last?.isEmpty == false }
        expectEqual(shareHints(core, after: sent).last, "101", "a share starting reaches the core as the hint")
        expectEqual(spine.shareSubscriptions.last?.first?["participantId"] as? String, "101", "and as the share subscription")
        expect(ShellLog.harnessLines.contains { $0 == "share: sharer none -> 101" }, "logged by id: \(ShellLog.harnessLines)")
        sent = core.bodies.count
        model.applyZoomForTesting(sharePeople(sharing: "102"))
        flushUntil(timers) {
            shareHints(core, after: sent).contains("102")
                && spine.shareSubscriptions.last?.first?["participantId"] as? String == "102"
        }
        expectEqual(spine.shareSubscriptions.last?.first?["participantId"] as? String, "102", "a sharer hand-over")
        sent = core.bodies.count
        model.applyZoomForTesting(sharePeople(sharing: nil))
        flushUntil(timers) { shareHints(core, after: sent).contains("") }
        expectEqual(shareHints(core, after: sent).last, "", "the share ending clears the hint")
        expect(ShellLog.harnessLines.contains { $0 == "share: sharer 102 -> none" }, "the end is logged")
        flushUntil(timers) { spine.shareSubscriptions.last?.isEmpty == true }
        expectEqual(spine.shareSubscriptions.last?.count, 0, "the share subscription is dropped (the core holds the picture)")
        expect(!model.shareHintClearOwed, "the delivered clear is no longer owed")
        sent = core.bodies.count
        model.syncScenes()
        flushUntil(timers) { core.bodies.count > sent }
        expect(core.bodies.count > sent, "another scene sync went out")
        expect(shareHints(core, after: sent).isEmpty, "after the delivered clear nothing more is sent (a fresh core starts at \"\")")
        expect(!ShellLog.harnessLines.contains { $0.hasPrefix("share:") && $0.contains("mv") },
               "no guest display name in a share log line")
    }

    /// The one-shot rule: the hint rides the scene sync, and every core generation gets a
    /// scene sync (onConnected), so a respawned core hears the sharer and the share again.
    @MainActor static func testACoreRespawnReSendsTheHintAndTheShare() {
        let (model, core, timers, spine) = shareCoreModel()
        model.applyZoomForTesting(sharePeople(sharing: "101"))
        flushUntil(timers) { shareHints(core, after: 0).contains("101") && spine.shareSubscriptions.last?.isEmpty == false }
        let sent = core.bodies.count, spines = spine.bodies.count
        model.onConnected()   // the respawned core's handshake
        flushUntil(timers) { shareHints(core, after: sent).contains("101") && spine.bodies.count > spines }
        expectEqual(shareHints(core, after: sent).last, "101", "the new core generation hears the sharer")
        expectEqual(spine.shareSubscriptions.last?.first?["participantId"] as? String, "101",
                    "and the share is subscribed again with no operator action")
    }

    static func testChoosingScreenShareSetsFit() {
        var layer = SceneLayer(id: "x", slotId: 1)   // fill by default
        layer.applyTarget(.screenShare)
        expectEqual(layer.target, .screenShare, "target set")
        expectEqual(layer.fitMode, "fit", "share content is not 16:9")
        layer.applyTarget(.slot(2))
        expectEqual(layer.fitMode, "fit", "leaving the share keeps the operator's fit")
    }

    static func testAHeldShareSaysSo() {
        let jordan = RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)
        let dana = RosterParticipant.forTests(id: "7", name: "Dana")
        let held = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: [], roles: [:], holding: true)
        expectEqual(held.label, "Screen share · held picture", "held label")
        expectEqual(held.warning, "Layer 1: screen share ended. Program is holding the last picture.", "held warning")
        expect(held.participantId == nil, "a share binds nobody")
        let live = LayerTarget.resolve(.screenShare, slotNumber: 2, slots: [], roster: [dana, jordan], roles: [:])
        expectEqual(live.label, "Screen share · Jordan", "the sharer is named")
        expect(live.warning == nil, "no warning while someone shares")
        expect(live.participantId == nil, "the share is not the sharer's camera")
        let none = LayerTarget.resolve(.screenShare, slotNumber: 2, slots: [], roster: [dana], roles: [:])
        expectEqual(none.label, "Screen share · nobody sharing", "nobody sharing")
        expectEqual(none.warning, "Layer 2: nobody is sharing a screen.", "plain sentence (review round 1)")
        let unnamed = RosterParticipant.forTests(id: "8", name: "", sharingScreen: true)
        expectEqual(LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: [unnamed], roles: [:]).label,
                    "Screen share · unnamed guest", "never an empty label part")
    }

    @MainActor static func testTheCardReadsTheCoresHoldFromTheSnapshot() {
        let model = AppModel.forShareTests(roster: [("101", "mv1")], sharing: "101")
        model.setLayers("share-scene", [SceneLayer(id: "share-scene-layer-0", target: .screenShare)])
        model.setLayers("other", [SceneLayer(id: "other-layer-0", target: .screenShare)])
        model.programSceneId = "share-scene"
        model.applySnapshotForTesting(["screenShare": coreShareLive])
        expectEqual(model.layerResolution(sceneId: "share-scene", index: 0).label, "Screen share · mv1", "live")
        model.setSharingForTests(nil)
        model.applySnapshotForTesting(["screenShare": coreShareHeld])
        let held = model.layerResolution(sceneId: "share-scene", index: 0)
        expectEqual(held.label, "Screen share · held picture", "the core holds: the card says so")
        expectEqual(held.warning, "Layer 1: screen share ended. Program is holding the last picture.", "and why")
        expectEqual(model.layerResolution(sceneId: "other", index: 0).label, "Screen share · nobody sharing",
                    "the hold is for its own scene only")
        model.applySnapshotForTesting(["screenShare": coreShareReleased])
        expectEqual(model.layerResolution(sceneId: "share-scene", index: 0).label, "Screen share · nobody sharing",
                    "released after the scene change")
        model.applySnapshotForTesting(["screenShare": coreShareHeld])
        model.applySnapshotForTesting(["captureDevices": [JSONObject]()])   // a snapshot without the node
        expectEqual(model.layerResolution(sceneId: "share-scene", index: 0).label, "Screen share · held picture",
                    "an absent node is unknown: the last reading stands (review round 1)")
    }

    @MainActor static func testTheFakeEnginesRosterNamesTheSharer() {
        let parsed = RosterParticipant.parse([fakeSharerRosterEntry, fakeStoppedRosterEntry.merging(["userId": "102"]) { $1 }])
        expectEqual(parsed.map(\.sharingScreen), [true, false], "sharingScreen maps through")
        let model = AppModel()
        model.roster = parsed
        expectEqual(model.currentSharer?.id, "101", "the first sharing participant is the sharer (the core's rule)")
        model.roster = RosterParticipant.parse([fakeStoppedRosterEntry])
        expect(model.currentSharer == nil, "nobody after the stop")
    }

    // MARK: Task 10: the menu, the strip prompt and the Speaker + Slides starter

    static func testThePromptNamesTheSharerAndTheFirstShareScene() {
        let scenes = [SceneDef.forTests(id: "a", layers: []),
                      SceneDef.forTests(id: "b", layers: [SceneLayer(id: "b-0", target: .screenShare)]),
                      SceneDef.forTests(id: "c", layers: [SceneLayer(id: "c-0", target: .screenShare)])]
        let prompt = SharePrompt.decide(sharerName: "Jordan", scenes: scenes)
        expectEqual(prompt?.text, "Jordan is sharing", "names the sharer")
        expectEqual(prompt?.buttonTitle, "Cue Scene b", "button names the scene it cues (review round 1)")
        expectEqual(prompt?.sceneId, "b", "first share scene in rail order")
        expectEqual(prompt?.canCue, true, "cueable")
        expect(SharePrompt.decide(sharerName: nil, scenes: scenes) == nil, "no sharer, no prompt")
        let cued = SharePrompt.decide(sharerName: "Jordan", scenes: scenes, previewSceneId: "b")
        expectEqual(cued?.sceneId, "b", "still names the share scene")
        expectEqual(cued?.canCue, false, "already on Preview: nothing to cue")
        expectEqual(SharePrompt.decide(sharerName: "Jordan", scenes: scenes, programSceneId: "b")?.canCue, false,
                    "already on Program: the share is on air")
    }
    static func testWithNoShareSceneThePromptPointsAtScenes() {
        let prompt = SharePrompt.decide(sharerName: "Jordan", scenes: [SceneDef.forTests(id: "a", layers: [])])
        expectEqual(prompt?.text, "Jordan is sharing", "still names the sharer")
        expectEqual(prompt?.buttonTitle, "Add a screen share layer in Scenes", "guidance copy")
        expect(prompt?.sceneId == nil, "nothing to cue")
        expectEqual(prompt?.canCue, false, "the button is disabled")
    }
    @MainActor static func testTheCueGoesToPreviewAndNeverTakes() {
        let core = FakeTakeCore()
        let model = takeModel(core)   // Program s2, Preview s1
        let timers = ManualTimers()
        model.timerSleepForTesting = { await timers.sleep($0) }
        model.roster = [RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)]
        model.setLayers("s3", [SceneLayer(id: "s3-layer-0", target: .screenShare)])
        let programBefore = model.programSceneId
        model.cueScreenShareScene(promisedSceneId: model.sharePrompt?.sceneId)
        expectEqual(model.previewSceneId, "s3", "cued to Preview")
        expectEqual(model.programSceneId, programBefore, "Program untouched")
        spin(until: { timers.fireAll(); return !core.bodies.isEmpty }, limit: 2)
        let commands = core.bodies.flatMap { ($0["commands"] as? [JSONObject]) ?? [] }
        expect(!commands.contains { $0["type"] as? String == "begin-take-transition" }, "no Take was started")
        expectEqual(commands.first { $0["type"] as? String == "load-scene-graph" }?["sceneId"] as? String, programBefore,
                    "the core's Program scene is unchanged")
        expectEqual(commands.first { $0["type"] as? String == "set-preview-scene" }?["sceneId"] as? String, "s3",
                    "the share scene goes to the core's Preview")
        expect(!model.takeInFlight, "no Take in flight")
    }
    @MainActor static func testACueIsReCheckedAtTheClick() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.setLayers("a", [SceneLayer(id: "a-0", target: .activeSpeaker)])
        model.setLayers("s", [SceneLayer(id: "s-0", target: .screenShare)])
        model.programSceneId = "a"; model.previewSceneId = "a"
        model.setLayers("s", [SceneLayer(id: "s-0", target: .activeSpeaker)])   // the share layer went after the prompt drew
        model.cueScreenShareScene(promisedSceneId: "s")
        expectEqual(model.previewSceneId, "a", "a scene that no longer shows a share is not cued")
        model.setLayers("s", [SceneLayer(id: "s-0", target: .screenShare)])
        model.setSharingForTests(nil)
        model.cueScreenShareScene(promisedSceneId: "s")
        expectEqual(model.previewSceneId, "a", "nobody sharing any more: nothing is cued")
        model.setSharingForTests("8")
        model.cueScreenShareScene(promisedSceneId: "gone")
        expectEqual(model.previewSceneId, "a", "a removed scene is not cued")
        model.cueScreenShareScene(promisedSceneId: "s")
        expectEqual(model.previewSceneId, "s", "the promised scene, still a share scene, is cued")
    }
    @MainActor static func testTheSpeakerSlidesStarterIsARealTwoLayerScene() {
        let starter = AppModel.starterScenes.first { $0.id == "speaker-slides" }
        expectEqual(starter?.name, "Speaker + Slides", "name")
        expectEqual(starter?.layout, "pip", "layout (review round 1: a layout older builds know)")
        expectEqual(starter?.layers.map(\.target), [.screenShare, .activeSpeaker], "share full-frame, speaker inset")
        expectEqual(starter?.layers.first?.fitMode, "fit", "share fits")
        expectEqual(starter?.layers.last?.fitMode, "fill", "speaker fills")
        let inset = starter?.layers.last
        expect(inset?.x == 0.68 && inset?.y == 0.68 && inset?.width == 0.28 && inset?.height == 0.28, "the inset rect")
        let full = starter?.layers.first
        expect(full?.x == 0 && full?.y == 0 && full?.width == 1 && full?.height == 1, "the full-frame rect")
        expect(starter?.layers.allSatisfy { !$0.workspaceAuthored } == true, "a starter is not operator-authored")
        expectEqual(AppModel.directorSceneMap["speaker-slides"], "speaker-slides", "no longer an alias of pip")
        expectEqual(AppModel.starterSceneIds, ["fullscreen", "two-up", "pip", "speaker-slides"], "catalog order")
    }
    @MainActor static func testTheSpeakerSlidesStarterRoutesTheShareAndTheSpeaker() {
        let model = AppModel()
        let routes = model.buildRoutes(for: "speaker-slides")
        expectEqual(routes.map { $0["mode"] as? String ?? "" }, ["screen-share", "active-speaker"], "the share, then the speaker")
        expect(routes.allSatisfy { $0["participantId"] == nil }, "nobody named: the core binds the share and the speaker")
    }
    @MainActor static func testAnExistingInstallGainsTheStarterOnlyByRestore() {
        let model = AppModel()
        model.scenes = Array(AppModel.starterScenes.prefix(3))   // a show saved before this version
        expect(!model.scenes.contains { $0.id == "speaker-slides" }, "not added behind the operator's back")
        _ = model.restoreStarterScenes()
        expectEqual(model.scenes.map(\.id), AppModel.starterSceneIds, "Restore starters adds it at its catalog place")
        model.removedStarterSceneIds = []
        expect(model.deleteScene("speaker-slides") == nil, "removable")
        expectEqual(model.removedStarterSceneIds, ["speaker-slides"], "a removed starter is recorded as removed")
    }
    static func testTheMenuNowOffersScreenShare() {
        let sections = LayerSourceMenu.sections(slots: [], roster: [], roles: [:], includeScreenShare: true)
        expectEqual(sections[0].items.map(\.title), ["Active speaker", "Screen share"], "Follow section")
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("SceneCanvas.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(text.contains("includeScreenShare: true"), "the layer card's menu offers the share")
        expect(!text.contains("includeScreenShare: false"), "nowhere hidden any more")
    }
    @MainActor static func testAddOverlayOffersTheShareAndItFits() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .activeSpeaker)])
        model.programSceneId = "a"; model.previewSceneId = "s"
        expect(model.addOverlayLayer(placement: "top-right", source: .screenShare) == nil, "added")
        let added = model.scenes.first { $0.id == "s" }?.layers.last
        expectEqual(added?.target, .screenShare, "a share overlay")
        expectEqual(added?.fitMode, "fit", "and it fits")
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("StudioSceneEditing.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(text.contains("placements(\"Screen share\", .screenShare)"), "Add overlay > Live sources offers it")
    }
    @MainActor static func testTheSceneMenuOffersTheShareCue() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: nil)
        model.scenes = []   // no starters: the Speaker + Slides starter is itself a share scene
        model.setLayers("a", [SceneLayer(id: "a-0", target: .activeSpeaker)])
        model.programSceneId = "a"; model.previewSceneId = "a"
        func item() -> MenuItemModel? { MenuBarModel.screenShareCue(model).first { !$0.isSeparator } }
        expectEqual(item()?.title, "Cue screen share scene", "title (sentence case, review round 1)")
        expectEqual(item()?.enabled, false, "nobody sharing: dimmed")
        expectEqual(item()?.reason, "Nobody is sharing a screen.", "and says why")
        model.setSharingForTests("8")
        expectEqual(item()?.enabled, false, "no share scene: dimmed")
        expectEqual(item()?.reason, "Add a screen share layer in Scenes", "and points at Scenes")
        model.setLayers("s", [SceneLayer(id: "s-0", target: .screenShare)])
        expectEqual(item()?.enabled, true, "a share scene: live")
        expectEqual(item()?.action, .shareCue(sceneId: "s"), "it cues that scene by id (the dispatcher re-checks it in full)")
        expect(item()?.shortcut == nil, "no keyboard shortcut (C18 owns the key map)")
        model.previewSceneId = "s"
        expectEqual(item()?.enabled, false, "already on Preview")
        expectEqual(item()?.reason, "Already on Preview", "the rail's own words")
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("MenuBarCommands.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(text.contains("MenuBarModel.screenShareCue(model)"), "the Scene menu installs it")
    }
    static func testTheStripRendersThePromptAndCuesOnly() {
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("ShellApp.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        guard let strip = text.range(of: "struct ReadinessStrip: View") else { expect(false, "the strip exists"); return }
        let body = String(text[strip.lowerBound...].prefix(3200))
        expect(body.contains("model.sharePrompt"), "the strip renders the pure decision")
        expect(body.contains("arrow.up.square"), "the share glyph")
        expect(body.contains("model.performMenu(item)") && body.contains("MenuBarModel.shareStripItem(model)"),
               "the button cues the promised scene, through the one dispatcher (review round 1)")
        expect(body.contains(".accessibilityLabel(prompt.buttonTitle)"), "named for VoiceOver")
        expect(!body.contains("take("), "the strip never Takes")
    }

    // MARK: Task 11: remote control stays as it is (characterization, no product change expected)

    @MainActor static func testRouteSetWithASlotReplacesAShareOrRoleTarget() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare),
                              SceneLayer(id: "s-layer-1", target: .role("host"))])
        _ = model.applyPreviewRoutes(sceneId: "s", routes: SceneRouteMap([("s-layer-0", 2), ("s-layer-1", nil)]))
        let layers = model.scenes.first { $0.id == "s" }!.layers
        expectEqual(layers[0].target, .slot(2), "a slot replaces the share target")
        expectEqual(layers[1].target, .activeSpeaker, "null still means active speaker")
    }
    @MainActor static func testAnUnnamedShareLayerIsLeftAlone() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare), SceneLayer(id: "s-layer-1", slotId: 1)])
        _ = model.applyPreviewRoutes(sceneId: "s", routes: SceneRouteMap([("s-layer-1", 3)]))
        let layers = model.scenes.first { $0.id == "s" }!.layers
        expectEqual(layers[0].target, .screenShare, "untouched")
        expectEqual(layers[0].fitMode, "fill", "and nothing else about it changed")
        expectEqual(layers[1].target, .slot(3), "the named layer moved")
        expectEqual(model.buildRoutes(for: "s")[0]["mode"] as? String, "screen-share", "it still goes out as the share route")
    }
    static func testShareCueIsWindowsOnly() {
        let shares = ControlManifestGenerated.entries.filter { $0.action.id.localizedCaseInsensitiveContains("share") }
        expectEqual(shares.map { $0.action.id }, ["zoom.share.cue"], "the registry exposes one Windows share cue")
        expectEqual(shares.first?.availability, .blocked(workstream: "RC2", label: "Remote control: session and inputs"),
                    "the Mac remote surface reports the share cue as unavailable")
        let fields = ControlManifestGenerated.feedbackFields.map(\.field)
        expect(!fields.contains { $0.localizedCaseInsensitiveContains("share") }, "no share feedback field")
        let routeSet = ControlManifestGenerated.entries.first { $0.action.id == "scene.route.set" }
        expect(routeSet != nil, "scene.route.set still exists")
        expectEqual(routeSet.map { $0.action.params.map(\.name).sorted() } ?? [], ["routeId", "sceneId", "slot"],
                    "with the same three parameters")
    }

    // MARK: Review round 1

    /// A model with no starters: a camera scene "a" on both buses and a share scene "s".
    @MainActor private static func r1Model(sharing: String? = "8") -> AppModel {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: sharing)
        model.scenes = []
        model.setLayers("a", [SceneLayer(id: "a-0", target: .activeSpeaker)])
        model.setLayers("s", [SceneLayer(id: "s-0", target: .screenShare)])
        model.scenes[1].name = "Slides"
        model.programSceneId = "a"; model.previewSceneId = "a"
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        return model
    }

    /// The menu item is built before the click; the click goes through cueScreenShareScene's re-check.
    @MainActor static func testR1TheMenuCueIsReCheckedAtTheClick() {
        var model = r1Model()
        var item = MenuBarModel.screenShareCue(model).first { !$0.isSeparator }!
        expect(item.enabled, "precondition: the item is live")
        model.setSharingForTests(nil)   // the share stops before the menu rebuilds
        model.performScreenShareCue(item, invocation: .pointer)
        expectEqual(model.previewSceneId, "a", "nobody sharing at the click: nothing is cued")
        expectEqual(model.takeStatus, "Nobody is sharing a screen.", "and the refusal is shown on the footer (MenuNotice: menu bar)")
        model = r1Model()
        item = MenuBarModel.screenShareCue(model).first { !$0.isSeparator }!
        model.setLayers("s", [SceneLayer(id: "s-0", target: .activeSpeaker)])   // the share layer goes
        model.performScreenShareCue(item, invocation: .pointer)
        expectEqual(model.previewSceneId, "a", "a scene that no longer shows a share is not cued")
        expectEqual(model.takeStatus, "That scene no longer shows a screen share.", "refusal on the footer")
        model = r1Model()
        item = MenuBarModel.screenShareCue(model).first { !$0.isSeparator }!
        model.performScreenShareCue(item, invocation: .pointer)
        expectEqual(model.previewSceneId, "s", "still valid: cued to Preview")
        expectEqual(model.programSceneId, "a", "never a Take")
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("MenuBarCommands.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(text.contains("MenuItemsView(items: MenuBarModel.screenShareCue(model)) { model.performScreenShareCue($0) }"),
               "the Scene menu sends the click through the re-check")
    }

    @MainActor static func testR1AStripCueRefusalIsShown() {
        let model = r1Model()
        let promised = model.sharePrompt?.sceneId
        model.setSharingForTests(nil)
        expectEqual(model.cueScreenShareScene(promisedSceneId: promised), "Nobody is sharing a screen.", "returned")
        expectEqual(model.studioCommandStatus, "Nobody is sharing a screen.", "and shown where the operator is")
        model.setSharingForTests("8")
        expectEqual(model.cueScreenShareScene(promisedSceneId: "gone"), "That scene no longer shows a screen share.", "gone")
        expect(model.cueScreenShareScene(promisedSceneId: promised) == nil, "valid: no refusal")
        expectEqual(model.cueScreenShareScene(promisedSceneId: promised), "Already on Preview", "a second click")
    }

    /// An older build keeps an unknown layout verbatim and its buildRoutes sent [] for it, so the
    /// core's empty-plan fallback painted a grid of decoded sources: the starter must use a layout
    /// every build knows ("pip": identical rects).
    @MainActor static func testR1TheStarterUsesALayoutOlderBuildsKnow() {
        let starter = AppModel.starterScenes.first { $0.id == "speaker-slides" }
        expectEqual(starter?.layout, "pip", "a known layout")
        expectEqual(starter?.name, "Speaker + Slides", "the name stays")
        expect(AppModel.layoutRects["speaker-slides"] == nil, "no new layout string")
        expectEqual(Set(AppModel.layoutRects.keys), ["single", "two-up", "pip"], "the layouts every build knows")
    }

    @MainActor static func testR1AnUnknownLayoutNeverSendsAnEmptyRouteList() {
        let model = AppModel.forShareTests(roster: [("7", "Dana")], sharing: nil)
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.scenes.append(SceneDef(id: "future", name: "Future", layout: "hologram"))
        let bare = model.buildRoutes(for: "future")
        expectEqual(bare.count, 1, "never zero routes (the core would improvise a grid)")
        expectEqual(bare.first?["mode"] as? String, "fixed", "one blank fixed route")
        expect(bare.first?["participantId"] == nil && bare.first?["captureDeviceId"] == nil && bare.first?["mediaAssetId"] == nil,
               "with no source: nobody is invented, not even the in-show slot")
        model.scenes.append(SceneDef(id: "future2", name: "Future 2", layout: "hologram",
                                     layers: [SceneLayer(id: "future2-layer-0", target: .screenShare)]))
        expectEqual(model.buildRoutes(for: "future2").map { $0["mode"] as? String ?? "" }, ["screen-share"],
                    "an unknown layout with layers sends its layers' routes")
    }

    static func testR1TheButtonNamesTheSceneItCues() {
        var b = SceneDef.forTests(id: "b", layers: [SceneLayer(id: "b-0", target: .screenShare)])
        b.name = "Slides only"
        let prompt = SharePrompt.decide(sharerName: "Jordan", scenes: [SceneDef.forTests(id: "a", layers: []), b])
        expectEqual(prompt?.buttonTitle, "Cue Slides only", "names the scene it cues, never a different one")
        b.name = "  "
        expectEqual(SharePrompt.decide(sharerName: "Jordan", scenes: [b])?.buttonTitle, "Cue the screen share scene",
                    "a blank name never makes an empty title")
    }

    @MainActor static func testR1TheStripSaysWhyTheButtonIsDimmed() {
        let model = r1Model()
        expect(model.sharePrompt?.reason == nil, "cueable: no reason")
        model.previewSceneId = "s"
        expectEqual(model.sharePrompt?.reason, "Already on Preview", "on Preview")
        model.programSceneId = "s"; model.previewSceneId = "a"
        expectEqual(model.sharePrompt?.reason, "Already on Program", "on Program")
        let item = MenuBarModel.screenShareCue(model).first { !$0.isSeparator }
        expectEqual(item?.reason, model.sharePrompt?.reason, "the menu and the strip say the same thing")
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("ShellApp.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(text.contains("if let reason = prompt.reason"), "the strip renders the reason")
    }

    @MainActor static func testR1TheRemoveSentenceNamesTheLayerNotAPerson() {
        let model = sceneEditModel()
        model.roster = [RosterParticipant.forTests(id: "7", name: "Dana", sharingScreen: true)]
        model.assignSlot(2, kind: "zoom", sourceId: "7", name: "Dana")
        model.setParticipantRole("7", role: "host")
        model.mediaAssets = [MediaAsset(id: "bug", name: "Bug", kind: "media-video", relativePath: "b.mov",
                                        filePath: "/tmp/b.mov", naturalWidth: 1, naturalHeight: 1)]
        model.scenes[0].layers = [
            SceneLayer(id: "share", target: .screenShare), SceneLayer(id: "role", target: .role("host")),
            SceneLayer(id: "slot", slotId: 2), SceneLayer(id: "speaker", target: .activeSpeaker),
            SceneLayer(id: "odd", target: .unsupported("hologram")), SceneLayer(id: "m", mediaAssetId: "bug"),
        ]
        let expected = [("share", "Remove the screen share layer from Intro?"), ("role", "Remove the Host layer from Intro?"),
                        ("slot", "Remove the Input 2 layer from Intro?"), ("speaker", "Remove the active speaker layer from Intro?"),
                        ("odd", "Remove the unsupported layer from Intro?"), ("m", "Remove Bug from Intro?")]
        for (id, sentence) in expected {
            let got = model.layerRemoval(sceneId: "s1", layerId: id)?.sentence ?? ""
            expectEqual(got, sentence, "\(id)")
            expect(!got.contains("Dana"), "\(id): never reads as removing a guest")
        }
    }

    @MainActor static func testR1AnAbsentScreenShareNodeKeepsTheLastReading() {
        let model = AppModel.forShareTests(roster: [("101", "mv1")], sharing: nil)
        model.setLayers("share-scene", [SceneLayer(id: "share-scene-layer-0", target: .screenShare)])
        model.programSceneId = "share-scene"
        model.applySnapshotForTesting(["screenShare": coreShareHeld])
        model.applySnapshotForTesting(["captureDevices": [JSONObject]()])   // no node: unknown, not "nothing held"
        expectEqual(model.layerResolution(sceneId: "share-scene", index: 0).label, "Screen share · held picture",
                    "the last known hold stands")
        model.applySnapshotForTesting(["screenShare": coreShareReleased])
        expectEqual(model.layerResolution(sceneId: "share-scene", index: 0).label, "Screen share · nobody sharing",
                    "a node that says released releases it")
        expect(ScreenShareHoldObservation.parse(["captureDevices": [JSONObject]()]) == nil, "absent parses as unknown")
    }

    static func testR1ASharerChangeSyncsScenesOnlyWhenAShareIsOnABus() {
        let share = SceneDef.forTests(id: "s", layers: [SceneLayer(id: "s-0", target: .screenShare)])
        let cam = SceneDef.forTests(id: "c", layers: [SceneLayer(id: "c-0", target: .activeSpeaker)])
        // A closure, not the bare function: a function reference drops the defaulted `slots:` (#1460).
        let rule = { AppModel.sharerChangeNeedsSceneSync($0, $1, $2, $3, $4) }
        expect(!rule("", "8", [share, cam], "c", "c"), "no share layer on Program or Preview: no scene sync")
        expect(rule("", "8", [share, cam], "c", "s"), "a share on Preview: sync")
        expect(rule("8", "", [share, cam], "s", "c"), "a share on Program: sync (the clear and the dropped subscription)")
        expect(!rule("8", "8", [share, cam], "s", "s"), "no change: nothing")
    }

    @MainActor static func testR1TheSharersCameraAndShareAreIndependent() {
        let model = AppModel.forShareTests(roster: [("7", "Dana"), ("8", "Jordan")], sharing: "8")
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "8"; slot.name = "Jordan"; slot.inShow = false
        model.slots[0] = slot
        model.setLayers("p", [SceneLayer(id: "p-0", target: .screenShare), SceneLayer(id: "p-1", slotId: 1)])
        model.programSceneId = "p"; model.previewSceneId = "p"
        func kinds(_ pid: String) -> [String] {
            model.resolveSpineSubscriptions().filter { $0["participantId"] as? String == pid }.compactMap { $0["kind"] as? String }
        }
        expect(kinds("8").contains("participant-video"), "the sharer's CAMERA on a route stays camera-subscribed")
        expect(kinds("8").contains("screen-share"), "and the share is subscribed beside it")
        model.setLayers("p", [SceneLayer(id: "p-0", target: .screenShare)])
        expect(!kinds("8").contains("participant-video"), "a sharer on no route gets no camera subscription")
        expectEqual(kinds("8").filter { $0 == "screen-share" || $0 == "participant-video" }, ["screen-share"],
                    "only the share")
    }

    // MARK: Review round 2

    /// CLAUDE.md "an empty render plan is not draw nothing": every non-Tiles scene sends at least one
    /// route on both buses; a Tiles scene sends none (the wall owns it).
    @MainActor static func testR2EveryNonTilesSceneSendsAtLeastOneRoute() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: nil)   // no in-show guests
        model.scenes = [
            SceneDef(id: "p-single", name: "Single", layout: "single"),
            SceneDef(id: "p-two-up", name: "Two", layout: "two-up"),
            SceneDef(id: "p-pip", name: "Pip", layout: "pip"),
            SceneDef(id: AppModel.soloSceneA, name: AppModel.soloSceneName, layout: "single"),   // no cue captured
            SceneDef(id: "media", name: "Media", layout: "single",
                     layers: [SceneLayer(id: "media-layer-0", mediaAssetId: "gone"),
                              SceneLayer(id: "media-layer-1", mediaAssetId: "gone-too")]),
            SceneDef(id: "future", name: "Future", layout: "hologram"),
            SceneDef(id: "edited", name: "Edited", layout: "single",
                     layers: [SceneLayer(id: "edited-layer-0", slotId: 1), SceneLayer(id: "edited-layer-1")]),
            SceneDef(id: "share", name: "Share", layout: "single",
                     layers: [SceneLayer(id: "share-layer-0", target: .screenShare)]),
            SceneDef(id: "wall", name: "Wall", layout: "single", tiles: TilesSettings()),
        ]
        for layer in ["edited-layer-0", "edited-layer-1"] { model.removeLayer(sceneId: "edited", layerId: layer) }
        for scene in model.scenes where scene.id != "wall" {
            for program in [true, false] {
                let routes = model.buildRoutes(for: scene.id, isProgram: program)
                expect(!routes.isEmpty, "\(scene.id) (program: \(program)) sends at least one route")
            }
        }
        expectEqual(model.buildRoutes(for: "wall").count, 0, "a Tiles scene sends no route: never a blank beside the wall")
        for id in ["media", AppModel.soloSceneA, "future"] {
            let routes = model.buildRoutes(for: id)
            expectEqual(routes.count, 1, "\(id): exactly one route")
            expectEqual(routes.first?["mode"] as? String, "fixed", "\(id): the blank fixed route")
            expect(routes.first?["participantId"] == nil && routes.first?["captureDeviceId"] == nil
                   && routes.first?["mediaAssetId"] == nil, "\(id): no source, nobody invented")
        }
        expectEqual(model.buildRoutes(for: "share").first?["mode"] as? String, "screen-share",
                    "a share-only scene still sends its share route (the core may hold the picture)")
    }

    /// The blank route carries what the scene would otherwise carry: the logo bug rides it (never on a solo cue,
    /// which never carries the bug).
    @MainActor static func testR2TheBlankRouteKeepsTheLogoBug() {
        let model = AppModel.forShareTests(roster: [], sharing: nil)
        model.scenes = [SceneDef(id: "future", name: "Future", layout: "hologram"),
                        SceneDef(id: AppModel.soloSceneA, name: AppModel.soloSceneName, layout: "single")]
        model.logoBug = MediaAsset(id: "bug", name: "Bug", kind: "media-video", relativePath: "b.png",
                                   filePath: "/tmp/b.png", naturalWidth: 100, naturalHeight: 50)
        let routes = model.buildRoutes(for: "future")
        expectEqual(routes.map { $0["routeId"] as? String ?? "" }, ["future-0", "future-bug"], "blank, then the bug on top")
        expectEqual(routes.last?["mediaAssetId"] as? String, "bug", "the bug is not removed")
        expectEqual(routes.last?["zIndex"] as? Int, 1, "topmost")
        expectEqual(model.buildRoutes(for: AppModel.soloSceneA).map { $0["routeId"] as? String ?? "" },
                    ["\(AppModel.soloSceneA)-0"], "a solo cue never carries the bug (as when it has a source)")
    }

    /// An all-blank scene says why: the layer card for a missing media layer, and the rail for a scene with no layer.
    @MainActor static func testR2ABlankSceneSaysWhy() {
        let model = AppModel.forShareTests(roster: [], sharing: nil)
        model.scenes = [
            SceneDef(id: "media", name: "Media", layout: "single", layers: [SceneLayer(id: "media-layer-0", mediaAssetId: "gone")]),
            SceneDef(id: "future", name: "Future", layout: "hologram"),
            SceneDef(id: AppModel.soloSceneA, name: AppModel.soloSceneName, layout: "single"),
            SceneDef(id: "fine", name: "Fine", layout: "single"),
        ]
        expectEqual(model.layerResolution(sceneId: "media", index: 0).warning,
                    "Layer 1: its media is no longer in the media bin, so this layer is blank.", "the card says why")
        expectEqual(model.blankSceneReason("media"), "Media shows nothing: its media is no longer in the media bin.", "media")
        expectEqual(model.blankSceneReason("future"), "Future shows nothing: its layout is not supported by this version.",
                    "unknown layout")
        expectEqual(model.blankSceneReason(AppModel.soloSceneA), "The one-up cue shows nothing: it has no source.", "solo")
        expect(model.blankSceneReason("fine") == nil, "a scene with routes has no reason")
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("ShellApp.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(text.contains("model.busBlankReasons") && text.contains("reasons.program") && text.contains("reasons.preview"),
               "the scene rail shows the reason for Program and Preview (computed once per change, review round 1)")
    }

    /// The menu click on the wire: Preview only, no Take command.
    @MainActor static func testR2TheMenuCueSendsNoTakeOnTheWire() {
        let core = FakeTakeCore()
        let model = takeModel(core)   // Program s2, Preview s1
        let timers = ManualTimers()
        model.timerSleepForTesting = { await timers.sleep($0) }
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.roster = [RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)]
        model.setLayers("s3", [SceneLayer(id: "s3-layer-0", target: .screenShare)])
        let item = MenuBarModel.screenShareCue(model).first { !$0.isSeparator }!
        model.performScreenShareCue(item, invocation: .pointer)
        spin(until: { timers.fireAll(); return !core.bodies.isEmpty }, limit: 2)
        let commands = core.bodies.flatMap { ($0["commands"] as? [JSONObject]) ?? [] }
        expect(!core.bodies.isEmpty, "a scene sync went out")
        expect(!commands.contains { $0["type"] as? String == "begin-take-transition" }, "no Take command on the wire")
        expectEqual(commands.first { $0["type"] as? String == "load-scene-graph" }?["sceneId"] as? String, "s2",
                    "the core's Program scene is unchanged")
        expectEqual(commands.first { $0["type"] as? String == "set-preview-scene" }?["sceneId"] as? String, "s3",
                    "the share scene goes to the core's Preview")
        expect(!model.takeInFlight, "no Take in flight")
    }
}

// Test-only helpers for this file.
extension AppModel {
    /// forLayerTargetTests with no roles, and `sharing` (an id in `roster`) sharing a screen.
    static func forShareTests(roster people: [(String, String)], sharing: String?) -> AppModel {
        let model = forLayerTargetTests(roster: people, roles: [:])
        model.setSharingForTests(sharing)
        return model
    }
    /// Exactly one roster member (or nobody) shares.
    func setSharingForTests(_ id: String?) {
        for i in roster.indices { roster[i].sharingScreen = roster[i].id == id }
    }
}

extension SceneDef {
    static func forTests(id: String, layers: [SceneLayer]) -> SceneDef {
        SceneDef(id: id, name: "Scene \(id)", layout: "single", layers: layers)
    }
}

extension MultiviewTile {
    static func forShareTests(participantId: String, activeSpeaker: Bool) -> MultiviewTile {
        MultiviewTile(id: "zoom:" + participantId, label: "", role: "source", tally: "none",
                      activeSpeaker: activeSpeaker, x: 0, y: 0, w: 0.5, h: 0.5, participantId: participantId)
    }
}
