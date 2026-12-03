// Lane B (C15 Task 6): the one line under a destination's status that says how
// the core encodes it: codec, encode path and the bitrate target. It reads only the sender row the core published; never a shell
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
    static let targetHelp = "The bitrate is the target the encoder was given. "
        + "It is not a measurement of what is being sent."

    /// Lifecycle states in which the line may be shown: a start has been
    /// requested and nothing has ended or failed. Any other state, and an absent
    /// lifecycle (unknown), shows nothing, so a finished or failing run's sticky
    /// path never reads as a neutral, healthy line beside the failure sentence.
    private static let shownStates: Set<String> = ["requested", "preparing", "producing"]

    /// nil before a start (encodePath null or absent) and whenever the run is not
    /// in a shown state. There is deliberately no pacer figure here: the core's
    /// count is 0 by design on the GPU-direct path and includes intended
    /// decimation below the Program rate, so it says nothing about delivery.
    static func line(_ sender: JSONObject?) -> StreamDestinationLine? {
        guard let sender, let path = sender["encodePath"] as? JSONObject else { return nil }
        guard let state = (sender["lifecycle"] as? JSONObject)?["state"] as? String,
              shownStates.contains(state) else { return nil }
        if let supervisor = sender["supervisor"] as? JSONObject {
            if (supervisor["gaveUp"] as? Bool) == true { return nil }
            if ((supervisor["consecutiveFailures"] as? NSNumber)?.intValue ?? 0) > 0 { return nil }
        }
        let codec = codecLabel(path["codec"] as? String)
        let pathName = (path["path"] as? String).flatMap { $0.isEmpty ? nil : $0 }
        let words = pathName.map { pathWords(path: $0, reason: path["reason"] as? String ?? "") } ?? "path unknown"
        let target = (sender["bitrateMbps"] as? NSNumber).map { String(format: "target %.1f Mbps", $0.doubleValue) }
            ?? "target unknown"
        let warn = pathName != "gpu-direct"
        return StreamDestinationLine(text: [codec, words, target].joined(separator: " · "),
                                     tone: warn ? .warn : .neutral, help: targetHelp)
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
            case "encoder-start-failed": why = "the hardware encoder could not be started"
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
