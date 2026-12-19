// ShellPrefs — the mac analogue of production-output-preferences.json:
// operator state that should survive a relaunch. Saved as JSON under
// Application Support; restored before the bridge starts. Writes are
// change-detected on a slow timer rather than hooked into every setter —
// snapshot-rate published fields (meters) never touch disk.

import Foundation

/// The in-binary harnesses (COREVIDEO_SHELL_TESTS / COREVIDEO_SHELL_SELFCHECK /
/// COREVIDEO_SHELL_TAB_SNAPSHOT, the offscreen tab renderer — its seed writes slots,
/// and those slot-write lines must not land in the operator's real shell log).
/// ONE predicate, read once: prefs, the shell log and anything else that must
/// never touch the operator's real files ask this, never the environment.
enum ShellHarness {
    static func detect(in environment: [String: String]) -> Bool {
        environment["COREVIDEO_SHELL_TESTS"] != nil
            || environment["COREVIDEO_SHELL_SELFCHECK"] != nil
            || environment["COREVIDEO_SHELL_TAB_SNAPSHOT"] != nil
            || environment["COREVIDEO_SHELL_GRAPHICS_SNAPSHOT"] != nil
    }

    static let isActive: Bool = detect(in: ShellEnvironment.current)

    /// Why a harness run must not proceed, or nil when prefs are isolated.
    static func prefsIsolationFailure(path: String, realPath: String) -> String? {
        path == realPath
            ? "shell harness ABORTED: prefs resolve to the operator's real file (\(realPath)); "
                + "refusing to run any test that could read or replace it."
            : nil
    }

    /// First thing every harness entry does, before any test or save runs.
    static func requireIsolatedPrefsOrExit() {
        if let failure = prefsIsolationFailure(path: ShellPrefs.path, realPath: ShellPrefs.realPath) {
            FileHandle.standardError.write(Data((failure + "\n").utf8))
            print(failure)
            exit(3)
        }
        let showFailure = ShowFilePaths.isolationFailure(
            paths: ShowFilePaths.tracked + [ShowFilePaths.statePath, RestoreJournal.path], realDirectory: ShowFilePaths.realDirectory)
        if let showFailure {
            FileHandle.standardError.write(Data((showFailure + "\n").utf8))
            print(showFailure)
            exit(3)
        }
    }
}

struct ShellPrefsLoad {
    var prefs: ShellPrefs
    var status: SafeFileLoadStatus
    var primaryFailure: SafeFileLoadStatus?
}

// A saved scene: identity + layout preset + the edited canvas layers.
struct PersistedScene: Codable, Equatable {
    var id = ""
    var name = ""
    var layout = "single"
    var backgroundAssetId = ""
    var layers: [PersistedLayer] = []
    /// CoreVideo Tiles settings. Optional so older files decode; its own decoder
    /// takes every key as optional, so a partial or newer object never fails the
    /// scene (and with it the whole prefs file).
    var tiles: PersistedTilesSettings?
}

struct PersistedLayer: Codable, Equatable {
    var id = ""
    var slotId: Int?
    /// `"screen-share"` or absent; absent with no slot means active speaker.
    var follow: String?
    /// A production role id; absent in every older file.
    var roleId: String?
    var x = 0.0
    var y = 0.0
    var width = 1.0
    var height = 1.0
    var fitMode = "fill"
    var opacity = 1.0
    // Add overlay (Tier 0.14): a layer bound to a media-bin still. Optional so
    // the synthesized decoder keeps older files (absent = a slot layer).
    var mediaAssetId: String?
    /// Windows WorkspaceAuthored: the operator placed or edited this layer. Absent in older
    /// files = false (automatic), so a saved show keeps its on-air behaviour on update.
    var workspaceAuthored: Bool?
}

/// One show-input slot assignment (Windows ShowInputSlotRecord,
/// ShowInputRosterStore.cs): operator INTENT — kind + source + name + in-show —
/// restored even when the source is not present yet (it reads offline until the
/// roster or device list produces it).
struct PersistedSlot: Codable, Equatable {
    var slotId = 0
    var kind = "unassigned"
    var sourceId = ""
    var name = ""
    var inShow = false
}

/// A persisted capture->microphone pairing. Reattached by `sourceKey`
/// ("capture:<id>") — the SOURCE it belongs to — so it can never land on
/// whatever else ends up in that slot. `slotId` is the legacy key, used only
/// for a record written before `sourceKey` existed.
struct CapturePairing: Codable, Equatable {
    var slotId = 0
    var audioDeviceId = ""
    var audioDeviceName = ""
    var sourceKey: String?
}

/// Chroma key settings for a slot. Only ENABLED keys are persisted — a saved
/// key that is off is indistinguishable from no key, and storing it would risk
/// restoring a key the operator turned off.
struct PersistedChromaKey: Codable, Equatable {
    var slotId = 0
    var colorHex = "#00ff00"
    var similarity = 0.4
    var smoothness = 0.1
    var spill = 0.2
    var sourceKey: String?   // see CapturePairing
}

/// Per-source dropout policy (core contract #535 slice 4a, `set-source-policy`).
/// Keyed by SLOT like `CapturePairing`/`PersistedChromaKey` — zoom pids churn
/// across meetings; the slot is the stable operator concept.
/// #1460: one routed crosspoint of the "Zoom screen share" A1 row (Windows
/// PersistedAudioRoutingSend): the bus and its send gain.
struct PersistedAudioRoutingSend: Codable, Equatable {
    var busId = ""
    var gainDb = 0.0
}

struct PersistedSlotPolicy: Codable, Equatable {
    var slotId = 0
    var dropoutPolicy = ""
    var sourceKey: String?   // see CapturePairing
}

