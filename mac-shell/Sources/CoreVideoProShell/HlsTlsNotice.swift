// C15 Task 10 (Lane D2): says when an https HLS destination's server certificate is
// not being checked. Pure decisions over the sender row the core published.
//
// Where the field comes from: native/src/core/CoreStateCapture.cpp:3055-3056 emits
// outputSenderSession.senders[].tlsVerification only when the sender's string is
// non-empty. The sender sets it at RtmpOutputSenderAdapter.cpp:1739, from
// publishedHlsTlsVerification (HlsTlsPolicy.h), so it is "verified" or "unverified"
// only once ffmpeg has launched; it is cleared at the start (:1709) and omitted for
// plain-http HLS and for RTMP and SRT. ABSENT therefore means unknown, never verified.

import Foundation

enum HlsTlsNotice {
    /// Plan sentence 17 (docs/superpowers/plans/2026-12-03-mac-c15-stream-options.md).
    static let uncheckedSentence =
        "This HLS address uses https, but the server's certificate is not checked on this Mac."
    /// Added: what that means, in plain words (not in the plan's list).
    static let consequenceSentence =
        "This Mac cannot confirm it is talking to the right server. Another server could pose as it and receive the stream."

    /// Same lifecycle window as the encode line: a start has been asked for and nothing has ended.
    private static let shownStates: Set<String> = ["requested", "preparing", "producing"]

    /// The warning for the destination row, or nil. Shown only for the "hls" destination, only when
    /// the core says "unverified", and only while the destination is starting or sending. "verified"
    /// and an absent or unrecognised field show nothing here (absence is unknown, never verified).
    static func notice(destination: String, sender: JSONObject?) -> String? {
        guard destination == "hls", let sender,
              sender["tlsVerification"] as? String == "unverified",
              let state = (sender["lifecycle"] as? JSONObject)?["state"] as? String,
              shownStates.contains(state) else { return nil }
        return uncheckedSentence + " " + consequenceSentence
    }

    /// The Diagnostics row for the HLS sender: (text, isWarning), or nil when no row belongs.
    /// Not lifecycle-gated: Diagnostics reports what the core last said.
    static func diagnostics(destination: String, playlistUrl: String?, sender: JSONObject?) -> (text: String, warn: Bool)? {
        guard destination == "hls" else { return nil }
        switch sender?["tlsVerification"] as? String {
        case "verified"?: return ("verified", false)
        case "unverified"?: return (uncheckedSentence + " " + consequenceSentence, true)
        case let other?: return (other.isEmpty ? "not recognised" : "not recognised: \(other)", true)
        case nil:
            // A known plain-http address has nothing to verify; otherwise the core did not say.
            if let url = playlistUrl, isPlainHttp(url) { return nil }
            return ("not reported", false)
        }
    }

    static func isPlainHttp(_ url: String) -> Bool {
        url.trimmingCharacters(in: .whitespaces).lowercased().hasPrefix("http://")
    }
}
