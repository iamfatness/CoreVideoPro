// C15 stream options, Lane A (docs plan 2026-12-03-mac-c15-stream-options.md).
// Own file so parallel lanes do not collide in ShellTests.swift.

import Foundation

extension ShellTests {

    @MainActor
    static var c15OptionsCases: [(String, () -> Void)] {
        [
            ("c15-options/bitrate-clamp", testC15BitrateClamp),
            ("c15-options/choices", testC15Choices),
            ("c15-options/sanitize", testC15Sanitize),
            ("c15-options/prefs-old-and-partial", testC15Prefs),
            ("c15-options/capability-read", testC15CapabilityRead),
            ("c15-options/preset-table", testC15PresetTable),
            ("c15-options/preset-apply", testC15PresetApply),
        ]
    }

    private static func testC15BitrateClamp() {
        typealias P = ProductionSettingsPolicy
        expect(P.streamBitrateRange == 0.5...80, "the Windows range")
        expectEqual(P.normalizedStreamBitrate(4.5), 4.5, "4.5 is reachable (Twitch 1080p30)")
        expectEqual(P.normalizedStreamBitrate(0.1), 0.5, "floor")
        expectEqual(P.normalizedStreamBitrate(500), 80, "ceiling")
        expectEqual(P.normalizedStreamBitrate(12.34), 12.3, "one decimal")
        expectEqual(P.normalizedStreamBitrate(.nan), 6.0, "non-finite falls back")
    }

    private static func testC15Choices() {
        typealias P = StreamOptionsPolicy
        func open(_ canvas: Int, _ gpu: Bool?) -> [Int] {
            P.fpsChoices(canvasFps: canvas, gpuDirect: gpu).filter(\.available).map(\.value)
        }
        expectEqual(P.fpsChoices(canvasFps: 60, gpuDirect: true).map(\.value), [24, 30, 60], "every value is always listed")
        expectEqual(open(60, true), [24, 30, 60], "60 Hz canvas with the hardware encoder")
        expectEqual(open(60, false), [24, 30], "no hardware encoder: nothing above 30")
        expectEqual(open(60, nil), [24, 30], "no core answer yet reads as not available")
        expectEqual(open(30, true), [24, 30], "never above the canvas")
        expectEqual(open(24, true), [24], "24 canvas")
        expectEqual(P.fpsChoices(canvasFps: 30, gpuDirect: true).last?.reason, "The canvas runs at 30 fps.", "canvas reason wins")
        expectEqual(P.fpsChoices(canvasFps: 60, gpuDirect: false).last?.reason,
                    "60 fps streaming needs the hardware stream encoder, which this media core does not report.", "encoder reason")
        let codecs = P.codecChoices(gpuDirect: true)
        expectEqual(codecs.map(\.value), ["h264", "h265", "av1"], "codec order")
        expectEqual(codecs.map(\.available), [true, true, false], "AV1 is never offered")
        expectEqual(codecs[2].reason, "AV1 is not available on Apple Silicon.", "AV1 reason")
        expectEqual(P.codecChoices(gpuDirect: false)[1].reason,
                    "H.265 streaming needs the hardware stream encoder, which this media core does not report.", "H.265 reason")
        expect(P.showsEnhancedRtmp(codec: "h265", rtmpEnabled: true), "shown for H.265 with RTMP on")
        expect(!P.showsEnhancedRtmp(codec: "h264", rtmpEnabled: true) && !P.showsEnhancedRtmp(codec: "h265", rtmpEnabled: false), "hidden otherwise")
        expectEqual(P.enhancedRtmpHint(codec: "h265", rtmpEnabled: true, allowEnhancedRtmp: false),
                    "H.265 over RTMP needs Enhanced RTMP. Turn it on, or the RTMP destination will not start.", "hint")
        expectEqual(P.enhancedRtmpHint(codec: "h265", rtmpEnabled: true, allowEnhancedRtmp: true), nil, "no hint once on")
    }