// Field-by-field decoders (in extensions, so the memberwise initializers stay). The rule
// (controller ruling, review round 4): anything that decides WHAT goes on air or WHERE is
// not lenient. A MISSING key (or null) takes its default, so older and newer files load.
// A key that is PRESENT with the wrong type throws for ids, source bindings (a layer's
// slot, role, follow kind or media asset, a slot's kind and source), geometry, fit, opacity, layout,
// background and inShow: the scenes or slots list then fails and ShellPrefs.isUsable
// reports the file as damaged (backup tried, original kept aside, operator told). A
// default there would silently put a different picture on air, and the next autosave
// would write the loss back. Only names (cosmetic) decode leniently.
extension PersistedScene {
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = PersistedScene()
        id = try c.decodeIfPresent(String.self, forKey: .id) ?? d.id
        name = c.lenient(.name, d.name)
        layout = try c.decodeIfPresent(String.self, forKey: .layout) ?? d.layout
        backgroundAssetId = try c.decodeIfPresent(String.self, forKey: .backgroundAssetId) ?? d.backgroundAssetId
        layers = try c.decodeIfPresent([PersistedLayer].self, forKey: .layers) ?? d.layers
        tiles = try c.decodeIfPresent(PersistedTilesSettings.self, forKey: .tiles)
    }
}

extension PersistedLayer {
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = PersistedLayer()
        id = try c.decodeIfPresent(String.self, forKey: .id) ?? d.id
        slotId = try c.decodeIfPresent(Int.self, forKey: .slotId)
        // The layer target (role / screen share): strict like slotId. Missing or null =
        // nil, which with slotId reproduces the old meaning (slot, else active speaker);
        // a present key with the wrong type throws (damage). A STRING value this version
        // does not know (a newer version's role or target kind) is NOT damage and is kept
        // verbatim, like an unknown layout or fit string: LayerTarget makes an unknown
        // roleId a `.role` (blank as an unheld role) and an unknown follow `.unsupported`
        // (blank, warning naming it), and the next save writes the same string back. It
        // never falls back to the slot or the active speaker.
        follow = try c.decodeIfPresent(String.self, forKey: .follow)
        roleId = try c.decodeIfPresent(String.self, forKey: .roleId)
        x = try c.decodeIfPresent(Double.self, forKey: .x) ?? d.x
        y = try c.decodeIfPresent(Double.self, forKey: .y) ?? d.y
        width = try c.decodeIfPresent(Double.self, forKey: .width) ?? d.width
        height = try c.decodeIfPresent(Double.self, forKey: .height) ?? d.height
        fitMode = try c.decodeIfPresent(String.self, forKey: .fitMode) ?? d.fitMode
        opacity = try c.decodeIfPresent(Double.self, forKey: .opacity) ?? d.opacity
        mediaAssetId = try c.decodeIfPresent(String.self, forKey: .mediaAssetId)
        // Strict: it decides whether one person may fill two layers on air.
        workspaceAuthored = try c.decodeIfPresent(Bool.self, forKey: .workspaceAuthored)
    }
}

extension PersistedAudioRoutingSend {
    /// Strict like a layer's binding (it decides what reaches Program): a present key with the
    /// wrong type throws; a missing one takes its default.
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        busId = try c.decodeIfPresent(String.self, forKey: .busId) ?? ""
        gainDb = try c.decodeIfPresent(Double.self, forKey: .gainDb) ?? 0
    }
}

extension PersistedSlot {
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = PersistedSlot()
        slotId = try c.decodeIfPresent(Int.self, forKey: .slotId) ?? d.slotId
        kind = try c.decodeIfPresent(String.self, forKey: .kind) ?? d.kind
        sourceId = try c.decodeIfPresent(String.self, forKey: .sourceId) ?? d.sourceId
        name = c.lenient(.name, d.name)
        inShow = try c.decodeIfPresent(Bool.self, forKey: .inShow) ?? d.inShow
    }
}

