// C15 Lane B (Task 6): the per-destination encode line and its Diagnostics rows.
// Pure projections of what the core publishes in outputSenderSession.senders[];
// no shell setting is read.
//
// Fixtures: ShellTestsC15StatusFixtures.swift holds rows CAPTURED from a current
// Release core (its header says how, and what could not be captured). Rows named
// "derived" below are those captured rows with named fields overridden, to reach
// states the capture did not catch; the override list is in the call.
// Emitter shape reference: native/src/core/CoreStateCapture.cpp (senders[] built
// in outputSenderSessionState; encodePath {path, reason, codec} or null).

import Foundation

extension ShellTests {

    @MainActor
    static var c15StatusCases: [(String, () -> Void)] {
        [
            ("c15-status/hardware-line", testC15HardwareLine),
            ("c15-status/fallback-line", testC15FallbackLine),
            ("c15-status/no-pacer-figure", testC15NoPacerFigure),
            ("c15-status/nothing-before-a-start", testC15NoLine),
            ("c15-status/path-words", testC15PathWords),
            ("c15-status/refusal-is-the-cores-sentence", testC15Refusal),
            ("c15-status/unknown-is-not-fine", testC15UnknownIsNotFine),
            ("c15-status/not-health", testC15LineIsNeverGood),
            ("c15-status/hidden-after-the-run", testC15HiddenByLifecycle),
            ("c15-status/interrupted-has-a-cause", testC15InterruptedHasACause),
            ("c15-status/captured-failed-sender", testC15CapturedFailedSender),
            ("c15-status/diagnostics-rows", testC15DiagnosticsRows),
        ]
    }

    private static func c15Row(_ json: String, _ overrides: JSONObject = [:], remove: [String] = []) -> JSONObject {
        var row = (try! JSONSerialization.jsonObject(with: Data(json.utf8))) as! JSONObject
        for (k, v) in overrides { row[k] = v }
        for k in remove { row.removeValue(forKey: k) }
        return row
    }

    // health as the core emits it per state: OutputLifecyclePolicy.h:88-93 (preparing unknown, producing
    // healthy, interrupted degraded), :108/:136 (failed failed), :96-99 (stopping/finalizing unknown).
    private static func c15Lifecycle(_ state: String) -> JSONObject {
        let health = ["preparing": "unknown", "producing": "healthy", "interrupted": "degraded",
                      "failed": "failed", "completed": "healthy", "idle": "unknown"][state] ?? "unknown"
        return ["sessionId": "rtmp:program", "desiredActive": true, "state": state, "health": health,
                "finalized": state == "completed" || state == "failed"]
    }

    // derived from the producing row: a sender that has not yet had a unit accepted (state preparing,
    // health unknown, framesSent 0, supervisor nothing accepted).
    private static func c15Preparing(_ overrides: JSONObject = [:]) -> JSONObject {
        var o: JSONObject = [
            "status": "starting", "destinationHealth": "starting", "framesSent": 0, "lastResultCode": "waiting-for-frame",
            "lifecycle": c15Lifecycle("preparing"),
            "supervisor": ["healthy": false, "gaveUp": false, "consecutiveFailures": 0, "failureClass": "none",
                           "reason": "", "lastProgressAgeMs": -1, "acceptedUnits": 0] as JSONObject,
        ]
        for (k, v) in overrides { o[k] = v }
        return c15Producing(o)
    }

    // derived from capturedSenderFailedEarly: a sender that is producing on the hardware path.
    // Overrides: status live, destinationHealth ok, lastResultCode, lifecycle producing, supervisor healthy,
    // lastError and warning removed.
    private static func c15Producing(_ overrides: JSONObject = [:]) -> JSONObject {
        var o: JSONObject = [
            "status": "live", "destinationHealth": "ok", "lastResultCode": "encoder-input-accepted",
            "lifecycle": c15Lifecycle("producing"),
            "supervisor": ["healthy": true, "gaveUp": false, "consecutiveFailures": 0, "failureClass": "none",
                           "reason": "", "lastProgressAgeMs": 40, "acceptedUnits": 900] as JSONObject,
        ]
        for (k, v) in overrides { o[k] = v }
        return c15Row(C15CapturedRows.capturedSenderFailedEarly, o, remove: ["lastError", "warning"])
    }

