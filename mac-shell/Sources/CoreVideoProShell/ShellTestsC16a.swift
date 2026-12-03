// C16a: audio beds, lip sync, audible audition (plan 2026-12-03-mac-c16a-lipsync-beds-audition).

import Foundation

extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var c16aCases: [(String, () -> Void)] {
        [
            ("c16a-bed/layer-kind", testSceneLayerKind),
            ("c16a-bed/bus-badge", testMediaBusBadge),
        ]
    }

    private static func testSceneLayerKind() {
        let assets = [bedAsset(), MediaAsset(id: "logo", name: "Logo", kind: "lower-third", relativePath: "lower-third/l.png",
                                             filePath: "/b/lower-third/l.png", naturalWidth: 0, naturalHeight: 0)]
        func kind(_ id: String?) -> SceneLayerKind {
            SceneLayerPresentation.kind(SceneLayer(id: "x", slotId: nil, mediaAssetId: id), assets: assets)
        }
        expectEqual(kind(nil), .source, "a slot or speaker layer")
        expectEqual(kind("logo"), .media(name: "Logo"), "a picture asset")
        expectEqual(kind("bed"), .audioBed(name: "Bed"), "an audio-only asset")
        expectEqual(kind("gone"), .missingMedia, "an asset no longer in the bin")
        expect(SceneLayerPresentation.drawsCanvasBox(.source) && SceneLayerPresentation.drawsCanvasBox(.media(name: "Logo")), "boxes")
        expect(!SceneLayerPresentation.drawsCanvasBox(.audioBed(name: "Bed")) && !SceneLayerPresentation.drawsCanvasBox(.missingMedia), "no box")
    }

    private static func testMediaBusBadge() {
        let on: [JSONObject] = [["mode": "fixed", "mediaAssetId": "bed"]]
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: on, previewRoutes: on), "PGM", "Program wins")
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: on), "PVW", "cued")
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: []), nil, "neither")
    }
}
