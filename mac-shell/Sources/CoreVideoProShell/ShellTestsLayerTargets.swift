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
            ("layer-target/unknown-follow-or-role", testAnUnknownFollowOrRoleFallsBackWithoutInventing),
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
    static func testAnUnknownFollowOrRoleFallsBackWithoutInventing() {
        expectEqual(LayerTarget(slotId: nil, follow: "spotlight", roleId: nil), .activeSpeaker, "unknown follow")
        expectEqual(LayerTarget(slotId: 4, follow: nil, roleId: "not-a-role"), .slot(4), "unknown role keeps the slot")
        expectEqual(LayerTarget(slotId: nil, follow: nil, roleId: "not-a-role"), .activeSpeaker, "unknown role, no slot")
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
        expectEqual(reader.warning, "Slot 2: Reader is not assigned.", "role warning")
        let share = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: roster, roles: [:])
        expectEqual(share.label, "Screen share · Jordan", "sharer named")
        let none = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: [roster[0]], roles: [:])
        expectEqual(none.label, "Screen share · nobody sharing", "no sharer")
        expectEqual(none.warning, "Slot 1 screen share is unavailable.", "Windows text")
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
        expectEqual(resolved.warning, "Slot 1: Input 3 is not assigned.", "warning names the input")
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
