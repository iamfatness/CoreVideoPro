// File-safety review round 2. Each case was written first and seen failing.
// Temp directories only, or the harness's per-process prefs path.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReview2Cases: [(String, () -> Void)] {
        [
            ("file-safety/review2/nested-missing-key-is-not-damage", testNestedMissingKeyIsNotDamage),
            ("file-safety/review2/newer-file-unknown-keys-survive-a-save", testNewerFileUnknownKeysSurviveASave),
            ("file-safety/review2/lists-are-validated-element-wise", testListsAreValidatedElementWise),
        ]
    }

    // I-1: nested objects used synthesized decoders that throw on a missing key, and the
    // shape check made that whole-file damage: one field added in a later version (or a
    // downgrade) would reset the show. A missing or unknown nested key is never damage.
    static func testNestedMissingKeyIsNotDamage() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"""
        {"version":1,"joinMeetingId":"7",
         "streamDestinations":{"rtmpEnabled":false,"srtHost":"10.0.0.2","keyFromLater":1},
         "overlays":{"brandName":"Gala"},
         "automation":{},
         "capturePairings":[{"slotId":1,"sourceKey":"capture:cam"}],
         "chromaKeys":[{"slotId":2}],
         "slotDropoutPolicies":[{"slotId":3}],
         "masteringUserPresets":[{"id":"u1","name":"Sunday"}],
         "recordingProfile":{"width":1280},
         "streamEncoder":{"bFrames":0}}
        """#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "nested objects with missing (or unknown) keys are not damage")
        let p = load.prefs
        expectEqual(p.streamDestinations?.rtmpEnabled, false, "destination value kept")
        expectEqual(p.streamDestinations?.srtHost, "10.0.0.2", "destination value kept")
        expectEqual(p.streamDestinations?.srtPort, "9000", "missing destination key takes its default")
        expectEqual(p.overlays?.brandName, "Gala", "overlay value kept")
        expectEqual(p.overlays?.buildInMs, 220, "missing overlay key takes its default")
        expect(p.automation == AutomationExtrasState(), "empty automation object is defaults")
        expectEqual(p.capturePairings?.first?.sourceKey, "capture:cam", "pairing kept")
        expectEqual(p.chromaKeys?.first?.colorHex, "#00ff00", "chroma key default filled")
        expectEqual(p.slotDropoutPolicies?.first?.slotId, 3, "dropout policy kept")
        expectEqual(p.masteringUserPresets?.first?.name, "Sunday", "user preset kept")
        expectEqual(p.recordingProfile?.width, 1280, "recording profile kept")
        expectEqual(p.recordingProfile?.audioBitrateKbps, 192, "recording profile default filled")
        expectEqual(p.streamEncoder?.bFrames, 0, "encoder kept")
    }

    // I-1: a file a newer version wrote must survive this version's saves. Top-level keys
    // this version does not know are carried forward on save. (Unknown keys INSIDE a nested
    // object are not: the nested object is rebuilt from this version's fields.)
    static func testNewerFileUnknownKeysSurviveASave() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"{"version":1,"joinMeetingId":"7","fieldFromTheFuture":{"a":[1,2]},"anotherNewField":"x"}"#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "a newer file loads")
        var p = load.prefs; p.joinMeetingId = "8"
        expect(p.save(to: path), "saved")
        let raw = FileManager.default.contents(atPath: path).flatMap { try? JSONSerialization.jsonObject(with: $0) as? JSONObject }
        expectEqual(raw?["joinMeetingId"] as? String, "8", "this version's change is written")
        expectEqual((raw?["fieldFromTheFuture"] as? JSONObject)?["a"] as? [Int], [1, 2], "an unknown key from the newer version is kept")
        expectEqual(raw?["anotherNewField"] as? String, "x", "every unknown key is kept")
        var cleared = ShellPrefs.loadWithResult(path: path).prefs
        cleared.streamDestinations = nil
        _ = cleared.save(to: path)
        let again = FileManager.default.contents(atPath: path).flatMap { try? JSONSerialization.jsonObject(with: $0) as? JSONObject }
        expect(again?["streamDestinations"] == nil, "a known field this version clears is not resurrected")
    }

    // M-3: one bad element silently dropped the whole list.
    static func testListsAreValidatedElementWise() {
        let rows: [(String, String)] = [
            (#"{"version":1,"masteringUserPresets":[{"id":"u","name":"A"},7]}"#, "a bad user preset"),
            (#"{"version":1,"slotDropoutPolicies":[{"slotId":1},"x"]}"#, "a bad dropout policy"),
            (#"{"version":1,"vstChannelSelections":{"ch1":"vst:A","ch2":5}}"#, "a bad VST selection"),
            (#"{"version":1,"removedStarterSceneIds":["pip",3]}"#, "a bad removed-scene id"),
        ]
        for (text, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(text, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) is damage, not a silent drop")
        }
    }
}