    private static func testC15Sanitize() {
        expectEqual(StreamOptions(codec: "av1", fps: 50).sanitized(canvasFps: 60), StreamOptions(codec: "h264", fps: 30), "unpickable values fall back")
        expectEqual(StreamOptions(codec: "h265", fps: 60).sanitized(canvasFps: 30).fps, 30, "follows the canvas down")
        expectEqual(StreamOptions(fps: 30).sanitized(canvasFps: 24).fps, 24, "24 canvas")
        expectEqual(StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true).sanitized(canvasFps: 60),
                    StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true), "a valid choice is untouched without a capability")
    }

    @MainActor private static func testC15Prefs() {
        let partial = try? JSONDecoder().decode(StreamOptions.self, from: Data(#"{"codec":"h265"}"#.utf8))
        expectEqual(partial, StreamOptions(codec: "h265"), "a partial object keeps the other defaults")
        let before = AppModel()
        before.streamEncoder = StreamEncoderSettings(audioBitrateKbps: 128, keyframeIntervalSeconds: 4, rateControl: "vbr", h264Profile: "main", bFrames: 0)
        before.streamBitrateMbps = 40
        var old = before.currentPrefs(); old.streamOptions = nil
        let upgraded = AppModel(); upgraded.applyRestoredPrefs(old)
        expectEqual(upgraded.streamOptions, StreamOptions(), "an older prefs file keeps the defaults")
        expectEqual(upgraded.streamEncoder, before.streamEncoder, "and loses nothing else")
        expectEqual(upgraded.streamBitrateMbps, 40, "40 Mbps is restored, not clamped to the old 20")
        before.streamOptions = StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true, presetId: "custom")
        let after = AppModel(); after.applyRestoredPrefs(before.currentPrefs())
        expectEqual(after.streamOptions, before.streamOptions, "round trip")
    }

    @MainActor private static func testC15CapabilityRead() {
        let model = AppModel()
        expect(model.coreHasGpuDirectStreamEncode == nil, "unknown before a core answers")
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "available", "detail": "videotoolbox"]]]])
        expect(model.coreHasGpuDirectStreamEncode == true, "available")
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "omitted", "detail": "no-platform-gpu-encoder"]]]])
        expect(model.coreHasGpuDirectStreamEncode == false, "omitted")
    }

    private static func testC15PresetTable() {
        expectEqual(StreamPresets.all.map(\.id), ["custom", "youtube-1080p60", "youtube-1080p30", "twitch-1080p60",
                                                   "twitch-1080p30", "facebook-1080p30", "linkedin-720p30"], "the Windows seven, in order")
        expectEqual(StreamPresets.all.map(\.label), ["Custom RTMP / RTMPS", "YouTube 1080p60", "YouTube 1080p30", "Twitch 1080p60",
                                                      "Twitch 1080p30", "Facebook Live 1080p30", "LinkedIn Live 720p30"], "labels")
        func row(_ id: String) -> String {
            let p = StreamPresets.find(id)
            return "\(p.width)x\(p.height) \(p.fps) \(p.codec) \(p.bitrateMbps) \(p.audioKbps) \(p.keyframeSeconds) \(p.rateControl) \(p.h264Profile) \(p.bFrames)"
        }
        expectEqual(row("youtube-1080p60"), "1920x1080 60 h264 12.0 128 2.0 cbr high 2", "YouTube 60")
        expectEqual(row("youtube-1080p30"), "1920x1080 30 h264 10.0 128 2.0 cbr high 2", "YouTube 30")
        expectEqual(row("twitch-1080p60"), "1920x1080 60 h264 6.0 160 2.0 cbr high 2", "Twitch 60")
        expectEqual(row("twitch-1080p30"), "1920x1080 30 h264 4.5 160 2.0 cbr high 2", "Twitch 30")
        expectEqual(row("facebook-1080p30"), "1920x1080 30 h264 6.0 128 2.0 cbr high 2", "Facebook")
        expectEqual(row("linkedin-720p30"), "1280x720 30 h264 3.5 128 2.0 cbr baseline 0", "LinkedIn")
        expectEqual(StreamPresets.find("nope").id, "custom", "unknown id is Custom")
    }

    private static func testC15PresetApply() {
        let start = StreamValues(options: StreamOptions(codec: "h265", fps: 30, allowEnhancedRtmp: true),
                                 encoder: StreamEncoderSettings(), bitrateMbps: 6)
        let hd60 = (width: 1920, height: 1080, fps: 60)
        let yt = StreamPresets.find("youtube-1080p60")
        let applied = StreamPresetPolicy.apply(yt, to: start, canvas: hd60, gpuDirect: true)
        expectEqual(applied.values.options, StreamOptions(codec: "h264", fps: 60, allowEnhancedRtmp: false, presetId: "youtube-1080p60"), "options")
        expectEqual(applied.values.bitrateMbps, 12, "bitrate")
        expectEqual(applied.values.encoder, StreamEncoderSettings(audioBitrateKbps: 128, keyframeIntervalSeconds: 2, rateControl: "cbr", h264Profile: "high", bFrames: 2), "encoder")
        expectEqual(applied.notes, [], "nothing reduced")
        expectEqual(StreamPresetPolicy.apply(yt, to: start, canvas: (1920, 1080, 30), gpuDirect: true).notes,
                    ["YouTube 1080p60 asks for 60 fps. The canvas runs at 30 fps, so the stream is set to 30 fps."], "canvas note")
        let noGpu = StreamPresetPolicy.apply(yt, to: start, canvas: hd60, gpuDirect: false)
        expectEqual(noGpu.values.options.fps, 30, "no hardware encoder: 30")
        expectEqual(noGpu.notes, ["YouTube 1080p60 asks for 60 fps. This media core does not report the hardware stream encoder, so the stream is set to 30 fps."], "encoder note")
        expectEqual(StreamPresetPolicy.apply(StreamPresets.find("linkedin-720p30"), to: start, canvas: hd60, gpuDirect: true).notes,
                    ["LinkedIn Live 720p30 asks for 720p. The stream is sent at the canvas size, 1080p."], "size note until stream size ships")
        let custom = StreamPresetPolicy.apply(StreamPresets.find("custom"), to: applied.values, canvas: hd60, gpuDirect: true)
        var expected = applied.values; expected.options.presetId = "custom"
        expectEqual(custom.values, expected, "Custom changes only the id")
        expectEqual(StreamPresetPolicy.displayedId(applied.values, canvas: hd60, gpuDirect: true), "youtube-1080p60", "still the preset")
        var edited = applied.values; edited.bitrateMbps = 11
        expectEqual(StreamPresetPolicy.displayedId(edited, canvas: hd60, gpuDirect: true), "custom", "an edit reads as Custom")
    }
}
