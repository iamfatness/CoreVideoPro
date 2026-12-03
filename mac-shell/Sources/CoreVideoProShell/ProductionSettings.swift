// ProductionSettings — the Settings-tab production values that must survive a
// relaunch and be re-applied to every core generation (Tier 0 item 0.7).
//
// Windows keeps these in production-output-preferences.json
// (StudioViewModel.cs:12064-12074 save, :12291 restore) and replays them into
// every sync. The Mac had them as session-only @Published defaults, so a 4K or
// 30 fps show came back as 1080p60, and nothing re-sent the canvas to a
// restarted core (docs/reference/gotchas.md: a one-shot command must be
// re-applied on every core generation).

import Foundation

/// The multiview overlay toggles, Windows defaults
/// (W/Services/ProductionOutputPreferencesStore.cs:160-163): labels, tally and
/// meters on, clock off.
struct MultiviewOverlays: Codable, Equatable {
    var showLabels = true
    var showTally = true
    var showMeters = true
    var showClock = false

    init(showLabels: Bool = true, showTally: Bool = true, showMeters: Bool = true, showClock: Bool = false) {
        self.showLabels = showLabels; self.showTally = showTally
        self.showMeters = showMeters; self.showClock = showClock
    }

    /// Per key: a missing or unreadable flag keeps its default instead of throwing
    /// away the other three (Windows' System.Text.Json defaults absent properties).
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        showLabels = (try? c.decodeIfPresent(Bool.self, forKey: .showLabels)) ?? nil ?? true
        showTally = (try? c.decodeIfPresent(Bool.self, forKey: .showTally)) ?? nil ?? true
        showMeters = (try? c.decodeIfPresent(Bool.self, forKey: .showMeters)) ?? nil ?? true
        showClock = (try? c.decodeIfPresent(Bool.self, forKey: .showClock)) ?? nil ?? false
    }
}

/// Windows MultiviewOverlayFormatting (W/Controls/MultiviewOverlayFormatting.cs:91-92).
enum MultiviewOverlayFormatting {
    /// The master L/R meter for a tile, or nil when it draws none: only the Program
    /// tile (PGM role or program tally) carries it, and only with meters on.
    static func programMeter(left: Double, right: Double, showMeters: Bool,
                             isProgramTile: Bool) -> (Double, Double)? {
        guard showMeters, isProgramTile else { return nil }
        return (left, right)
    }

    /// Windows NormalizeTally: trimmed, any case; "pgm"/"program" and "pvw"/"preview".
    /// The core sends "pgm" | "pvw" | "none" (MediaCore.cpp, Interfaces.h).
    static func normalizeTally(_ tally: String) -> String {
        switch tally.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() {
        case "pgm", "program": return "pgm"
        case "pvw", "preview": return "pvw"
        default: return "none"
        }
    }

    /// Windows ResolveTally: a pgm/pvw ROLE forces its tally, else the source's tally.
    static func resolveTally(role: String, tally: String) -> String {
        let cell = role.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        if cell == "pgm" || cell == "pvw" { return cell }
        return normalizeTally(tally)
    }

    /// Windows ShouldShowMeter's tile test: the PGM cell, or a source on Program.
    static func isProgramTile(role: String, tally: String) -> Bool {
        resolveTally(role: role, tally: tally) == "pgm"
    }
}

enum ProductionSettingsPolicy {
    /// The canvas sizes the Settings picker offers (SettingsPane "Canvas size").
    static let canvasSizes: [(width: Int, height: Int)] = [
        (3840, 2160), (2560, 1440), (1920, 1080), (1280, 720),
    ]
    static let canvasFpsChoices = [60, 30, 24]
    static let streamBitrateRange: ClosedRange<Double> = 0.5...80

    /// The shell's clamp is the ONLY ceiling on a row's bitrate: the core reads an explicit
    /// row value raw (an explicit destination value wins over the stream profile, #606).
    /// One decimal, so 4.5 (Twitch 1080p30) is reachable; non-finite falls back to 6.0.
    static func normalizedStreamBitrate(_ value: Double) -> Double {
        guard value.isFinite else { return 6.0 }
        let clamped = min(max(value, streamBitrateRange.lowerBound), streamBitrateRange.upperBound)
        return min(max((clamped * 10).rounded() / 10, streamBitrateRange.lowerBound), streamBitrateRange.upperBound)
    }
    static let recordFormats = ["mp4", "mov"]
    static let multiviewLayoutModes = ["pgmPvwTop", "pgmPvwLarge", "pgmPvwSide", "grid"]
    static let multiviewTileRange: ClosedRange<Int> = 1...16

