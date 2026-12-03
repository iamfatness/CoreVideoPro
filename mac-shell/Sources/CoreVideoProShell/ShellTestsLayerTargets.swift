// C03 PR A: explicit layer targets and role routes
// (docs/superpowers/plans/2026-12-03-mac-c03-zoom-screen-share.md, Tasks 1 to 3).
// Its own file so parallel Mac branches extending ShellTests.swift do not collide.

import Foundation

extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var layerTargetCases: [(String, () -> Void)] {
        [
            ("layer-target/old-file-active-speaker", testAnOldFileLoadsAsActiveSpeaker),
            ("layer-target/every-target-round-trips", testEveryTargetRoundTrips),
            ("layer-target/unknown-follow-or-role", testAnUnknownFollowOrRoleIsKeptNeverAFallback),
            ("layer-target/slot-id-reads-writes-target", testSlotIdStillReadsAndWritesTheTarget),
            ("layer-target/role-route-carries-holder", testARoleRouteCarriesItsHoldersId),
            ("layer-target/role-no-holder-sends-no-participant", testARoleWithNoHolderSendsNoParticipant),
            ("layer-target/holder-who-left-not-sent", testAHolderWhoLeftIsNotSent),
            ("layer-target/role-holder-enters-budget", testARoleHolderEntersTheBudgetAsAFixedRoute),
            ("layer-target/label-and-warning-table", testTheLabelAndWarningTable),
            ("layer-target/menu-sectioned-share-hidden", testTheMenuIsSectionedAndHidesShareUntilTheCoreLands),
            ("layer-target/used-by-lists-scenes", testUsedByListsTheScenesThatTargetARole),
            ("layer-target/departed-holder-resent-to-core", testADepartedHolderIsResentToTheCoreWithNoId),
            ("layer-target/role-change-pushes-scenes", testARoleChangePushesScenesToTheCore),
            ("layer-target/unassigned-slot-renders-blank", testALayerWhoseSlotWasUnassignedRendersBlankWithAWarning),
            ("layer-target/role-route-matches-slot-route", testARoleRouteCarriesTheHoldersKeyExactlyLikeASlotRoute),
            ("layer-target/role-layer-save-restore", testARoleLayerSurvivesSaveAndRestore),
            // Post-merge (#1307 strict settings decoding meets the target fields).
            ("layer-target/decoder-reads-follow-and-role", testTheLayerDecoderReadsFollowAndRole),
            ("layer-target/wrong-typed-target-is-damage", testAWrongTypedTargetIsDamage),
            ("layer-target/missing-target-keeps-old-default", testAMissingTargetKeepsTheOldDefault),
            ("layer-target/every-kind-file-reloads-equal", testAFileWithEveryTargetKindReloadsLoadedAndEqual),
            // Coordinator review of 390954e4f.
            ("layer-target/unknown-role-kept-blank-and-resaved", testAnUnknownRoleIdIsKeptRendersBlankAndResaves),
            ("layer-target/unknown-follow-kept-blank-and-resaved", testAnUnknownFollowIsKeptRendersBlankAndResaves),
            ("layer-target/hand-written-decoders-read-every-field", testEveryHandWrittenDecoderReadsEveryStoredField),
            // Coordinator review of edbf4298b.
            ("layer-target/duplicate-scene-copies-every-target", testDuplicatingASceneCopiesEveryTargetExactly),
            ("layer-target/wire-route-for-every-target", testTheWireRouteForEveryTargetKind),
            ("layer-target/unknown-target-keeps-original-triple", testAnUnknownTargetKeepsItsOriginalTripleUntilEdited),
            ("layer-target/canvas-box-label-matches-card", testTheCanvasBoxLabelMatchesTheLayerCard),
            ("layer-target/grade-decoders-read-every-field", testEveryGradeFileDecoderReadsEveryStoredField),
            // Whole-branch final review of a5575cae6.
            ("layer-target/edited-canvas-routes-are-workspace-authored", testEditedCanvasRoutesAreWorkspaceAuthored),
            ("layer-target/role-changes-are-logged", testRoleChangesAndHolderReResolvesAreLogged),
            ("layer-target/role-holders-listed-and-clearable", testRoleHoldersAreListedAndClearableFromSources),
            ("layer-target/unassigning-a-role-holder-says-so", testUnassigningARoleHolderSaysTheyStayOnAir),
            ("layer-target/volt-clip-retargets-deliberately", testAVoltClipRetargetsTheLayerDeliberately),
            ("layer-target/lower-third-names-role-holder", testTheLowerThirdNamesARoleHolderOnProgram),
            ("layer-target/scenes-using-role-ignores-case", testScenesUsingRoleIgnoresCase),
            ("layer-target/operator-text", testTheOperatorTextSaysLayerAndIsNeverEmpty),
            // Review of 04efc1229.
            ("layer-target/untouched-follow-speaker-is-not-authored", testAnUntouchedFollowSpeakerCellIsNotAuthored),
            ("layer-target/opening-the-editor-changes-no-route", testOpeningTheEditorChangesNoRoutePayload),
            ("layer-target/workspace-authored-persists", testWorkspaceAuthoredPersistsStrictly),
            // Review of b2cfe51af.
            ("layer-target/operator-added-follow-speaker-is-authored", testAnOperatorAddedFollowSpeakerLayerIsAuthored),
            ("layer-target/duplicate-person-rule-mirrored", testTheDuplicatePersonRuleIsMirroredInOrder),
            ("layer-target/duplicate-person-warning-and-clear", testABlankedDuplicateLayerSaysSoAndClears),
            ("layer-target/choosing-the-same-source-authors", testChoosingTheSameSourceAgainAuthorsTheLayer),
            // Approval of 426e447a4: test gaps.
            ("layer-target/source-menu-calls-choose-layer-target", testTheSourceMenuCallsChooseLayerTarget),
            ("layer-target/multiview-tile-participant-parsed", testTheMultiviewTileParticipantIsParsedAndDrivesTheWarning),
            ("layer-target/duplicate-mirror-role-and-media", testTheDuplicateMirrorCoversRolesAndSkipsMedia),
        ]
    }

    static func testAnOldFileLoadsAsActiveSpeaker() {
        let old = #"{"id":"a-layer-0","x":0,"y":0,"width":1,"height":1,"fitMode":"fill","opacity":1}"#
        let layer = try! JSONDecoder().decode(PersistedLayer.self, from: Data(old.utf8))
        expectEqual(LayerTarget(slotId: layer.slotId, follow: layer.follow, roleId: layer.roleId),
                    .activeSpeaker, "absent fields still mean active speaker")
    }
    static func testEveryTargetRoundTrips() {
        for target in [LayerTarget.activeSpeaker, .slot(3), .screenShare, .role("reader")] {
            let p = target.persisted
            expectEqual(LayerTarget(slotId: p.slotId, follow: p.follow, roleId: p.roleId), target, "\(target)")
        }
        expectEqual(LayerTarget.screenShare.persisted.follow, "screen-share", "share stores the follow kind")
        expectEqual(LayerTarget.role("host").persisted.roleId, "host", "role stores the role id")
    }
    // Rule changed by the coordinator review of 390954e4f: an unknown follow or role is kept
    // verbatim and renders blank; it never falls back to the slot or the active speaker.
    static func testAnUnknownFollowOrRoleIsKeptNeverAFallback() {
        expectEqual(LayerTarget(slotId: nil, follow: "spotlight", roleId: nil), .unsupported("spotlight"), "unknown follow is kept")
        expectEqual(LayerTarget(slotId: 4, follow: "spotlight", roleId: nil), .unsupported("spotlight"), "unknown follow never becomes the slot")
        expectEqual(LayerTarget(slotId: 4, follow: nil, roleId: "not-a-role"), .role("not-a-role"), "unknown role is a role, not the slot")
        expectEqual(LayerTarget(slotId: nil, follow: nil, roleId: "not-a-role"), .role("not-a-role"), "unknown role, no slot")
        expectEqual(LayerTarget(slotId: nil, follow: nil, roleId: "HOST"), .role("host"), "a known role is still canonical")
    }
    static func testSlotIdStillReadsAndWritesTheTarget() {
        var layer = SceneLayer(id: "x", slotId: 2)
        expectEqual(layer.target, .slot(2), "init maps slotId")
        layer.target = .screenShare
        expectEqual(layer.slotId, nil, "a share layer has no slot")
        layer.slotId = nil
        expectEqual(layer.target, .activeSpeaker, "nil slot is active speaker, as before")
    }

    // MARK: Task 2: role routes, labels and warnings

    @MainActor static func testARoleRouteCarriesItsHoldersId() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
        let route = model.buildRoutes(for: "s")[0]
        expectEqual(route["mode"] as? String, "fixed", "role goes out as fixed")
        expectEqual(route["audioRole"] as? String, "mix", "role audio is mix")
        expectEqual(route["participantId"] as? String, "7", "the holder")
    }
    @MainActor static func testARoleWithNoHolderSendsNoParticipant() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana"), ("8", "Jordan")], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("reader"))])
        let route = model.buildRoutes(for: "s")[0]
        expectEqual(route["mode"] as? String, "fixed", "still a fixed route")
        expect(route["participantId"] == nil, "nobody is substituted")
        expect(route["captureDeviceId"] == nil, "no capture either")
    }
    @MainActor static func testAHolderWhoLeftIsNotSent() {
        let model = AppModel.forLayerTargetTests(roster: [("8", "Jordan")], roles: ["7": "host"])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
        expect(model.buildRoutes(for: "s")[0]["participantId"] == nil, "an absent holder binds nothing")
    }
    @MainActor static func testARoleHolderEntersTheBudgetAsAFixedRoute() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
        expectEqual(ZoomSourceBudget.routedZoomPids(model.buildRoutes(for: "s")), ["7"], "budget sees the holder")
    }
    static func testTheLabelAndWarningTable() {
        let roster = [RosterParticipant.forTests(id: "7", name: "Dana"),
                      RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)]
        let host = LayerTarget.resolve(.role("host"), slotNumber: 2, slots: [], roster: roster, roles: ["7": "host"])
        expectEqual(host.label, "Host · Dana", "held role"); expect(host.warning == nil, "no warning")
        let reader = LayerTarget.resolve(.role("reader"), slotNumber: 2, slots: [], roster: roster, roles: [:])
        expectEqual(reader.label, "Reader · not assigned", "free role")
        expectEqual(reader.warning, "Layer 2: Reader is not assigned.", "role warning")
        // Coordinator ruling (review of edbf4298b): this version does not request shares, so a
        // share layer names nobody, binds nobody and says so in a plain sentence.
        let share = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: roster, roles: [:])
        expectEqual(share.label, "Screen share", "nobody named, even while someone shares")
        expect(share.participantId == nil, "nobody bound")
        expectEqual(share.warning, "Layer 1: screen share is not available in this version yet.", "plain sentence")
    }

    // MARK: Task 3: source menu and "Used by"

    static func testTheMenuIsSectionedAndHidesShareUntilTheCoreLands() {
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.name = "Dana"
        let sections = LayerSourceMenu.sections(slots: [slot],
            roster: [.forTests(id: "7", name: "Dana")], roles: ["7": "host"], includeScreenShare: false)
        expectEqual(sections.map(\.title), ["Follow", "Roles", "Show inputs"], "section order")
        expectEqual(sections[0].items.map(\.title), ["Active speaker"], "no share entry yet")
        expectEqual(sections[1].items.count, 8, "all eight roles")
        expectEqual(sections[1].items[0].title, "Host · Dana", "held role names its holder")
        expectEqual(sections[1].items[2].title, "Reader · not assigned", "free role says so")
        expectEqual(sections[2].items[0].target, .slot(1), "inputs bind slots")
        let withShare = LayerSourceMenu.sections(slots: [], roster: [], roles: [:], includeScreenShare: true)
        expectEqual(withShare[0].items.map(\.title), ["Active speaker", "Screen share"], "share entry when on")
    }
    @MainActor static func testUsedByListsTheScenesThatTargetARole() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("reader"))])
        expectEqual(model.scenesUsingRole("reader"), [model.scenes.first { $0.id == "s" }!.name], "one scene")
        expectEqual(model.scenesUsingRole("host"), [], "unused role")
    }

    // MARK: Review fixes: on-air resend, blank unassigned slot, key parity, save/restore

    private static func layerSceneGraphs(_ core: FakeTakeCore, after count: Int = 0) -> [JSONObject] {
        core.bodies.dropFirst(count).flatMap { ($0["commands"] as? [JSONObject]) ?? [] }
            .filter { $0["type"] as? String == "load-scene-graph" }
    }

    /// Fires the parked debounce until a scene graph lands after `count` bodies.
    @MainActor private static func flushLayerSync(_ core: FakeTakeCore, _ timers: ManualTimers,
                                                  after count: Int) -> JSONObject? {
        spin(until: { timers.fireAll(); return !layerSceneGraphs(core, after: count).isEmpty }, limit: 2)
        return layerSceneGraphs(core, after: count).last
    }

    @MainActor private static func roleCoreModel() -> (AppModel, FakeTakeCore, ManualTimers) {
        let core = FakeTakeCore()
        let model = takeModel(core)
        let timers = ManualTimers()
        model.timerSleepForTesting = { await timers.sleep($0) }
        model.setAutoAssignInputs(false)   // no slot law: only the role rule can carry the change
        model.setLayers("s2", [SceneLayer(id: "s2-layer-0", target: .role("host"))])   // Program scene
        return (model, core, timers)
    }

    private static func people(_ ids: [String]) -> JSONObject {
        ["meetingState": "in_meeting", "participants": ids.map {
            ["userId": $0, "displayName": "Guest \($0)", "videoOn": true] as JSONObject }]
    }

    @MainActor static func testADepartedHolderIsResentToTheCoreWithNoId() {
        let (model, core, timers) = roleCoreModel()
        model.applyZoomForTesting(people(["7", "8"]))
        model.setParticipantRole("7", role: "host")
        var sent = core.bodies.count
        let first = flushLayerSync(core, timers, after: 0)
        expectEqual((first?["routes"] as? [JSONObject])?.first?["participantId"] as? String, "7", "holder on Program")
        sent = core.bodies.count
        model.applyZoomForTesting(people(["8"]))   // the holder leaves
        let after = flushLayerSync(core, timers, after: sent)
        expect(after != nil, "a scene graph is re-sent when a role holder leaves")
        expect((after?["routes"] as? [JSONObject])?.first?["participantId"] == nil,
               "the departed holder's id is not kept on the Program route")
        // And the roster emptying clears roles: the same rule.
        model.applyZoomForTesting(people(["7", "8"]))
        _ = flushLayerSync(core, timers, after: sent)
        sent = core.bodies.count
        model.applyZoomForTesting(["meetingState": "idle", "participants": [JSONObject](), "rosterRevision": 5])
        let cleared = flushLayerSync(core, timers, after: sent)
        expect(cleared != nil, "roles cleared with the roster re-send the scene graph")
        expect((cleared?["routes"] as? [JSONObject])?.first?["participantId"] == nil, "no id after roles clear")
    }

    @MainActor static func testARoleChangePushesScenesToTheCore() {
        let (model, core, timers) = roleCoreModel()
        model.applyZoomForTesting(people(["7", "8"]))
        _ = flushLayerSync(core, timers, after: 0)
        let sent = core.bodies.count
        model.setParticipantRole("8", role: "host")
        let graph = flushLayerSync(core, timers, after: sent)
        expectEqual((graph?["routes"] as? [JSONObject])?.first?["participantId"] as? String, "8",
                    "a role change reaches the core as a scene graph carrying the new holder")
    }

    @MainActor static func testALayerWhoseSlotWasUnassignedRendersBlankWithAWarning() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", slotId: 3),
                              SceneLayer(id: "s-layer-1", target: .activeSpeaker)])
        let routes = model.buildRoutes(for: "s")
        expectEqual(routes[0]["mode"] as? String, "fixed", "a dangling slot is a fixed route")
        expect(routes[0]["participantId"] == nil && routes[0]["captureDeviceId"] == nil,
               "no source id: it renders blank, nobody is substituted")
        expectEqual(routes[1]["mode"] as? String, "active-speaker", "a genuine active-speaker layer stays")
        let resolved = LayerTarget.resolve(.slot(3), slotNumber: 1, slots: model.slots, roster: [], roles: [:])
        expectEqual(resolved.warning, "Layer 1: Input 3 is not assigned.", "warning names the input")
        expectEqual(resolved.label, "Input 3 · not assigned", "label says so")
        let old = #"{"id":"a-layer-0","x":0,"y":0,"width":1,"height":1,"fitMode":"fill","opacity":1}"#
        let layer = try! JSONDecoder().decode(PersistedLayer.self, from: Data(old.utf8))
        model.setLayers("old", [SceneLayer(id: "old-layer-0",
            target: LayerTarget(slotId: layer.slotId, follow: layer.follow, roleId: layer.roleId))])
        expectEqual(model.buildRoutes(for: "old")[0]["mode"] as? String, "active-speaker",
                    "an old saved active-speaker layer stays active speaker")
    }

    @MainActor static func testARoleRouteCarriesTheHoldersKeyExactlyLikeASlotRoute() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        slot.keyEnabled = true; slot.keyColorHex = "#0000ff"; slot.keySimilarity = 0.55
        model.slots[0] = slot
        model.setLayers("a", [SceneLayer(id: "a-layer-0", target: .role("host"))])
        model.setLayers("b", [SceneLayer(id: "b-layer-0", slotId: 1)])
        var role = model.buildRoutes(for: "a")[0], bound = model.buildRoutes(for: "b")[0]
        expect(role["chromaKey"] != nil, "the holder's chroma key rides the role route")
        role["routeId"] = nil; bound["routeId"] = nil
        expect(NSDictionary(dictionary: role).isEqual(to: bound),
               "a role route is the slot-bound route for the same person (key included)")
    }

    @MainActor static func testARoleLayerSurvivesSaveAndRestore() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("reader")),
                              SceneLayer(id: "s-layer-1", slotId: 2),
                              SceneLayer(id: "s-layer-2", target: .screenShare)])
        let data = (try? JSONEncoder().encode(model.currentPrefs())) ?? Data()
        let decoded = (try? JSONDecoder().decode(ShellPrefs.self, from: data)) ?? ShellPrefs()
        let fresh = AppModel()
        fresh.applyRestoredPrefs(decoded)
        let layers = fresh.scenes.first { $0.id == "s" }?.layers ?? []
        expectEqual(layers.map(\.target), [.role("reader"), .slot(2), .screenShare], "targets survive a save and restore")
    }

    // MARK: Post-merge: #1307's hand-written PersistedLayer decoder and the target fields

    static func testTheLayerDecoderReadsFollowAndRole() {
        let role = #"{"id":"l","roleId":"reader"}"#, share = #"{"id":"l","follow":"screen-share"}"#
        let r = try? JSONDecoder().decode(PersistedLayer.self, from: Data(role.utf8))
        let s = try? JSONDecoder().decode(PersistedLayer.self, from: Data(share.utf8))
        expectEqual(r?.roleId, "reader", "the role id is decoded")
        expectEqual(s?.follow, "screen-share", "the follow kind is decoded")
    }

    static func testAWrongTypedTargetIsDamage() {
        func layer(_ field: String) -> String { #"{"version":1,"scenes":[{"id":"s1","layers":[{"id":"l1",\#(field)}]}]}"# }
        let rows: [(String, String)] = [
            (layer(#""roleId":5"#), "a layer's role"),
            (layer(#""roleId":["host"]"#), "a layer's role as a list"),
            (layer(#""follow":true"#), "a layer's target kind"),
            (layer(#""follow":{"kind":"screen-share"}"#), "a layer's target kind as an object"),
        ]
        for (text, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(text, path)
            expect(!ShellPrefs.isUsable(Data(text.utf8)), "\(what) with the wrong type is not usable")
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) with the wrong type is damage")
        }
    }

    static func testAMissingTargetKeepsTheOldDefault() {
        // An older file: slotId only, no follow / roleId keys (and one with explicit nulls).
        let text = #"{"version":1,"scenes":[{"id":"s1","layers":[{"id":"l1","slotId":3},{"id":"l2"},{"id":"l3","follow":null,"roleId":null}]}]}"#
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(text, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "an old file without target keys loads")
        let targets = load.prefs.scenes.first?.layers.map { LayerTarget(slotId: $0.slotId, follow: $0.follow, roleId: $0.roleId) }
        expectEqual(targets ?? [], [.slot(3), .activeSpeaker, .activeSpeaker], "missing or null targets keep the old meaning")
    }

    @MainActor static func testAFileWithEveryTargetKindReloadsLoadedAndEqual() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("reader")),
                              SceneLayer(id: "s-layer-1", slotId: 2),
                              SceneLayer(id: "s-layer-2", target: .screenShare),
                              SceneLayer(id: "s-layer-3", target: .activeSpeaker)])
        let written = model.currentPrefs()
        let path = graphicsTempDir() + "/shell-preferences.json"
        expect(written.save(to: path), "the real save writes it")
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "a file this version wrote with every target kind is loaded, not damaged")
        expect(load.prefs == written, "and comes back equal")
        // The self-check instance must carry a role and a screen-share layer, so the
        // "strict never rejects what the app wrote" guard covers them.
        let layers = ShellPrefs.populatedForSelfCheck().scenes.flatMap(\.layers)
        expect(layers.contains { $0.roleId != nil }, "the populated instance has a role layer")
        expect(layers.contains { $0.follow == "screen-share" }, "the populated instance has a screen-share layer")
        expect(ShellPrefs.roundTripSelfCheck() == nil, "the self-check passes with them")
    }

    // MARK: Coordinator review of 390954e4f: unknown targets are kept, blank, re-saved

    /// Loads a one-layer scene "s1" file into a fresh model (the real load + restore path).
    @MainActor private static func modelFromLayerFile(_ layerJSON: String) -> (AppModel, SafeFileLoadStatus) {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"{"version":1,"scenes":[{"id":"s1","name":"S1","layout":"single","layers":[\#(layerJSON)]}]}"#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        let model = AppModel()
        model.applyRestoredPrefs(load.prefs)
        return (model, load.status)
    }

    @MainActor static func testAnUnknownRoleIdIsKeptRendersBlankAndResaves() {
        let (model, status) = modelFromLayerFile(#"{"id":"s1-layer-0","roleId":"director-2","slotId":3}"#)
        expectEqual(status, .loaded, "an unknown role id is not damage")
        let layer = model.scenes.first { $0.id == "s1" }?.layers.first
        expectEqual(layer?.target, .role("director-2"), "reloads as the role, never the slot")
        let res = LayerTarget.resolve(layer?.target ?? .activeSpeaker, slotNumber: 1, slots: model.slots,
                                      roster: model.roster, roles: [:])
        expect(res.participantId == nil, "nobody is bound")
        expectEqual(res.warning, "Layer 1: role \"director-2\" does not exist in this version.", "the warning names the role")
        let route = model.buildRoutes(for: "s1").first
        expectEqual(route?["mode"] as? String, "fixed", "a fixed route")
        expect(route?["participantId"] == nil && route?["captureDeviceId"] == nil, "with no source: blank")
        let saved = model.currentPrefs().scenes.first { $0.id == "s1" }?.layers.first
        expectEqual(saved?.roleId, "director-2", "the next save keeps the role id")
    }

    @MainActor static func testAnUnknownFollowIsKeptRendersBlankAndResaves() {
        let (model, status) = modelFromLayerFile(#"{"id":"s1-layer-0","follow":"spotlight","slotId":3}"#)
        expectEqual(status, .loaded, "a newer version's target kind is not damage")
        let layer = model.scenes.first { $0.id == "s1" }?.layers.first
        expectEqual(layer?.target, .unsupported("spotlight"), "kept verbatim, never the slot or active speaker")
        let res = LayerTarget.resolve(layer?.target ?? .activeSpeaker, slotNumber: 1, slots: model.slots,
                                      roster: model.roster, roles: [:])
        expect(res.participantId == nil, "nobody is bound")
        expectEqual(res.label, "Unsupported target · spotlight", "the label names it")
        expectEqual(res.warning, "Layer 1: target \"spotlight\" is not supported by this version.", "the warning names it")
        let route = model.buildRoutes(for: "s1").first
        expectEqual(route?["mode"] as? String, "fixed", "a fixed route, not active speaker")
        expect(route?["participantId"] == nil && route?["captureDeviceId"] == nil, "with no source: blank")
        let saved = model.currentPrefs().scenes.first { $0.id == "s1" }?.layers.first
        expectEqual(saved?.follow, "spotlight", "the next save keeps the follow string")
        expectEqual(saved?.slotId, 3, "and the slot id beside it (a downgrade loses nothing)")
        expect(saved?.roleId == nil, "and invents nothing")
    }

    // MARK: Guard: every hand-written init(from:) reads every stored property

    /// For one Codable type: across `instances` (taken from the populated self-check
    /// instance) every stored property is set away from `blank`'s value at least once,
    /// and every instance survives encode -> decode equal. A stored property the
    /// hand-written decoder does not read either stays at its default in every instance
    /// (caught by the first rule, which forces the populated instance to set it) or comes
    /// back as the default (caught by the second).
    static func decoderReadsEveryField<T: Codable & Equatable>(_ name: String, _ instances: [T], blank: T,
                                                               exempt: Set<String> = []) {
        expect(!instances.isEmpty, "\(name): the populated instance carries at least one")
        let blankValues = Dictionary(Mirror(reflecting: blank).children.compactMap { c in
            c.label.map { ($0, String(describing: c.value)) } }, uniquingKeysWith: { a, _ in a })
        for label in blankValues.keys.sorted() where !exempt.contains(label) {
            let set = instances.contains { inst in
                Mirror(reflecting: inst).children.contains { $0.label == label && String(describing: $0.value) != blankValues[label] }
            }
            expect(set, "\(name).\(label) is never set away from its default in the populated instance")
        }
        for (i, inst) in instances.enumerated() {
            guard let data = try? JSONEncoder().encode(inst) else { expect(false, "\(name)[\(i)] encodes"); continue }
            let back = try? JSONDecoder().decode(T.self, from: data)
            expect(back == inst, "\(name)[\(i)] survives encode -> decode equal (a field missing from init(from:)?)")
        }
    }

    static func testEveryHandWrittenDecoderReadsEveryStoredField() {
        let p = ShellPrefs.populatedForSelfCheck()
        let tiles = p.scenes.compactMap(\.tiles)
        let overrides = tiles.flatMap { $0.overrides.values }
        // autoTakeEnabled: retired; its decoder pins it false on purpose, so it cannot be set.
        decoderReadsEveryField("ShellPrefs", [p], blank: ShellPrefs(), exempt: ["autoTakeEnabled"])
        decoderReadsEveryField("PersistedScene", p.scenes, blank: PersistedScene())
        decoderReadsEveryField("PersistedLayer", p.scenes.flatMap(\.layers), blank: PersistedLayer())
        decoderReadsEveryField("PersistedSlot", p.showInputSlots ?? [], blank: PersistedSlot())
        decoderReadsEveryField("CapturePairing", p.capturePairings ?? [], blank: CapturePairing())
        decoderReadsEveryField("PersistedChromaKey", p.chromaKeys ?? [], blank: PersistedChromaKey())
        decoderReadsEveryField("PersistedSlotPolicy", p.slotDropoutPolicies ?? [], blank: PersistedSlotPolicy())
        decoderReadsEveryField("PersistedTilesSettings", tiles, blank: PersistedTilesSettings())
        decoderReadsEveryField("TilesRect", tiles.map(\.wallRect) + overrides.compactMap(\.rect), blank: TilesRect())
        decoderReadsEveryField("TilesMemberOverride", overrides, blank: TilesMemberOverride())
        // Every other hand-written init(from:) reachable from ShellPrefs (review of edbf4298b).
        // Lenient ones too: a correctly typed value must still round-trip.
        let racks = [p.masteringCurrent, p.masteringCompareA, p.masteringCompareB].compactMap { $0 }
            + (p.masteringUserPresets ?? []).map(\.settings)
        decoderReadsEveryField("MasteringParams", racks, blank: MasteringParams())
        decoderReadsEveryField("MasteringUserPreset", p.masteringUserPresets ?? [],
                               blank: MasteringUserPreset(id: "", name: "", settings: MasteringParams()))
        decoderReadsEveryField("AutomationExtrasState", p.automation.map { [$0] } ?? [], blank: AutomationExtrasState())
        decoderReadsEveryField("OverlaysState", p.overlays.map { [$0] } ?? [], blank: OverlaysState())
        decoderReadsEveryField("StreamDestinationsConfig", p.streamDestinations.map { [$0] } ?? [], blank: StreamDestinationsConfig())
        decoderReadsEveryField("PersistedVirtualCamera", p.virtualCamera.map { [$0] } ?? [], blank: PersistedVirtualCamera())
        decoderReadsEveryField("NdiOutputSettings", p.ndiOutput.map { [$0] } ?? [], blank: NdiOutputSettings())
        decoderReadsEveryField("MultiviewOverlays", p.multiviewOverlays.map { [$0] } ?? [], blank: MultiviewOverlays())
        decoderReadsEveryField("RecordingProfile", p.recordingProfile.map { [$0] } ?? [], blank: RecordingProfile())
        decoderReadsEveryField("StreamEncoderSettings", p.streamEncoder.map { [$0] } ?? [], blank: StreamEncoderSettings())
        decoderReadsEveryField("SourcesColumnPrefs", p.sourcesWorkspace.map { [$0] } ?? [], blank: SourcesColumnPrefs())
    }
    // MARK: Coordinator review of edbf4298b

    static let everyTarget: [LayerTarget] = [.activeSpeaker, .slot(1), .slot(5), .role("host"), .role("director-2"),
                                             .screenShare, .unsupported("spotlight")]

    @MainActor static func testDuplicatingASceneCopiesEveryTargetExactly() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        var layers = everyTarget.enumerated().map { SceneLayer(id: "d-layer-\($0.offset)", target: $0.element,
                                                               x: 0.1, y: 0.2, width: 0.3, height: 0.4) }
        // An unknown target restored beside a slot keeps its original triple on the copy too.
        layers[6].preservedTarget = LayerTargetTriple(slotId: 3, follow: "spotlight", roleId: nil)
        model.setLayers("d", layers)
        model.duplicateScene("d")
        let copyId = model.previewSceneId
        expect(copyId != "d", "a copy was made")
        let copy = model.scenes.first { $0.id == copyId }?.layers ?? []
        expectEqual(copy.map(\.target), everyTarget, "every target is copied exactly")
        expectEqual(copy.map(\.persistedTarget), layers.map(\.persistedTarget), "and so is the persisted form")
        let prefs = model.currentPrefs()
        let saved = { (id: String) in prefs.scenes.first { $0.id == id }?.layers.map { [$0.slotId as Any, $0.follow as Any, $0.roleId as Any].map { "\($0)" } } ?? [] }
        expectEqual(saved(copyId), saved("d"), "the saved copy equals the saved original, target by target")
    }

    @MainActor static func testTheWireRouteForEveryTargetKind() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana"), ("8", "Jordan")], roles: ["7": "host"])
        model.roster[1] = RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "8"; slot.name = "Jordan"; slot.inShow = true
        model.slots[0] = slot
        model.setLayers("w", everyTarget.enumerated().map { SceneLayer(id: "w-layer-\($0.offset)", target: $0.element) })
        let routes = model.buildRoutes(for: "w")
        expectEqual(routes.count, everyTarget.count, "one route per layer")
        func row(_ i: Int) -> (String?, String?, String?) {
            (routes[i]["mode"] as? String, routes[i]["participantId"] as? String, routes[i]["captureDeviceId"] as? String)
        }
        let expected: [(String?, String?, String?)] = [
            ("active-speaker", nil, nil),   // active speaker
            ("fixed", "8", nil),            // an assigned slot binds its source
            ("fixed", nil, nil),            // an unassigned slot: blank
            ("fixed", "7", nil),            // a held role binds its holder
            ("fixed", nil, nil),            // an unknown / unheld role: blank
            ("fixed", nil, nil),            // screen share: blank until the share route lands (never the speaker)
            ("fixed", nil, nil),            // unsupported: blank
        ]
        for (i, want) in expected.enumerated() where i < routes.count {
            let got = row(i)
            expect(got.0 == want.0 && got.1 == want.1 && got.2 == want.2,
                   "\(everyTarget[i]) goes out as \(want), got \(got)")
        }
    }

    @MainActor static func testAnUnknownTargetKeepsItsOriginalTripleUntilEdited() {
        let rows: [(String, Int?, String?, String?)] = [
            (#"{"id":"s1-layer-0","follow":"spotlight","slotId":3,"roleId":"host"}"#, 3, "spotlight", "host"),
            (#"{"id":"s1-layer-0","roleId":"director-2","slotId":3}"#, 3, nil, "director-2"),
            (#"{"id":"s1-layer-0","roleId":"HOST"}"#, nil, nil, "HOST"),
        ]
        for (json, slot, follow, role) in rows {
            let (model, _) = modelFromLayerFile(json)
            let saved = model.currentPrefs().scenes.first { $0.id == "s1" }?.layers.first
            expect(saved?.slotId == slot && saved?.follow == follow && saved?.roleId == role,
                   "\(json) re-saves verbatim, got (\(String(describing: saved?.slotId)), \(String(describing: saved?.follow)), \(String(describing: saved?.roleId)))")
            model.updateLayer(sceneId: "s1", layerId: "s1-layer-0") { $0.x = 0.25 }
            let moved = model.currentPrefs().scenes.first { $0.id == "s1" }?.layers.first
            expect(moved?.slotId == slot && moved?.roleId == role, "a geometry edit keeps the original triple")
            model.updateLayer(sceneId: "s1", layerId: "s1-layer-0") { $0.target = .slot(1) }
            let edited = model.currentPrefs().scenes.first { $0.id == "s1" }?.layers.first
            expect(edited?.slotId == 1 && edited?.follow == nil && edited?.roleId == nil,
                   "once the operator picks a target, the new target is what is saved")
        }
    }

    @MainActor static func testTheCanvasBoxLabelMatchesTheLayerCard() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        for (i, target) in everyTarget.enumerated() {
            let layer = SceneLayer(id: "c-\(i)", target: target)
            let card = LayerTarget.resolve(target, slotNumber: i + 1, slots: model.slots, roster: model.roster,
                                           roles: model.productionRoles.byParticipant).label
            expectEqual(LayerCard.targetLabel(layer, index: i, model: model), card, "\(target): canvas box says what the card says")
        }
    }

    static func testEveryGradeFileDecoderReadsEveryStoredField() {
        var op = GradeOperation()
        op.kind = "curves"; op.enabled = false; op.intensity = 0.5; op.exposureStops = 0.25; op.contrast = 1.2
        op.pivot = 0.4; op.saturation = 0.8; op.temperature = 0.1; op.tint = -0.1; op.lift = 0.05; op.gamma = 1.1
        op.gain = 0.9; op.curves = Array(repeating: [GradeCurvePoint(x: 0, y: 0.1), GradeCurvePoint(x: 1, y: 0.9)], count: 4)
        op.cubeText = "LUT_3D_SIZE 2"; op.cubeSha256 = "ab"; op.name = "Warm"
        var doc = AdvancedGradeDocument()
        doc.version = 3; doc.colorSpace = "rec2020-pq"; doc.bypass = true; doc.intensity = 0.7; doc.operations = [op]
        let grade = SourceColorGrade(lut: "punch", exposure: 5, contrast: -3, saturation: 7, temperature: 2, advanced: doc)
        decoderReadsEveryField("GradeOperation", [op], blank: GradeOperation())
        decoderReadsEveryField("AdvancedGradeDocument", [doc], blank: AdvancedGradeDocument())
        decoderReadsEveryField("SourceColorGrade", [grade], blank: SourceColorGrade())
    }
    // MARK: Whole-branch final review of a5575cae6

    /// Windows sends WorkspaceAuthored for operator-placed/edited canvas routes
    /// (SceneRoutingService.cs:109, SceneCanvasLayerViewModel.cs:97/377, StudioViewModel.cs:9457,
    /// MediaCoreCommandBuilder.cs:282) and the core then lets one person fill two layers
    /// (MediaCore.cpp:4890). Every Mac edited-canvas layer is operator-authored.
    // Only a layer the operator placed or edited is authored (Windows: the route the operator
    // adds or moves), any mode; screen share and unsupported routes are blank and unflagged.
    @MainActor static func testEditedCanvasRoutesAreWorkspaceAuthored() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: [:])
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.setLayers("d", [SceneLayer(id: "d-layer-0"), SceneLayer(id: "d-layer-1")])
        model.updateLayer(sceneId: "d", layerId: "d-layer-0") { $0.target = .slot(1) }      // operator picks Input 1
        model.updateLayer(sceneId: "d", layerId: "d-layer-1") { $0.target = .role("host") } // and Host
        model.setParticipantRole("7", role: "host")
        let routes = model.buildRoutes(for: "d")
        expectEqual(routes.map { $0["participantId"] as? String }, ["7", "7"], "Dana is on both layers")
        expectEqual(routes.map { $0["workspaceAuthored"] as? Bool }, [true, true],
                    "both chosen by the operator, so the core shows the same person twice instead of blanking one")
        // Explicit picks that bind no chosen source stay unflagged.
        model.setLayers("e", [SceneLayer(id: "e-0", slotId: 1), SceneLayer(id: "e-1"), SceneLayer(id: "e-2"), SceneLayer(id: "e-3")])
        // The card's menu path (chooseLayerTarget), as the operator picks.
        model.chooseLayerTarget(sceneId: "e", layerId: "e-1", .activeSpeaker)
        model.chooseLayerTarget(sceneId: "e", layerId: "e-2", .screenShare)
        model.chooseLayerTarget(sceneId: "e", layerId: "e-3", .unsupported("spotlight"))
        model.updateLayer(sceneId: "e", layerId: "e-0") { $0.x = 0.5 }   // a moved slot layer (Windows rect edit)
        // Coordinator reversal (review of b2cfe51af): Windows flags every mode the operator
        // placed or edited, active speaker included; share and unsupported are blank anyway.
        expectEqual(model.buildRoutes(for: "e").map { $0["workspaceAuthored"] as? Bool }, [true, true, nil, nil],
                    "a moved slot layer and a picked follow-speaker are authored; share and unsupported are not")
        let preset = model.buildRoutes(for: "two-up")
        expect(!preset.isEmpty && preset.allSatisfy { $0["workspaceAuthored"] == nil }, "a layout-preset scene stays automatic")
    }

    /// (a) The current speaker in a fixed slot layer plus an untouched follow-speaker cell:
    /// neither route is flagged, so the core still refuses the duplicate as before this branch.
    @MainActor static func testAnUntouchedFollowSpeakerCellIsNotAuthored() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: [:])
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.ensureLayers(for: "two-up")   // opening the editor: Input 1 + a follow-speaker cell
        let layers = model.scenes.first { $0.id == "two-up" }?.layers ?? []
        expectEqual(layers.map(\.target), [.slot(1), .activeSpeaker], "the preset cells")
        let routes = model.buildRoutes(for: "two-up")
        expectEqual(routes.map { $0["mode"] as? String }, ["fixed", "active-speaker"], "fixed Dana + follow speaker")
        expect(routes.allSatisfy { $0["workspaceAuthored"] == nil }, "neither is authored: the core blanks a duplicate speaker as before")
    }

    /// (b) Opening the editor materializes the preset cells as layers; the wire must not
    /// change. Unfilled cells follow the active speaker on both paths (existing behaviour).
    @MainActor static func testOpeningTheEditorChangesNoRoutePayload() {
        for inShowCount in [2, 1] {
            let model = AppModel.forLayerTargetTests(roster: [("7", "Dana"), ("8", "Jordan")], roles: [:])
            for i in 0..<inShowCount {
                var slot = ShowInputSlot(id: i + 1)
                slot.kind = "zoom"; slot.sourceId = ["7", "8"][i]; slot.name = ["Dana", "Jordan"][i]; slot.inShow = true
                model.slots[i] = slot
            }
            func wire() -> [String] {
                model.buildRoutes(for: "two-up").map { route in
                    var r = route; r["routeId"] = nil   // the id spelling differs by path (pre-existing)
                    let data = (try? JSONSerialization.data(withJSONObject: r, options: [.sortedKeys])) ?? Data()
                    return String(decoding: data, as: UTF8.self)
                }
            }
            let before = wire()
            model.ensureLayers(for: "two-up")
            expectEqual(wire(), before, "\(inShowCount) of 2 cells filled: opening the editor changes no route")
        }
    }

    @MainActor static func testWorkspaceAuthoredPersistsStrictly() {
        let (model, status) = modelFromLayerFile(#"{"id":"s1-layer-0","slotId":2,"workspaceAuthored":true}"#)
        expectEqual(status, .loaded, "loads")
        expectEqual(model.scenes.first { $0.id == "s1" }?.layers.first?.workspaceAuthored, true, "restored")
        expectEqual(model.currentPrefs().scenes.first { $0.id == "s1" }?.layers.first?.workspaceAuthored, true, "re-saved")
        let (old, _) = modelFromLayerFile(#"{"id":"s1-layer-0","slotId":2}"#)
        expectEqual(old.scenes.first { $0.id == "s1" }?.layers.first?.workspaceAuthored, false,
                    "an older file is automatic, so a saved show does not change on update")
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"{"version":1,"scenes":[{"id":"s1","layers":[{"id":"l1","workspaceAuthored":"yes"}]}]}"#, path)
        expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "a wrong-typed flag is damage")
    }

    @MainActor static func testRoleChangesAndHolderReResolvesAreLogged() {
        let (model, _, _) = roleCoreModel()   // Program scene s2 has a Host layer
        model.applyZoomForTesting(people(["7", "8"]))
        ShellLog.harnessLines.removeAll()
        model.setParticipantRole("7", role: "host")
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("role: Host -> 7 by=operator") && $0.contains("by=operator") },
               "an assignment is logged: \(ShellLog.harnessLines)")
        model.setParticipantRole("8", role: "host")
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("role: Host 7 -> 8 by=operator") }, "a move is logged")
        model.applyZoomForTesting(people(["7"]))   // the holder leaves
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("role: Host layers now show nobody") && $0.contains("by=holder-left") },
               "a holder leaving changes the role route and is logged: \(ShellLog.harnessLines)")
        model.applyZoomForTesting(people(["7", "8"]))   // and returns
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("role: Host layers now show 8 by=") && $0.contains("by=holder-returned") },
               "a holder returning is logged")
        model.clearRole("host")
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("role: Host 8 -> none") && $0.contains("by=operator-clear") },
               "a clear is logged")
        model.setParticipantRole("7", role: "reader")
        model.applyZoomForTesting(["meetingState": "idle", "participants": [JSONObject](), "rosterRevision": 9])
        expect(ShellLog.harnessLines.contains { $0.hasPrefix("role: all roles cleared") && $0.contains("by=roster-empty") },
               "roles cleared with the roster are logged")
        expect(!ShellLog.harnessLines.contains { $0.hasPrefix("role:") && $0.contains("Guest") },
               "no guest display name in a role log line (support bundles)")
    }

    @MainActor static func testRoleHoldersAreListedAndClearableFromSources() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana"), ("8", "Jordan")], roles: ["7": "host", "9": "reader"])
        let rows = model.roleHolderRows()
        expectEqual(rows.map(\.roleId), ["host", "reader"], "held roles, in role order")
        expectEqual(rows.map(\.text), ["Host · Dana", "Reader · held by a guest who left"], "who holds each role")
        model.clearRole("reader")   // the holder is not in the meeting and not in a slot
        expectEqual(model.roleHolderRows().map(\.roleId), ["host"], "an absent holder's role can still be cleared")
        expectEqual(model.sourcesStatus, "Reader role cleared", "and the status says so")
        model.clearRole("host")
        expect(model.productionRoles.byParticipant.isEmpty, "every role cleared")
    }

    @MainActor static func testUnassigningARoleHolderSaysTheyStayOnAir() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        model.setAutoAssignInputs(false)
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
        model.toggleSlotInShow(1)
        expectEqual(model.sourcesStatus,
                    "Dana still holds the Host role, so layers that target Host keep showing them. Clear the role under Zoom feed health to take them off.",
                    "taking a role holder out of the show says they stay on air")
        model.unassignSlot(1)
        expectEqual(model.productionRoles.byParticipant["7"], "host", "unassign keeps the role, as on Windows")
        expect(model.sourcesStatus.hasPrefix("Dana still holds the Host role"), "and says so")
        expectEqual(model.buildRoutes(for: "s").first?["participantId"] as? String, "7", "the role layer still shows Dana")
        model.setParticipantRole("7", role: nil)
        model.slots[0] = slot
        model.unassignSlot(1)
        expect(!model.sourcesStatus.contains("still holds"), "no role, no sentence")
        // A role no scene uses: no sentence (nothing keeps them on air).
        model.setParticipantRole("7", role: "reader")
        model.slots[0] = slot
        model.unassignSlot(1)
        expect(!model.sourcesStatus.contains("still holds"), "a role no scene uses: no sentence")
        // A guest with no name is never shown by raw id.
        model.setParticipantRole("7", role: "host")
        var nameless = slot; nameless.name = ""
        model.roster = [RosterParticipant.forTests(id: "7", name: "")]
        model.slots[0] = nameless
        model.unassignSlot(1)
        expect(model.sourcesStatus.hasPrefix("This guest still holds the Host role"), "falls back to This guest: \(model.sourcesStatus)")
    }

    @MainActor static func testAVoltClipRetargetsTheLayerDeliberately() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        var layer = SceneLayer(id: "v-layer-0", target: .role("director-2"))
        layer.preservedTarget = LayerTargetTriple(slotId: 3, follow: nil, roleId: "director-2")
        model.setLayers("v", [layer])
        model.retargetLayerToVoltClip(sceneId: "v", layerIndex: 0, clipId: "clip-1")
        let after = model.scenes.first { $0.id == "v" }?.layers.first
        expectEqual(after?.mediaAssetId, "clip-1", "the clip is cued on the layer")
        expectEqual(after?.target, .activeSpeaker, "the role is replaced, as Windows clears ProductionRoleId (VoltRundown.cs:68)")
        expect(after?.preservedTarget == nil, "and the preserved keys go with it: an operator retarget")
    }

    @MainActor static func testTheLowerThirdNamesARoleHolderOnProgram() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        model.setLayers(model.programSceneId, [SceneLayer(id: "p-layer-0", target: .role("host"))])
        let source = model.automationLowerThirdSource()
        expectEqual(source?.name, "Dana", "the role holder on Program is a lower-third candidate")
        expectEqual(source?.id, "zoom:7", "keyed like a Zoom slot source")
    }

    @MainActor static func testScenesUsingRoleIgnoresCase() {
        let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
        model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
        expectEqual(model.scenesUsingRole("HOST"), ["Scene s"], "matched like resolve: case-insensitive")
    }

    static func testTheOperatorTextSaysLayerAndIsNeverEmpty() {
        let named = RosterParticipant.forTests(id: "7", name: "")
        var slot = ShowInputSlot(id: 3); slot.kind = "zoom"; slot.sourceId = "7"; slot.name = ""
        let rows: [(LayerTarget, [RosterParticipant], [String: String], String, String?)] = [
            (.role("director-2"), [], [:], "Unknown role · director-2", "Layer 2: role \"director-2\" does not exist in this version."),
            (.role(""), [], [:], "Unknown role", "Layer 2: this layer's role is missing."),
            (.role("host"), [named], ["7": "host"], "Host · unnamed guest", nil),
            (.slot(3), [], [:], "Input 3", nil),
            (.unsupported(""), [], [:], "Unsupported target", "Layer 2: this layer's target is not supported by this version."),
            (.role("reader"), [], [:], "Reader · not assigned", "Layer 2: Reader is not assigned."),
            (.slot(4), [], [:], "Input 4 · not assigned", "Layer 2: Input 4 is not assigned."),
            (.screenShare, [], [:], "Screen share", "Layer 2: screen share is not available in this version yet."),
        ]
        for (target, roster, roles, label, warning) in rows {
            let r = LayerTarget.resolve(target, slotNumber: 2, slots: [slot], roster: roster, roles: roles)
            expectEqual(r.label, label, "\(target) label")
            expectEqual(r.warning, warning, "\(target) warning")
            expect(!r.label.hasSuffix(" · ") && !r.label.isEmpty, "\(target): no empty label part")
        }
    }
    // MARK: Review of b2cfe51af

    /// Dana in Input 1, published by the core as the directed speaker (multiview tally).
    @MainActor private static func danaSpeakingModel() -> AppModel {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana"), ("8", "Jordan")], roles: [:])
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.multiviewTiles = [MultiviewTile(id: "zoom:7", label: "Dana", role: "source", tally: "none",
                                              activeSpeaker: true, x: 0, y: 0, w: 0.5, h: 0.5, participantId: "7")]
        return model
    }

    @MainActor static func testAnOperatorAddedFollowSpeakerLayerIsAuthored() {
        let model = danaSpeakingModel()
        model.ensureLayers(for: "two-up")   // Input 1 (Dana) + a preset follow-speaker cell
        expect(model.buildRoutes(for: "two-up").allSatisfy { $0["workspaceAuthored"] == nil }, "the editor's own layers stay automatic")
        expectEqual(model.layerResolution(sceneId: "two-up", index: 1).blankedByLayer, 1,
                    "so the preset follow-speaker cell is blanked while Dana talks, as on Windows")
        model.addLayer(to: "two-up")   // the operator adds a layer: a follow-speaker layer
        let routes = model.buildRoutes(for: "two-up")
        expectEqual(routes.last?["mode"] as? String, "active-speaker", "Add layer makes a follow-speaker layer")
        expectEqual(routes.last?["workspaceAuthored"] as? Bool, true, "which the operator placed, so it is authored")
        expect(model.layerResolution(sceneId: "two-up", index: 2).blankedByLayer == nil,
               "and shows the speaker even though Dana is in a fixed box")
    }

    static func testTheDuplicatePersonRuleIsMirroredInOrder() {
        func fixed(_ pid: String, authored: Bool = false) -> JSONObject {
            var r: JSONObject = ["mode": "fixed", "participantId": pid]; if authored { r["workspaceAuthored"] = true }; return r
        }
        func follow(authored: Bool = false) -> JSONObject {
            var r: JSONObject = ["mode": "active-speaker"]; if authored { r["workspaceAuthored"] = true }; return r
        }
        let rule = AppModel.duplicatePersonRefusals
        expectEqual(rule([(0, fixed("7")), (1, fixed("7"))], nil), [1: 0], "fixed/fixed: the later one is refused")
        expectEqual(rule([(0, fixed("7")), (1, fixed("8"))], nil), [:], "different people: nothing refused")
        expectEqual(rule([(0, fixed("7")), (1, follow())], "7"), [1: 0], "fixed then follow while Dana talks: follow refused")
        expectEqual(rule([(0, follow()), (1, fixed("7"))], "7"), [1: 0], "follow then fixed: the FIXED one is refused")
        expectEqual(rule([(0, fixed("7")), (1, follow())], "8"), [:], "someone else talking: no duplicate")
        expectEqual(rule([(0, fixed("7")), (1, follow())], nil), [:], "no published speaker: nothing is claimed for follow")
        expectEqual(rule([(0, fixed("7", authored: true)), (1, fixed("7"))], nil), [:], "flagged first never claims")
        expectEqual(rule([(0, fixed("7")), (1, fixed("7", authored: true))], nil), [:], "flagged second is never refused")
        expectEqual(rule([(0, follow(authored: true)), (1, fixed("7"))], "7"), [:], "flagged follow + unflagged fixed")
        expectEqual(rule([(0, ["mode": "capture-input", "captureDeviceId": "cam"]), (1, ["mode": "capture-input", "captureDeviceId": "cam"])], nil),
                    [1: 0], "a capture source counts too")
        expectEqual(rule([(0, fixed("7")), (1, fixed("7")), (2, fixed("7"))], nil), [1: 0, 2: 0], "each later one names the first")
    }

    @MainActor static func testABlankedDuplicateLayerSaysSoAndClears() {
        let model = danaSpeakingModel()
        model.setLayers("d", [SceneLayer(id: "d-layer-0", slotId: 1), SceneLayer(id: "d-layer-1"),
                              SceneLayer(id: "d-layer-2", slotId: 1)])
        expectEqual(model.layerResolution(sceneId: "d", index: 1).warning,
                    "Layer 2: Dana is already shown in Layer 1, so this layer is blank. Choose this layer's source again to show them in both.",
                    "the follow-speaker layer says why it is blank")
        expectEqual(model.layerResolution(sceneId: "d", index: 2).warning,
                    "Layer 3: Dana is already shown in Layer 1, so this layer is blank. Choose this layer's source again to show them in both.",
                    "and so does the second fixed Dana")
        expect(model.layerResolution(sceneId: "d", index: 0).warning == nil, "the layer showing her has no warning")
        model.multiviewTiles = [MultiviewTile(id: "zoom:8", label: "Jordan", role: "source", tally: "none",
                                              activeSpeaker: true, x: 0, y: 0, w: 0.5, h: 0.5, participantId: "8")]
        expect(model.layerResolution(sceneId: "d", index: 1).warning == nil, "the follow sentence clears when Jordan talks")
        expect(model.layerResolution(sceneId: "d", index: 2).warning != nil, "the fixed duplicate does not depend on who talks")
    }

    @MainActor static func testChoosingTheSameSourceAgainAuthorsTheLayer() {
        let model = danaSpeakingModel()
        model.setLayers("d", [SceneLayer(id: "d-layer-0", slotId: 1), SceneLayer(id: "d-layer-1", slotId: 1)])
        expect(model.layerResolution(sceneId: "d", index: 1).warning != nil, "blanked")
        model.chooseLayerTarget(sceneId: "d", layerId: "d-layer-1", .slot(1))   // what the sentence says to do
        expectEqual(model.scenes.first { $0.id == "d" }?.layers[1].workspaceAuthored, true, "an explicit choice authors the layer")
        expectEqual(model.buildRoutes(for: "d")[1]["workspaceAuthored"] as? Bool, true, "on the wire")
        expect(model.layerResolution(sceneId: "d", index: 1).warning == nil, "and the warning clears: Dana is in both")
    }
    // MARK: Approval of 426e447a4: test gaps

    /// Source-level: the layer card's source menu goes through chooseLayerTarget (F3), not a
    /// bare target write that would leave the layer unauthored on a same-source choice.
    static func testTheSourceMenuCallsChooseLayerTarget() {
        let file = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().appendingPathComponent("SceneCanvas.swift")
        let text = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        expect(!text.isEmpty, "SceneCanvas.swift is readable")
        guard let menu = text.range(of: "ForEach(LayerSourceMenu.sections(") else {
            expect(false, "the layer source menu is in SceneCanvas.swift"); return
        }
        let body = String(text[menu.lowerBound...].prefix(900))
        expect(body.contains("model.chooseLayerTarget(sceneId: sceneId, layerId: layer.id, item.target)"),
               "the menu item calls chooseLayerTarget")
        expect(!body.contains("$0.target = item.target"), "and never writes the target directly")
    }

    @MainActor static func testTheMultiviewTileParticipantIsParsedAndDrivesTheWarning() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: [:])
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.setLayers("d", [SceneLayer(id: "d-layer-0", slotId: 1), SceneLayer(id: "d-layer-1")])
        func tiles(_ entry: JSONObject) {
            model.handleEventForTesting(["type": "multiview-shared-texture", "tiles": [entry]])
        }
        tiles(["sourceId": "zoom:7", "participantId": "7", "label": "Dana", "role": "source", "tally": "none",
               "activeSpeaker": true, "x": 0, "y": 0, "w": 0.5, "h": 0.5])
        expectEqual(model.multiviewTiles.first?.participantId, "7", "the published participantId is parsed onto the tile")
        expect(model.layerResolution(sceneId: "d", index: 1).warning != nil, "so the follow duplicate is named")
        tiles(["sourceId": "zoom:7", "label": "Dana", "role": "source", "tally": "none",
               "activeSpeaker": true, "x": 0, "y": 0, "w": 0.5, "h": 0.5])
        expect(model.layerResolution(sceneId: "d", index: 1).warning == nil,
               "without it the speaker is unknown and the follow warning is silent (nothing invented)")
    }

    @MainActor static func testTheDuplicateMirrorCoversRolesAndSkipsMedia() {
        let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
        var slot = ShowInputSlot(id: 1)
        slot.kind = "zoom"; slot.sourceId = "7"; slot.name = "Dana"; slot.inShow = true
        model.slots[0] = slot
        model.setLayers("r", [SceneLayer(id: "r-layer-0", slotId: 1), SceneLayer(id: "r-layer-1", target: .role("host"))])
        expectEqual(model.layerResolution(sceneId: "r", index: 1).warning,
                    "Layer 2: Dana is already shown in Layer 1, so this layer is blank. Choose this layer's source again to show them in both.",
                    "a role resolving to the person in a slot layer is the core's duplicate too")
        let rule = AppModel.duplicatePersonRefusals
        let media: JSONObject = ["mode": "fixed", "mediaAssetId": "m1", "mediaAssetPath": "/x.png", "participantId": "7"]
        expectEqual(rule([(0, ["mode": "fixed", "participantId": "7"]), (1, media)], nil), [:], "a media route binds media, never the person")
        expectEqual(rule([(0, media), (1, media)], nil), [:], "two media routes are not a person duplicate")
    }
}

