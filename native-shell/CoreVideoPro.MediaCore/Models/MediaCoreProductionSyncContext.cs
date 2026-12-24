namespace CoreVideoPro.MediaCore.Models;

/// <summary>#764: <paramref name="AudioRole"/> is the shell's route audio role (mix / isolated /
/// audience). It is NOT serialized to the core, which never read it; the shell applies it itself
/// (SceneRoutingService derives the isolated-audio participants from it).</summary>
public sealed record MediaCoreSceneRouteWire(
    string RouteId,
    string Mode,
    string AudioRole,
    string? ParticipantId,
    double? RectX = null,
    double? RectY = null,
    double? RectWidth = null,
    double? RectHeight = null,
    int? ZIndex = null,
    string? CaptureDeviceId = null,
    string? FitMode = null,
    string? BorderStyle = null,
    string? BorderColor = null,
    double? BorderThickness = null,
    double? SourceScale = null,
    double? SourceOffsetX = null,
    double? SourceOffsetY = null,
    double? Opacity = null,
    MediaCoreColorGradeWire? ColorGrade = null,
    string? MediaAssetId = null,
    string? MediaAssetName = null,
    string? MediaAssetKind = null,
    string? MediaAssetPath = null,
    // Operator "loop" for a routed asset (shell: MediaRoutePlaybackService.IsLoopingAsset).
    // Without it a looping route asset plays once and freezes on its last frame.
    //
    // #535 slice 3b: MediaPlaybackKey / MediaAssetPlaying are GONE. The core owns a media
    // source's play state (cued/live/paused/ended) and decides it at command time from which
    // bus the route is on; a shell-asserted key or playing flag could only fight that
    // decision. The route carries the ASSET and its loop flag, nothing about transport.
    bool MediaAssetLoop = false,
    string? PersonId = null, bool WorkspaceAuthored = false,
    // Remote protocol v0 (section 4): ease this route's scale/offset change over this many ms (0..3000) when the
    // next scene graph changes them. Sent only when set; a core that does not read it applies the change at once.
    int? FramingGlideMs = null);

/// <summary>
/// One ordered multiview tile source for <c>set-multiview-layout</c>. <paramref name="Kind"/> is
/// "zoom" | "capture" | "media"; the matching id field carries the source identity.
/// </summary>
public sealed record MediaCoreMultiviewSourceWire(
    string SourceId,
    string Kind,
    int Slot,
    string Label,
    string? ParticipantId = null,
    string? CaptureDeviceId = null,
    string? MediaAssetId = null);

/// <summary>
/// Full multiview layout carried on the frequent <c>zoom-media-spine-sync</c> channel so the
/// core-composited GPU multiview receives the roster continuously (the user-action-triggered
/// production sync only sends it on scene publishes). Same per-source shape as
/// <c>set-multiview-layout</c>.
/// </summary>
public sealed record MediaCoreMultiviewLayout(
    int CanvasWidth,
    int CanvasHeight,
    int Cols,
    int Rows,
    IReadOnlyList<MediaCoreMultiviewSourceWire> Sources);

/// <summary>
/// T1 core wall: the "tiles" node carried on load-scene-graph/set-preview-scene for a
/// CoreVideo Tiles (dynamic-gallery) scene. Mirrors <c>TilesLayerPayload</c>
/// Wall membership, style, instance bounds and opacity. Rect uses w/h on the
/// native wire; ordinary source routes use width/height. The media core owns layout.
/// </summary>
public sealed record MediaCoreTilesLayerWire(
    string LayerId,
    int Order,
    IReadOnlyList<string> Members,
    string TileAspect,
    double CustomAspectRatio,
    double GutterPercent,
    double MarginPercent,
    string BackgroundColor,
    string BorderShape = "square", string BorderColor = "#000000", double BorderThickness = 0,
    double CornerRadius = 16, string GlowColor = "#FFFFFF", double GlowSize = 0,
    double GlowIntensity = 100, double GlowSoftness = 0, bool AnimateLayout = false, int AnimationDurationMs = 350, string FillMode = "auto",
    string BackgroundSourceId = "", IReadOnlyDictionary<string, MediaCoreTilesOverrideWire>? Overrides = null, MediaCoreTilesRectWire? Rect = null, double Opacity = 1, bool TransparentBackground = false,
    bool NameEachTile = false);

public sealed record MediaCoreTilesRectWire(double X, double Y, double Width, double Height);
public sealed record MediaCoreTilesOverrideWire(MediaCoreTilesRectWire? Rect, double CropLeftPercent, double CropRightPercent, int? Z);

