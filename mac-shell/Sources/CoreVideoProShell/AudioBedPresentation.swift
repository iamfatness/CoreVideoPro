// How a scene layer that carries a media asset is presented (IO-5, plan 2026-12-03 Task 2):
// an audio-only bed has sound and no picture, so it gets no canvas box; an asset that left
// the bin reads as missing media. Display only: nothing here touches Program.

import Foundation

enum SceneLayerKind: Equatable {
    case source
    case media(name: String)
    case audioBed(name: String)
    case missingMedia
}

enum SceneLayerPresentation {
    static let bedGlyph = "speaker.wave.2.fill"
    static let bedDetail = "Audio only · no picture"

    static func kind(_ layer: SceneLayer, assets: [MediaAsset]) -> SceneLayerKind {
        guard let id = layer.mediaAssetId else { return .source }
        guard let asset = assets.first(where: { $0.id == id }) else { return .missingMedia }
        return asset.isAudioOnly ? .audioBed(name: asset.name) : .media(name: asset.name)
    }

    static func drawsCanvasBox(_ kind: SceneLayerKind) -> Bool {
        switch kind {
        case .source, .media: return true
        case .audioBed, .missingMedia: return false
        }
    }
}

/// "PGM" when the asset is routed on Program, else "PVW" when cued in Preview, else nil.
enum MediaBusBadge {
    static func badge(assetId: String, programRoutes: [JSONObject], previewRoutes: [JSONObject]) -> String? {
        if MediaRoutePlayback.isRoutedOnProgram(assetId, programRoutes: programRoutes) { return "PGM" }
        if MediaRoutePlayback.isRoutedOnProgram(assetId, programRoutes: previewRoutes) { return "PVW" }
        return nil
    }
}