    /// Windows preferences v18 (ProductionOutputPreferencesStore.cs): a tile count of exactly
    /// 10 saved before Show Inputs held 16 meant "every input on the wall", so it moves once to
    /// 16. Any other count, and any count a v2+ file saved, is kept.
    static func migratedTileCount(_ saved: Int, prefsVersion: Int) -> Int {
        prefsVersion < 2 && saved == 10 ? ShowInputAssignmentLaw.slotCount : saved
    }

    /// "1080p60" from the real canvas, never a literal.
    static func canvasLabel(height: Int, fps: Int) -> String { "\(height)p\(fps)" }

    /// The stream flyout's recipe line, built from the live values: the Program canvas
    /// height, the operator's stream rate and codec, bitrate and encoder settings.
    static func streamRecipeLabel(bitrateMbps: Double, height: Int = 1080,
                                  encoder: StreamEncoderSettings = StreamEncoderSettings(),
                                  fps: Int = 30, codec: String = "h264") -> String {
        let mbps = bitrateMbps.rounded() == bitrateMbps
            ? String(format: "%.0f", bitrateMbps) : String(format: "%.1f", bitrateMbps)
        return "\(height)p\(fps) \(StreamOptionsPolicy.codecLabel(codec)) (VideoToolbox) \u{00B7} \(mbps) Mbps \(encoder.rateControl.uppercased())"
            + " \u{00B7} AAC \(encoder.audioBitrateKbps) kbps"
    }
}

extension AppModel {
    /// Applies the saved production values. Anything absent (an older prefs
    /// file) or outside what the Settings controls can produce keeps the
    /// current value — a hand-edited or corrupt file never puts an unpickable
    /// canvas on the wire.
    func restoreProductionSettings(_ prefs: ShellPrefs) {
        if let width = prefs.canvasWidth, let height = prefs.canvasHeight,
           ProductionSettingsPolicy.canvasSizes.contains(where: {
               $0.width == width && $0.height == height
           }) {
            canvasWidth = width
            canvasHeight = height
        }
        if let fps = prefs.canvasFps, ProductionSettingsPolicy.canvasFpsChoices.contains(fps) {
            canvasFps = fps
        }
        if let bitrate = prefs.streamBitrateMbps, bitrate.isFinite {
            streamBitrateMbps = ProductionSettingsPolicy.normalizedStreamBitrate(bitrate)
        }
        if let format = prefs.recordFormat, ProductionSettingsPolicy.recordFormats.contains(format) {
            recordFormat = format
        }
        if let prefix = prefs.recordPrefix { recordPrefix = prefix }
        if let mode = prefs.multiviewLayoutMode,
           ProductionSettingsPolicy.multiviewLayoutModes.contains(mode) {
            multiviewLayoutMode = mode
        }
        // O1: a saved profile is sanitized field by field against the defaults.
        if let profile = prefs.recordingProfile {
            recordingProfile = profile.sanitized(fallback: RecordingProfile())
        }
        if let encoder = prefs.streamEncoder { streamEncoder = encoder.sanitized() }
        // Task 1: applied after the canvas fps above, so a saved 60 on a 30 canvas follows it down.
        if let options = prefs.streamOptions { streamOptions = options.sanitized(canvasFps: canvasFps) }
        if let overlays = prefs.multiviewOverlays { multiviewOverlays = overlays }
        if let ndi = prefs.ndiOutput { ndiOutput = ndi }
        if let tiles = prefs.multiviewTileCount {
            let range = ProductionSettingsPolicy.multiviewTileRange
            let migrated = ProductionSettingsPolicy.migratedTileCount(tiles, prefsVersion: prefs.version)
            multiviewTileCount = min(max(migrated, range.lowerBound), range.upperBound)
        }
    }

    /// Applies a platform preset to the stream values (never to a destination URL or key).
    /// A value the machine cannot do is lowered by the preset rule and said in `streamPresetNotes`.
    func applyStreamPreset(_ id: String) {
        let result = StreamPresetPolicy.apply(
            StreamPresets.find(id), to: currentStreamValues,
            canvas: (canvasWidth, canvasHeight, canvasFps), gpuDirect: coreHasGpuDirectStreamEncode)
        streamOptions = result.values.options
        streamEncoder = result.values.encoder
        streamBitrateMbps = result.values.bitrateMbps
        streamPresetNotes = result.notes
    }

    /// An unavailable choice is never applied (the picker dims it with its reason).
    func setStreamFps(_ fps: Int) {
        guard StreamOptionsPolicy.fpsChoices(canvasFps: canvasFps, gpuDirect: coreHasGpuDirectStreamEncode)
            .contains(where: { $0.value == fps && $0.available }) else { return }
        streamOptions.fps = fps
        streamPresetNotes = []
    }

    func setStreamCodec(_ codec: String) {
        guard StreamOptionsPolicy.codecChoices(gpuDirect: coreHasGpuDirectStreamEncode)
            .contains(where: { $0.value == codec && $0.available }) else { return }
        streamOptions.codec = codec
        streamPresetNotes = []
    }