struct ShellPrefs: Codable, Equatable {
    /// v2 (owner ruling 2026-11-13, Windows preferences v18): Show Inputs hold 16. A saved
    /// multiview tile count of exactly 10 (the old "every input on the wall") moves once to
    /// 16 (ProductionSettings.restoreProductionSettings). A file with no `version` reads as 1.
    static let currentVersion = 2
    var version = ShellPrefs.currentVersion
    var joinMeetingId = ""
    var displayName = "CoreVideo Pro (mac)"
    var monitorEnabled = false
    var monitorVolume = 0.7
    var isoRecordingEnabled = false
    var isoSelectedSourceIds: [String] = []
    var autoTakeEnabled = false
    var autoConfidenceThreshold = 70.0
    var autoHoldSeconds = 4.0
    // Automation-tab policy (AutomationExtras.swift). OPTIONAL on purpose: a
    // non-optional key throws keyNotFound on every prefs file written before it
    // existed, and load()'s `try?` would reset the whole file to defaults.
    var automation: AutomationExtrasState?
    var overlays: OverlaysState?
    var capturePairings: [CapturePairing]?
    var chromaKeys: [PersistedChromaKey]?
    var slotDropoutPolicies: [PersistedSlotPolicy]?
    var lowerThirdName = ""
    var lowerThirdTitle = ""
    var lowerThirdPosition = "lower-left"
    var logoBugAssetId = ""
    var streamUrl = "rtmp://a.rtmp.youtube.com/live2"  // key lives in the Keychain
    // SRT/HLS rows (mac streaming Phase 2). OPTIONAL: an older file without the
    // key must decode; the SRT passphrase is never here (Keychain).
    var streamDestinations: StreamDestinationsConfig?
    var recentMeetings: [String] = []  // most-recent first, capped at 5
    var scenes: [PersistedScene] = []  // custom scenes survive relaunches
    var webinar = false
    // Program color grade [exposure, contrast, saturation, temperature]. Empty
    // means neutral; a short array is tolerated so an older prefs file loads.
    var colorGrade: [Double] = []
    // Per-channel VST3 insert selection ("vst:<name>" / "vst:<name>/<class>").
    // OPTIONAL on purpose: Swift's synthesized Codable decodes a non-optional
    // property with `decode` and THROWS on a missing key even when the property
    // has a default — a new non-optional field would make every existing
    // preferences file fail to decode, and load() silently falls back to
    // defaults, wiping the operator's saved show. Optional gets decodeIfPresent.
    var vstChannelSelections: [String: String]?
    // Operator opted in to the virtual camera extension (roadmap M9.2). OPTIONAL: nil = never asked.
    var cameraExtensionOptedIn: Bool?
    // Virtual camera intent (roadmap M9.2, VirtualCamera.swift). OPTIONAL: nil = never set.
    var virtualCamera: PersistedVirtualCamera?
    // Production settings (the Windows ProductionSettingsWindow values that
    // production-output-preferences.json keeps: canvas size/fps, stream bitrate,
    // recording format/prefix, multiview layout + tile count). OPTIONAL: nil
    // means "never saved", and the model keeps its built-in default. A 4K or
    // 30 fps show used to come back as 1080p60 on every launch.
    var canvasWidth: Int?
    var canvasHeight: Int?
    var canvasFps: Int?
    var streamBitrateMbps: Double?
    var recordFormat: String?
    var recordPrefix: String?
    var multiviewLayoutMode: String?
    var multiviewTileCount: Int?
    /// Multiview overlay toggles (Windows MultiviewShow*; nil = Windows defaults).
    var multiviewOverlays: MultiviewOverlays?
    /// Starter scene ids the operator deleted (Windows RemovedCatalogSceneIds).
    var removedStarterSceneIds: [String]?
    // Show-input slot assignments (Tier 0.8). nil = a file written before this
    // existed: slots start empty, exactly as before.
    var showInputSlots: [PersistedSlot]?
    // Recording folder (Tier 0.11). nil/"" = the default ~/Movies/CoreVideoPro.
    var recordingFolder: String?
    // Monitor output device (Tier 0.12): CoreAudio UID + its name (kept so a
    // disconnected device can still be named). nil = system default output.
    var monitorDeviceId: String?
    var monitorDeviceName: String?
    // "Fill free inputs with camera-on guests" (Sources plan Task 3). nil = never
    // set → on, the Windows default (MagicSceneCoordinator.cs:458).
    var autoAssignInputs: Bool?
    // Sources table column visibility + inspector open (sources plan Task 6).
    var sourcesWorkspace: SourcesColumnPrefs?
    // Mastering rack (A3, Windows ProductionOutputPreferencesStore.cs:225-232):
    // the live rack, both compare slots, the active slot and the user presets.
    // nil = never saved; the model keeps its defaults.
    var masteringCurrent: MasteringParams?
    var masteringCompareA: MasteringParams?
    var masteringCompareB: MasteringParams?
    var masteringCompareSlot: String?
    var masteringUserPresets: [MasteringUserPreset]?
    // Settings quick wins (2026-11-22 plan). nil = never saved -> the defaults.
    // A1: "perGuestIso" | "programMix" (ZoomAudioMode.parse; unknown -> perGuestIso).
    var zoomAudioMode: String?
    // A5: the local audio source (Windows LocalAudioSourceEnabled + the device).
    var localAudioEnabled: Bool?
    var localAudioDeviceId: String?
    var localAudioDeviceName: String?
    // Z1: Zoom camera ceilings ("360p" | "720p" | "1080p", 15/24/25/30/60).
    var zoomCameraMaxResolution: String?
    var zoomCameraMaxFps: Int?
    // Comms: the operator's "Private comms" choice. nil = never saved = OFF
    // (owner ruling 2026-11-10; Windows' default too).
    var commsPrivate: Bool?
    // O1: the recording render profile and the stream encoder settings.
    var recordingProfile: RecordingProfile?
    var streamEncoder: StreamEncoderSettings?
    // C15: codec, fps, Enhanced RTMP, preset. A missing key = today's behaviour.
    var streamOptions: StreamOptions?
    // Phase 4 N1b: NDI output on/off, program name and group (Windows persists all three).
    var ndiOutput: NdiOutputSettings?
    // #1460: the operator's routing of the "Zoom screen share" A1 row (zoom-share-audio).
    // nil = never touched, so the default Program sends are seeded (perGuestIso). Non-nil
    // (even empty) = the operator's routing stands and is restored on the next launch
    // (Windows ProductionOutputPreferences.ZoomShareAudioRouting).
    var zoomShareAudioRouting: [PersistedAudioRoutingSend]?

