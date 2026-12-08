// File-safety review round 5 (controller ruling): capture pairings, chroma keys, dropout
// policies, stream destinations and the Tiles settings follow the scenes rule. A key that
// is present with the wrong type is damage; a missing key still takes its default.
// Each case was written first and seen failing. Temp directories only.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReview5Cases: [(String, () -> Void)] {
        [
            ("file-safety/review5/wrong-typed-pairing-key-policy-or-destination-is-damage", testWrongTypedPairingKeyPolicyOrDestinationIsDamage),
            ("file-safety/review5/wrong-typed-tiles-value-is-damage", testWrongTypedTilesValueIsDamage),
            ("file-safety/review5/missing-keys-there-are-still-not-damage", testMissingKeysThereAreStillNotDamage),
            ("file-safety/review5/a-bad-tiles-value-tries-the-backup-and-keeps-the-original", testBadTilesValueTriesTheBackupAndKeepsTheOriginal),
        ]
    }

    static func testWrongTypedPairingKeyPolicyOrDestinationIsDamage() {
        let rows: [(String, String)] = [
            (#""capturePairings":[{"slotId":"one"}]"#, "a pairing's slot"),
            (#""capturePairings":[{"slotId":1,"audioDeviceId":5}]"#, "a pairing's audio device"),
            (#""capturePairings":[{"slotId":1,"sourceKey":7}]"#, "a pairing's source"),
            (#""chromaKeys":[{"slotId":"two"}]"#, "a chroma key's slot"),
            (#""chromaKeys":[{"slotId":2,"colorHex":65280}]"#, "a chroma key's colour"),
            (#""chromaKeys":[{"slotId":2,"similarity":"high"}]"#, "a chroma key's similarity"),
            (#""chromaKeys":[{"slotId":2,"smoothness":true}]"#, "a chroma key's smoothness"),
            (#""chromaKeys":[{"slotId":2,"spill":"some"}]"#, "a chroma key's spill"),
            (#""chromaKeys":[{"slotId":2,"sourceKey":[1]}]"#, "a chroma key's source"),
            (#""slotDropoutPolicies":[{"slotId":"three"}]"#, "a dropout policy's slot"),
            (#""slotDropoutPolicies":[{"slotId":3,"dropoutPolicy":1}]"#, "a dropout policy"),
            (#""slotDropoutPolicies":[{"slotId":3,"sourceKey":9}]"#, "a dropout policy's source"),
            (#""streamDestinations":{"rtmpEnabled":"yes"}"#, "RTMP on/off"),
            (#""streamDestinations":{"rtmpUrl":5}"#, "the RTMP address"),
            (#""streamDestinations":{"srtEnabled":1}"#, "SRT on/off"),
            (#""streamDestinations":{"srtMode":true}"#, "the SRT mode"),
            (#""streamDestinations":{"srtHost":["10.0.0.2"]}"#, "the SRT host"),
            (#""streamDestinations":{"srtPort":9000}"#, "the SRT port"),
            (#""streamDestinations":{"srtLatencyMs":120}"#, "the SRT latency"),
            (#""streamDestinations":{"srtStreamId":4}"#, "the SRT stream id"),
            (#""streamDestinations":{"srtKeyLength":16}"#, "the SRT key length"),
            (#""streamDestinations":{"hlsEnabled":"no"}"#, "HLS on/off"),
            (#""streamDestinations":{"hlsPlaylistUrl":false}"#, "the HLS address"),
        ]
        for (field, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(#"{"version":1,\#(field)}"#, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) with the wrong type is damage")
        }
    }

    static func testWrongTypedTilesValueIsDamage() {
        let rows: [(String, String)] = [
            (#""oops""#, "tiles that is not an object"),
            (#"{"wallRect":"big"}"#, "a wall rect that is not an object"),
            (#"{"wallRect":{"x":"left"}}"#, "a wall rect value"),
            (#"{"wallOrder":"top"}"#, "the wall order"),
            (#"{"wallOpacity":"half"}"#, "the wall opacity"),
            (#"{"wallVisible":"yes"}"#, "the wall visible flag"),
            (#"{"transparentBackground":1}"#, "the transparent flag"),
            (#"{"backgroundColor":0}"#, "the background colour"),
            (#"{"backgroundSourceId":5}"#, "the background source"),
            (#"{"overrides":[1]}"#, "overrides that are not a map"),
            (#"{"overrides":{"zoom:7":5}}"#, "an override that is not an object"),
            (#"{"overrides":{"zoom:7":{"rect":{"width":"wide"}}}}"#, "an override's rect"),
            (#"{"overrides":{"zoom:7":{"cropLeftPercent":"ten"}}}"#, "an override's crop"),
            (#"{"overrides":{"zoom:7":{"z":"front"}}}"#, "an override's order"),
            (#"{"autoFill":"on"}"#, "auto-fill"),
            (#"{"membershipMode":5}"#, "the membership mode"),
            (#"{"manualSlots":"a"}"#, "manual slots that are not a list"),
            (#"{"manualSlots":["a",5]}"#, "a manual slot"),
            (#"{"excludedSourceIds":["a",5]}"#, "an excluded source"),
            (#"{"omittedSourceIds":[true]}"#, "an omitted source"),
            (#"{"boundMeetingId":8675309}"#, "the bound meeting"),
            (#"{"maxTiles":"many"}"#, "the tile count"),
            (#"{"tileAspect":1.77}"#, "the tile aspect"),
            (#"{"customAspectRatio":"16:9"}"#, "the custom aspect"),
            (#"{"gutterPercent":"1"}"#, "the gutter"),
            (#"{"marginPercent":"1"}"#, "the margin"),
            (#"{"borderShape":2}"#, "the border shape"),
            (#"{"borderColor":0}"#, "the border colour"),
            (#"{"borderThickness":"thick"}"#, "the border thickness"),
            (#"{"cornerRadius":"round"}"#, "the corner radius"),
            (#"{"glowColor":1}"#, "the glow colour"),
            (#"{"glowSize":"big"}"#, "the glow size"),
            (#"{"glowIntensity":"max"}"#, "the glow intensity"),
            (#"{"glowSoftness":"soft"}"#, "the glow softness"),
            (#"{"animateLayout":"yes"}"#, "the animate flag"),
            (#"{"animationDurationMs":"350"}"#, "the animation time"),
            (#"{"nameEachTile":"yes"}"#, "the name-each-tile flag"),
        ]
        for (tiles, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(#"{"version":1,"scenes":[{"id":"wall","layout":"dynamic-gallery","tiles":\#(tiles)}]}"#, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) with the wrong type is damage")
        }
    }

    static func testMissingKeysThereAreStillNotDamage() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"""
        {"version":1,
         "capturePairings":[{"sourceKey":"capture:cam","audioDeviceName":7}],
         "chromaKeys":[{"slotId":2,"sourceKey":null}],
         "slotDropoutPolicies":[{"slotId":3}],
         "streamDestinations":{"srtHost":"10.0.0.2","keyFromLater":1},
         "scenes":[{"id":"wall","layout":"dynamic-gallery",
                    "tiles":{"maxTiles":4,"futureKey":true,"manualSlots":["zoom-pid:a",null,"capture:b"],
                             "overrides":{"zoom:7":{"z":3}},"wallRect":{"width":0.5}}}]}
        """#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "missing keys, null, unknown keys and an unreadable device NAME are not damage")
        let p = load.prefs
        expectEqual(p.capturePairings?.first?.sourceKey, "capture:cam", "the pairing is kept")
        expectEqual(p.capturePairings?.first?.audioDeviceName, "", "an unreadable device name takes its default")
        expectEqual(p.chromaKeys?.first?.colorHex, "#00ff00", "a missing chroma colour takes its default")
        expectEqual(p.slotDropoutPolicies?.first?.slotId, 3, "the policy is kept")
        expectEqual(p.streamDestinations?.srtHost, "10.0.0.2", "the destination is kept")
        expectEqual(p.streamDestinations?.srtPort, "9000", "a missing port takes its default")
        let tiles = p.scenes.first?.tiles
        expectEqual(tiles?.maxTiles, 4, "the tile count is kept")
        expectEqual(tiles?.manualSlots, ["zoom-pid:a", nil, "capture:b"], "an empty manual slot (null) is a hole, not damage")
        expectEqual(tiles?.overrides["zoom:7"]?.z, 3, "the override is kept")
        expectEqual(tiles?.wallRect, TilesRect(x: 0, y: 0, width: 0.5, height: 1), "missing rect values take their defaults")
        expectEqual(tiles?.borderShape, PersistedTilesSettings().borderShape, "a missing tiles key takes its default")
    }

    @MainActor static func testBadTilesValueTriesTheBackupAndKeepsTheOriginal() {
        let dir = graphicsTempDir(); let path = dir + "/shell-preferences.json"
        func file(_ maxTiles: String) -> String {
            #"{"version":1,"scenes":[{"id":"wall","layout":"dynamic-gallery","tiles":{"maxTiles":\#(maxTiles)}}]}"#
        }
        graphicsWrite(file(#""many""#), path)
        graphicsWrite(file("9"), path + ".bak")
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .recovered, "the backup is used")
        expectEqual(load.prefs.scenes.first?.tiles?.maxTiles, 9, "with its wall intact")
        let model = AppModel()
        model.noteStartupFileLoad(settings: load, grades: .loaded)
        expectEqual(model.startupFileNotices, [ShowFileNotice.settings(.recovered)], "and the operator is told")
        _ = load.prefs.save(to: path)
        let kept = fsDamagedNames(dir, stem: "shell-preferences")
        expectEqual(kept.count, 1, "the original is kept aside")
        expectEqual(kept.first.flatMap { fsText(dir + "/" + $0) }, file(#""many""#), "byte for byte")
    }
}
