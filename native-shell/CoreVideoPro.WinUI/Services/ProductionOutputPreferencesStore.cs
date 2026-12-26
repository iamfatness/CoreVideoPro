using System.Text.Json;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One saved audio return (#1538): bus id, mode (program-minus | manual), excluded strip ids, level, mute.</summary>
public sealed class AudioReturnPreference
{
    public string BusId { get; set; } = "";
    public string Mode { get; set; } = "program-minus";
    public List<string> Exclude { get; set; } = [];
    public double LevelDb { get; set; }
    public bool Muted { get; set; }
}

/// <summary>One saved audio return device output (#1538): the return bus and the device it plays into.</summary>
public sealed class AudioReturnOutputPreference
{
    public string BusId { get; set; } = "";
    public string DeviceId { get; set; } = "";
    public string DeviceName { get; set; } = "";
}

/// <summary>The saved Zoom feed settings (#1538 phase 2): display name, return bus and Guest / Feed account. The meeting
/// link is never saved (each show joins its own meeting B).</summary>
public sealed class ZoomFeedPreference
{
    public string DisplayName { get; set; } = "";
    public string ReturnBusId { get; set; } = "";
    public bool UseFeedAccount { get; set; }
}

public sealed class ProductionOutputPreferences
{
    // v4 (beta spec S4): StreamRtmpStreamKey / StreamSrtPassphrase are stored
    // DPAPI-encrypted at rest ("dpapi:" + base64 blob, field-level so the rest
    // of the file stays diffable). Older plaintext files load fine and are
    // re-saved encrypted on first load.
    // v5 (beta spec O1): virtual-camera enable/mirror/name persist so they
    // survive restarts (they were live-synced but reset every launch). Older
    // files migrate with the in-app defaults: enabled=false, mirror=false,
    // name=null (blank keeps the default "CoreVideo Pro Camera" name).
    // v6 (master-vst-round2-spec §B2): the master rack persists — the full
    // mastering settings block (incl. B1 glue dynamics/multiband), both A/B
    // compare slots + which slot is active, and the operator's saved presets
    // (built-ins stay code-defined in MasteringPresetCatalog and are never
    // written here). Older files migrate with null blocks = keep the in-app
    // defaults (mastering off, both slots neutral, no user presets).
    // v7 (VST round-2 A2): VstInsertStates persists VST3 component-state
    // blobs (base64) keyed by insert selection name ("vst:<class>"). Older
    // files migrate with an empty map (no saved plugin state). Keying is per
    // SELECTION, not per slot: the isolated host runs ONE instance per
    // selection, so two chips naming the same plugin share one state by
    // construction. Not a secret-bearing field (plugin DSP settings).
    // v8 (ISO-record-spec §7, ISO-4): the operator's ISO recording selection
    // persists — the "Program + ISOs" master switch (IsoRecordingEnabled) and
    // the set of canonical ISO source ids (IsoRecordingSourceIds:
    // "zoom:<pid>"/"capture:<id>"). Older files migrate with enabled=false + an
    // empty set = program-only (byte-identical to the pre-ISO product). Not
    // secret-bearing (source ids are per-meeting handles, not credentials).
    // v9 (2026-08-10, follow-up to PR #397): the Zoom→program audio topology
    // persists — "programMix" (Zoom's own echo-cancelled mix rides the program
    // buses; the long-standing Z1 default) or "perGuestIso" (each guest's stem
    // routes through their own strip and zoom-mix leaves the program buses).
    // Older files migrate with the field absent = programMix, so every existing
    // profile behaves exactly as it did before the upgrade. Stored as a string,
    // not a bool: an unrecognized value falls back to programMix (see
    // ZoomAudioModePreference). Not secret-bearing.
    // Downgrade (verified, matches every prior bump): an older v8 build reading
    // this file ignores the unknown ZoomAudioMode member, does not migrate
    // (9 < 8 is false), and on its next save rewrites Version: 8 with the field
    // dropped. Returning to a v9 build then reads the field absent -> programMix.
    // That is the safe direction, so no downgrade guard is needed.
    // v10 (2026-08-14): per-guest ISO is now the product default. Existing
    // profiles migrate once from programMix so Zoom ISO sources automatically
    // reach MASTER + Program L/R through their own faders. The operator can
    // still explicitly select Zoom program mix after migration.
    // v11: startup-only Program buffer depth, default three frames.
    // v12: Multiview defaults to all ten Show Inputs. Older profiles carried the
    // obsolete eight-source wall default and are migrated once.
    // v13 (#535 slice 4a): per-source "on dropout" policy persists —
    // SourceDropoutPolicies, keyed by canonical source id (zoom:<pid> /
    // capture:<id>), value "hold" | "black". Absent key = default "hold", so
    // older files migrate with an empty map (byte-identical behavior). Not
    // secret-bearing.
    // v14 (#681): a global Zoom camera request ceiling. Absent/unknown means
    // 1080p, preserving the shipped behavior for existing installs.
    // v15 (#1070): RemovedCatalogSceneIds — the catalog scenes (intro, interview,
    // speaker-slides, panel, closing) the operator removed. They are re-seeded
    // from ProductionCatalog.Scenes on every launch, so the removal is kept by
    // id and applied after the custom scenes are restored. Absent = nothing
    // removed (byte-identical behavior for older files). Downgrade is safe: an
    // older build drops the field and the catalog scenes simply reappear.
    // v17 (#1196): scene names are metadata, including renamed catalog scenes.
    // v18 (owner ruling 2026-11-13): Show Inputs and the multiviewer hold 16. A saved
    // tile count of 10 was the old product maximum ("every input on the wall"), so it
    // moves once to the new maximum; any other saved count is kept.
    // v19 (graphics operate P1): the Studio graphics rail is expanded by default and
    // remembers its open/closed state and width. Absent = expanded at 380 (older files).
    // v20 (#1426 panelist tally): TallyEnabled (off), TallyShowName ("") and TallyKey (a DPAPI
    // secret field like the stream keys). Older files migrate with tally off and no key; nothing
    // else changes. Downgrade drops the three fields (tally simply stays off).
    // v21 (#1610 scene reorder): SceneOrder (the visible scene ids in the operator's rail order) and SceneHotkeys
    // (scene id -> Remote TD key, q..p). Older files have neither: the rail keeps its implicit order (catalog scenes,
    // then custom scenes in save order) and keys are handed out in that order, which is exactly what Remote TD showed
    // before, so nothing moves on upgrade. Downgrade drops both fields (the rail returns to the implicit order).
    public const int CurrentVersion = 21;

    private int _programBufferFrames = ProgramBufferPreference.DefaultFrames;
    public int ProgramBufferFrames
    {
        get => _programBufferFrames;
        set => _programBufferFrames = ProgramBufferPreference.Normalize(value);
    }

    public int Version { get; set; } = CurrentVersion;
    public string? FfmpegBinDirectory { get; set; }
    public bool StreamRtmpEnabled { get; set; } = true;
    /// <summary>NDI is its own output (v16), independent of Streaming.</summary>
    public bool NdiOutputEnabled { get; set; }
    /// <summary>Pre-v16 NDI-as-a-stream-destination tick. Read on load only so the
    /// migration can discard it; never written by the view model.</summary>
    [Obsolete("Superseded by NdiOutputEnabled (v16); read only for migration.")]
    public bool StreamNdiEnabled { get; set; }
    public bool StreamSrtEnabled { get; set; }
    public bool StreamHlsEnabled { get; set; }
    public string? StreamHlsPlaylistUrl { get; set; }
    public string? StreamRtmpProtocol { get; set; }
    public string? StreamRtmpServerUrl { get; set; }
    public string? StreamRtmpStreamKey { get; set; }
    public string? StreamNdiProgramName { get; set; }
    public string? StreamNdiGroupName { get; set; }
    // NDI graphics key (titler spec Phase 1). Additive, no version bump: a file
    // without these fields loads with the key off and the default name.
    public bool StreamNdiGraphicsKeyEnabled { get; set; }
    public string? StreamNdiGraphicsName { get; set; }
    public string? StreamSrtMode { get; set; }
    public string? StreamSrtHost { get; set; }
    public string? StreamSrtPort { get; set; }
    public string? StreamSrtLatencyMs { get; set; }
    public string? StreamSrtStreamId { get; set; }
    public string? StreamSrtKeyLength { get; set; }
    public string? StreamSrtPassphrase { get; set; }
    public string? CanvasResolution { get; set; }
    // #439: operator opted past the GPU-tier recommended canvas/tile ceiling.
    // Additive; absent = false. No version bump needed (absent deserializes to the default).
    public bool GpuTierLimitsOverride { get; set; }
    public string? CanvasFps { get; set; }
    // Opening a capture endpoint can affect multi-endpoint USB interfaces such
    // as GoXLR. Capture must therefore be an explicit operator action, not a
    // side effect of launching the application.
    public bool LocalAudioSourceEnabled { get; set; }
    public string? SelectedLocalAudioCaptureDeviceId { get; set; }
    public bool AudioMonitoringEnabled { get; set; }
    public string? SelectedAudioMonitorDeviceId { get; set; }
    public double AudioMonitorVolume { get; set; } = 0.75;
    public string? StreamRenderResolution { get; set; }
    public string? StreamRenderFps { get; set; }
    public string? StreamVideoCodec { get; set; }
    public double StreamTargetBitrateMbps { get; set; }
    public int StreamAudioBitrateKbps { get; set; } = 160;
    public string? StreamEncoderMode { get; set; }
    public string? StreamPlatformProfileId { get; set; }
    public double StreamKeyframeIntervalSeconds { get; set; } = 2;
    public string? StreamRateControl { get; set; }
    public string? StreamH264Profile { get; set; }
    public int StreamBFrames { get; set; } = 2;
    public bool StreamAllowEnhancedRtmp { get; set; }
    public string? RecordingRenderResolution { get; set; }
    public string? RecordingRenderFps { get; set; }
    public string? RecordingVideoCodec { get; set; }
    public double RecordingTargetBitrateMbps { get; set; }
    public int RecordingAudioBitrateKbps { get; set; } = 192;
    public string? RecordingTargetFolder { get; set; }
    public int RecordingWriteQueueDepth { get; set; } = 10;
    public string? RecordingFilenamePrefix { get; set; }
    public string? RecordingFormat { get; set; }
    public string? RecordingQuality { get; set; }
    public string? LowerThirdPosition { get; set; }
    public double LowerThirdBuildInMs { get; set; }
    public double LowerThirdBuildOutMs { get; set; }
    public CoreVideoPro.MediaCore.Models.LowerThirdAppearance? LowerThirdAppearance { get; set; }
    public Dictionary<string,CoreVideoPro.MediaCore.Models.LowerThirdAppearance> LowerThirdPresets { get; set; } = new();
    public string? BrandDefaultOverlayBehavior { get; set; }
    // Virtual camera (beta spec O1): operator intent survives restarts. Enabled
    // deliberately defaults to false — exposing the program feed system-wide is
    // an explicit operator action on a fresh profile, mirroring the local-audio
    // capture posture above.
    public bool VirtualCameraEnabled { get; set; }
    public bool VirtualCameraMirror { get; set; }
    public bool VirtualCameraFramerEnabled { get; set; }
    public string? VirtualCameraName { get; set; }
    public string? MultiviewLayoutMode { get; set; }
    public int MultiviewTileCount { get; set; } = ShowInputRosterService.MaxMultiviewBoxes;
    public bool MultiviewShowLabels { get; set; } = true;
    public bool MultiviewShowTally { get; set; } = true;
    public bool MultiviewShowMeters { get; set; } = true;
    public bool MultiviewShowClock { get; set; }
    // #1076: Graphics tab mode, "manage" (default) or "design"; a saved "playout" restores as manage. UI preference only.
    public string? GraphicsMode { get; set; }
    // Studio graphics rail (v19): null = expanded (true). Width null = 380, clamped to 300..560.
    public bool? ShowGraphicsRail { get; set; }
    public double? GraphicsRailWidth { get; set; }
    // W4 step key: Ctrl+Space steps through the rail's SHOW tiles (graphics.show.next). Additive, no version bump; absent = off.
    public bool GraphicsRailStepKeyEnabled { get; set; }
    // P1 Task 10 (#1166): the one-time conversion of enabled legacy overlay graphics into playlist rows ran.
    // Additive, no version bump (like StreamNdiGraphicsKeyEnabled): absent = false = run it once on next launch.
    public bool LegacyOverlaysMigrated { get; set; }
    // Comms "Private comms": the meeting mic is the silent virtual mic and the
    // operator speaks only through talkback. OFF by default (existing shows).
    public bool CommsPrivate { get; set; }
    public Dictionary<string, string> SceneBackgroundAssetIds { get; set; } = new(StringComparer.Ordinal);

    // Operator-overridden display names, keyed by canonical source id
    // (zoom:&lt;pid&gt; / capture:&lt;deviceId&gt; / media:&lt;assetId&gt;). When present, the
    // override replaces the derived Zoom/UVC/asset name everywhere the source is
    // labelled — most importantly the auto lower-thirds. Absent keys fall back to
    // the derived name. capture:/media: keys are stable across sessions; zoom:
    // keys are per-meeting (the SDK participant id changes), so those entries are
    // effectively session-scoped.
    public Dictionary<string, string> SourceDisplayNames { get; set; } = new(StringComparer.Ordinal);

    // Absent key uses metadata; empty value deliberately hides the second line.
    public Dictionary<string, string> SourceSecondaryLines { get; set; } = new(StringComparer.Ordinal);

    // #1425 "Use Mukana names on screen": registered Mukana names and locations sit under the typed Sources text above.
    // Additive, no version bump; absent = on. Only this switch is stored; Mukana values never are.
    public bool MukanaNamesEnabled { get; set; } = true;

    // v20 (#1426): the panelist tally page. Off by default; the show name is the first path
    // segment of tally.iamfatness.us/<show>/; the key is stored DPAPI-encrypted (SecretFieldNames).
    public bool TallyEnabled { get; set; }
    public string TallyShowName { get; set; } = "";
    public string? TallyKey { get; set; }

    // Settings > Remote (CVP Remote gateway link). Additive, no version bump: a file without these
    // fields loads with remote crew off and the default gateway. The show SECRET is deliberately
    // not here: it lives in its own DPAPI file (DpapiGatewaySecretStore, remote\gateway-secrets.json), never in
    // this file, even DPAPI-encrypted. Downgrade drops the three fields (the link stays off).
    public bool RemoteEnabled { get; set; }
    public string? RemoteGatewayUrl { get; set; }
    public string? RemoteShowId { get; set; }

    // Audio return buses ret-1..ret-4 (#1538, docs/reference/audio-returns.md). Additive, no version bump: null (an
    // older file) = four Program-minus returns with nothing excluded, at 0 dB, unmuted. Downgrade drops the field.
    // Not secret-bearing (strip ids are source handles).
    public List<AudioReturnPreference>? AudioReturns { get; set; }
    // Audio return device outputs (#1538 spec 6.2): the device each return bus plays into, by endpoint id. Additive,
    // no version bump: absent = no device chosen. On is never saved (an output is turned on in the show).
    public List<AudioReturnOutputPreference>? AudioReturnOutputs { get; set; }
    // The Zoom feed (#1538 phase 2): display name, return bus, Guest / Feed account. Additive, no version bump: absent =
    // "CoreVideo Pro", ret-1, Guest. The meeting link is never saved. Not secret-bearing (the feed account's tokens live
    // in their own DPAPI file, zoom-feed-account.json).
    public ZoomFeedPreference? ZoomFeed { get; set; }
    // The operator's routing of the "Zoom feed" A1 strip (zoom-feed), the same rule as ZoomShareAudioRouting: null = never
    // touched (the default Program sends are seeded); non-null (even empty) = the operator's routing stands.
    public List<PersistedAudioRoutingSend>? ZoomFeedRouting { get; set; }

    // #535 slice 4a: operator's per-source "on dropout" choice ("hold" |
    // "black"), keyed by the same canonical source id as SourceDisplayNames.
    // Absent key = default "hold". Not secret-bearing.
    public Dictionary<string, string> SourceDropoutPolicies { get; set; } = new(StringComparer.Ordinal);

    // VST round-2 A2: persisted VST3 component states. Key = insert selection
    // name (e.g. "vst:Curves AQ Stereo"), value = base64 IComponent state.
    // Captured on a debounce after param/editor activity; restored at startup
    // by pushing every entry to the core (which re-injects after host
    // respawns too).
    public Dictionary<string, string> VstInsertStates { get; set; } = new(StringComparer.OrdinalIgnoreCase);

    // v8 (ISO-4, spec §7): the "Program only" ↔ "Program + ISOs" master switch.
    // Default false = program-only. Not secret-bearing.
    public bool IsoRecordingEnabled { get; set; }

    // v8 (ISO-4): the operator's per-source ISO selection — canonical scheme-qualified
    // source ids ("zoom:<pid>" / "capture:<id>"). zoom: ids are per-meeting handles;
    // capture: ids are stable across sessions. Not secret-bearing.
    public List<string> IsoRecordingSourceIds { get; set; } = [];

    // v10: the operator's Zoom→program audio topology. Null/absent/unrecognized =
    // "perGuestIso". Read and written ONLY through ZoomAudioModePreference so the
    // wire strings are spelled in exactly one place.
    public string? ZoomAudioMode { get; set; } = ZoomAudioModePreference.PerGuestIsoValue;

    // #1460 review: the operator's routing of the "Zoom screen share" A1 strip
    // (zoom-share-audio). Null/absent = the operator never touched that row, so the default
    // Program sends are seeded (perGuestIso). Non-null (even empty) = the operator's routing
    // stands: nothing re-seeds it, and it is restored onto the row on the next launch.
    public List<PersistedAudioRoutingSend>? ZoomShareAudioRouting { get; set; }

    public string? ZoomCameraMaxResolution { get; set; } = ZoomCameraResolutionPreference.Default;
    public int ZoomCameraMaxFps { get; set; } = ZoomCameraFrameRatePreference.Default;

    // Bars & tone (#1429): the tone level, -20 dBFS (default) or -18 dBFS (EBU). Any other
    // stored value reads back as -20 (BuiltInSources.NormalizeToneLevel).
    public double BarsToneLevelDbfs { get; set; } = BuiltInSources.DefaultToneLevelDbfs;

    // Custom scenes (scenes redesign S2): previously scenes lived only in
    // process memory and died with the app. Persisted on scene lifecycle ops
    // (new/save/update/remove/duplicate) — not on every canvas drag; unsaved
    // canvas edits are committed by "Update scene", matching the save model.
    // Zoom participant ids inside routes are per-meeting and go stale across
    // sessions; show-input-slot assignments (the primary path) survive.
    public List<PersistedScene> CustomScenes { get; set; } = [];
    // #1070 (v15): catalog scene ids the operator removed; see SceneCatalogPolicy.
    public List<string> RemovedCatalogSceneIds { get; set; } = [];
    public Dictionary<string, string> SceneNames { get; set; } = new(StringComparer.Ordinal);
    // #1610 (v21): the rail order by scene id, and each scene's Remote TD hotkey (bound to the scene, not its place).
    // Null = a file saved before #1610 (see SceneOrderPolicy.Apply / Hotkeys).
    public List<string>? SceneOrder { get; set; }
    public Dictionary<string, string>? SceneHotkeys { get; set; }
    public Dictionary<string, ColorGrade> SourceGrades { get; set; } = new(StringComparer.Ordinal);
    public Dictionary<string, GradeScopeRoi> ScopeRegions { get; set; } = new(StringComparer.Ordinal);

    // Master rack (v6, master-vst-round2-spec §B2). Null blocks = an older
    // file or a fresh profile — the in-app defaults apply and nothing syncs
    // to the core beyond what the operator had before the bump.
    public PersistedMasteringSettings? MasteringCurrent { get; set; }
    public PersistedMasteringSettings? MasteringCompareA { get; set; }
    public PersistedMasteringSettings? MasteringCompareB { get; set; }
    public string MasteringCompareSlot { get; set; } = "A";
    public List<PersistedMasteringPreset> MasteringUserPresets { get; set; } = [];
}

/// <summary>
/// One complete mastering-processor state at rest (mirrors
/// <c>MasteringSettings</c>; defaults are the neutral in-app values so absent
/// JSON fields deserialize to the documented pre-B2 behavior).
/// </summary>
public sealed class PersistedMasteringSettings
{
    public bool Enabled { get; set; }
    public int TargetIndex { get; set; }
    public double GlueAmount { get; set; }
    public double CeilingDbfs { get; set; } = -1.3;
    public double MaxRideDb { get; set; }
    public double InputGainDb { get; set; }
    public double HighPassHz { get; set; }
    public double LowPassHz { get; set; }
    public double LowShelfDb { get; set; }
    public double PresenceDb { get; set; }
    public double HighShelfDb { get; set; }
    public double StereoWidth { get; set; } = 1.0;
    public bool LimiterEnabled { get; set; } = true;
    public double GlueRatio { get; set; } = 2.0;
    public double GlueAttackMs { get; set; } = 30.0;
    public double GlueReleaseMs { get; set; } = 250.0;
    public double GlueMakeupDb { get; set; }
    public bool GlueMultiband { get; set; }
    public double GlueBandLowDb { get; set; }
    public double GlueBandMidDb { get; set; }
    public double GlueBandHighDb { get; set; }
}

public sealed class PersistedMasteringPreset
{
    public string Id { get; set; } = string.Empty;
    public string Name { get; set; } = string.Empty;
    public PersistedMasteringSettings Settings { get; set; } = new();
}

public sealed class PersistedScene
{
    public string Id { get; set; } = string.Empty;
    public string Name { get; set; } = string.Empty;
    public string Layout { get; set; } = string.Empty;
    public PersistedDynamicGallerySettings? DynamicGallery { get; set; }
    public List<PersistedSceneRoute> Routes { get; set; } = [];
}

public sealed class PersistedDynamicGallerySettings
{
    public NormalizedCanvasRect WallRect { get; set; } = new() { X = 0, Y = 0, Width = 1, Height = 1 };
    public int WallOrder { get; set; }
    public double WallOpacity { get; set; } = 1;
    public bool WallVisible { get; set; } = true;
    public bool WallLocked { get; set; }
    public bool TransparentBackground { get; set; }

    public string BackgroundColor { get; set; } = "#000000";
    public string BackgroundSourceId { get; set; } = string.Empty;
    public Dictionary<string, TilesMemberOverride> Overrides { get; set; } = new(StringComparer.Ordinal);
    public List<string?> ManualSlots { get; set; } = [];
    public List<string> ExcludedSourceIds { get; set; } = [];
    public List<string> OmittedSourceIds { get; set; } = [];
    public string? BoundMeetingId { get; set; }
    public bool AutoFill { get; set; } = true;
    public string? MembershipMode { get; set; }
    public int MaxTiles { get; set; } = 16;
    public List<PinnedPerson>? PinnedPeople { get; set; }
    public string TileAspect { get; set; } = "16:9";
    public double CustomAspectRatio { get; set; } = 16.0 / 9.0;
    public double GutterPercent { get; set; } = 0.741;
    public double MarginPercent { get; set; } = 0.741;
    public string BorderShape { get; set; } = "square";
    public string BorderColor { get; set; } = "#000000";
    public double BorderThickness { get; set; }
    public double CornerRadius { get; set; } = 16;
    public string GlowColor { get; set; } = "#FFFFFF";
    public double GlowSize { get; set; }
    public double GlowIntensity { get; set; } = 100;
    public double GlowSoftness { get; set; }
    public bool AnimateLayout { get; set; }
    public int AnimationDurationMs { get; set; } = 350;
    public bool NameEachTile { get; set; }
}

/// <summary>One routed crosspoint of a persisted audio routing row: the bus and its send gain.</summary>
public sealed class PersistedAudioRoutingSend
{
    public string BusId { get; set; } = string.Empty;
    public double GainDb { get; set; }
}

public sealed class PersistedSceneRoute
{
    public CoreVideoPro.WinUI.Models.SceneGraphic? Graphic { get; set; }
    public bool WorkspaceAuthored { get; set; }
    public string DisplayName { get; set; } = string.Empty;
    public bool Visible { get; set; } = true;
    public bool EditorLocked { get; set; }

    public string Id { get; set; } = string.Empty;
    public string Mode { get; set; } = "fixed";      // wire strings (SceneRoutingService)
    public string AudioRole { get; set; } = "mix";
    public string? ParticipantId { get; set; }
    public string? CaptureDeviceId { get; set; }
    public int? ShowInputSlotNumber { get; set; }
    public string? ProductionRoleId { get; set; }
    public double? RectX { get; set; }
    public double? RectY { get; set; }
    public double? RectWidth { get; set; }
    public double? RectHeight { get; set; }
    public string FitMode { get; set; } = "fill";
    // #1383: absent in older files (false): their fit was chosen before the rule existed.
    public bool FitModeExplicit { get; set; }
    public string BorderStyle { get; set; } = "accent";
    public string BorderColor { get; set; } = "#44C1A1";
    public double BorderThickness { get; set; } = 2;
    public double SourceScale { get; set; } = 1;
    public double SourceOffsetX { get; set; }
    public double SourceOffsetY { get; set; }
    public double Opacity { get; set; } = 1;
    public int ZIndex { get; set; }
}

public interface IProductionOutputPreferencesStore
{
    void Save(ProductionOutputPreferences preferences);

    ProductionOutputPreferences? Load();
}

public static class ProductionOutputPreferencesSerializer
{
    private static readonly JsonSerializerOptions Options = new()
    {
        WriteIndented = true
    };

    public static string Serialize(ProductionOutputPreferences preferences) =>
        JsonSerializer.Serialize(preferences, Options);

    /// <summary>
    /// Runs the secret-bearing fields (RTMP stream key, SRT passphrase and Stream ID)
    /// through <paramref name="protect"/> at the JSON level so the caller's
    /// in-memory preferences object stays plaintext and every other field stays
    /// human-readable on disk (beta spec S4: field-level, not whole-file).
    /// </summary>
    public static string ProtectSecretFields(string json, Func<string, string> protect)
    {
        var node = System.Text.Json.Nodes.JsonNode.Parse(json);
        if (node is null)
        {
            return json;
        }

        foreach (var field in SecretFieldNames)
        {
            if (node[field]?.GetValue<string?>() is { Length: > 0 } value)
            {
                node[field] = protect(value);
            }
        }

        return node.ToJsonString(Options);
    }

    public static readonly string[] SecretFieldNames =
    [
        nameof(ProductionOutputPreferences.StreamRtmpStreamKey),
        nameof(ProductionOutputPreferences.StreamSrtPassphrase),
        nameof(ProductionOutputPreferences.StreamSrtStreamId),
        nameof(ProductionOutputPreferences.TallyKey)
    ];

    public static ProductionOutputPreferences? Deserialize(string? json) =>
        Deserialize(json, out _);

    public static ProductionOutputPreferences? Deserialize(string? json, out bool migratedFromOlderVersion)
    {
        migratedFromOlderVersion = false;
        if (string.IsNullOrWhiteSpace(json))
        {
            return null;
        }

        try
        {
            var preferences = JsonSerializer.Deserialize<ProductionOutputPreferences>(json, Options);
            if (preferences is null)
            {
                return null;
            }

            // Versions 1-2 defaulted local capture to enabled and selected the
            // first discovered endpoint automatically. Treat that legacy state
            // as implicit, not consent to seize the device on every launch.
            // (Pinned to < 3: the v4 secrets / v5 vcam / v6 mastering / v7 VST
            // state bumps must not re-run it. Those fields need no explicit
            // migration — absent fields deserialize to the documented defaults:
            // vcam off/unmirrored/default name; mastering blocks null = in-app
            // defaults, no user presets; VstInsertStates empty = no saved state.)
            if (preferences.Version < 3)
            {
                preferences.LocalAudioSourceEnabled = false;
            }

            if (preferences.Version < 10)
            {
                // Product-default migration: old profiles wrote programMix even
                // when the operator never made a topology choice. Move them once
                // to independently routed ISO stems; a later explicit switch back
                // to programMix persists at v10 and is not touched again.
                preferences.ZoomAudioMode = ZoomAudioModePreference.PerGuestIsoValue;
            }

            if (preferences.Version < 12 && preferences.MultiviewTileCount == 8)
            {
                preferences.MultiviewTileCount = 10;
            }

            if (preferences.Version < 16)
            {
                // v16: NDI left the stream destinations. A ticked stream-NDI is
                // deliberately NOT carried over (it would start emitting NDI the
                // operator never switched on); the program name is kept.
#pragma warning disable CS0618
                preferences.StreamNdiEnabled = false;
#pragma warning restore CS0618
                preferences.NdiOutputEnabled = false;
            }

            if (preferences.Version < 18 && preferences.MultiviewTileCount == 10)
            {
                preferences.MultiviewTileCount = ShowInputRosterService.MaxMultiviewBoxes;
            }

            if (preferences.Version < 19)
            {
                // v19: the graphics rail is expanded by default. Older files carry no rail
                // fields, so they resolve to expanded at the default width.
                preferences.ShowGraphicsRail ??= true;
                preferences.GraphicsRailWidth = GraphicsRailLayout.ClampWidth(preferences.GraphicsRailWidth);
            }

            if (preferences.Version < ProductionOutputPreferences.CurrentVersion)
            {
                preferences.Version = ProductionOutputPreferences.CurrentVersion;
                migratedFromOlderVersion = true;
            }

            return preferences;
        }
        catch (JsonException)
        {
            return null;
        }
    }
}

public enum ProductionPreferencesLoadStatus { Loaded, Missing, Corrupt, Unreadable, Recovered }

public sealed record ProductionPreferencesLoadResult(
    ProductionPreferencesLoadStatus Status, ProductionOutputPreferences? Preferences,
    ProductionPreferencesLoadStatus? PrimaryFailure = null);

public sealed class FileProductionOutputPreferencesStore : IProductionOutputPreferencesStore
{
    public const string DefaultFileName = "production-output-preferences.json";

    private readonly AtomicJsonFile _file;
    private readonly Func<string, string>? _protectSecret;
    private readonly Func<string, string>? _unprotectSecret;

    /// <param name="protectSecret">Optional at-rest encryption for the secret
    /// fields (RTMP stream key, SRT passphrase and Stream ID); e.g. DPAPI via
    /// <c>DpapiSecretProtector.Protect</c>. Null keeps plaintext (tests).</param>
    /// <param name="unprotectSecret">Counterpart decryptor; must pass plaintext
    /// (unprefixed) values through unchanged so legacy files keep loading.</param>
    public FileProductionOutputPreferencesStore(
        string folderPath,
        string? fileName = null,
        Func<string, string>? protectSecret = null,
        Func<string, string>? unprotectSecret = null)
    {
        _file = new AtomicJsonFile(Path.Combine(folderPath, fileName ?? DefaultFileName));
        _protectSecret = protectSecret;
        _unprotectSecret = unprotectSecret;
    }

    internal FileProductionOutputPreferencesStore(string folderPath, Action<string> beforeReplace,
        Func<string, string>? protectSecret = null, Func<string, string>? unprotectSecret = null)
    {
        _file = new AtomicJsonFile(Path.Combine(folderPath, DefaultFileName), beforeReplace);
        _protectSecret = protectSecret;
        _unprotectSecret = unprotectSecret;
    }

    /// <summary>The preferences file (the pre-1.3.0 upgrade backup copies it, programme final review I2).</summary>
    public string FilePath => _file.Path;

    public void Save(ProductionOutputPreferences preferences) => _file.Locked(() =>
    {
        SaveLocked(preferences);
        return true;
    });

    private string Protect(string json) => _protectSecret is null ? json :
        ProductionOutputPreferencesSerializer.ProtectSecretFields(json, _protectSecret);

    private void SaveLocked(ProductionOutputPreferences preferences)
    {
        // Serialize/protect before touching either durable file. Reject non-finite
        // values or encryption failures without disturbing the existing show.
        var json = Protect(ProductionOutputPreferencesSerializer.Serialize(preferences));
        var previous = Read(_file.Path, out var previousJson, out _);
        if (previous.Status == ProductionPreferencesLoadStatus.Unreadable)
            throw new IOException("The existing production preferences could not be read; save cancelled.");
        _file.Write(json, previous.Preferences is null ? null : Protect(previousJson!));
    }

    public ProductionOutputPreferences? Load() => LoadWithResult().Preferences;

    public ProductionPreferencesLoadResult LoadWithResult() => _file.Locked(() =>
    {
        var result = Read(_file.Path, out _, out var migrated);
        if (result.Preferences is null)
        {
            var backup = Read(_file.BackupPath, out _, out migrated);
            if (backup.Preferences is not null)
                result = new(ProductionPreferencesLoadStatus.Recovered, backup.Preferences, result.Status);
            else
            {
                // Missing both files is normal first launch. All other failures
                // are logged for operators/support instead of silently disappearing.
                if (result.Status == ProductionPreferencesLoadStatus.Missing &&
                    backup.Status != ProductionPreferencesLoadStatus.Missing)
                    result = backup;
                if (result.Status != ProductionPreferencesLoadStatus.Missing)
                    LaunchLog.Write($"prefs: load failed ({result.Status}); no usable backup; defaults will be used");
                return result;
            }
        }

        var preferences = result.Preferences!;
        var hadPlaintextSecret = false;
        if (_unprotectSecret is not null)
        {
            preferences.StreamRtmpStreamKey = UnprotectField(nameof(preferences.StreamRtmpStreamKey),
                preferences.StreamRtmpStreamKey, ref hadPlaintextSecret);
            preferences.StreamSrtPassphrase = UnprotectField(nameof(preferences.StreamSrtPassphrase),
                preferences.StreamSrtPassphrase, ref hadPlaintextSecret);
            preferences.StreamSrtStreamId = UnprotectField(nameof(preferences.StreamSrtStreamId),
                preferences.StreamSrtStreamId, ref hadPlaintextSecret);
            preferences.TallyKey = UnprotectField(nameof(preferences.TallyKey),
                preferences.TallyKey, ref hadPlaintextSecret);
        }

        if (result.Status == ProductionPreferencesLoadStatus.Recovered)
            LaunchLog.Write($"prefs: recovered production preferences from backup (primary {result.PrimaryFailure})");

        // Recovery does not replace an unreadable primary: it may be a transient
        // sharing/permissions problem. A corrupt/missing primary can be repaired.
        if ((result.Status == ProductionPreferencesLoadStatus.Recovered &&
             result.PrimaryFailure != ProductionPreferencesLoadStatus.Unreadable) ||
            (result.Status == ProductionPreferencesLoadStatus.Loaded &&
             (migrated || (_protectSecret is not null && hadPlaintextSecret))))
        {
            try { SaveLocked(preferences); }
            catch (Exception ex)
            {
                LaunchLog.Write($"prefs: durable re-save failed (keeping loaded preferences): {ex.GetType().Name}");
            }
        }
        return result;
    });

    private static ProductionPreferencesLoadResult Read(string path, out string? json, out bool migrated)
    {
        json = null;
        migrated = false;
        try
        {
            json = File.ReadAllText(path);
            var preferences = ProductionOutputPreferencesSerializer.Deserialize(json, out migrated);
            return new(preferences is null ? ProductionPreferencesLoadStatus.Corrupt :
                ProductionPreferencesLoadStatus.Loaded, preferences);
        }
        catch (FileNotFoundException) { return new(ProductionPreferencesLoadStatus.Missing, null); }
        catch (DirectoryNotFoundException) { return new(ProductionPreferencesLoadStatus.Missing, null); }
        catch (IOException) { return new(ProductionPreferencesLoadStatus.Unreadable, null); }
        catch (UnauthorizedAccessException) { return new(ProductionPreferencesLoadStatus.Unreadable, null); }
    }

    private string? UnprotectField(string fieldName, string? stored, ref bool hadPlaintextSecret)
    {
        if (string.IsNullOrEmpty(stored))
        {
            return stored;
        }

        try
        {
            var value = _unprotectSecret!(stored);
            // Pass-through of a non-empty value means it sat plaintext at rest.
            hadPlaintextSecret |= string.Equals(value, stored, StringComparison.Ordinal);
            return value;
        }
        catch (Exception ex)
        {
            // A blob that cannot be decrypted (e.g. the file was copied from a
            // different Windows user) is unusable — drop the single field LOUDLY
            // rather than failing the whole preferences load.
            LaunchLog.Write($"prefs: could not decrypt {fieldName}; the value must be re-entered: {ex.Message}");
            return null;
        }
    }
}

/// <summary>Studio graphics rail width rules (graphics operate P1).</summary>
public static class GraphicsRailLayout
{
    public const double DefaultWidth = 380, MinWidth = 300, MaxWidth = 560;

    /// <summary>Null or non-finite means the default; otherwise clamped to 300..560.</summary>
    public static double ClampWidth(double? width) =>
        width is { } value && double.IsFinite(value)
            ? Math.Clamp(value, MinWidth, MaxWidth)
            : DefaultWidth;

    /// <summary>Picture-tile columns for a rail content width: two at 300 px, three from about 560 px (168 px per tile slot incl. the 8 px gap).</summary>
    public static int TileColumns(double contentWidth) => Math.Clamp((int)((contentWidth + 8) / 168), 2, 3);
}

public sealed class InMemoryProductionOutputPreferencesStore : IProductionOutputPreferencesStore
{
    private ProductionOutputPreferences? _preferences;

    public void Save(ProductionOutputPreferences preferences) => _preferences = preferences;

    public ProductionOutputPreferences? Load() => _preferences;
}
