// Lane B (C15 Task 6): the one line under a destination's status that says how
// the core encodes it: codec, encode path, bitrate target, pictures the pacer
// turned away. It reads only the sender row the core published; never a shell
// setting, which may have changed since the stream started.
//
// It is not a health signal. Its tone is never good, a sticky lastError is not
// read, and anything the core did not report is shown as unknown, not as fine.
// Size and frame rate are absent on purpose: the core does not publish them per
// sender yet.

import Foundation

struct StreamDestinationLine: Equatable {
    let text: String
    let tone: DestinationTone
    let help: String
}

enum StreamDestinationLinePolicy {
    static let lostHelp = "Dropped counts pictures the stream pacer turned away since this stream started. "
        + "Zero does not prove every picture reached the viewer."

    /// nil before a start (encodePath null or absent): nothing is shown rather
    /// than something that reads as fine.
    static func line(_ sender: JSONObject?) -> StreamDestinationLine? {
        guard let path = sender?["encodePath"] as? JSONObject, let sender else { return nil }
        let codec = codecLabel(path["codec"] as? String)
        let pathName = (path["path"] as? String).flatMap { $0.isEmpty ? nil : $0 }
        let words = pathName.map { pathWords(path: $0, reason: path["reason"] as? String ?? "") } ?? "path unknown"
        let bitrate = (sender["bitrateMbps"] as? NSNumber).map { String(format: "%.1f Mbps", $0.doubleValue) }
            ?? "bitrate unknown"
        let dropped = (sender["framesPacerRejected"] as? NSNumber)?.intValue
        let droppedText = dropped.map { "dropped \($0)" } ?? "dropped unknown"
        let warn = pathName != "gpu-direct" || dropped == nil || (dropped ?? 0) > 0
        return StreamDestinationLine(text: [codec, words, bitrate, droppedText].joined(separator: " · "),
                                     tone: warn ? .warn : .neutral, help: lostHelp)
    }

    static func pathWords(path: String, reason: String) -> String {
        switch path {
        case "gpu-direct": return "hardware"
        case "cpu-fallback":
            let why: String
            switch reason {
            case "no-free-encoder-session": why = "no free encoder"
            case "no-hardware-encoder": why = "no hardware encoder"
            case "no-encoder-texture": why = "no encoder picture"
            case "encoder-create-failed": why = "the encoder did not start"
            case "forced-off-by-env": why = "turned off for testing"
            case "platform-unsupported": why = "not supported here"
            default: why = reason.isEmpty ? "reason not reported" : reason
            }
            return "software fallback (\(why))"
        default: return path
        }
    }

    private static func codecLabel(_ codec: String?) -> String {
        switch codec {
        case "h264": return "H.264"
        case "hevc": return "H.265"
        case "av1": return "AV1"
        case let other?: return other.isEmpty ? "codec unknown" : other
        case nil: return "codec unknown"
        }
    }
}