public sealed record MediaCoreSceneBackgroundWire(
    string MediaAssetId,
    string MediaAssetName,
    string MediaAssetKind,
    string MediaAssetPath,
    bool Playing = true);

public sealed record MediaCoreParticipantWire(
    string Id,
    string Name,
    string Role,
    string BreakoutRoomId,
    string BreakoutRoomName,
    bool IsActiveSpeaker,
    bool IsMuted,
    bool IsScreenSharing,
    string Health);

public sealed record MediaCoreGraphicWire(
    string Id,
    string Text,
    string Position,
    bool Enabled,
    string Kind = "graphic");

public sealed record MediaCoreLowerThirdKeyWire(
    string SourceId,
    string SourceName,
    string Title,
    string Org,
    string Position,
    string Phase,
    bool Enabled,
    int BuildInMs = 250,
    int BuildOutMs = 200);

public sealed record MediaCoreAudioMixChannelWire(
    string ParticipantId,
    bool Muted,
    bool NoiseSuppression,
    double? ManualGainDb,
    double Pan = 0,
    bool Solo = false,
    IReadOnlyList<string>? PluginInserts = null,
    // C5b: per-insert parameter overrides {insertName -> {param -> value}};
    // null/missing = core defaults.
    IReadOnlyDictionary<string, Dictionary<string, double>>? InsertSettings = null);

/// <summary>One routed crosspoint in the audio routing gain matrix.</summary>
public sealed record MediaCoreAudioRouteWire(string SourceId, string BusId, bool Enabled, double GainDb);

/// <summary>One routed crosspoint in the audio routing gain matrix.</summary>
public sealed record MediaCoreAudioRoutingSendWire(
    string SourceId,
    string BusId,
    double GainDb,
    IReadOnlyList<string>? BusPluginInserts = null);

/// <summary>
/// Bus OUTPUT routing (mixer topology): an aux/custom bus's mix summed into a
/// fixed program bus (master/pgm-l/pgm-r/stream/mon), like a subgroup feeding
/// the master on a real desk.
/// </summary>
public sealed record MediaCoreAudioBusSendWire(
    string FromBusId,
    string ToBusId,
    double GainDb);

/// <summary>
/// One audio return bus (#1538, docs/reference/audio-returns.md): <c>ret-1..ret-4</c>, mode <c>program-minus</c>
/// (Program minus the excluded strips) or <c>manual</c> (its own crosspoints), level (dB) and mute.
/// </summary>
public sealed record MediaCoreAudioReturnWire(
    string BusId,
    string Mode,
    IReadOnlyList<string> Exclude,
    double LevelDb,
    bool Muted);

/// <summary>An audio return device output (#1538 spec 6.2): the return bus, the device and on/off.</summary>
public sealed record MediaCoreAudioReturnOutputWire(
    string BusId,
    string DeviceId,
    string DeviceName,
    bool Enabled);

public sealed record MediaCoreCaptureAudioSourceWire(
    string CaptureDeviceId,
    string? AudioDeviceId,
    string? AudioDeviceName,
    int AudioSyncOffsetMs,
    string AudioSourceKind = "none",
    string? NativeAudioDeviceId = null,
    string? AudioDriverName = null,
    bool Embedded = false);

public sealed record MediaCoreAudioMonitorWire(
    bool Enabled,
    string? DeviceId,
    string? DeviceName,
    double Volume);

public sealed record MediaCoreColorGradeWire(
    string Lut,
    int Exposure,
    int Contrast,
    int Saturation,
    int Temperature,
    AdvancedGradeDocument? Advanced = null,
    bool ScopesEnabled = false,
    bool ScopesOriginal = false,
    int HistogramMode = 1,
    int WaveformMode = 1,
    bool CompareOriginal = false,
    int ScopeView = 0,
    GradeScopeRoi? ScopeRoi = null,
    LowerThirdPreview? LowerThirdPreview = null);

// #535 slice 4a: set-source-policy wire fields, verbatim. DropoutPolicy is
// "hold" | "black", or null for a NAME-ONLY entry (round 2, final review: a
// policy is Zoom-only this slice — a capture:/media: id must never carry one,
// or the core's correct "only zoom:<pid> sources take a dropout policy"
// refusal fires on every sync and permanently degrades programFrame.health).
// DropoutPolicy and DisplayName are BOTH omitted from the command when null.
public sealed record MediaCoreSourcePolicyWire(string SourceId, string? DropoutPolicy, string? DisplayName);

