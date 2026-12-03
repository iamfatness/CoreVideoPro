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
}
