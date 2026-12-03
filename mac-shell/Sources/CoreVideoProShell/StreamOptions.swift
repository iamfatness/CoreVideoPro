// StreamOptions — what the operator picks for the stream: codec, frame rate,
// Enhanced RTMP and the platform preset (C15 stream options, Task 1). Pure
// values and rules; no model, no I/O.
//
// Never downgrade silently: a choice the machine cannot do is listed with its
// reason (dimmed), and a start that needs it is refused with a sentence.

import Foundation

struct StreamOptions: Codable, Equatable {
    var codec = "h264"
    var fps = 30
    var allowEnhancedRtmp = false
    var presetId = "custom"

    init(codec: String = "h264", fps: Int = 30, allowEnhancedRtmp: Bool = false, presetId: String = "custom") {
        self.codec = codec; self.fps = fps
        self.allowEnhancedRtmp = allowEnhancedRtmp; self.presetId = presetId
    }

    /// The settings-file rule (#1307): a MISSING key (or null) takes its default, which is
    /// today's behaviour (H.264, 30 fps, no Enhanced RTMP), so older files load. A key that
    /// is PRESENT with the wrong type throws for the codec, rate and Enhanced RTMP flag: they
    /// decide what goes on air and where, so ShellPrefs.isUsable reports the file as damaged
    /// instead of silently streaming something else. Only the preset id (a label) is lenient.
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        codec = try c.strict(.codec, "h264")
        fps = try c.strict(.fps, 30)
        allowEnhancedRtmp = try c.strict(.allowEnhancedRtmp, false)
        presetId = c.lenient(.presetId, "custom")
    }

    /// Brings a saved value inside what the pickers can produce. The core's
    /// capability is NOT an input, so a saved H.265 or 60 survives a launch
    /// before the core has answered.
    func sanitized(canvasFps: Int) -> StreamOptions {
        var out = self
        if !StreamOptionsPolicy.fpsValues.contains(out.fps) { out.fps = 30 }
        if out.fps > canvasFps {
            out.fps = StreamOptionsPolicy.fpsValues.filter { $0 <= canvasFps }.max()
                ?? StreamOptionsPolicy.fpsValues.min() ?? 30
        }
        if out.codec != "h264" && out.codec != "h265" { out.codec = "h264" }
        return out
    }
}

struct StreamChoice<Value: Equatable>: Equatable {
    let value: Value
    let label: String
    let available: Bool
    let reason: String?
}

enum StreamOptionsPolicy {
    /// 50 is not offered: the core renders on a fixed 60 Hz grid (plan Lane F).
    static let fpsValues = [24, 30, 60]

    static let noEncoderClause = "which this media core does not report."

    static func fpsChoices(canvasFps: Int, gpuDirect: Bool?) -> [StreamChoice<Int>] {
        fpsValues.map { fps in
            if fps > canvasFps {
                return StreamChoice(value: fps, label: "\(fps)", available: false,
                                    reason: "The canvas runs at \(canvasFps) fps.")
            }
            if fps > 30 && gpuDirect != true {
                return StreamChoice(value: fps, label: "\(fps)", available: false,
                                    reason: "60 fps streaming needs the hardware stream encoder, \(noEncoderClause)")
            }
            return StreamChoice(value: fps, label: "\(fps)", available: true, reason: nil)
        }
    }

    static func codecChoices(gpuDirect: Bool?) -> [StreamChoice<String>] {
        [
            StreamChoice(value: "h264", label: "H.264", available: true, reason: nil),
            StreamChoice(value: "h265", label: "H.265", available: gpuDirect == true,
                         reason: gpuDirect == true ? nil
                             : "H.265 streaming needs the hardware stream encoder, \(noEncoderClause)"),
            StreamChoice(value: "av1", label: "AV1", available: false,
                         reason: "AV1 is not available on Apple Silicon."),
        ]
    }

    /// "H.264" / "H.265" / "AV1"; the core spells H.265 "hevc".
    static func codecLabel(_ codec: String) -> String {
        switch codec.lowercased() {
        case "h265", "hevc": return "H.265"
        case "av1": return "AV1"
        default: return "H.264"
        }
    }

    static func showsEnhancedRtmp(codec: String, rtmpEnabled: Bool) -> Bool {
        codec == "h265" && rtmpEnabled
    }

    static func enhancedRtmpHint(codec: String, rtmpEnabled: Bool, allowEnhancedRtmp: Bool) -> String? {
        guard showsEnhancedRtmp(codec: codec, rtmpEnabled: rtmpEnabled), !allowEnhancedRtmp else { return nil }
        return "H.265 over RTMP needs Enhanced RTMP. Turn it on, or the RTMP destination will not start."
    }
}