/// <summary>The brand-kit fields the core applies. <paramref name="LogoAssetPath"/> is not part of
/// set-brand-kit; it rides the lower-third overlay command when the look shows a logo.</summary>
public sealed record MediaCoreBrandKitWire(
    string Name,
    string? LogoAssetPath,
    string BrandColor,
    string AccentColor,
    string BackgroundColor,
    string FontFamily,
    LowerThirdAppearance? LowerThirdAppearance = null);

public sealed record MediaCoreRecordingTargetsWire(
    string TargetFolder,
    string FilenamePrefix,
    string Format,
    string Quality,
    IReadOnlyList<string> IsoParticipantIds,
    // Canonical scheme-qualified ISO selection (`zoom:<pid>` / `capture:<id>`). The core
    // prefers this over IsoParticipantIds (the legacy bare-id list, kept for back-compat).
    IReadOnlyList<string>? IsoSourceIds = null,
    int WriteQueueDepth = 10);

public sealed record MediaCoreStreamDestinationWire(
    string Id,
    string Label,
    string? Protocol = null,
    string? Url = null,
    string? StreamKey = null,
    string? Mode = null,
    string? Host = null,
    int? Port = null,
    int? LatencyMs = null,
    int? LatencyUs = null,
    string? Passphrase = null,
    int? KeyLength = null,
    string? StreamId = null,
    string? NdiName = null,
    string? NdiGroup = null,
    string? FfmpegBinDirectory = null,
    int? Fps = null,
    double? TargetBitrateMbps = null,
    int? AudioBitrateKbps = null,
    string? VideoCodec = null,
    string? EncoderMode = null,
    double? KeyframeIntervalSeconds = null,
    string? RateControl = null,
    string? H264Profile = null,
    int? BFrames = null,
    bool? AllowEnhancedRtmp = null);

public sealed record MediaCoreSrtIngestSourceWire(
    string Id,
    string DeviceId,
    string Name,
    string Mode,
    string Host,
    int Port,
    int LatencyMs,
    string? StreamId = null,
    string? Passphrase = null);

public sealed record MediaCoreRtmpIngestSourceWire(
    string Id,
    string DeviceId,
    string Name,
    string Url);

public sealed record MediaCoreOutputProfileWire(
    string ProfileId,
    string Resolution,
    int Width,
    int Height,
    int Fps,
    double TargetBitrateMbps,
    string Codec = "h264",
    int AudioBitrateKbps = 160);

public sealed record GraphicsLayoutCue(string InstanceId, long CueRevision);

public sealed record GraphicsLayoutTakeGuard(
    string CoreEpoch, string SceneId, long PreviewRevision, bool KeepProgramScene,
    bool PlayOutOthers, IReadOnlyList<GraphicsLayoutCue> Cues);

public sealed record GraphicsLayoutTakeRequest(string OperationId, GraphicsLayoutTakeGuard Guard);

public sealed record GraphicsLayoutTakeReceipt(string OperationId, string Disposition, string Reason);


/// <summary>
/// A render-clock transition requested by a Take. This is intentionally present only on
/// the one production sync that performs the Take; ordinary state reconciliation must not
/// restart an effect.
/// </summary>
public sealed record MediaCoreTakeTransitionWire(
    string OperationId,
    long Revision,
    string Mode,
    int DurationMs = 300,
    string Direction = "left-to-right",
    string DipColor = "#000000",
    GraphicsLayoutTakeGuard? GraphicsLayout = null);

/// <summary>
/// Production inputs for building a media-core-sync command batch.
/// Mirrors the React <c>buildNativeMediaCoreCommands</c> production state slice.
/// </summary>
public sealed record MediaCoreProductionSyncContext
{
    public NativeDirectorPolicy DirectorPolicy { get; init; } = new();
    public MediaCoreTakeTransitionWire? TakeTransition { get; init; }
    public required string ActiveSceneId { get; init; }
    public IReadOnlyList<MediaCoreSceneRouteWire> SceneRoutes { get; init; } = [];
    public MediaCoreSceneBackgroundWire? SceneBackground { get; init; }
    /// <summary>T1 core wall membership for the PROGRAM scene; null when it isn't a gallery scene.</summary>
    public MediaCoreTilesLayerWire? TilesLayer { get; init; }

    /// <summary>
    /// The PREVIEW scene graph (routes + background + grade), synced via set-preview-scene so the
    /// core composites it into its own preview shared texture. Null/single-route previews leave
    /// the operator preview on the cheap single-source path (the core skips the extra composite).
    /// </summary>
    public string? PreviewSceneId { get; init; }
    public IReadOnlyList<MediaCoreSceneRouteWire> PreviewSceneRoutes { get; init; } = [];
    public MediaCoreSceneBackgroundWire? PreviewSceneBackground { get; init; }
    public MediaCoreColorGradeWire? PreviewColorGrade { get; init; }
    /// <summary>T1 core wall membership for the PREVIEW scene; null when it isn't a gallery scene.</summary>
    public MediaCoreTilesLayerWire? PreviewTilesLayer { get; init; }

