// C15 Task 10: the HLS row and Diagnostics say when the certificate is not checked.
//
// Fixtures: the real sender row captured for Lane B (C15CapturedRows.capturedSenderFailedEarly,
// destination rewritten to "hls") plus tlsVerification exactly as the core publishes it
// (CoreStateCapture.cpp:3055-3056; values from HlsTlsPolicy.h hlsTlsVerificationId). The core never
// emits the field for a sender that has not launched ffmpeg, nor for plain http, RTMP or SRT.

import Foundation

extension ShellTests {

    @MainActor
    static var c15HlsCases: [(String, () -> Void)] {
        [
            ("c15-hls/notice-table", testC15HlsNoticeTable),
            ("c15-hls/sentences", testC15HlsSentences),
            ("c15-hls/diagnostics-table", testC15HlsDiagnostics),
        ]
    }

    private static func hlsRow(destination: String = "hls", tls: String?, state: String?) -> JSONObject {
        var row = (try! JSONSerialization.jsonObject(
            with: Data(C15CapturedRows.capturedSenderFailedEarly.utf8))) as! JSONObject
        row["destination"] = destination
        row["lastError"] = nil; row["warning"] = nil
        if let tls { row["tlsVerification"] = tls }
        if let state { row["lifecycle"] = ["sessionId": "hls:program", "state": state] as JSONObject }
        else { row["lifecycle"] = nil }
        return row
    }

    private static func testC15HlsNoticeTable() {
        let warned = HlsTlsNotice.uncheckedSentence + " " + HlsTlsNotice.consequenceSentence
        let states: [String?] = ["requested", "preparing", "producing", "interrupted", "failed", "completed", "idle", nil]
        let shown: Set<String> = ["requested", "preparing", "producing"]
        // (destination, tlsVerification) -> warns while starting or sending
        let values: [(String, String?, Bool)] = [
            ("hls", "unverified", true), ("hls", "verified", false), ("hls", nil, false), ("hls", "", false),
            ("rtmp", "unverified", false), ("rtmp", nil, false), ("srt", "unverified", false), ("srt", nil, false),
        ]
        for (dest, tls, warns) in values {
            for state in states {
                let got = HlsTlsNotice.notice(destination: dest, sender: hlsRow(destination: dest, tls: tls, state: state))
                let want = warns && state.map(shown.contains) == true
                expectEqual(got, want ? warned : nil, "notice \(dest) tls=\(tls ?? "absent") state=\(state ?? "absent")")
            }
        }
        expectEqual(HlsTlsNotice.notice(destination: "hls", sender: nil), nil, "no sender row: nothing, never a claim")
    }

    private static func testC15HlsSentences() {
        expectEqual(HlsTlsNotice.uncheckedSentence,
                    "This HLS address uses https, but the server's certificate is not checked on this Mac.",
                    "plan sentence 17 verbatim")
        expectEqual(HlsTlsNotice.consequenceSentence,
                    "This Mac cannot confirm it is talking to the right server. Another server could pose as it and receive the stream.",
                    "risk stated plainly")
        expect(!HlsTlsNotice.consequenceSentence.lowercased().contains("fine"), "never reassures")
        expect(!HlsTlsNotice.consequenceSentence.lowercased().hasPrefix("the upload is encrypted"), "does not open with comfort")
    }

    private static func testC15HlsDiagnostics() {
        let https = "https://o.example/p.m3u8", http = "http://o.example/p.m3u8"
        func d(_ dest: String, _ url: String?, _ tls: String?) -> (text: String, warn: Bool)? {
            HlsTlsNotice.diagnostics(destination: dest, playlistUrl: url, sender: hlsRow(destination: dest, tls: tls, state: "failed"))
        }
        expectEqual(d("hls", https, "verified")?.text, "verified", "verified")
        expectEqual(d("hls", https, "verified")?.warn, false, "verified is not a warning")
        expectEqual(d("hls", https, "unverified")?.text,
                    HlsTlsNotice.uncheckedSentence + " " + HlsTlsNotice.consequenceSentence, "unverified sentence")
        expectEqual(d("hls", https, "unverified")?.warn, true, "unverified warns")
        expectEqual(d("hls", https, nil)?.text, "not reported", "absent on https is not reported, not verified")
        expectEqual(d("hls", nil, nil)?.text, "not reported", "absent with no address is not reported")
        expectEqual(d("hls", " HTTP://x/p.m3u8", nil) == nil, true, "plain http: no certificate row")
        expectEqual(d("hls", http, "unverified")?.warn, true, "a field saying unverified always warns")
        expectEqual(d("hls", https, "wat")?.warn, true, "unrecognised value warns")
        expectEqual(d("hls", https, "wat")?.text, "not recognised: wat", "unrecognised value is named")
        expectEqual(d("hls", https, "")?.text, "not recognised", "empty value: no colon, no empty value")
        expectEqual(d("hls", https, "")?.warn, true, "empty value warns")
        expectEqual(d("rtmp", nil, "unverified") == nil, true, "nothing for RTMP")
        expectEqual(d("srt", nil, nil) == nil, true, "nothing for SRT")
        let items = StreamingDiagnostics.senderItems(hlsRow(tls: "unverified", state: "producing"), hlsPlaylistUrl: https)
        expectEqual(items.first { $0.label == "  certificate check" }?.tone, .warn, "Diagnostics row warns")
        let rtmp = StreamingDiagnostics.senderItems(hlsRow(destination: "rtmp", tls: nil, state: "producing"))
        expectEqual(rtmp.contains { $0.label == "  certificate check" }, false, "no certificate row on RTMP")
    }
}
