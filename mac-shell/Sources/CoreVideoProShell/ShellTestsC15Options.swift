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
            ("c15-options/rows-carry-the-options", testC15Rows),
            ("c15-options/profile-stays-the-canvas", testC15ProfileStaysCanvas),
            ("c15-options/sixty-refused-without-encoder", testC15SixtyRefused),
            ("c15-options/values-frozen-while-live", testC15Frozen),
            ("c15-options/codecs-offered-follow-the-core", testC15CodecsFollowCore),   // replaces encoder/no-unlicensed-codecs
            ("c15-options/recipe-and-labels", testC15Recipe),
            ("c15-options/model-setters", testC15Setters),
            ("c15-options/wrong-typed-options-are-damage", testC15WrongTypedIsDamage),
            ("c15-options/m1-frozen-profile", testC15FrozenProfile),
            ("c15-options/m2-canvas-rate-while-streaming", testC15CanvasRateWhileStreaming),
            ("c15-options/m3-enhanced-rtmp-only-h265", testC15EnhancedRtmpOnlyForH265),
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

    // Every destination valid, as testO1 at ShellTestsQuickWins.swift.
    @MainActor private static func c15StreamModel() -> AppModel {
        let model = AppModel()
        model.streamKey = "rtmp-key-1"
        model.streamDestinations.srtEnabled = true
        model.streamDestinations.srtHost = "receiver.example.com"
        model.streamDestinations.srtKeyLength = "16"
        model.srtPassphrase = "srt-passphrase-1"
        model.streamDestinations.hlsEnabled = true
        model.streamDestinations.hlsPlaylistUrl = "https://ingest.example.com/live/playlist.m3u8"
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "available", "detail": "videotoolbox"]]]])
        return model
    }

    @MainActor private static func testC15Rows() {
        let model = c15StreamModel()
        model.streamOptions = StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true)
        model.streamBitrateMbps = 500                                  // a hand-edited value
        let rows = model.startProgramOutput(recording: false, streaming: true)["destinationSettings"] as? [JSONObject] ?? []
        func row(_ id: String) -> JSONObject { rows.first { $0["id"] as? String == id } ?? [:] }
        expectEqual(rows.map { $0["id"] as? String ?? "" }, ["rtmp", "srt", "hls"], "three rows")
        for id in ["rtmp", "srt", "hls"] {
            expectEqual(row(id)["fps"] as? Int, 60, "\(id) fps")
            expectEqual(row(id)["videoCodec"] as? String, "h265", "\(id) codec")
            expectEqual(row(id)["targetBitrateMbps"] as? Double, 80, "\(id) bitrate is clamped by the shell")
            expectEqual(row(id)["encoderMode"] as? String, "auto", "\(id) encoder mode")
        }
        expectEqual(row("rtmp")["allowEnhancedRtmp"] as? Bool, true, "RTMP carries the checkbox")
        expect(row("hls")["allowEnhancedRtmp"] == nil && row("srt")["allowEnhancedRtmp"] == nil, "only RTMP carries it")
        for key in StreamEncoderSettings.ownedKeys { expect(row("srt")[key] == nil, "the srt row carries no \(key), as on Windows") }
    }

    @MainActor private static func testC15ProfileStaysCanvas() {
        let model = c15StreamModel()
        model.canvasWidth = 3840; model.canvasHeight = 2160; model.canvasFps = 60
        model.streamOptions = StreamOptions(fps: 30)
        let command = model.startProgramOutput(recording: false, streaming: true)
        let profile = command["streamOutputProfile"] as? JSONObject ?? [:]
        expectEqual(profile["width"] as? Int, 3840, "Program width"); expectEqual(profile["height"] as? Int, 2160, "Program height")
        expectEqual(profile["fps"] as? Int, 60, "Program is never re-rated")
        expectEqual((command["destinationSettings"] as? [JSONObject])?.first?["fps"] as? Int, 30, "the row carries the stream rate")
    }

    @MainActor private static func testC15SixtyRefused() {
        expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(fps: 60), gpuDirect: false),
                    "60 fps streaming needs the hardware stream encoder, which this media core does not report. Choose 30 fps or lower.", "refused")
        expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(fps: 60), gpuDirect: nil) != nil, true, "unknown is refused too")
        expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(fps: 60), gpuDirect: true), nil, "admitted")
        expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(codec: "h265", fps: 30), gpuDirect: false), nil, "H.265 is the core's refusal, not the shell's")
        let model = c15StreamModel(); model.streamOptions = StreamOptions(fps: 60)
        expect(model.streamStartRefusal == nil, "available: no refusal")
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "omitted", "detail": "no-platform-gpu-encoder"]]]])
        expect(model.streamStartRefusal?.hasPrefix("60 fps streaming needs") == true, "omitted: refused before any command is sent")
    }

    /// Mutation it must turn red: reading `currentStreamValues` instead of
    /// `activeStreamValues` in startProgramOutput (a Record toggle would then
    /// re-send a changed bitrate or rate and restart the stream encoder).
    @MainActor private static func testC15Frozen() {
        let model = c15StreamModel()
        final class Box: @unchecked Sendable { let lock = NSLock(); var bodies: [JSONObject] = [] }
        let box = Box()
        model.quitRequestForTesting = { body, _ in box.lock.withLock { box.bodies.append(body) }; return [:] }
        model.streamSecretSaver = { _, _ in }          // never touch the Keychain
        model.streamBitrateMbps = 6
        model.streamOptions = StreamOptions(fps: 30)
        model.toggleStreaming()
        spin(until: { box.lock.withLock { !box.bodies.isEmpty } }, limit: 3)
        expect(model.streamingDesired, "streaming started")
        expect(!model.streamChangesPending, "nothing pending yet")
        model.streamBitrateMbps = 20
        model.streamOptions.fps = 60
        let resent = model.startProgramOutput(recording: true, streaming: true)
        let rtmp = (resent["destinationSettings"] as? [JSONObject])?.first { $0["id"] as? String == "rtmp" }
        expectEqual(rtmp?["targetBitrateMbps"] as? Double, 6, "the live bitrate is the Start-time one")
        expectEqual(rtmp?["fps"] as? Int, 30, "the live rate is the Start-time one")
        expectEqual((resent["streamOutputProfile"] as? JSONObject)?["targetBitrateMbps"] as? Double, 6, "and so is the profile's")
        expect(model.streamChangesPending, "the change is pending")
        model.toggleStreaming()      // stop
        expect(model.liveStreamValues == nil, "stop clears the frozen values")
        expect(!model.streamChangesPending, "nothing pending when not streaming")
        let next = model.startProgramOutput(recording: false, streaming: true)
        let nextRtmp = (next["destinationSettings"] as? [JSONObject])?.first { $0["id"] as? String == "rtmp" }
        expectEqual(nextRtmp?["targetBitrateMbps"] as? Double, 20, "the next stream carries the edit")
        expectEqual(nextRtmp?["fps"] as? Int, 60, "and the new rate")
    }

    @MainActor private static func testC15CodecsFollowCore() {
        let model = c15StreamModel()
        expectEqual(StreamOptionsPolicy.codecChoices(gpuDirect: model.coreHasGpuDirectStreamEncode).filter(\.available).map(\.value),
                    ["h264", "h265"], "available: H.264 and H.265")
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "omitted", "detail": "no-platform-gpu-encoder"]]]])
        expectEqual(StreamOptionsPolicy.codecChoices(gpuDirect: model.coreHasGpuDirectStreamEncode).filter(\.available).map(\.value),
                    ["h264"], "omitted: H.264 only")
        expect(!StreamOptionsPolicy.codecChoices(gpuDirect: true).filter(\.available).map(\.value).contains("av1"), "AV1 is never available")
        expectEqual(AppModel().streamOptions.codec, "h264", "the default is always encodable")
    }

    private static func testC15Recipe() {
        let encoder = StreamEncoderSettings(audioBitrateKbps: 128)
        expectEqual(ProductionSettingsPolicy.streamRecipeLabel(bitrateMbps: 12, height: 1080, encoder: encoder, fps: 60, codec: "h265"),
                    "1080p60 H.265 (VideoToolbox) \u{00B7} 12 Mbps CBR \u{00B7} AAC 128 kbps", "recipe from live values")
        expectEqual(ProductionSettingsPolicy.streamRecipeLabel(bitrateMbps: 4.5),
                    "1080p30 H.264 (VideoToolbox) \u{00B7} 4.5 Mbps CBR \u{00B7} AAC 160 kbps", "defaults")
        expectEqual(StreamOptionsPolicy.codecLabel("h265"), "H.265", "label"); expectEqual(StreamOptionsPolicy.codecLabel("hevc"), "H.265", "core spelling")
    }

    @MainActor private static func testC15Setters() {
        let model = c15StreamModel()
        model.applyStreamPreset("youtube-1080p60")
        expectEqual(model.streamOptions.fps, 60, "preset fps"); expectEqual(model.streamBitrateMbps, 12, "preset bitrate")
        expectEqual(model.streamEncoder.audioBitrateKbps, 128, "preset audio")
        expectEqual(StreamPresetPolicy.displayedId(model.currentStreamValues, canvas: (model.canvasWidth, model.canvasHeight, model.canvasFps),
                                                   gpuDirect: model.coreHasGpuDirectStreamEncode), "youtube-1080p60", "shown")
        model.setStreamBitrate(123.456)
        expectEqual(model.streamBitrateMbps, 80, "the field cannot leave the range")
        model.canvasFps = 30; model.applyOutputProfile(); model.canvasFpsChanged()
        expectEqual(model.streamOptions.fps, 30, "the stream rate follows the canvas down")
        expectEqual(model.streamPresetNotes, ["The stream frame rate changed to 30 fps to match the canvas."], "and says so")
        // Refusal, not downgrade: an unavailable choice is not applied.
        model.setStreamFps(60)
        expectEqual(model.streamOptions.fps, 30, "60 is above the 30 canvas: ignored")
        model.setStreamCodec("av1")
        expectEqual(model.streamOptions.codec, "h264", "AV1 is never set")
        model.setStreamCodec("h265")
        expectEqual(model.streamOptions.codec, "h265", "H.265 with the capability")
    }

    /// The settings-file rule (#1307): what goes on air or where is never replaced by a default.
    /// A wrong-typed codec, rate or Enhanced RTMP flag is damage; a missing or null key takes
    /// today's behaviour; only the preset id (a label) is lenient.
    /// Mutation it must turn red: decoding these three keys leniently.
    private static func testC15WrongTypedIsDamage() {
        let rows: [(String, String)] = [
            (#"{"codec":5}"#, "the stream codec"),
            (#"{"fps":"60"}"#, "the stream frame rate"),
            (#"{"fps":30.5}"#, "a fractional frame rate"),
            (#"{"allowEnhancedRtmp":"yes"}"#, "Enhanced RTMP"),
            (#"[1]"#, "stream options that are not an object"),
        ]
        for (value, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(#"{"version":1,"streamOptions":\#(value)}"#, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) with the wrong type is damage")
        }
        for (value, what) in [(#"{"presetId":7}"#, "a wrong-typed preset id"), (#"{"codec":null,"fps":null}"#, "null keys"),
                              (#"{}"#, "no keys"), (#"{"codec":"h265"}"#, "a partial object")] {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(#"{"version":1,"streamOptions":\#(value)}"#, path)
            let load = ShellPrefs.loadWithResult(path: path)
            expect(load.status != .damaged, "\(what) is not damage")
            let options = load.prefs.streamOptions
            expectEqual(options?.fps, 30, "\(what): a missing key takes today's rate")
            expectEqual(options?.allowEnhancedRtmp, false, "\(what): and no Enhanced RTMP")
            expectEqual(options?.presetId, "custom", "\(what): and the Custom preset")
        }
        let old = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"{"version":1}"#, old)
        expect(ShellPrefs.loadWithResult(path: old).prefs.streamOptions == nil, "an older file has no stream options at all")
    }

    private final class C15Capture: @unchecked Sendable {
        let lock = NSLock(); var bodies: [JSONObject] = []
        func add(_ b: JSONObject) { lock.withLock { bodies.append(b) } }
        var count: Int { lock.withLock { bodies.count } }
        func clear() { lock.withLock { bodies.removeAll() } }
        /// Every command of one type, across all captured bodies.
        func commands(_ type: String) -> [JSONObject] {
            lock.withLock { bodies }.flatMap { ($0["commands"] as? [JSONObject]) ?? [$0] }
                .filter { $0["type"] as? String == type }
        }
    }

    /// A streaming model (H.265, 60, 6 Mbps unless given) whose outbound commands are captured.
    @MainActor private static func c15LiveModel(codec: String = "h265", fps: Int = 60,
                                                 enhanced: Bool = true) -> (AppModel, C15Capture) {
        let model = c15StreamModel()
        let capture = C15Capture()
        model.quitRequestForTesting = { body, _ in capture.add(body); return [:] }
        model.streamSecretSaver = { _, _ in }
        model.streamOptions = StreamOptions(codec: codec, fps: fps, allowEnhancedRtmp: enhanced)
        model.streamBitrateMbps = 6
        model.toggleStreaming()
        spin(until: { capture.count > 0 }, limit: 3)
        return (model, capture)
    }

    /// M1. Mutations it must turn red: outputProfileCommand reading the live (unfrozen) codec and
    /// bitrate; or the stop branch not clearing `liveStreamValues`.
    @MainActor private static func testC15FrozenProfile() {
        let (model, _) = c15LiveModel()
        model.setStreamCodec("h264"); model.streamBitrateMbps = 20
        let profile = model.outputProfileCommand()
        expectEqual(profile["codec"] as? String, "h265", "M1: the profile reports the codec on air")
        expectEqual(profile["targetBitrateMbps"] as? Double, 6, "M1: and the bitrate on air")
        // The every-core-generation path, not only the canvas-change path.
        let generation = model.productionSettingsCommands().first { $0["type"] as? String == "set-output-profile" }
        expectEqual(generation?["codec"] as? String, "h265", "M1: a fresh core generation is told the frozen codec")
        expectEqual(generation?["targetBitrateMbps"] as? Double, 6, "M1: and the frozen bitrate")
        model.toggleStreaming()   // stop
        let after = model.outputProfileCommand()
        expectEqual(after["codec"] as? String, "h264", "M1: after stop the profile sends the live codec again")
        expectEqual(after["targetBitrateMbps"] as? Double, 20, "M1: and the live bitrate")
        let afterGen = model.productionSettingsCommands().first { $0["type"] as? String == "set-output-profile" }
        expectEqual(afterGen?["targetBitrateMbps"] as? Double, 20, "M1: a fresh core generation after stop carries the live values")
    }

    /// M2, with a 30 fps stream so a hard-coded 60 fails. Mutation it must turn red:
    /// `canvasFpsRefusal` returning nil.
    @MainActor private static func testC15CanvasRateWhileStreaming() {
        let (model, capture) = c15LiveModel(codec: "h264", fps: 30, enhanced: false)
        expectEqual(model.canvasFps, 60, "fixture: a 60 canvas")
        capture.clear()
        let sentence = "The canvas cannot go below the running stream's frame rate (30 fps). Stop the stream to change it."
        expectEqual(model.canvasFpsRefusal(24), sentence, "M2: 24 is refused and names the 30 fps stream")
        model.setCanvasFps(24)
        spin(until: { false }, limit: 0.3)
        expectEqual(model.canvasFps, 60, "M2: the canvas did not move")
        expectEqual(capture.commands("set-output-profile").count, 0, "M2: no command reached the core")
        model.setCanvasFps(30)     // equal to the stream: allowed
        spin(until: { capture.commands("set-output-profile").count == 1 }, limit: 3)
        expectEqual(model.canvasFps, 30, "M2: 30 is allowed")
        model.setCanvasFps(60)     // raising is allowed
        spin(until: { capture.commands("set-output-profile").count == 2 }, limit: 3)
        expectEqual(model.canvasFps, 60, "M2: raising the canvas while streaming works")
        let last = capture.commands("set-output-profile").last
        expectEqual(last?["fps"] as? Int, 60, "M2: and sends its command")
        expectEqual(model.liveStreamValues?.options.fps, 30, "M2: the running stream is untouched")
    }

    /// M3. Mutation it must turn red: dropping the `codec == "h265"` condition.
    @MainActor private static func testC15EnhancedRtmpOnlyForH265() {
        func rtmp(_ model: AppModel) -> JSONObject? {
            (model.startProgramOutput(recording: false, streaming: true)["destinationSettings"] as? [JSONObject])?
                .first { $0["id"] as? String == "rtmp" }
        }
        let model = c15StreamModel()
        model.streamOptions = StreamOptions(codec: "h265", fps: 30, allowEnhancedRtmp: true)
        expectEqual(rtmp(model)?["allowEnhancedRtmp"] as? Bool, true, "M3: H.265 with the opt-in sends true")
        model.streamOptions = StreamOptions(codec: "h264", fps: 30, allowEnhancedRtmp: true)
        expect(rtmp(model)?["allowEnhancedRtmp"] as? Bool != true, "M3: H.264 never sends the opt-in")
        expectEqual(model.streamOptions.allowEnhancedRtmp, true, "M3: the saved preference is still true")
    }
}