    // EVERY FIELD IS OPTIONAL ON READ. Swift's synthesized Decodable does NOT
    // honour a property's default value — it calls decode() and THROWS
    // keyNotFound when the key is absent. A failed decode now counts as a damaged
    // file (loadWithResult falls back to the .bak, then to defaults with a notice), so
    // adding one non-optional field reset the operator's ENTIRE
    // preferences file: scenes, meeting id, stream URL, everything. Shipping
    // `colorGrade` did exactly that to any prefs file written before it.
    //
    // Decoding field-by-field with decodeIfPresent makes the struct permanently
    // additive-safe: an older file keeps its values and the new key takes its
    // default. Do not replace this with the synthesized initializer.
    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        func v<T: Decodable>(_ key: CodingKeys, _ fallback: T) -> T {
            ((try? c.decodeIfPresent(T.self, forKey: key)) ?? nil) ?? fallback
        }
        version = v(.version, 1)
        joinMeetingId = v(.joinMeetingId, "")
        displayName = v(.displayName, "CoreVideo Pro (mac)")
        monitorEnabled = v(.monitorEnabled, false)
        monitorVolume = v(.monitorVolume, 0.7)
        isoRecordingEnabled = v(.isoRecordingEnabled, false)
        isoSelectedSourceIds = v(.isoSelectedSourceIds, [])
        autoTakeEnabled = false // Retired scene automation cannot be restored from preferences.
        autoConfidenceThreshold = v(.autoConfidenceThreshold, 70.0)
        autoHoldSeconds = v(.autoHoldSeconds, 4.0)
        lowerThirdName = v(.lowerThirdName, "")
        lowerThirdTitle = v(.lowerThirdTitle, "")
        lowerThirdPosition = v(.lowerThirdPosition, "lower-left")
        logoBugAssetId = v(.logoBugAssetId, "")
        streamUrl = v(.streamUrl, "rtmp://a.rtmp.youtube.com/live2")
        streamDestinations = ((try? c.decodeIfPresent(StreamDestinationsConfig.self,
                                                      forKey: .streamDestinations)) ?? nil)
        recentMeetings = v(.recentMeetings, [])
        scenes = v(.scenes, [])
        webinar = v(.webinar, false)
        colorGrade = v(.colorGrade, [])
        automation = ((try? c.decodeIfPresent(AutomationExtrasState.self,
                                              forKey: .automation)) ?? nil)
        vstChannelSelections = ((try? c.decodeIfPresent([String: String].self,
                                                        forKey: .vstChannelSelections)) ?? nil)
        overlays = ((try? c.decodeIfPresent(OverlaysState.self, forKey: .overlays)) ?? nil)
        capturePairings = ((try? c.decodeIfPresent([CapturePairing].self,
                                                   forKey: .capturePairings)) ?? nil)
        chromaKeys = ((try? c.decodeIfPresent([PersistedChromaKey].self,
                                              forKey: .chromaKeys)) ?? nil)
        slotDropoutPolicies = ((try? c.decodeIfPresent([PersistedSlotPolicy].self,
                                                       forKey: .slotDropoutPolicies)) ?? nil)
        cameraExtensionOptedIn = ((try? c.decodeIfPresent(Bool.self,
                                                          forKey: .cameraExtensionOptedIn)) ?? nil)
        virtualCamera = ((try? c.decodeIfPresent(PersistedVirtualCamera.self,
                                                 forKey: .virtualCamera)) ?? nil)
        canvasWidth = ((try? c.decodeIfPresent(Int.self, forKey: .canvasWidth)) ?? nil)
        canvasHeight = ((try? c.decodeIfPresent(Int.self, forKey: .canvasHeight)) ?? nil)
        canvasFps = ((try? c.decodeIfPresent(Int.self, forKey: .canvasFps)) ?? nil)
        streamBitrateMbps = ((try? c.decodeIfPresent(Double.self, forKey: .streamBitrateMbps)) ?? nil)
        recordFormat = ((try? c.decodeIfPresent(String.self, forKey: .recordFormat)) ?? nil)
        recordPrefix = ((try? c.decodeIfPresent(String.self, forKey: .recordPrefix)) ?? nil)
        multiviewLayoutMode = ((try? c.decodeIfPresent(String.self,
                                                       forKey: .multiviewLayoutMode)) ?? nil)
        multiviewTileCount = ((try? c.decodeIfPresent(Int.self, forKey: .multiviewTileCount)) ?? nil)
        multiviewOverlays = ((try? c.decodeIfPresent(MultiviewOverlays.self, forKey: .multiviewOverlays)) ?? nil)
        removedStarterSceneIds = ((try? c.decodeIfPresent([String].self, forKey: .removedStarterSceneIds)) ?? nil)
        showInputSlots = ((try? c.decodeIfPresent([PersistedSlot].self,
                                                  forKey: .showInputSlots)) ?? nil)
        recordingFolder = ((try? c.decodeIfPresent(String.self, forKey: .recordingFolder)) ?? nil)
        monitorDeviceId = ((try? c.decodeIfPresent(String.self, forKey: .monitorDeviceId)) ?? nil)
        monitorDeviceName = ((try? c.decodeIfPresent(String.self, forKey: .monitorDeviceName)) ?? nil)
        autoAssignInputs = ((try? c.decodeIfPresent(Bool.self, forKey: .autoAssignInputs)) ?? nil)
        sourcesWorkspace = ((try? c.decodeIfPresent(SourcesColumnPrefs.self, forKey: .sourcesWorkspace)) ?? nil)
        masteringCurrent = ((try? c.decodeIfPresent(MasteringParams.self, forKey: .masteringCurrent)) ?? nil)
        masteringCompareA = ((try? c.decodeIfPresent(MasteringParams.self, forKey: .masteringCompareA)) ?? nil)
        masteringCompareB = ((try? c.decodeIfPresent(MasteringParams.self, forKey: .masteringCompareB)) ?? nil)
        masteringCompareSlot = ((try? c.decodeIfPresent(String.self, forKey: .masteringCompareSlot)) ?? nil)
        masteringUserPresets = ((try? c.decodeIfPresent([MasteringUserPreset].self,
                                                        forKey: .masteringUserPresets)) ?? nil)
        zoomAudioMode = ((try? c.decodeIfPresent(String.self, forKey: .zoomAudioMode)) ?? nil)
        localAudioEnabled = ((try? c.decodeIfPresent(Bool.self, forKey: .localAudioEnabled)) ?? nil)
        localAudioDeviceId = ((try? c.decodeIfPresent(String.self, forKey: .localAudioDeviceId)) ?? nil)
        localAudioDeviceName = ((try? c.decodeIfPresent(String.self, forKey: .localAudioDeviceName)) ?? nil)
        zoomCameraMaxResolution = ((try? c.decodeIfPresent(String.self,
                                                           forKey: .zoomCameraMaxResolution)) ?? nil)
        zoomCameraMaxFps = ((try? c.decodeIfPresent(Int.self, forKey: .zoomCameraMaxFps)) ?? nil)
        commsPrivate = ((try? c.decodeIfPresent(Bool.self, forKey: .commsPrivate)) ?? nil)
        recordingProfile = ((try? c.decodeIfPresent(RecordingProfile.self, forKey: .recordingProfile)) ?? nil)
        streamEncoder = ((try? c.decodeIfPresent(StreamEncoderSettings.self, forKey: .streamEncoder)) ?? nil)
        // Strict inside (StreamOptions.init): a damaged object makes this nil and isUsable rejects the file.
        streamOptions = ((try? c.decodeIfPresent(StreamOptions.self, forKey: .streamOptions)) ?? nil)
        ndiOutput = ((try? c.decodeIfPresent(NdiOutputSettings.self, forKey: .ndiOutput)) ?? nil)
        zoomShareAudioRouting = ((try? c.decodeIfPresent([PersistedAudioRoutingSend].self,
                                                         forKey: .zoomShareAudioRouting)) ?? nil)
    }

    // GUARD for the hazard this initializer exists to fix. A hand-written
    // decoder trades one silent failure for another: add a field to the struct,
    // forget a line here, and it encodes fine but NEVER restores from disk.
    // ShellPrefs is Equatable, so a full round-trip catches exactly that — any
    // field missing from init(from:) comes back as its default and the compare
    // fails. Runs in the headless self-check; keep it wired to a populated
    // instance, not a default one (a default survives a dropped field).
    static func roundTripSelfCheck() -> String? {
        let p = populatedForSelfCheck()
        guard let data = try? JSONEncoder().encode(p) else { return "encode failed" }
        guard let back = try? JSONDecoder().decode(ShellPrefs.self, from: data) else {
            return "decode failed"
        }
        // The strict rules must never reject what this build writes.
        guard isUsable(data) else { return "a file this build writes is reported as damaged by isUsable" }
        return back == p ? nil
            : "a field survives encode but NOT decode — it is missing from init(from:)"
    }

    /// Every field set to a non-default value, with every kind of nested entry the app can write.
    static func populatedForSelfCheck() -> ShellPrefs {
        var p = ShellPrefs()
        p.version = 7
        p.joinMeetingId = "8675309"
        p.displayName = "round-trip"
        p.monitorEnabled = true
        p.monitorVolume = 0.42
        p.isoRecordingEnabled = true
        p.isoSelectedSourceIds = ["zoom:101"]
        p.autoTakeEnabled = false
        p.autoConfidenceThreshold = 55.5
        p.autoHoldSeconds = 9.0
        p.lowerThirdName = "Name"
        p.lowerThirdTitle = "Title"
        p.lowerThirdPosition = "lower-right"
        p.logoBugAssetId = "asset-1"
        p.streamUrl = "rtmp://example/live"
        p.recentMeetings = ["1", "2"]
        var tiles = PersistedTilesSettings()
        tiles.wallRect = TilesRect(x: 0.1, y: 0.05, width: 0.8, height: 0.9)
        tiles.wallOrder = 2; tiles.wallOpacity = 0.75; tiles.wallVisible = false; tiles.wallLocked = true
        tiles.transparentBackground = true; tiles.backgroundColor = "#101820"; tiles.backgroundSourceId = "capture:bg"
        tiles.overrides = ["zoom:7": TilesMemberOverride(rect: TilesRect(x: 0.5, y: 0, width: 0.5, height: 1),
                                                         cropLeftPercent: 10, cropRightPercent: 20, z: 3),
                           "capture:cam-a": TilesMemberOverride(cropLeftPercent: 5)]
        tiles.autoFill = false; tiles.membershipMode = "manual"
        tiles.manualSlots = ["zoom-pid:abc", nil, "capture:cam-a"]
        tiles.excludedSourceIds = ["zoom-name:Ann"]; tiles.omittedSourceIds = ["zoom-pid:def"]
        tiles.boundMeetingId = "8675309"; tiles.maxTiles = 9; tiles.tileAspect = "custom"; tiles.customAspectRatio = 1.5
        tiles.gutterPercent = 1.25; tiles.marginPercent = 2.5; tiles.borderShape = "rounded"; tiles.borderColor = "#657D87"
        tiles.borderThickness = 3; tiles.cornerRadius = 24; tiles.glowColor = "#FFCC00"; tiles.glowSize = 12
        tiles.glowIntensity = 60; tiles.glowSoftness = 40; tiles.animateLayout = true; tiles.animationDurationMs = 500
        tiles.nameEachTile = true
        p.scenes = [
            PersistedScene(id: "s", name: "S", layout: "duo", backgroundAssetId: "bg-1", layers: [
                PersistedLayer(id: "l1", slotId: 2, x: 0.1, y: 0.2, width: 0.4, height: 0.5, fitMode: "fit", opacity: 0.9,
                               workspaceAuthored: true),
                PersistedLayer(id: "l2", slotId: nil, x: 0.6, y: 0.7, width: 0.25, height: 0.2, fitMode: "fill", opacity: 1,
                               mediaAssetId: "still-1"),
                // Every layer target kind this build writes (role, screen share).
                PersistedLayer(id: "l3", slotId: nil, roleId: "reader", x: 0.05, y: 0.05, width: 0.3, height: 0.3,
                               fitMode: "fit", opacity: 0.8),
                PersistedLayer(id: "l4", slotId: nil, follow: "screen-share", x: 0.5, y: 0.5, width: 0.5, height: 0.5,
                               fitMode: "fill", opacity: 1),
            ]),
            PersistedScene(id: "wall", name: "Wall", layout: "dynamic-gallery", layers: [], tiles: tiles),
        ]
        var destinations = StreamDestinationsConfig()
        destinations.rtmpEnabled = false; destinations.rtmpUrl = "rtmp://ingest.example/app"
        destinations.srtEnabled = true; destinations.srtMode = "listener"; destinations.srtHost = "10.0.0.2"
        destinations.srtPort = "9001"; destinations.srtLatencyMs = "200"; destinations.srtStreamId = "live/1"
        destinations.srtKeyLength = "16"; destinations.hlsEnabled = true
        destinations.hlsPlaylistUrl = "https://cdn.example/live/index.m3u8"
        p.streamDestinations = destinations
        p.webinar = true
        p.colorGrade = [1, 2, 3, 4]
        var automation = AutomationExtrasState(); automation.panelParticipantThreshold += 1
        automation.lowerThirdsEnabled = false; automation.preferScreenShare = false
        p.automation = automation
        var overlays = OverlaysState()
        overlays.buildInMs = 300; overlays.buildOutMs = 200; overlays.motionTiming = MotionTiming.custom.rawValue
        overlays.brandName = "Gala"; overlays.brandColor = "#112233"; overlays.accentColor = "#445566"
        overlays.backgroundColor = "#778899"; overlays.defaultOverlayBehavior = "manual"; overlays.captionsEnabled = true
        p.overlays = overlays
        p.capturePairings = [CapturePairing(slotId: 1, audioDeviceId: "d", audioDeviceName: "Mic", sourceKey: "capture:cam"),
                             CapturePairing(slotId: 4, audioDeviceId: "e", audioDeviceName: "Lav", sourceKey: nil)]
        p.chromaKeys = [PersistedChromaKey(slotId: 1, colorHex: "#00aa11", similarity: 0.35, smoothness: 0.15, spill: 0.25,
                                           sourceKey: "capture:cam"),
                        PersistedChromaKey(slotId: 3, sourceKey: nil)]
        p.slotDropoutPolicies = [PersistedSlotPolicy(slotId: 2, dropoutPolicy: "black", sourceKey: "zoom:42"),
                                 PersistedSlotPolicy(slotId: 5, dropoutPolicy: "hold", sourceKey: nil),
                                 // "" = never chosen (the slot default); the core knows only hold and black.
                                 PersistedSlotPolicy(slotId: 6, dropoutPolicy: "", sourceKey: "capture:cam-b")]
        p.showInputSlots = [PersistedSlot(slotId: 1, kind: "capture", sourceId: "cam", name: "Cam", inShow: true),
                            PersistedSlot(slotId: 2, kind: "zoom", sourceId: "zoom-pid:abc", name: "Ann", inShow: false),
                            PersistedSlot(slotId: 3, kind: "zoom-share", sourceId: "", name: "Slides", inShow: true)]
        p.zoomShareAudioRouting = [PersistedAudioRoutingSend(busId: "master", gainDb: -3),
                                   PersistedAudioRoutingSend(busId: "stream", gainDb: 0)]
        p.recordingFolder = "/Volumes/Show/Recordings"
        p.monitorDeviceId = "AppleUSBAudioEngine:Interface:1"
        p.monitorDeviceName = "Headphones Interface"
        p.vstChannelSelections = ["ch1": "vst:Test"]
        p.cameraExtensionOptedIn = true
        p.virtualCamera = PersistedVirtualCamera(enabled: true, mirror: true,
                                                 framerEnabled: true, deviceName: "Round Trip Cam")
        p.canvasWidth = 3840
        p.canvasHeight = 2160
        p.canvasFps = 30
        p.streamBitrateMbps = 12.5
        p.recordFormat = "mov"
        p.recordPrefix = "gala"
        p.multiviewLayoutMode = "grid"
        p.multiviewTileCount = 6
        p.multiviewOverlays = MultiviewOverlays(showLabels: false, showTally: false, showMeters: false, showClock: true)
        p.removedStarterSceneIds = ["pip"]
        p.autoAssignInputs = false
        var columns = SourcesColumnPrefs(); columns.showAudio = false
        columns.showType = false; columns.showSignal = false; columns.inspectorOpen = true
        p.sourcesWorkspace = columns
        var rack = MasteringParams(); rack.glueMultiband = true; rack.lowPassHz = 15000; rack.limiterEnabled = false
        p.masteringCurrent = rack
        p.masteringCompareA = MasteringPresetCatalog.create("podcast")
        // Every mastering field away from its default (the decoder guard checks each one).
        var full = MasteringParams()
        full.enabled = true; full.targetLufs = -14; full.ceilingDbfs = -1.5; full.glueAmount = 0.5
        full.maxRideDb = 4; full.inputGainDb = 1.5; full.highPassHz = 80; full.lowShelfDb = -2
        full.presenceDb = 1; full.highShelfDb = 0.5; full.stereoWidth = 1.2; full.lowPassHz = 18000
        full.limiterEnabled = false; full.glueRatio = 3; full.glueAttackMs = 20; full.glueReleaseMs = 300
        full.glueMakeupDb = 1; full.glueMultiband = true; full.glueBandLowDb = -1; full.glueBandMidDb = 0.5
        full.glueBandHighDb = 1.5
        p.masteringCompareB = full
        p.masteringCompareSlot = "B"
        p.masteringUserPresets = [MasteringUserPreset(id: "user-abc", name: "Sunday Show", settings: rack)]
        p.zoomAudioMode = "programMix"
        p.localAudioEnabled = true
        p.localAudioDeviceId = "BuiltInMicrophoneDevice"
        p.localAudioDeviceName = "MacBook Pro Microphone"
        p.zoomCameraMaxResolution = "720p"
        p.zoomCameraMaxFps = 30
        p.commsPrivate = true
        p.recordingProfile = RecordingProfile(width: 1280, height: 720, codec: "h265",
                                              targetBitrateMbps: 9, audioBitrateKbps: 256)
        p.streamEncoder = StreamEncoderSettings(audioBitrateKbps: 128, keyframeIntervalSeconds: 4,
                                                rateControl: "vbr", h264Profile: "main", bFrames: 0)
        p.streamOptions = StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true, presetId: "custom")
        var ndi = NdiOutputSettings()
        ndi.enabled = true
        ndi.programName = "Round Trip"
        ndi.groupName = "studio"
        p.ndiOutput = ndi
        return p
    }

    /// The operator's real preferences file. Never touched by a test run.
    static let realPath = StateRoot.realApplicationSupport + "/shell-preferences.json"

    /// Structural isolation: under COREVIDEO_SHELL_TESTS or COREVIDEO_SHELL_SELFCHECK
    /// every load/save goes to a per-process temp file, so no harness run (CI or
    /// local) can read or replace the operator's saved scenes and settings.
    static let path: String = StateRoot.current.applicationSupport + "/shell-preferences.json"

    /// Keys every file this app writes carries (the non-optional fields). A file with none
    /// of them is not a settings file (`{}`, someone else's JSON).
    static let alwaysWrittenKeys: Set<String> = {
        guard let data = try? JSONEncoder().encode(ShellPrefs()),
              let obj = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject else { return [] }
        return Set(obj.keys)
    }()

    // WHICH SETTINGS ARE STRICT, AND WHY (controller rulings, file-safety review rounds 4-6).
    //
    // Rule: a value that decides WHAT goes on air, WHERE, or HOW IT LOOKS OR SOUNDS is never
    // replaced by a default. If its key is PRESENT with the wrong type, the file is DAMAGED:
    // the .bak is tried, the original is kept aside, the operator is told. A silent default
    // would put a different show on air, and the next autosave would write the loss back.
    // A MISSING key (or null) always takes its default, so older and newer files load.
    //
    // Strict (wrong type = damage):
    //   - version, joinMeetingId, displayName, streamUrl
    //   - scenes: id, layout, background; layers: id, slot, target (roleId, follow), media
    //     asset, x/y/width/height, fit, opacity, workspaceAuthored (missing = false); the whole Tiles object (wall, overrides,
    //     membership, look). A missing roleId / follow means the old target (slot, else
    //     active speaker), so files that carry only slotId load unchanged. An unknown
    //     roleId / follow STRING (a newer version's) is kept verbatim, renders blank with
    //     a warning and is saved back unchanged: never damage, never a different source.
    //   - showInputSlots: slot number, kind, source, inShow
    //   - capturePairings, chromaKeys, slotDropoutPolicies (all but the device display name)
    //   - streamDestinations (every value)
    //   - streamOptions: codec, fps, allowEnhancedRtmp (the preset id is a label, lenient)
    //   - lowerThirdPosition, logoBugAssetId; overlays: captionsEnabled, defaultOverlayBehavior
    //   - colorGrade (the Program grade), canvasWidth / canvasHeight / canvasFps
    //   - masteringCurrent / CompareA / CompareB and a user preset's id and settings
    //   - ndiOutput: programName, groupName
    //   - lists and maps as a whole: recentMeetings, isoSelectedSourceIds,
    //     removedStarterSceneIds, vstChannelSelections (every element must come back)
    // Lenient (wrong type = that one value's default):
    //   - names: scene name, slot name, pairing device name, user preset name
    //   - automation, sourcesWorkspace, multiviewOverlays, recordingProfile, streamEncoder,
    //     virtualCamera; overlays timing, brand name and colours; ndiOutput.enabled
    //   - the other top-level scalars (monitor, ISO, Zoom audio and camera ceilings, ...)
    //
    // CHANGING THE TYPE OF A STRICT KEY NEEDS A MIGRATION. A build that reads the old type
    // would report every existing file as damaged. Write the new shape under a new key (or
    // bump `version` and convert on load, after the pre-upgrade copy), and keep reading the
    // old one. `populatedForSelfCheck` + the round-trip case
    // (file-safety/review6/everything-the-app-writes-loads-back-equal) fail if a file this
    // build writes is ever rejected by these rules: extend the populated instance whenever a
    // field or a nested kind is added. layer-target/hand-written-decoders-read-every-field
    // covers EVERY hand-written init(from:) reachable from ShellPrefs: ShellPrefs,
    // PersistedScene, PersistedLayer, PersistedSlot, CapturePairing, PersistedChromaKey,
    // PersistedSlotPolicy, PersistedTilesSettings, TilesRect, TilesMemberOverride,
    // MasteringParams, MasteringUserPreset, AutomationExtrasState, OverlaysState,
    // StreamDestinationsConfig, PersistedVirtualCamera, NdiOutputSettings, MultiviewOverlays,
    // RecordingProfile, StreamEncoderSettings and SourcesColumnPrefs (lenient ones included:
    // a correctly typed value must round-trip). It fails when a stored property of any of
    // them is left at its default everywhere in the populated instance, or does not survive
    // encode -> decode. (The source-grades file's GradeOperation, AdvancedGradeDocument and
    // SourceColorGrade have the same check: layer-target/grade-decoders-read-every-field.)
    // Adding a type with a hand-written decoder to ShellPrefs means adding it to that test.

    /// Usable = a JSON object that is recognisably a settings file AND whose key fields
    /// survive decoding intact. The field-by-field decoder falls back to a default for a
    /// field it cannot read; for these fields that fallback would silently drop the
    /// operator's show (scenes, slots, destinations), so it makes the file damaged instead:
    /// kept aside, the .bak tried, the operator told. An older file with missing keys or a
    /// newer file with unknown keys is still usable.
    static func isUsable(_ data: Data) -> Bool {
        guard let raw = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject,
              !alwaysWrittenKeys.isDisjoint(with: raw.keys),
              let prefs = try? JSONDecoder().decode(ShellPrefs.self, from: data) else { return false }
        func present(_ key: String) -> Any? {
            guard let v = raw[key], !(v is NSNull) else { return nil }
            return v
        }
        if let v = present("version"), !(v is NSNumber) || (v as? NSNumber).map({ CFGetTypeID($0) == CFBooleanGetTypeID() }) == true { return false }
        for key in ["joinMeetingId", "displayName", "streamUrl", "lowerThirdPosition", "logoBugAssetId"] {
            if let v = present(key), !(v is String) { return false }
        }
        // Arrays: present means an array, and every element came back. "scenes" carries the
        // per-layer strict fields (slot, target roleId / follow, media asset, geometry): a
        // wrong-typed one throws in PersistedLayer.init(from:), the scenes list decodes to
        // its empty fallback, and the count check below reports the file as damaged.
        let arrays: [(String, Int?)] = [
            ("scenes", prefs.scenes.count), ("recentMeetings", prefs.recentMeetings.count),
            ("isoSelectedSourceIds", prefs.isoSelectedSourceIds.count),
            ("showInputSlots", prefs.showInputSlots?.count), ("capturePairings", prefs.capturePairings?.count),
            ("chromaKeys", prefs.chromaKeys?.count),
            ("slotDropoutPolicies", prefs.slotDropoutPolicies?.count),
            ("masteringUserPresets", prefs.masteringUserPresets?.count),
            ("removedStarterSceneIds", prefs.removedStarterSceneIds?.count),
            ("zoomShareAudioRouting", prefs.zoomShareAudioRouting?.count),   // #1460: decides what reaches Program
            ("colorGrade", prefs.colorGrade.count),
        ]
        for (key, decoded) in arrays {
            guard let v = present(key) else { continue }
            guard let array = v as? [Any], decoded == array.count else { return false }
        }
        // The canvas: present means a whole number that decoded.
        for (key, decoded) in [("canvasWidth", prefs.canvasWidth), ("canvasHeight", prefs.canvasHeight), ("canvasFps", prefs.canvasFps)] {
            if present(key) != nil, decoded == nil { return false }
        }
        // Objects: present means an object that decoded.
        let objects: [(String, Bool)] = [
            ("streamDestinations", prefs.streamDestinations != nil), ("overlays", prefs.overlays != nil),
            ("virtualCamera", prefs.virtualCamera != nil), ("ndiOutput", prefs.ndiOutput != nil),
            ("automation", prefs.automation != nil),
            ("recordingProfile", prefs.recordingProfile != nil), ("streamEncoder", prefs.streamEncoder != nil),
            ("streamOptions", prefs.streamOptions != nil),
            ("masteringCurrent", prefs.masteringCurrent != nil), ("masteringCompareA", prefs.masteringCompareA != nil),
            ("masteringCompareB", prefs.masteringCompareB != nil), ("multiviewOverlays", prefs.multiviewOverlays != nil),
        ]
        for (key, decoded) in objects {
            guard let v = present(key) else { continue }
            guard v is JSONObject, decoded else { return false }
        }
        // A string-to-string map: every entry came back.
        if let v = present("vstChannelSelections") {
            guard let map = v as? JSONObject, prefs.vstChannelSelections?.count == map.count else { return false }
        }
        return true
    }

    static func loadWithResult(path: String = ShellPrefs.path) -> ShellPrefsLoad {
        let load = SafeJSONFile.load(path: path, isUsable: isUsable)
        let prefs = load.data.flatMap { try? JSONDecoder().decode(ShellPrefs.self, from: $0) } ?? ShellPrefs()
        return ShellPrefsLoad(prefs: prefs, status: load.status, primaryFailure: load.primaryFailure)
    }

    static func load() -> ShellPrefs { loadWithResult().prefs }

    /// Goes through SafeJSONFile: the last good copy is kept as `.bak`, and a file
    /// that failed to load is moved aside, never overwritten. False when the write
    /// was refused (a restore is in progress) or failed.
    @discardableResult
    func save(to path: String = ShellPrefs.path) -> Bool {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        guard var data = try? encoder.encode(self) else { return false }
        data = Self.carryingUnknownKeys(into: data, from: path)
        return SafeJSONFile.save(data, path: path, isUsable: Self.isUsable)
    }

    /// Every stored property name (= its JSON key; nil optionals included).
    static let knownKeys: Set<String> = Set(Mirror(reflecting: ShellPrefs()).children.compactMap(\.label))

    /// A newer (or older, after a downgrade) version's top-level keys this build does not
    /// know are carried forward from the usable file on disk, so this build's saves do not
    /// erase them. Keys inside a known nested object are not carried (that object is
    /// rebuilt from this build's fields). A known key this build leaves out stays out.
    static func carryingUnknownKeys(into data: Data, from path: String) -> Data {
        guard let disk = FileManager.default.contents(atPath: path), BackupSets.isRegularFile(path), isUsable(disk),
              let old = (try? JSONSerialization.jsonObject(with: disk)) as? JSONObject,
              var new = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject else { return data }
        let unknown = old.filter { !knownKeys.contains($0.key) && new[$0.key] == nil }
        guard !unknown.isEmpty else { return data }
        for (k, v) in unknown { new[k] = v }
        return (try? JSONSerialization.data(withJSONObject: new, options: [.prettyPrinted, .sortedKeys])) ?? data
    }
}

