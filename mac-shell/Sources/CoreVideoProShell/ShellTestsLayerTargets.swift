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
