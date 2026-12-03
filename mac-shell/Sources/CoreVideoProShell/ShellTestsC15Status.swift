// C15 Lane B (Task 6): the per-destination encode line. Pure projection of what
// the core publishes in outputSenderSession.senders[]; no shell setting is read.
//
// Fixtures. The Mac core could not be run for this lane (the worktree has no
// native build, and the main checkout's build-metal binary is from September),
// so these rows are written to the emitter's exact shape instead of captured:
//   - key set and types: native/src/core/CoreStateCapture.cpp:2985-3038
//     (senderId, destination, status, framesSent, framesPacerRejected,
//      bitrateMbps, destinationHealth, lastResultCode, ... encodePath);
//     encodePath is {path, reason, codec} or null (:3031-3038).
//   - encodePath values: native/tests/BitstreamQueuePosixTest.cpp:340-353
//     ("gpu-direct"/"gpu-direct"/"h264" and "cpu-fallback"/"no-encoder-texture").
//   - forced-off-by-env is what `scripts/validate-gpu-encode.mjs --force-raw`
//     produces (it sets COREVIDEO_GPU_ENCODE=0; scripts/validate-gpu-encode.mjs:24).
//   - the refused start: RtmpOutputSenderAdapter.cpp:1662-1669 (status "warning",
//     warning and lastError = the admission sentence, lastResultCode =
//     "enhanced-rtmp-required"); the sentence is StreamStartAdmission.h:72;
//     that code is terminal (OutputDestinationSupervisorPolicy.h:127) so the
//     supervisor gives up with the reason built at
//     OutputDestinationSupervisorPolicy.h:426-427, and the published status is
//     "failed" (OutputLifecyclePolicy.h:215-216).
// Still to capture from a live core when one is built: a real row for each
// of these (the plan's Step 1). Until then these are emitter-shaped, not captured.

import Foundation

extension ShellTests {

    @MainActor
    static var c15StatusCases: [(String, () -> Void)] {
        [
            ("c15-status/hardware-line", testC15HardwareLine),
            ("c15-status/fallback-line", testC15FallbackLine),
            ("c15-status/lost-warns", testC15LostWarns),
            ("c15-status/nothing-before-a-start", testC15NoLine),
            ("c15-status/path-words", testC15PathWords),
            ("c15-status/refusal-is-the-cores-sentence", testC15Refusal),
            ("c15-status/unknown-is-not-fine", testC15UnknownIsNotFine),
            ("c15-status/not-health", testC15LineIsNeverGood),
        ]
    }

    // (a) an H.264 stream on the GPU-direct path.
    private static func c15FixtureHardware(lost: Int = 0) -> JSONObject {
        [
            "senderId": "rtmp", "destination": "rtmp", "status": "live",
            "framesSent": 1800, "framesPacerRejected": lost, "retryCount": 0,
            "bitrateMbps": 6.0, "destinationHealth": "ok",
            "lastResultCode": "encoder-input-accepted",
            "encodePath": ["path": "gpu-direct", "reason": "gpu-direct", "codec": "h264"] as JSONObject,
        ]
    }

    // (b) the same stream with the hardware encoder switched off for testing.
    private static func c15FixtureFallback() -> JSONObject {
        var row = c15FixtureHardware()
        row["encodePath"] = ["path": "cpu-fallback", "reason": "forced-off-by-env", "codec": "h264"] as JSONObject
        return row
    }

    // (c) an H.265 RTMP start refused because Enhanced RTMP is off.
    private static let c15Sentence =
        "H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264."
    private static func c15FixtureRefused() -> JSONObject {
        [
            "senderId": "rtmp", "destination": "rtmp", "status": "failed",
            "framesSent": 0, "framesPacerRejected": 0, "retryCount": 0,
            "bitrateMbps": 6.0, "destinationHealth": "warning",
            "lastResultCode": "enhanced-rtmp-required",
            "warning": c15Sentence, "lastError": c15Sentence,
            "encodePath": NSNull(),
            "lifecycle": ["state": "failed", "error": c15Sentence] as JSONObject,
            "supervisor": [
                "healthy": false, "gaveUp": true, "consecutiveFailures": 0, "nextAttemptInMs": 0,
                "lastProgressAgeMs": -1, "failureClass": "terminal",
                "reason": "Destination configuration was rejected and will be rejected again: "
                    + c15Sentence + ". Fix it and re-arm the destination.",
            ] as JSONObject,
        ]
    }

    private static func testC15HardwareLine() {
        let line = StreamDestinationLinePolicy.line(c15FixtureHardware())
        expectEqual(line?.text, "H.264 · hardware · 6.0 Mbps · dropped 0", "hardware line")
        expectEqual(line?.tone, .neutral, "hardware, nothing lost is neutral, never good")
        expectEqual(line?.help, StreamDestinationLinePolicy.lostHelp, "help is the lost sentence")
        expectEqual(StreamDestinationLinePolicy.lostHelp,
                    "Dropped counts pictures the stream pacer turned away since this stream started. "
                    + "Zero does not prove every picture reached the viewer.", "help text verbatim")
    }