    /// <summary>
    /// Ordered Show Input roster that drives the core-composited GPU multiview (set-multiview-layout).
    /// Empty clears the layout (turns the second composite pass off).
    /// </summary>
    public IReadOnlyList<MediaCoreMultiviewSourceWire> MultiviewSources { get; init; } = [];
    public int MultiviewCanvasWidth { get; init; }
    public int MultiviewCanvasHeight { get; init; }
    public int MultiviewColumns { get; init; }
    public int MultiviewRows { get; init; }
    public IReadOnlyList<MediaCoreParticipantWire> Participants { get; init; } = [];
    public bool Recording { get; init; }
    public bool Streaming { get; init; }
    /// <summary>NDI output is independent of Stream and Record; true sends <see cref="NdiDestinations"/>.</summary>
    public bool NdiOutput { get; init; }
    public IReadOnlyList<string> NdiDestinations { get; init; } = [];
    public IReadOnlyList<string> StreamDestinations { get; init; } = ["rtmp"];
    public IReadOnlyList<MediaCoreStreamDestinationWire> StreamDestinationSettings { get; init; } = [];
    public IReadOnlyList<MediaCoreSrtIngestSourceWire> SrtIngestSources { get; init; } = [];
    public IReadOnlyList<MediaCoreRtmpIngestSourceWire> RtmpIngestSources { get; init; } = [];
    public MediaCoreOutputProfileWire CanvasOutputProfile { get; init; } = DefaultCanvasOutputProfile;
    public MediaCoreOutputProfileWire StreamOutputProfile { get; init; } = DefaultStreamOutputProfile;
    public MediaCoreOutputProfileWire RecordingOutputProfile { get; init; } = DefaultRecordingOutputProfile;
    public MediaCoreRecordingTargetsWire RecordingTargets { get; init; } = DefaultRecordingTargets;
    public IReadOnlyList<MediaCoreGraphicWire> Graphics { get; init; } = [];
    public MediaCoreLowerThirdKeyWire? LowerThirdKey { get; init; }
    public MediaCoreColorGradeWire ColorGrade { get; init; } = NeutralColorGrade;
    // #535 slice 4a: per-source "on dropout" policy + display name, keyed by
    // canonical source id (zoom:<pid> / capture:<id>). Sent as set-source-policy
    // on every sync, idempotent like colour grade, for every source that has
    // EITHER a persisted policy OR a display name (so the core learns names for
    // the failed slate).
    public IReadOnlyDictionary<string, MediaCoreSourcePolicyWire> SourcePolicies { get; init; } =
        new Dictionary<string, MediaCoreSourcePolicyWire>(StringComparer.Ordinal);
    // Bars & tone (#1429): the tone level in dBFS (-20 or -18), sent as set-bars-tone. Null
    // while nothing uses the source, so an unused Bars & tone adds nothing to the sync.
    public double? BarsToneLevelDbfs { get; init; }
    public MediaCoreBrandKitWire BrandKit { get; init; } = DefaultBrandKit;
    public bool AudioLimiterEnabled { get; init; } = true;
    // Mastering chain (docs/mastering-chain-spec.md M1) - master-bus processor
    // settings; the core applies once and program L/R inherit (owner topology).
    public bool AudioMasteringEnabled { get; init; }
    public double AudioMasteringTargetLufs { get; init; } = -14.0;
    public double AudioMasteringCeilingDbfs { get; init; } = -1.3;
    public double AudioMasteringGlueAmount { get; init; } = 0.5;
    public double AudioMasteringMaxRideDb { get; init; } = 12.0;
    // M2 rack stages
    public double AudioMasteringInputGainDb { get; init; }
    public double AudioMasteringHighPassHz { get; init; }
    public double AudioMasteringLowPassHz { get; init; }
    public double AudioMasteringLowShelfDb { get; init; }
    public double AudioMasteringPresenceDb { get; init; }
    public double AudioMasteringHighShelfDb { get; init; }
    public double AudioMasteringStereoWidth { get; init; } = 1.0;
    // B1 glue dynamics (master-vst-round2-spec §B1); defaults = the pre-B1
    // fixed values so an untouched context is bit-identical to old behavior.
    public double AudioMasteringGlueRatio { get; init; } = 2.0;
    public double AudioMasteringGlueAttackMs { get; init; } = 30.0;
    public double AudioMasteringGlueReleaseMs { get; init; } = 250.0;
    public double AudioMasteringGlueMakeupDb { get; init; }
    public bool AudioMasteringGlueMultiband { get; init; }
    public double AudioMasteringGlueBandLowDb { get; init; }
    public double AudioMasteringGlueBandMidDb { get; init; }
    public double AudioMasteringGlueBandHighDb { get; init; }