    private static let c15Sentence =
        "H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264."

    private static func testC15HardwareLine() {
        let line = StreamDestinationLinePolicy.line(c15Producing())
        expectEqual(line?.text, "H.264 · hardware · target 6.0 Mbps", "hardware line: a target, not a measurement")
        expectEqual(line?.tone, .neutral, "neutral, never good")
        expectEqual(line?.help, StreamDestinationLinePolicy.targetHelp, "help names the bitrate as a target")
        expectEqual(StreamDestinationLinePolicy.targetHelp,
                    "The bitrate is the target the encoder was given. It is not a measurement of what is being sent.",
                    "help text verbatim")
    }

    private static func testC15FallbackLine() {
        var path = (c15Producing()["encodePath"] as! JSONObject)
        path["path"] = "cpu-fallback"; path["reason"] = "forced-off-by-env"   // derived: path overridden
        let line = StreamDestinationLinePolicy.line(c15Producing(["encodePath": path]))
        expectEqual(line?.text, "H.264 · software fallback (turned off for testing) · target 6.0 Mbps", "whole line")
        expectEqual(line?.tone, .warn, "a software fallback warns")
    }

    private static func testC15NoPacerFigure() {
        // The pacer count is 0 by design on GPU-direct and counts intended decimation below the Program
        // rate (Interfaces.h framesPacerRejected). It is not on the line, whatever its value.
        for n in [0, 14] {
            let text = StreamDestinationLinePolicy.line(c15Producing(["framesPacerRejected": n]))?.text ?? ""
            expect(!text.contains("lost") && !text.contains("dropped") && !text.contains("refused"),
                   "no pacer figure on the line: \(text)")
            expect(!text.contains("14"), "the count does not appear: \(text)")
        }
        expectEqual(StreamDestinationLinePolicy.line(c15Producing(["framesPacerRejected": 14]))?.tone, .neutral,
                    "a pacer count never changes the tone")
    }

    private static func testC15NoLine() {
        expect(StreamDestinationLinePolicy.line(nil) == nil, "no sender, no line")
        expect(StreamDestinationLinePolicy.line(c15Row(C15CapturedRows.capturedRefusedEarly)) == nil,
               "captured refused row: encodePath is null, no line")
        expect(StreamDestinationLinePolicy.line(c15Producing(["encodePath": NSNull()])) == nil, "encodePath NSNull")
        var absent = c15Producing(); absent.removeValue(forKey: "encodePath")
        expect(StreamDestinationLinePolicy.line(absent) == nil, "encodePath absent, no line")
    }

    private static func testC15PathWords() {
        typealias P = StreamDestinationLinePolicy
        expectEqual(P.pathWords(path: "gpu-direct", reason: "gpu-direct"), "hardware", "gpu-direct")
        let table: [(String, String)] = [
            ("no-free-encoder-session", "no free encoder"), ("no-hardware-encoder", "no hardware encoder"),
            ("no-encoder-texture", "no encoder picture"), ("encoder-create-failed", "the encoder did not start"),
            ("forced-off-by-env", "turned off for testing"), ("platform-unsupported", "not supported here"),
            ("encoder-start-failed", "the hardware encoder could not be started"),
        ]
        for (code, words) in table {
            expectEqual(P.pathWords(path: "cpu-fallback", reason: code), "software fallback (\(words))", code)
        }
        expectEqual(P.pathWords(path: "cpu-fallback", reason: "mystery-code"),
                    "software fallback (mystery-code)", "an unknown code is shown as it is")
        expectEqual(P.pathWords(path: "cpu-fallback", reason: ""), "software fallback (reason not reported)", "empty reason")
    }

    private static func testC15Refusal() {
        for json in [C15CapturedRows.capturedRefusedEarly, C15CapturedRows.capturedRefusedGaveUp] {
            let status = DestinationStatusProjection.project(c15Row(json), desired: true)
            expect(status.detail.contains(c15Sentence), "the detail carries the core's sentence: \(status.detail)")
            expectEqual(status.label, "Stopped retrying", "gave up")
            expectEqual(status.tone, .bad, "a refused start is bad")
            expect(!status.isLive, "never live")
            expect(StreamDestinationLinePolicy.line(c15Row(json)) == nil, "and no encode line")
        }
    }

