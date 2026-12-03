// MediaPreviewPlayer — the Media tab's LOCAL picture of the selected clip
// (Windows: MediaPlayerElement). It is an operator's look at the file, never what
// is on air: Program is composited by the core.
//
// The player belongs to MediaAuditionEngine, which owns play/pause, the monitor
// output device and the mute rule (an asset that could reach Program is muted
// before anything else). This view only shows the engine's player.

import AVKit
import SwiftUI

struct MediaPreviewPlayer: NSViewRepresentable {
    let player: AVPlayer?

    func makeNSView(context: Context) -> AVPlayerView {
        let view = AVPlayerView()
        view.controlsStyle = .none
        view.videoGravity = .resizeAspect
        view.setAccessibilityLabel("Local preview of the selected clip")
        view.player = player
        return view
    }

    func updateNSView(_ view: AVPlayerView, context: Context) {
        if view.player !== player { view.player = player }
    }

    static func dismantleNSView(_ view: AVPlayerView, coordinator: ()) {
        view.player = nil
    }
}