// Lenient leaf decoding for persisted settings: a key that is missing, or present with a
// value this version cannot read, takes the default for that one field. Since review
// rounds 4 and 5 this is ONLY for values that do not decide what goes on air or where:
// names, and whole optional sections such as ndiOutput, overlays, automation, mastering
// and the encoder profiles. Everything else uses `strict` (below).
extension KeyedDecodingContainer {
    func lenient<T: Decodable>(_ key: Key, _ fallback: T) -> T {
        ((try? decodeIfPresent(T.self, forKey: key)) ?? nil) ?? fallback
    }
    func lenient<T: Decodable>(_ key: Key) -> T? {
        (try? decodeIfPresent(T.self, forKey: key)) ?? nil
    }
}

// The scenes rule (controller ruling, review round 5): these decide which microphone a
// camera gets, how a source is keyed and what a dropout shows. A present key with the wrong
// type throws, the list fails and ShellPrefs.isUsable reports damage; a missing key (or
// null) takes its default. Only the device's display name is lenient.
extension KeyedDecodingContainer {
    /// Missing or null = `fallback`; present with the wrong type throws.
    func strict<T: Decodable>(_ key: Key, _ fallback: T) throws -> T {
        try decodeIfPresent(T.self, forKey: key) ?? fallback
    }
    func strict<T: Decodable>(_ key: Key) throws -> T? {
        try decodeIfPresent(T.self, forKey: key)
    }
}

extension CapturePairing {
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = CapturePairing()
        slotId = try c.strict(.slotId, d.slotId); audioDeviceId = try c.strict(.audioDeviceId, d.audioDeviceId)
        audioDeviceName = c.lenient(.audioDeviceName, d.audioDeviceName); sourceKey = try c.strict(.sourceKey)
    }
}

extension PersistedChromaKey {
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = PersistedChromaKey()
        slotId = try c.strict(.slotId, d.slotId); colorHex = try c.strict(.colorHex, d.colorHex)
        similarity = try c.strict(.similarity, d.similarity); smoothness = try c.strict(.smoothness, d.smoothness)
        spill = try c.strict(.spill, d.spill); sourceKey = try c.strict(.sourceKey)
    }
}

extension PersistedSlotPolicy {
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = PersistedSlotPolicy()
        slotId = try c.strict(.slotId, d.slotId); dropoutPolicy = try c.strict(.dropoutPolicy, d.dropoutPolicy)
        sourceKey = try c.strict(.sourceKey)
    }
}
