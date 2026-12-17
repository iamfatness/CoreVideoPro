// #1460: the Zoom screen share Show Input and its A1 strip on the Mac (Windows parity:
// ZoomMediaSpinePayloadBuilderTests, MixerChannelSetPolicyTests, StudioViewModelAudioStatusTests,
// ZoomScreenShareInputTests, GuestAvSyncControllerTests). Its own file and case list so parallel
// Mac branches do not collide; the one shared edit is its name on ShellTests' case line.

import Foundation

extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var shareInputCases: [(String, () -> Void)] {
        [
            // Subscription (Windows ZoomMediaSpinePayloadBuilderTests).
            ("1460/share-audio-subscribed-whenever-someone-shares", testShareAudioIsSubscribedWheneverSomeoneShares),
            ("1460/share-audio-wire-order", testShareAudioSitsAfterTheShareAndBeforeTheCameras),
            ("1460/share-input-warms-share-at-preview", testAShareInputInTheShowWarmsTheShareAtPreview),
            ("1460/model-spine-reads-the-share-input", testTheModelsSpineReadsTheShareInput),
            ("1460/sharer-change-repushes-spine", testASharerChangeRePushesTheSpineWithNoShareScene),
            // A1 strip (MixerChannelSetPolicyTests, StudioViewModelAudioStatusTests).
            ("1460/share-strip-is-not-a-guest", testTheShareStripIsNotAGuestChannel),
            ("1460/share-strip-always-present", testTheShareStripIsAlwaysPresentAndLabelled),
            ("1460/share-sends-seeded-in-per-guest-iso-only", testShareSendsAreSeededInPerGuestIsoOnly),
            ("1460/operator-share-routing-wins-and-persists", testTheOperatorsShareRoutingWinsAndPersists),
            ("1460/share-routing-restored-at-launch", testTheShareRoutingIsRestoredAtLaunch),
            // Show Input (ZoomScreenShareInputTests).
            ("1460/picker-offers-share-input-once", testThePickerOffersTheShareInputToOneSlot),
            ("1460/assign-share-input-no-ids-one-per-show", testAssigningTheShareInputNeedsNoIdsAndIsOnePerShow),
            ("1460/share-input-layer-is-the-share-route", testALayerOnTheShareInputIsTheShareRoute),
            ("1460/share-checks-resolve-the-input", testEveryShareCheckResolvesTheInputFirst),
            ("1460/share-input-pick-and-add-fit", testPickingOrAddingTheShareInputFits),
            ("1460/share-input-audio-and-no-iso", testTheShareInputsAudioIsTheShareStripWithNoIso),
            ("1460/share-input-one-per-show-on-load-save", testRosterLoadAndSaveKeepOneShareInput),
        ]
    }

    // ── subscription ────────────────────────────────────────────────────────

    private static func shareAudio(_ payloads: [JSONObject]) -> [JSONObject] {
        payloads.filter { $0["kind"] as? String == "screen-share-audio" }
    }

    static func testShareAudioIsSubscribedWheneverSomeoneShares() {
        var input = ZoomSourceBudget.Input()
        input.participants = [("101", true), ("109", false)]
        input.programRoutes = [["mode": "fixed", "participantId": "101"]]
        input.sharerId = "109"
        let sharing = ZoomSourceBudget.spineParts(input, names: [:]).subscriptions
        expectEqual(shareAudio(sharing).count, 1, "one screen-share-audio while someone shares, with no share route")
        expectEqual(shareAudio(sharing).first?["participantId"] as? String, "0", "keyed at 0, never the sharer")
        expectEqual(shareAudio(sharing).first?["purpose"] as? String, "program", "purpose program")
        expectEqual(shareAudio(sharing).first?["priority"] as? Int, 1, "priority 1")
        expect(!sharing.contains { $0["kind"] as? String == "screen-share" },
               "no share VIDEO without a share route or a share input")
        input.sharerId = nil
        expect(shareAudio(ZoomSourceBudget.spineParts(input, names: [:]).subscriptions).isEmpty, "nobody shares: none")
        input.sharerId = "  "
        expect(shareAudio(ZoomSourceBudget.spineParts(input, names: [:]).subscriptions).isEmpty, "a blank id is nobody")
    }

    static func testShareAudioSitsAfterTheShareAndBeforeTheCameras() {
        let payloads = AppModel.spineSubscriptionPayloads(
            [ZoomSourceBudget.Entry(participantId: "101", purpose: "program")], audioParticipantIds: ["101"],
            meetingHasParticipants: true, share: ZoomSourceBudget.ShareSubscription(participantId: "109", purpose: "preview"),
            shareAudio: true)
        expectEqual(payloads.map { $0["kind"] as? String ?? "" },
                    ["meeting-audio", "screen-share", "screen-share-audio", "participant-video", "participant-audio"],
                    "Windows order: meeting audio, share video, share audio, cameras, guest audio")
        let none = AppModel.spineSubscriptionPayloads([], audioParticipantIds: [], meetingHasParticipants: true)
        expect(shareAudio(none).isEmpty, "no share audio by default")
    }

    static func testAShareInputInTheShowWarmsTheShareAtPreview() {
        let share: [JSONObject] = [["mode": "screen-share"]]
        expectEqual(ZoomSourceBudget.shareSubscription(sharerId: "9", programRoutes: [], previewRoutes: [],
                                                       shareInputInShow: true)?.purpose,
                    "preview", "a share input in the show subscribes the share at preview")
        expectEqual(ZoomSourceBudget.shareSubscription(sharerId: "9", programRoutes: share, previewRoutes: [],
                                                       shareInputInShow: true)?.purpose,
                    "program", "a Program share route still wins")
        expect(ZoomSourceBudget.shareSubscription(sharerId: nil, programRoutes: [], previewRoutes: [],
                                                  shareInputInShow: true) == nil, "nobody sharing: nothing")
        expect(ZoomSourceBudget.shareSubscription(sharerId: "9", programRoutes: [], previewRoutes: []) == nil,
               "no input, no route: nothing (unchanged)")
    }

    @MainActor static func testTheModelsSpineReadsTheShareInput() {
        let model = AppModel.forShareTests(roster: [("7", "Dana"), ("8", "Jordan")], sharing: "8")
        model.scenes = []
        model.setLayers("cam", [SceneLayer(id: "cam-layer-0", target: .activeSpeaker)])
        model.programSceneId = "cam"; model.previewSceneId = "cam"
        func video() -> [JSONObject] { model.resolveSpineSubscriptions().filter { $0["kind"] as? String == "screen-share" } }
        expect(!model.spineSourceInput().shareInputInShow, "no share input yet")
        expect(video().isEmpty, "no share layer and no share input: no share video")
        expectEqual(shareAudio(model.resolveSpineSubscriptions()).count, 1, "but share audio is subscribed")
        model.assignSlot(3, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        expect(model.spineSourceInput().shareInputInShow, "an in-show share input is read")
        expectEqual(video().first?["purpose"] as? String, "preview", "and warms the share at preview")
        model.toggleSlotInShow(3)
        expect(!model.spineSourceInput().shareInputInShow, "a parked share input is not in the show")
        model.setSharingForTests(nil)
        expect(shareAudio(model.resolveSpineSubscriptions()).isEmpty, "nobody shares: no share audio")
    }

    @MainActor static func testASharerChangeRePushesTheSpineWithNoShareScene() {
        let model = AppModel.forShareTests(roster: [], sharing: nil)
        model.scenes = []
        model.setLayers("cam", [SceneLayer(id: "cam-layer-0", target: .activeSpeaker)])
        model.programSceneId = "cam"; model.previewSceneId = "cam"
        func people(_ sharing: String?) -> JSONObject {
            ["meetingState": "in_meeting", "participants": ["101", "102"].map { id -> JSONObject in
                ["userId": id, "displayName": "Guest \(id)", "videoOn": true, "sharingScreen": id == sharing]
            }]
        }
        model.applyZoomForTesting(people(nil))
        let before = model.spineSyncRequests
        model.applyZoomForTesting(people("101"))
        expect(model.spineSyncRequests > before,
               "a share starting re-pushes the spine (share audio) though no bus shows a share")
        let started = model.spineSyncRequests
        model.applyZoomForTesting(people(nil))
        expect(model.spineSyncRequests > started, "and so does it ending")
    }

    // ── A1 strip ────────────────────────────────────────────────────────────

    static func testTheShareStripIsNotAGuestChannel() {
        let id = AudioConsolePolicy.shareAudioId
        expectEqual(id, "zoom-share-audio", "the core's mixer source id")
        expect(!AudioConsolePolicy.isZoomParticipantChannel(id), "not a participant channel (no guest lip-sync trim)")
        expect(!AudioConsolePolicy.isMeterOnly(id, mode: .programMix), "never meter-only: its fader always applies")
        expectEqual(ZoomSourceBudget.screenShareAudioKind, "screen-share-audio", "the subscription kind")
    }

    @MainActor static func testTheShareStripIsAlwaysPresentAndLabelled() {
        let model = AppModel()
        expect(model.expectedAudioSourceIds.contains(AudioConsolePolicy.shareAudioId),
               "no meeting, no share input: the strip still exists (fader law; ruling 2)")
        model.refreshStrips()
        expect(model.strips.contains { $0.id == AudioConsolePolicy.shareAudioId }, "a strip on the console")
        expectEqual(model.audioSourceLabel(AudioConsolePolicy.shareAudioId), "Zoom screen share", "Windows label")
        expectEqual(AudioConsolePolicy.expectedSourceIds(meetingAudio: true, zoomAudioIds: ["11"], captureAudioIds: [],
                                                         mediaStrip: false, shareAudio: true),
                    ["zoom-mix", "11", "zoom-share-audio"], "one strip, after the meeting's own")
    }

    private static func shareBuses(_ sends: [JSONObject]) -> [String] {
        sends.filter { $0["sourceId"] as? String == AudioConsolePolicy.shareAudioId }
            .compactMap { $0["busId"] as? String }.sorted()
    }

    static func testShareSendsAreSeededInPerGuestIsoOnly() {
        let iso = AudioConsolePolicy.baseRoutingSends(zoomAudioIds: [], captureAudioIds: [], mediaRouted: false,
                                                      operatorEdits: [:], zoomAudioMode: .perGuestIso,
                                                      shareAudio: true)
        expectEqual(shareBuses(iso), AudioConsolePolicy.defaultSendBuses.sorted(),
                    "perGuestIso: master, pgm-l, pgm-r, stream, mon")
        expect(iso.allSatisfy { ($0["gainDb"] as? Double) == 0 }, "at unity")
        let mix = AudioConsolePolicy.baseRoutingSends(zoomAudioIds: [], captureAudioIds: [], mediaRouted: false,
                                                      operatorEdits: [:], zoomAudioMode: .programMix,
                                                      meetingAudio: true, shareAudio: true)
        expectEqual(shareBuses(mix), [], "programMix: the share row starts unrouted (pending the live check)")
        expect(AudioConsolePolicy.seedsShareAudioProgramSends(.perGuestIso), "the one policy point: perGuestIso")
        expect(!AudioConsolePolicy.seedsShareAudioProgramSends(.programMix), "the one policy point: not programMix")
        let owned = AudioConsolePolicy.baseRoutingSends(
            zoomAudioIds: [], captureAudioIds: [], mediaRouted: false, operatorEdits: [:], zoomAudioMode: .perGuestIso,
            shareAudio: true, shareAudioRouting: [PersistedAudioRoutingSend(busId: "stream", gainDb: -4)])
        expectEqual(shareBuses(owned), ["stream"], "operator routing replaces the seed")
        expectEqual(owned.first?["gainDb"] as? Double, -4, "at the operator's gain")
        let empty = AudioConsolePolicy.baseRoutingSends(
            zoomAudioIds: [], captureAudioIds: [], mediaRouted: false, operatorEdits: [:], zoomAudioMode: .perGuestIso,
            shareAudio: true, shareAudioRouting: [])
        expectEqual(shareBuses(empty), [], "an operator who unrouted everything stays unrouted")
    }

    @MainActor static func testTheOperatorsShareRoutingWinsAndPersists() {
        let model = AppModel()
        let id = AudioConsolePolicy.shareAudioId
        expectEqual(shareBuses(model.routingBaseSends()), AudioConsolePolicy.defaultSendBuses.sorted(), "seeded")
        expect(model.zoomShareAudioRouting == nil && model.currentPrefs().zoomShareAudioRouting == nil,
               "never touched: nothing persisted")
        model.removeSend(source: id, bus: "master")
        expectEqual(shareBuses(model.routingBaseSends()), ["mon", "pgm-l", "pgm-r", "stream"], "master unrouted")
        expectEqual(model.zoomShareAudioRouting?.map(\.busId), ["mon", "pgm-l", "pgm-r", "stream"],
                    "the first edit makes the routing the operator's")
        expectEqual(model.currentPrefs().zoomShareAudioRouting, model.zoomShareAudioRouting, "and it is saved")
        model.zoomAudioSourceIds = ["11"]
        model.refreshStrips()
        expect(!shareBuses(model.routingBaseSends()).contains("master"), "a later sync never re-seeds master")
        model.setZoomAudioMode(.programMix)
        expectEqual(shareBuses(model.routingBaseSends()), ["mon", "pgm-l", "pgm-r", "stream"],
                    "the operator's routing stands in programMix too")
        model.removeSend(source: "11", bus: "stream")
        expectEqual(model.zoomShareAudioRouting?.count, 4, "another row's edit leaves the share routing alone")
    }

    @MainActor static func testTheShareRoutingIsRestoredAtLaunch() {
        var prefs = ShellPrefs()
        prefs.zoomShareAudioRouting = [PersistedAudioRoutingSend(busId: "stream", gainDb: -2)]
        let model = AppModel()
        model.applyRestoredPrefs(prefs)
        expectEqual(shareBuses(model.routingBaseSends()), ["stream"], "the saved routing is the row after a launch")
        let data = (try? JSONEncoder().encode(prefs)) ?? Data()
        let back = try? JSONDecoder().decode(ShellPrefs.self, from: data)
        expectEqual(back?.zoomShareAudioRouting, prefs.zoomShareAudioRouting, "round-trips through the file")
        let fresh = AppModel()
        fresh.applyRestoredPrefs(ShellPrefs())
        expectEqual(shareBuses(fresh.routingBaseSends()), AudioConsolePolicy.defaultSendBuses.sorted(),
                    "an older file (no key) seeds the defaults")
    }

    // ── Show Input ──────────────────────────────────────────────────────────

    private static func shareOption(_ groups: [(title: String, options: [SourcePickerOption])]) -> SourcePickerOption? {
        groups.first { $0.title == "Zoom" }?.options.first { $0.kind == ZoomScreenShareInput.kind }
    }

    @MainActor static func testThePickerOffersTheShareInputToOneSlot() {
        let offered = SourcePickerCatalog.groups(roster: [], devices: [], current: nil, offerZoomShare: true)
        expectEqual(shareOption(offered)?.label, "Zoom screen share", "listed in the Zoom group with no meeting")
        expectEqual(shareOption(offered)?.sourceKey, "zoom-share", "keyed zoom-share, never a zoom: guest id")
        expect(shareOption(SourcePickerCatalog.groups(roster: [], devices: [], current: nil)) == nil,
               "not offered unless the caller offers it")
        let model = AppModel()
        expect(ZoomScreenShareInput.offered(to: 2, slots: model.slots), "no holder: every slot is offered it")
        model.assignSlot(4, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        expect(ZoomScreenShareInput.offered(to: 4, slots: model.slots), "its holder keeps it")
        expect(!ZoomScreenShareInput.offered(to: 2, slots: model.slots), "no other slot is offered it")
        expectEqual(SourceType.of(kind: ZoomScreenShareInput.kind, sourceId: "", vendor: nil).category, "Zoom",
                    "listed under Zoom in the Sources filter")
        let slot = model.slots.first { $0.id == 4 }!
        expect(shareOption(SourcePickerCatalog.groups(roster: [], devices: [], current: slot, offerZoomShare: true)) != nil
               && !SourcePickerCatalog.groups(roster: [], devices: [], current: slot, offerZoomShare: true)
                .contains { $0.title == "Saved" }, "its holder's picker shows it, never as a missing source")
    }

    @MainActor static func testAssigningTheShareInputNeedsNoIdsAndIsOnePerShow() {
        let model = AppModel()
        model.assignSlot(2, kind: ZoomScreenShareInput.kind, sourceId: "ignored", name: ZoomScreenShareInput.label)
        let slot = model.slots.first { $0.id == 2 }
        expectEqual(slot?.kind, "zoom-share", "assigned")
        expectEqual(slot?.sourceId, "", "with no participant or device id")
        expectEqual(slot?.sourceKey, "zoom-share", "its key is the kind")
        expect(slot?.inShow == true && slot?.offline == false, "in the show, never offline")
        expectEqual(slot?.name, "Zoom screen share", "named")
        model.assignSlot(5, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        expectEqual(model.slots.first { $0.id == 5 }?.kind, "unassigned", "a second share input is refused")
        expectEqual(model.sourcesStatus, ZoomScreenShareInput.refusedSecond, "and says why")
        expect(AppModel.multiviewSourcePayloads(model.slots).isEmpty, "no wall tile (the core has no share tile kind)")
        expectEqual(ControlSourceId.windowsKind(of: slot!, devices: []), "ZoomScreenShare", "the Windows kind name")
    }

    @MainActor static func testALayerOnTheShareInputIsTheShareRoute() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.assignSlot(3, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .slot(3))])
        let route = model.buildRoutes(for: "s")[0]
        expectEqual(route["mode"] as? String, "screen-share", "the screen-share route (Windows ApplySlotRoute)")
        expectEqual(route["audioRole"] as? String, "audience", "audience audio, like the share mode")
        expect(route["participantId"] == nil && route["captureDeviceId"] == nil, "no ids: the core binds the sharer")
        // A preset scene that fills a cell with the share input fits it.
        model.scenes.append(SceneDef(id: "p", name: "P", layout: "single"))
        model.slots = model.slots.map { var s = $0; if s.id != 3 { s.kind = "unassigned" }; return s }
        let preset = model.buildRoutes(for: "p")[0]
        expectEqual(preset["mode"] as? String, "screen-share", "a preset cell on the input is the share route")
        expectEqual(preset["fitMode"] as? String, "fit", "and fits")
        let seeded = AppModel.seedLayers(sceneId: "p", layout: "single", inShow: model.inShowSlots)
        expectEqual(seeded.first?.fitMode, "fit", "a seeded preset layer on the input fits")
    }

    @MainActor static func testEveryShareCheckResolvesTheInputFirst() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.scenes = []
        model.assignSlot(3, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        let layer = SceneLayer(id: "s-layer-0", target: .slot(3))
        model.setLayers("s", [layer])
        expect(ZoomScreenShareInput.isShareLayer(.slot(3), slots: model.slots), "a layer on the input is a share layer")
        expect(!ZoomScreenShareInput.isShareLayer(.slot(4), slots: model.slots), "another slot is not")
        expect(SharePrompt.showsShare(model.scenes[0], slots: model.slots), "the share cue finds its scene")
        expect(!SharePrompt.showsShare(model.scenes[0]), "which the stored target alone misses")
        expectEqual(model.sharePrompt?.sceneId, "s", "the prompt cues it, never 'Add a screen share layer'")
        let resolved = LayerTarget.resolve(.slot(3), slotNumber: 1, slots: model.slots, roster: model.roster, roles: [:])
        expectEqual(resolved.label, "Input 3 · Screen share · Jordan", "the card names the sharer")
        model.setSharingForTests(nil)
        let idle = LayerTarget.resolve(.slot(3), slotNumber: 1, slots: model.slots, roster: model.roster, roles: [:])
        expectEqual(idle.warning, "Layer 1: nobody is sharing a screen.", "and warns like a share layer")
        expectEqual(model.blankSceneReason("s"),
                    "Scene s: nobody is sharing a screen, so its screen share layer is blank.", "the rail says so too")
        expect(AppModel.sharerChangeNeedsSceneSync("", "8", model.scenes, "s", "", slots: model.slots),
               "a sharer change re-syncs a bus scene with a share-input layer")
    }

    @MainActor static func testPickingOrAddingTheShareInputFits() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.assignSlot(3, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        model.assignSlot(4, kind: "capture", sourceId: "cam", name: "Cam")
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .slot(4))])
        model.chooseLayerTarget(sceneId: "s", layerId: "s-layer-0", .slot(3))
        expectEqual(model.scenes.first { $0.id == "s" }?.layers.first?.fitMode, "fit", "picking the input fits")
        model.updateLayer(sceneId: "s", layerId: "s-layer-0") { $0.fitMode = "fill" }
        model.chooseLayerTarget(sceneId: "s", layerId: "s-layer-0", .slot(4))
        expectEqual(model.scenes.first { $0.id == "s" }?.layers.first?.fitMode, "fill",
                    "only on the pick: a later operator fit stands")
        model.programSceneId = "a"; model.previewSceneId = "s"
        expect(model.addOverlayLayer(placement: "top-right", source: .slot(3)) == nil, "added")
        expectEqual(model.scenes.first { $0.id == "s" }?.layers.last?.fitMode, "fit", "adding a layer on it fits")
    }

    @MainActor static func testTheShareInputsAudioIsTheShareStripWithNoIso() {
        let model = AppModel()
        model.assignSlot(3, kind: ZoomScreenShareInput.kind, sourceId: "", name: ZoomScreenShareInput.label)
        model.refreshStrips()
        let slot = model.slots.first { $0.id == 3 }!
        let context = SourceMenu.context(model, slot: slot)
        expectEqual(context.audioChannel, AudioConsolePolicy.shareAudioId, "its audio is the fixed share strip")
        expect(!context.isoAvailable, "no ISO toggle")
        expectEqual(model.strips.filter { $0.id == AudioConsolePolicy.shareAudioId }.count, 1, "no second strip")
        model.toggleSlotIso(3)
        expect(!model.isoSelectedSourceIds.contains("zoom-share"), "ISO cannot be armed on it")
        expectEqual(ZoomScreenShareInput.audioSummary, "Zoom screen-share audio (A1 strip)", "the audio column (Windows)")
    }

    @MainActor static func testRosterLoadAndSaveKeepOneShareInput() {
        let records = [
            PersistedSlot(slotId: 2, kind: "zoom-share", sourceId: "", name: "", inShow: false),
            PersistedSlot(slotId: 5, kind: "zoom-share", sourceId: "", name: "", inShow: true),
            PersistedSlot(slotId: 7, kind: "zoom-share", sourceId: "", name: "", inShow: true),
            PersistedSlot(slotId: 1, kind: "capture", sourceId: "cam", name: "Cam", inShow: true),
        ]
        let kept = ZoomScreenShareInput.enforceOne(records)
        expectEqual(kept.records.filter { $0.kind == "zoom-share" }.map(\.slotId), [5], "the lowest IN-SHOW share slot")
        expectEqual(kept.records.count, 2, "the capture slot is untouched")
        expectEqual(kept.warnings.count, 2, "one warning per unassigned duplicate")
        let parked = ZoomScreenShareInput.enforceOne([records[0], PersistedSlot(slotId: 9, kind: "zoom-share")])
        expectEqual(parked.records.map(\.slotId), [2], "else the lowest parked one")
        ShellLog.clearHarnessLines()
        let model = AppModel()
        model.restoreSlotAssignments(records)
        expectEqual(model.slots.filter { $0.kind == "zoom-share" }.map(\.id), [5], "load keeps one")
        expect(model.slots.first { $0.id == 5 }?.offline == false, "restored live (no source to go missing)")
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("WARNING show-inputs: slot 2 also held") },
               "the unassigned duplicate is logged: \(ShellLog.harnessLines)")
        let saved = model.currentPrefs().showInputSlots ?? []
        expectEqual(saved.filter { $0.kind == "zoom-share" }.map(\.slotId), [5], "save keeps it (it names no person)")
    }
}