    private static func testC15FallbackLine() {
        let line = StreamDestinationLinePolicy.line(c15FixtureFallback())
        expect(line?.text.contains("software fallback (turned off for testing)") == true, "fallback words")
        expectEqual(line?.text, "H.264 · software fallback (turned off for testing) · 6.0 Mbps · dropped 0", "whole line")
        expectEqual(line?.tone, .warn, "a software fallback warns")
    }

    private static func testC15LostWarns() {
        let line = StreamDestinationLinePolicy.line(c15FixtureHardware(lost: 14))
        expect(line?.text.hasSuffix("dropped 14") == true, "ends with the count")
        expectEqual(line?.tone, .warn, "pictures turned away warns")
    }

    private static func testC15NoLine() {
        expect(StreamDestinationLinePolicy.line(nil) == nil, "no sender, no line")
        expect(StreamDestinationLinePolicy.line(c15FixtureRefused()) == nil, "encodePath NSNull, no line")
        var absent = c15FixtureHardware(); absent.removeValue(forKey: "encodePath")
        expect(StreamDestinationLinePolicy.line(absent) == nil, "encodePath absent, no line")
    }

    private static func testC15PathWords() {
        typealias P = StreamDestinationLinePolicy
        expectEqual(P.pathWords(path: "gpu-direct", reason: "gpu-direct"), "hardware", "gpu-direct")
        let table: [(String, String)] = [
            ("no-free-encoder-session", "no free encoder"), ("no-hardware-encoder", "no hardware encoder"),
            ("no-encoder-texture", "no encoder picture"), ("encoder-create-failed", "the encoder did not start"),
            ("forced-off-by-env", "turned off for testing"), ("platform-unsupported", "not supported here"),
        ]
        for (code, words) in table {
            expectEqual(P.pathWords(path: "cpu-fallback", reason: code), "software fallback (\(words))", code)
        }
        expectEqual(P.pathWords(path: "cpu-fallback", reason: "mystery-code"),
                    "software fallback (mystery-code)", "an unknown code is shown as it is")
    }

    private static func testC15Refusal() {
        let status = DestinationStatusProjection.project(c15FixtureRefused(), desired: true)
        expect(status.detail.contains(c15Sentence), "the detail carries the core's sentence: \(status.detail)")
        expectEqual(status.tone, .bad, "a refused start is bad")
        expect(!status.isLive, "a refused start is never live")
        // Same sentence when the supervisor has not published yet.
        var noSupervisor = c15FixtureRefused(); noSupervisor.removeValue(forKey: "supervisor")
        let bare = DestinationStatusProjection.project(noSupervisor, desired: true)
        expect(bare.detail.contains(c15Sentence), "lifecycle error also carries it: \(bare.detail)")
    }

    private static func testC15UnknownIsNotFine() {
        typealias P = StreamDestinationLinePolicy
        var noLost = c15FixtureHardware(); noLost.removeValue(forKey: "framesPacerRejected")
        let a = P.line(noLost)
        expectEqual(a?.text, "H.264 · hardware · 6.0 Mbps · dropped unknown", "absent count is unknown, not 0")
        expectEqual(a?.tone, .warn, "unknown loss is not fine")
        var noBitrate = c15FixtureHardware(); noBitrate.removeValue(forKey: "bitrateMbps")
        expectEqual(P.line(noBitrate)?.text, "H.264 · hardware · bitrate unknown · dropped 0", "absent bitrate")
        var noCodec = c15FixtureHardware()
        noCodec["encodePath"] = ["path": "gpu-direct", "reason": "gpu-direct"] as JSONObject
        expectEqual(P.line(noCodec)?.text, "codec unknown · hardware · 6.0 Mbps · dropped 0", "absent codec")
        var noPath = c15FixtureHardware()
        noPath["encodePath"] = ["codec": "hevc"] as JSONObject
        expect(P.line(noPath)?.text.contains("path unknown") == true, "absent path is unknown")
        expectEqual(P.line(noPath)?.tone, .warn, "unknown path warns")
    }

    private static func testC15LineIsNeverGood() {
        // The line describes the encoder. It must not read as a health claim,
        // whatever the sender says about itself.
        var healthy = c15FixtureHardware()
        healthy["status"] = "live"; healthy["destinationHealth"] = "ok"
        healthy["supervisor"] = ["healthy": true, "gaveUp": false] as JSONObject
        expect(StreamDestinationLinePolicy.line(healthy)?.tone != .good, "never .good")
        // A sticky lastError on a producing sender changes nothing.
        healthy["lastError"] = "waiting for composed BGRA program pixels"
        expectEqual(StreamDestinationLinePolicy.line(healthy)?.tone, .neutral, "lastError is history, not state")
        // hevc and av1 labels.
        var h265 = c15FixtureHardware(); h265["encodePath"] = ["path": "gpu-direct", "reason": "gpu-direct", "codec": "hevc"] as JSONObject
        expect(StreamDestinationLinePolicy.line(h265)?.text.hasPrefix("H.265 · ") == true, "hevc is H.265")
        var av1 = c15FixtureHardware(); av1["encodePath"] = ["path": "gpu-direct", "reason": "gpu-direct", "codec": "av1"] as JSONObject
        expect(StreamDestinationLinePolicy.line(av1)?.text.hasPrefix("AV1 · ") == true, "av1 label")
    }
}