    private static func testC15UnknownIsNotFine() {
        typealias P = StreamDestinationLinePolicy
        let ok: JSONObject = ["path": "gpu-direct", "reason": "gpu-direct", "codec": "h264"]
        var noBitrate = c15Producing(); noBitrate.removeValue(forKey: "bitrateMbps")
        expectEqual(P.line(noBitrate)?.text, "H.264 · hardware · target unknown", "absent bitrate")
        var noCodec = ok; noCodec.removeValue(forKey: "codec")
        expectEqual(P.line(c15Producing(["encodePath": noCodec]))?.text, "codec unknown · hardware · target 6.0 Mbps", "absent codec")
        let noPath: JSONObject = ["codec": "hevc"]
        let line = P.line(c15Producing(["encodePath": noPath]))
        expect(line?.text.contains("path unknown") == true, "absent path is unknown")
        expectEqual(line?.tone, .warn, "unknown path warns")
        var h265 = ok; h265["codec"] = "hevc"
        expect(P.line(c15Producing(["encodePath": h265]))?.text.hasPrefix("H.265 · ") == true, "hevc is H.265")
        var av1 = ok; av1["codec"] = "av1"
        expect(P.line(c15Producing(["encodePath": av1]))?.text.hasPrefix("AV1 · ") == true, "av1")
    }

    private static func testC15LineIsNeverGood() {
        var row = c15Producing()
        row["lastError"] = "waiting for composed BGRA program pixels"   // sticky history on a healthy sender
        expectEqual(StreamDestinationLinePolicy.line(row)?.tone, .neutral, "lastError is history, not state")
        expect(StreamDestinationLinePolicy.line(row)?.tone != .good, "never .good")
    }

    // Keyed on the lifecycle state, not on a label. The core's sender lifecycle emits idle, preparing,
    // producing, interrupted, failed and completed (OutputLifecyclePolicy.h SenderLifecyclePolicy); the
    // names requested, stopping and finalizing are handled defensively and are NOT core sender shapes.
    private static func testC15HiddenByLifecycle() {
        typealias P = StreamDestinationLinePolicy
        expect(P.line(c15Producing()) != nil, "shown while producing")
        expect(P.line(c15Preparing()) != nil, "shown while preparing (nothing accepted yet)")
        let lifecycleOnly: [(String, String)] = [("idle", "idle"), ("completed", "completed"),
            ("failed", "failed"), ("interrupted", "interrupted")]
        for (state, _) in lifecycleOnly {
            expect(P.line(c15Producing(["lifecycle": c15Lifecycle(state)])) == nil, "hidden while \(state)")
        }
        // defensive only: names a sender lifecycle never emits
        for state in ["requested"] {
            expect(P.line(c15Producing(["lifecycle": c15Lifecycle(state)])) != nil, "defensive: shown while \(state)")
        }
        for state in ["stopping", "finalizing", "mystery"] {
            expect(P.line(c15Producing(["lifecycle": c15Lifecycle(state)])) == nil, "defensive: hidden while \(state)")
        }
        var noLifecycle = c15Producing(); noLifecycle.removeValue(forKey: "lifecycle")
        expect(P.line(noLifecycle) == nil, "no lifecycle is unknown, hidden")
        // defensive: the core never emits producing with gaveUp (give-up rewrites status to failed)
        let gaveUp: JSONObject = ["healthy": false, "gaveUp": true, "consecutiveFailures": 0, "failureClass": "terminal"]
        expect(P.line(c15Producing(["supervisor": gaveUp])) == nil, "defensive: hidden when the supervisor gave up")
        let retrying: JSONObject = ["healthy": false, "gaveUp": false, "consecutiveFailures": 2, "failureClass": "transient"]
        expect(P.line(c15Preparing(["supervisor": retrying])) == nil, "hidden while the supervisor is failing and retrying")
    }

