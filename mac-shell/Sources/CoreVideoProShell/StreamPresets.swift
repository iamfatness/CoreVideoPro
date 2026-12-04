// StreamPresets — the platform presets, a port of the Windows catalog
// (W/Services/StreamingProfileCatalog.cs), entry for entry: ids, labels,
// summaries and values are identical; the layout is Mac-native.
//
// A preset never touches a destination URL or key. A value the machine cannot
// do is lowered by a stated rule and said in a sentence, never silently.

import Foundation

struct StreamPreset: Equatable {
    let id, label, summary: String
    let width, height, fps: Int
    let codec: String
    let bitrateMbps: Double
    let audioKbps: Int
    let keyframeSeconds: Double
    let rateControl, h264Profile: String
    let bFrames: Int
}

enum StreamPresets {
    static let customId = "custom"

    private static func preset(_ id: String, _ label: String, _ summary: String, _ width: Int, _ height: Int,
                               _ fps: Int, _ mbps: Double, _ audio: Int, _ profile: String, _ bFrames: Int) -> StreamPreset {
        StreamPreset(id: id, label: label, summary: summary, width: width, height: height, fps: fps,
                     codec: "h264", bitrateMbps: mbps, audioKbps: audio, keyframeSeconds: 2.0,
                     rateControl: "cbr", h264Profile: profile, bFrames: bFrames)
    }

    static let all: [StreamPreset] = [
        StreamPreset(id: customId, label: "Custom RTMP / RTMPS",
                     summary: "Use any RTMP endpoint and tune every encoder setting manually.",
                     width: 0, height: 0, fps: 0, codec: "", bitrateMbps: 0, audioKbps: 0,
                     keyframeSeconds: 0, rateControl: "", h264Profile: "", bFrames: 0),
        preset("youtube-1080p60", "YouTube 1080p60",
               "YouTube recommended H.264 starting point: 12 Mbps, 2-second keyframes, AAC 128 kbps.",
               1920, 1080, 60, 12, 128, "high", 2),
        preset("youtube-1080p30", "YouTube 1080p30",
               "YouTube recommended H.264 starting point: 10 Mbps, 2-second keyframes, AAC 128 kbps.",
               1920, 1080, 30, 10, 128, "high", 2),
        preset("twitch-1080p60", "Twitch 1080p60",
               "Twitch maximum-quality starting point: 6 Mbps CBR, 2-second keyframes, AAC 160 kbps.",
               1920, 1080, 60, 6, 160, "high", 2),
        preset("twitch-1080p30", "Twitch 1080p30",
               "Twitch recommended starting point: 4.5 Mbps CBR, 2-second keyframes, AAC 160 kbps.",
               1920, 1080, 30, 4.5, 160, "high", 2),
        preset("facebook-1080p30", "Facebook Live 1080p30",
               "Facebook upper recommended range: 6 Mbps, 2-second keyframes, AAC 128 kbps.",
               1920, 1080, 30, 6, 128, "high", 2),
        preset("linkedin-720p30", "LinkedIn Live 720p30",
               "LinkedIn recommended starting point: 3.5 Mbps, 2-second keyframes, H.264 Baseline, no B-frames.",
               1280, 720, 30, 3.5, 128, "baseline", 0),
    ]

    /// An unknown id is Custom (case-insensitive, as the Windows catalog).
    static func find(_ id: String?) -> StreamPreset {
        all.first { $0.id.caseInsensitiveCompare(id ?? "") == .orderedSame } ?? all[0]
    }
}

struct StreamValues: Equatable {
    var options: StreamOptions
    var encoder: StreamEncoderSettings
    var bitrateMbps: Double
}

enum StreamPresetPolicy {
    typealias Canvas = (width: Int, height: Int, fps: Int)

    static func apply(_ preset: StreamPreset, to values: StreamValues, canvas: Canvas,
                      gpuDirect: Bool?) -> (values: StreamValues, notes: [String]) {
        var out = values
        out.options.presetId = preset.id
        guard preset.id != StreamPresets.customId else { return (out, []) }
        var notes: [String] = []
        out.options.codec = preset.codec
        out.options.allowEnhancedRtmp = false
        out.encoder = StreamEncoderSettings(audioBitrateKbps: preset.audioKbps,
                                            keyframeIntervalSeconds: preset.keyframeSeconds,
                                            rateControl: preset.rateControl,
                                            h264Profile: preset.h264Profile, bFrames: preset.bFrames)
        out.bitrateMbps = ProductionSettingsPolicy.normalizedStreamBitrate(preset.bitrateMbps)
        // The preset's rate, lowered to the highest choice this canvas and core can do.
        let open = StreamOptionsPolicy.fpsChoices(canvasFps: canvas.fps, gpuDirect: gpuDirect)
            .filter(\.available).map(\.value)
        let fps = open.filter { $0 <= preset.fps }.max() ?? open.min() ?? StreamOptions().fps
        out.options.fps = fps
        if fps != preset.fps {
            if preset.fps > canvas.fps {
                notes.append("\(preset.label) asks for \(preset.fps) fps. The canvas runs at \(canvas.fps) fps, so the stream is set to \(fps) fps.")
            } else {
                notes.append("\(preset.label) asks for \(preset.fps) fps. This media core does not report the hardware stream encoder, so the stream is set to \(fps) fps.")
            }
        }
        // Until the independent stream size ships (Task 15) the size is not applied.
        if preset.height != canvas.height {
            notes.append("\(preset.label) asks for \(preset.height)p. The stream is sent at the canvas size, \(canvas.height)p.")
        }
        return (out, notes)
    }

    /// The stored id while applying it would change nothing; otherwise Custom.
    /// This is how "Custom when any field is edited" works without tracking edits.
    static func displayedId(_ values: StreamValues, canvas: Canvas, gpuDirect: Bool?) -> String {
        let id = values.options.presetId
        guard id != StreamPresets.customId else { return StreamPresets.customId }
        let preset = StreamPresets.find(id)
        guard preset.id == id else { return StreamPresets.customId }
        return apply(preset, to: values, canvas: canvas, gpuDirect: gpuDirect).values == values
            ? id : StreamPresets.customId
    }
}