    // Virtual camera (virtual-camera-spec V4/V5).
    public bool VirtualCameraEnabled { get; init; }
    public bool VirtualCameraMirror { get; init; }
    public bool VirtualCameraFramerEnabled { get; init; }
    public string VirtualCameraDeviceName { get; init; } = string.Empty;

    /// <summary>
    /// One-shot: emit scan-vst-plugins this sync (VST host P1). The caller
    /// clears its request flag after building, so the command fires once.
    /// </summary>
    public bool ScanVstPlugins { get; init; }
    public MediaCoreAudioMonitorWire AudioMonitor { get; init; } = new(false, null, null, 0);
    public IReadOnlyList<MediaCoreAudioMixChannelWire> AudioMixChannels { get; init; } = [];
    public IReadOnlyList<MediaCoreAudioRoutingSendWire> AudioRoutingSends { get; init; } = [];
    public IReadOnlyList<MediaCoreAudioBusSendWire> AudioBusSends { get; init; } = [];
    /// <summary>The audio return buses (#1538); empty = no returns.</summary>
    public IReadOnlyList<MediaCoreAudioReturnWire> AudioReturns { get; init; } = [];
    /// <summary>Audio return device outputs (#1538): one set-audio-return-output per row every sync (the core keeps a
    /// running output that already matches).</summary>
    public IReadOnlyList<MediaCoreAudioReturnOutputWire> AudioReturnOutputs { get; init; } = [];
    /// <summary>PFL/listen: the monitor auditions this bus instead of "mon"; null/empty = normal.</summary>
    public string? AudioMonitorListenBusId { get; init; }
    /// <summary>Pre-fader listen (remote A1): the one source the monitor output plays pre-fader instead of the
    /// listened bus; null = none. Monitor only: never changes a bus.</summary>
    public string? AudioMonitorPflSourceId { get; init; }
    /// <summary>The remote monitor bus <c>rmon</c> (remote A1): the bus it carries (null = Program) and its pre-fader
    /// listen source (null = none). Never the local monitor's selection.</summary>
    public string? RemoteMonitorBusId { get; init; }
    public string? RemoteMonitorPflSourceId { get; init; }
    public IReadOnlyList<MediaCoreCaptureAudioSourceWire> CaptureAudioSources { get; init; } = [];
    public string? CaptionText { get; init; }
    public string? CaptionSpeaker { get; init; }
    public string? SelectedMediaAssetId { get; init; }
    public string? SelectedMediaAssetName { get; init; }
    public string? SelectedMediaAssetKind { get; init; }
    public string? SelectedMediaAssetPath { get; init; }

    public static MediaCoreOutputProfileWire DefaultCanvasOutputProfile { get; } = new(
        ProfileId: "1080p60",
        Resolution: "1920x1080",
        Width: 1920,
        Height: 1080,
        Fps: 60,
        TargetBitrateMbps: 8.2,
        Codec: "h264",
        AudioBitrateKbps: 160);

    public static MediaCoreOutputProfileWire DefaultStreamOutputProfile { get; } = DefaultCanvasOutputProfile;

    public static MediaCoreOutputProfileWire DefaultRecordingOutputProfile { get; } = DefaultCanvasOutputProfile with { AudioBitrateKbps = 192 };

    public static MediaCoreRecordingTargetsWire DefaultRecordingTargets { get; } = new(
        TargetFolder: "Recordings/CoreVideo Pro",
        FilenamePrefix: "corevideo-recording",
        Format: "mp4",
        Quality: "high",
        IsoParticipantIds: []);

    public static MediaCoreColorGradeWire NeutralColorGrade { get; } = new(
        Lut: "none",
        Exposure: 0,
        Contrast: 0,
        Saturation: 0,
        Temperature: 0);

    public static MediaCoreBrandKitWire DefaultBrandKit { get; } = new(
        Name: "CoreVideo",
        LogoAssetPath: null,
        BrandColor: "#44c1a1",
        AccentColor: "#f0a85c",
        BackgroundColor: "#0c1118",
        FontFamily: "Inter");
}