    // derived from the producing row: lifecycle interrupted (health degraded), supervisor unhealthy with a reason.
    private static func testC15InterruptedHasACause() {
        let cause = "Destination stopped accepting output for 7s without being asked to stop."
        let sup: JSONObject = ["healthy": false, "gaveUp": false, "consecutiveFailures": 1, "nextAttemptInMs": 9000,
                               "lastProgressAgeMs": 7000, "failureClass": "transient", "reason": cause]
        let row = c15Producing(["status": "warning", "lifecycle": c15Lifecycle("interrupted"), "supervisor": sup])
        let status = DestinationStatusProjection.project(row, desired: true)
        expectEqual(status.label, "Interrupted", "label")
        expectEqual(status.detail, "No media accepted for 7 s; retrying in 9 s. " + cause, "cause on the row")
        // no supervisor reason: the sender's lastError stands in
        var noReason = sup; noReason["reason"] = ""
        var errRow = c15Producing(["status": "warning", "lifecycle": c15Lifecycle("interrupted"), "supervisor": noReason])
        errRow["lastError"] = "FFmpeg stdin write failed"
        let viaError = DestinationStatusProjection.project(errRow, desired: true)
        expect(viaError.detail.hasSuffix(" FFmpeg stdin write failed"), "lastError appended: \(viaError.detail)")
    }

    private static func testC15CapturedFailedSender() {
        for json in [C15CapturedRows.capturedSenderFailedEarly, C15CapturedRows.capturedSenderFailedLate] {
            let row = c15Row(json)
            expect(StreamDestinationLinePolicy.line(row) == nil,
                   "a captured sender whose lifecycle is failed shows no encode line")
            let status = DestinationStatusProjection.project(row, desired: true)
            expect(!status.isLive, "and the status is not live: \(status.label)")
            expect(status.tone == .bad, "failed reads bad: \(status.label)")
        }
    }

    private static func testC15DiagnosticsRows() {
        func item(_ items: [DiagItem], _ label: String) -> DiagItem? { items.first { $0.label == label } }
        let captured = StreamingDiagnostics.senderItems(c15Row(C15CapturedRows.capturedSenderFailedEarly))
        expectEqual(item(captured, "  encode path")?.value, "gpu-direct / gpu-direct", "encode path row")
        let bitrate = item(captured, "  latency / target bitrate")
        expect(bitrate?.value?.hasSuffix("6.00 Mbps") == true, "bitrate shown: \(bitrate?.value ?? "nil")")
        expect(item(captured, "  latency / bitrate") == nil, "the old label, which read as measured, is gone")
        let pacer = item(captured, "  pacer refused")
        expect(pacer?.value?.hasPrefix("0. ") == true, "raw counter first: \(pacer?.value ?? "nil")")
        expect(pacer?.value?.hasSuffix(StreamingDiagnostics.pacerSentence) == true, "then the sentence")
        expect(pacer?.value?.contains("it is not network loss") == true, "says it is not network loss")
        expect(pacer?.value?.contains("on purpose when the stream rate is below the Program rate") == true,
               "says it includes intended decimation")
        expectEqual(pacer?.tone, .neutral, "neutral tone")
        let fourteen = StreamingDiagnostics.senderItems(c15Producing(["framesPacerRejected": 14]))
        expect(item(fourteen, "  pacer refused")?.value?.hasPrefix("14. ") == true, "raw count shown")
        expectEqual(item(fourteen, "  pacer refused")?.tone, .neutral, "still neutral above zero")
        var absent = c15Producing(); absent.removeValue(forKey: "framesPacerRejected")
        expect(item(StreamingDiagnostics.senderItems(absent), "  pacer refused")?.value?.hasPrefix("not reported. ") == true,
               "absent is not reported, not 0")
        let refused = StreamingDiagnostics.senderItems(c15Row(C15CapturedRows.capturedRefusedEarly))
        expect(item(refused, "  encode path")?.value == nil, "no encode path before a decided start")
        expect(item(refused, "  last error")?.value?.contains(c15Sentence) == true, "last error shown")
        let snap = Snap(["realtimeEvidence": ["videoOutput": ["coalescedFrames": 7]] as JSONObject])
        expectEqual(StreamingDiagnostics.coalescedItem(snap).value, "7", "coalesced frames from realtimeEvidence.videoOutput")
        expectEqual(StreamingDiagnostics.coalescedItem(Snap([:])).value, nil, "absent is blank, not 0")
    }
}