    func setStreamBitrate(_ mbps: Double) {
        streamBitrateMbps = ProductionSettingsPolicy.normalizedStreamBitrate(mbps)
        streamPresetNotes = []
    }

    /// While streaming, the canvas may not go below the running stream's rate: the frozen
    /// stream keeps what it started with, so its cadence is never changed under it.
    func canvasFpsRefusal(_ fps: Int) -> String? {
        guard let live = liveStreamValues?.options.fps, fps < live else { return nil }
        return "The canvas cannot go below the running stream's frame rate (\(live) fps). Stop the stream to change it."
    }

    func setCanvasFps(_ fps: Int) {
        guard canvasFpsRefusal(fps) == nil else { return }
        canvasFps = fps
        applyOutputProfile()
        canvasFpsChanged()
    }

    /// Called after the canvas rate changed: the stream never runs above the canvas.
    func canvasFpsChanged() {
        let before = streamOptions.fps
        streamOptions = streamOptions.sanitized(canvasFps: canvasFps)
        if streamOptions.fps != before {
            streamPresetNotes = ["The stream frame rate changed to \(streamOptions.fps) fps to match the canvas."]
        }
    }

    /// Writes the production values into a prefs snapshot (currentPrefs()).
    func storeProductionSettings(into prefs: inout ShellPrefs) {
        prefs.canvasWidth = canvasWidth
        prefs.canvasHeight = canvasHeight
        prefs.canvasFps = canvasFps
        prefs.streamBitrateMbps = streamBitrateMbps
        prefs.recordFormat = recordFormat
        prefs.recordPrefix = recordPrefix
        prefs.multiviewLayoutMode = multiviewLayoutMode
        prefs.multiviewTileCount = multiviewTileCount
        prefs.multiviewOverlays = multiviewOverlays
        prefs.recordingProfile = recordingProfile
        prefs.streamEncoder = streamEncoder
        prefs.streamOptions = streamOptions
        prefs.ndiOutput = ndiOutput
    }

    var canvasLabel: String {
        ProductionSettingsPolicy.canvasLabel(height: canvasHeight, fps: canvasFps)
    }

    /// What the CORE renders Program at (snapshot `outputProfile`), or nil
    /// before a core has answered. Labels read this, not the Settings value:
    /// a stream start used to drop Program to 1080p30 while the chip said
    /// otherwise (review I3).
    var coreOutputProfile: (width: Int, height: Int, fps: Int)? {
        guard let profile = lastSnapshot["outputProfile"] as? JSONObject,
              let height = (profile["height"] as? NSNumber)?.intValue,
              let fps = (profile["fps"] as? NSNumber)?.intValue, height > 0, fps > 0 else { return nil }
        return ((profile["width"] as? NSNumber)?.intValue ?? 0, height, fps)
    }

    /// The canvas the core reports ("1080p60"), or an em dash until it does.
    var coreCanvasLabel: String {
        coreOutputProfile.map { ProductionSettingsPolicy.canvasLabel(height: $0.height, fps: $0.fps) }
            ?? "\u{2014}"
    }

    /// The stream profile: the canvas, as on Windows (DefaultStreamOutputProfile
    /// = DefaultCanvasOutputProfile, MediaCoreProductionSyncContext.cs:422).
    /// The core writes this profile into the SAME fields as set-output-profile
    /// (MediaCore.cpp startProgramOutput), so anything but the canvas re-sizes
    /// Program for every output. The RTMP destination pins its own 30 fps.
    func streamOutputProfile() -> JSONObject {
        ["width": canvasWidth, "height": canvasHeight, "fps": canvasFps,
         "targetBitrateMbps": streamBitrateMbps, "codec": streamCodec]
    }

    func outputProfileCommand() -> JSONObject {
        [
            "type": "set-output-profile",
            "width": canvasWidth, "height": canvasHeight, "fps": canvasFps,
            // The values frozen at stream start while streaming (M1), so the core's profile never
            // reports an edited codec or bitrate while another one is on air.
            "targetBitrateMbps": ProductionSettingsPolicy.normalizedStreamBitrate(activeStreamValues.bitrateMbps),
            "codec": activeStreamValues.options.codec,
            "resolution": "\(canvasWidth)x\(canvasHeight)",
        ]
    }

    func multiviewConfigCommand() -> JSONObject {
        CoreCommands.configureMultiviewer(layoutMode: multiviewLayoutMode,
                                          tileCount: multiviewTileCount,
                                          overlays: multiviewOverlays)
    }

    /// What a fresh core generation must be told about production settings.
    /// The core starts at its built-in 1920x1080@60 every launch.
    func productionSettingsCommands() -> [JSONObject] {
        [outputProfileCommand(), multiviewConfigCommand()]
    }
}