// Test-only helpers for this file.
extension AppModel {
    /// A model with a roster and held roles; `productionRoles` is private(set), so roles
    /// go in through the same `setParticipantRole` the UI uses.
    static func forLayerTargetTests(roster people: [(String, String)], roles: [String: String]) -> AppModel {
        let model = AppModel()
        model.roster = people.map { RosterParticipant.forTests(id: $0.0, name: $0.1) }
        // A role holder who is not on the roster cannot be set; seed those through a
        // temporary roster entry and then drop it, which is how a holder "leaves".
        for (id, role) in roles {
            let onRoster = model.roster.contains { $0.id == id }
            if !onRoster { model.roster.append(.forTests(id: id, name: "temp")) }
            model.setParticipantRole(id, role: role)
            if !onRoster { model.roster.removeAll { $0.id == id } }
        }
        return model
    }
    /// Sets the layers of scene `id`, a non-Tiles `single` scene created when absent.
    func setLayers(_ id: String, _ layers: [SceneLayer]) {
        if let index = scenes.firstIndex(where: { $0.id == id }) {
            scenes[index].layers = layers
        } else {
            scenes.append(SceneDef(id: id, name: "Scene \(id)", layout: "single", layers: layers))
        }
    }
}

extension RosterParticipant {
    static func forTests(id: String, name: String, sharingScreen: Bool = false) -> RosterParticipant {
        var p = RosterParticipant(id: id, name: name, hasVideo: true, muted: false, talking: false, assigned: false)
        p.sharingScreen = sharingScreen
        return p
    }
}
