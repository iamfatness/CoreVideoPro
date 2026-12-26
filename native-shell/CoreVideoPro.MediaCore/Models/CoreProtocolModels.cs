namespace CoreVideoPro.MediaCore.Models;

public sealed class ZoomVideoFrame
{
    public required string ParticipantId { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int FrameId { get; init; }
    public required byte[] Bgra { get; init; }
}

/// <summary>Metadata-only core ingest fact for the Sources Format cell.</summary>
public sealed class ZoomSourceFormatFact
{
    public required string ParticipantId { get; init; }
    public required string RosterEpoch { get; init; }
    public long SourceGeneration { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int Fps { get; init; }
    public int FrameId { get; init; }
    public double FrameAtMs { get; init; }
}

public sealed class CoreZoomVideoFrameEvent
{
    public string Type => "zoom-video-frame";
    public required ZoomVideoFrame Frame { get; init; }
}

public sealed class ProgramSharedTexture
{
    public string SharedHandleHex { get; init; } = string.Empty;
    public int Width { get; init; }
    public int Height { get; init; }
    public string Format { get; init; } = "B8G8R8A8_UNORM";
    public int FrameNumber { get; init; }

    public bool IsValid =>
        !string.IsNullOrWhiteSpace(SharedHandleHex) &&
        Width > 0 &&
        Height > 0;
}

public sealed class ProgramFramePreview
{
    public int FrameNumber { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public string? RenderPlanId { get; init; }
    public string Renderer { get; init; } = "software";
    public string Health { get; init; } = "live";
    public string PixelFormat { get; init; } = "bgra";
    public byte[] Bgra { get; init; } = [];
    public ProgramSharedTexture? SharedTexture { get; init; }
}

public sealed class CoreProgramFramePreviewEvent
{
    public string Type => "program-frame-preview";
    public required ProgramFramePreview Preview { get; init; }
}

public sealed class CoreProgramSharedTextureEvent
{
    public string Type => "program-shared-texture";
    public required ProgramSharedTexture Texture { get; init; }
}

/// <summary>
/// The single GPU shared texture carrying the whole core-composited PREVIEW scene
/// (routes + overlays + background + grade). Mirrors <c>program-shared-texture</c>;
/// presented on the dedicated preview monitor and the multiviewer PVW cell.
/// </summary>
public sealed class CorePreviewSharedTextureEvent
{
    public string Type => "preview-shared-texture";
    public required ProgramSharedTexture Texture { get; init; }
}

public sealed class ParticipantSharedTexture
{
    public string ParticipantId { get; init; } = string.Empty;
    public string SharedHandleHex { get; init; } = string.Empty;
    public int Width { get; init; }
    public int Height { get; init; }
    public string Format { get; init; } = "B8G8R8A8_UNORM";
    public ulong SourceEpoch { get; init; }
    public long SourceGeneration { get; init; }
    public int FrameNumber { get; init; }

    public bool IsValid =>
        !string.IsNullOrWhiteSpace(ParticipantId) &&
        !string.IsNullOrWhiteSpace(SharedHandleHex) &&
        Width > 0 &&
        Height > 0;
}

public sealed class CoreParticipantSharedTextureEvent
{
    public string Type => "participant-shared-texture";
    public required ParticipantSharedTexture Texture { get; init; }
}

/// <summary>
/// One tile in the core-composited multiview. The rect (x,y,w,h) is normalized [0,1] to the
/// multiview canvas; the active-speaker border is baked into the shared texture, so this is
/// only used to position the transparent click overlay and label.
/// </summary>
public sealed class MultiviewTile
{
    public string SourceId { get; init; } = string.Empty;
    public string ParticipantId { get; init; } = string.Empty;
    public int Slot { get; init; }
    public string Label { get; init; } = string.Empty;
    // Tile semantics for the user-selectable multiviewer layouts:
    //   Role  = "pgm" | "pvw" | "source" (the cell kind).
    //   Tally = "pgm" | "pvw" | "none"   (the source's live status).
    public string Role { get; init; } = "source";
    public string Tally { get; init; } = "none";
    public bool ActiveSpeaker { get; init; }
    public double X { get; init; }
    public double Y { get; init; }
    public double W { get; init; }
    public double H { get; init; }
}

/// <summary>
/// The single GPU shared texture carrying the whole composited multiview grid, plus the
/// normalized tile rects for the transparent click overlay. Mirrors <c>multiview-shared-texture</c>.
/// </summary>
public sealed class MultiviewSharedTexture
{
    public ProgramSharedTexture Texture { get; init; } = new();
    public int CanvasWidth { get; init; }
    public int CanvasHeight { get; init; }
    public IReadOnlyList<MultiviewTile> Tiles { get; init; } = [];

    public bool IsValid => Texture.IsValid;
}

public sealed class CoreMultiviewSharedTextureEvent
{
    public string Type => "multiview-shared-texture";
    public required MultiviewSharedTexture Multiview { get; init; }
}

/// <summary>The Studio key preview's shared texture (graphics 1.3.0, W4): the graphics-only key the core renders while the shell holds
/// a <c>set-graphics-key-preview-demand</c> lease. <see cref="Epoch"/> is a new exporter; a new epoch is a new surface.</summary>
public sealed class GraphicsKeyPreviewSharedTexture
{
    public ProgramSharedTexture Texture { get; init; } = new();
    public long Epoch { get; init; }
    /// <summary>The incarnation of the core that wrote this fact (<c>CoreGenerationCounter</c>), stamped by the supervisor; 0 when unstamped.</summary>
    public int CoreGeneration { get; init; }
    public bool IsValid => Texture.IsValid;
}

public sealed class CoreGraphicsKeyPreviewSharedTextureEvent
{
    public string Type => "graphics-key-preview-shared-texture";
    public required GraphicsKeyPreviewSharedTexture KeyPreview { get; init; }
}

public sealed class CoreError
{
    public required string Code { get; init; }
    public required string Message { get; init; }
}

public sealed class CoreResponseEnvelope
{
    public required string Id { get; init; }
    public bool Ok { get; init; }
    public string? Type { get; init; }
    public CoreError? Error { get; init; }
}

/// <summary>
/// One capture device reported by the native core's "capture-devices"
/// responses (list-capture-devices / connect-capture-device /
/// select-capture-input). Mirrors captureDeviceJson in
/// native/src/core/MediaCore.cpp.
/// </summary>
public sealed class NativeCaptureDeviceStatus
{
    public required string Id { get; init; }
    public string Name { get; init; } = "";
    public string Vendor { get; init; } = "";
    public string ConnectionState { get; init; } = "";
    public bool SignalPresent { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int FrameRate { get; init; }
    public string? Warning { get; init; }
    public long? DecoderFailures { get; init; }
    public long? CodecDecodeErrors { get; init; }
    public long? PacketDecodeErrors { get; init; }
    public long? LastFrameAgeMs { get; init; }
    public double? RttMs { get; init; }
    public string? RttStatus { get; init; }

    /// <summary>
    /// OS-level device identity (the Windows device-interface symbolic link for
    /// native UVC devices). Lets the shell correlate a core-enumerated device
    /// with its own WinRT enumeration even when the hashed stable ids disagree
    /// (symbolic-link casing differences). Null when the core device carries no
    /// OS identity (stub/virtual devices).
    /// </summary>
    public string? NativeDeviceId { get; init; }
}

public sealed class NativeMediaCoreWireHealth
{
    public string? Status { get; init; }
    public string? Renderer { get; init; }
    public string? ProgramFrameHealth { get; init; }
    public string? Encoder { get; init; }
    public string? Codec { get; init; }
    public bool? HardwareEncoder { get; init; }
    public string? RecordingArtifactPath { get; init; }
    public long? RecordingBytesWritten { get; init; }
    public int? EncodedFrameCount { get; init; }
    public int? FrameCount { get; init; }
    public IReadOnlyList<string>? Messages { get; init; }
}

public sealed class NativeMediaCoreCaptureAudioSource
{
    public required string CaptureDeviceId { get; init; }
    public string? SourceId { get; init; }
    public string? AudioDeviceId { get; init; }
    public string? AudioDeviceName { get; init; }
    public string? AudioSourceKind { get; init; }
    public string? NativeAudioDeviceId { get; init; }
    public string? AudioDriverName { get; init; }
    public bool Embedded { get; init; }
    public int AudioSyncOffsetMs { get; init; }
    public bool Paired { get; init; }
    public bool CaptureStreaming { get; init; }
    public long CaptureFramesReceived { get; init; }
    public long CaptureFramesRendered { get; init; }
    public long CaptureQueuedFrames { get; init; }
    public long CaptureUnderrunCount { get; init; }
    public long EmptyPacketPolls { get; init; }
    public double CaptureStartedAtMs { get; init; }
    public double CaptureLastFrameAtMs { get; init; }
    public double CaptureLastFrameAgeMs { get; init; }
    public double CaptureStoppedAtMs { get; init; }
    public int CaptureSampleRate { get; init; }
    public int CaptureChannels { get; init; }
    public double PeakDbfs { get; init; } = -120;
    public double RmsDbfs { get; init; } = -120;
    public bool SignalPresent { get; init; }
    public string? EndpointId { get; init; }
    public string? EndpointName { get; init; }
    public string? LastError { get; init; }
    public string? Warning { get; init; }
}

public sealed class NativeMediaCoreCaptureAudioSources
{
    public required string Status { get; init; }
    public int SourceCount { get; init; }
    public int PairedCount { get; init; }
    public int StreamingCount { get; init; }
    public long CaptureFramesReceived { get; init; }
    public int RoutedMasterFrames { get; init; }
    public int RoutedStreamFrames { get; init; }
    public int RoutedMonitorFrames { get; init; }
    public int FallbackMonitorFrames { get; init; }
    public long MonitorFramesPlayed { get; init; }
    public IReadOnlyList<NativeMediaCoreCaptureAudioSource> Sources { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
    public required string Summary { get; init; }
}

public sealed class NativeMediaCoreAudioBusTap
{
    public required string BusId { get; init; }
    public int Channels { get; init; }
    public int Frames { get; init; }
    public double PeakDbfs { get; init; }
    public double RmsDbfs { get; init; }
}

// One routed crosspoint as the CORE actually applies it (engine source ids).
// The core has always published these in the snapshot's audioRoutingMatrix
// "sends" array; the shell previously dropped them, leaving the routing grid
// a client-side ghost that never showed engine defaults or overrides (audio
// tab redesign phase B1).
public sealed class NativeMediaCoreAudioRoutingSend
{
    public required string SourceId { get; init; }
    public required string BusId { get; init; }
    public double GainDb { get; init; }
}

public sealed class NativeMediaCoreAudioRoutingMatrix
{
    public required string Status { get; init; }
    public NativeMediaCoreAudioRouteControl? Control { get; init; }
    public int RoutedSendCount { get; init; }
    public int RoutedSourceCount { get; init; }
    public int ProgramTapFrames { get; init; }
    public IReadOnlyList<NativeMediaCoreAudioRoutingSend> Sends { get; init; } = [];
    public IReadOnlyList<NativeMediaCoreAudioBusTap> BusTaps { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
    public required string Summary { get; init; }
    /// <summary>Audio return device outputs as the core measures them (#1538 spec 6.2).</summary>
    public IReadOnlyList<NativeMediaCoreAudioReturnOutput> ReturnOutputs { get; init; } = [];
}

/// <summary>One audio return device output (#1538 spec 6.2, docs/reference/audio-returns.md): state off | starting |
/// running | error, the device, exclusive or shared, measured latency and the counters.</summary>
public sealed class NativeMediaCoreAudioReturnOutput
{
    public required string BusId { get; init; }
    public bool Enabled { get; init; }
    public string State { get; init; } = "off";
    public string DeviceId { get; init; } = string.Empty;
    public string DeviceName { get; init; } = string.Empty;
    public bool Exclusive { get; init; }
    public int DeviceSampleRate { get; init; }
    public double LatencyMs { get; init; }
    public long Underruns { get; init; }
    public long UnderrunFrames { get; init; }
    public long OverrunFrames { get; init; }
    public double DriftPpm { get; init; }
    public double CorrectionPpm { get; init; }
    public long Retries { get; init; }
    public string Error { get; init; } = string.Empty;
}

/// <summary>One browser source as the core reports it (snapshot <c>browserSources[]</c>,
/// docs/reference/browser-sources.md "Health"; serialized by native/src/core/BrowserSourceState.h). The frame
/// counters are cumulative for the source and count Program ticks: painted (a fresh frame), held (no change on a page
/// that stopped changing: a counted repeat), late (no answer once steady, or a frame an animating page missed, #1609),
/// dropped (a fresh frame the core could not place), missed (the part of late that was a frame an animating page
/// missed).</summary>
public sealed class NativeMediaCoreBrowserSource
{
    public required string Id { get; init; }
    public string Url { get; init; } = string.Empty;
    public int Width { get; init; }
    public int Height { get; init; }
    public int Fps { get; init; }
    public double MeasuredFps { get; init; }
    public bool Running { get; init; }
    public bool GaveUp { get; init; }
    public int RestartCount { get; init; }
    public int ConsecutiveFailures { get; init; }
    /// <summary>starting | live | failed.</summary>
    public string Health { get; init; } = "starting";
    public string LastError { get; init; } = string.Empty;
    public long FramesReceived { get; init; }
    public long FramesPainted { get; init; }
    public long FramesHeld { get; init; }
    public long FramesLate { get; init; }
    public long FramesDropped { get; init; }
    public long FramesMissed { get; init; }
    public bool Steady { get; init; }
    public ulong Generation { get; init; }
    public string AdapterLuid { get; init; } = string.Empty;
    public bool IsoReady { get; init; }
    public string IsoError { get; init; } = string.Empty;
    /// <summary>"cef &lt;version&gt;" (Windows), "wkwebview" (Mac), "none".</summary>
    public string Engine { get; init; } = string.Empty;
}

/// <summary>
/// The core's operator alerts (#1562, snapshot node <c>operatorAlerts</c>): the classified commit-memory level and the
/// Program sources drawn without a picture for 30 frames or more. Null = a core without the node.
/// </summary>
public sealed record MediaCoreOperatorAlerts
{
    /// <summary>ok | low | critical | unknown.</summary>
    public string MemoryLevel { get; init; } = "unknown";
    public double CommitAvailableMb { get; init; }
    /// <summary>The commit limit (RAM plus page file) in MB, for the MEMORY bar; 0 from a core without it.</summary>
    public double CommitLimitMb { get; init; }
    public IReadOnlyList<MediaCoreProgramSourceNotDrawing> ProgramSourcesNotDrawing { get; init; } = [];
    /// <summary>#1612: running destinations whose encoded video carries no Program picture while Program moves.</summary>
    public IReadOnlyList<MediaCoreOutputWithoutPicture> OutputsWithoutPicture { get; init; } = [];
}

/// <summary>One destination encoding no Program picture (<c>operatorAlerts.outputsWithoutPicture[]</c>, #1612): the encoded
/// video averaged under <see cref="FloorBytesPerFrame"/> while the Program tap had a moving picture.</summary>
public sealed record MediaCoreOutputWithoutPicture
{
    public string Destination { get; init; } = "";
    public double BytesPerFrame { get; init; }
    public double FloorBytesPerFrame { get; init; }
}

/// <summary>One Program source without a picture (<c>operatorAlerts.programSourcesNotDrawing[]</c>).</summary>
public sealed record MediaCoreProgramSourceNotDrawing
{
    public string SourceId { get; init; } = "";
    public string Reason { get; init; } = "";
    public int Frames { get; init; }
}

/// <summary>
/// The Studio footer's RENDER cell (snapshot node <c>renderTiming</c>, native/src/core/RenderTimingWindow.h): the p95 and the
/// longest of the core's display ticks over the last <see cref="WindowMs"/>, the frame budget and the deadline misses in that
/// window. CPU tick time only, never GPU completion or output delivery. Null = a core without the node.
/// </summary>
public sealed record MediaCoreRenderTiming
{
    public double WindowMs { get; init; }
    public double Samples { get; init; }
    public double TickP95Ms { get; init; }
    public double TickMaxMs { get; init; }
    public double BudgetMs { get; init; }
    public double DeadlineMisses { get; init; }
}

/// <summary>
/// The Zoom feed's state (#1538 phase 2, snapshot node <c>zoomFeed</c>, docs/reference/zoom-feed.md): CVP's own join of a
/// second meeting (B), sending Program and a return bus. Fields after <see cref="EngineRunning"/> arrive with the feed
/// engine's media lanes; absent means off / 0.
/// </summary>
public sealed record MediaCoreZoomFeedState
{
    public const string StatusOff = "off";
    public const string StatusJoining = "joining";
    public const string StatusWaitingRoom = "waiting_room";
    public const string StatusLive = "live";
    public const string StatusError = "error";

    /// <summary>off | joining | waiting_room | live | error.</summary>
    public string Status { get; init; } = StatusOff;
    public string? Error { get; init; }
    public string? MeetingId { get; init; }
    public string? DisplayName { get; init; }
    public string? ReturnBusId { get; init; }
    /// <summary>guest | signed-in.</summary>
    public string? Account { get; init; }
    public bool EngineRunning { get; init; }
    /// <summary>off | ready | sending.</summary>
    public string? Mic { get; init; }
    /// <summary>off | ready | sending.</summary>
    public string? Video { get; init; }
    public int SendWidth { get; init; }
    public int SendHeight { get; init; }
    public double SendFps { get; init; }
    public int SuggestWidth { get; init; }
    public int SuggestHeight { get; init; }
    public double SuggestFps { get; init; }
    /// <summary>off | waiting | receiving: meeting B's sound coming back as the zoom-feed strip.</summary>
    public string? AudioBack { get; init; }
    public MediaCoreZoomFeedAudio? Audio { get; init; }
    public MediaCoreZoomFeedVideoFrames? VideoFrames { get; init; }

    /// <summary>Every status but off: the feed holds (or is getting) a place in meeting B.</summary>
    public bool IsActive => !string.IsNullOrEmpty(Status) && !string.Equals(Status, StatusOff, StringComparison.Ordinal);
}

/// <summary>The feed's audio pacer counters (<c>zoomFeed.audio</c>).</summary>
public sealed record MediaCoreZoomFeedAudio
{
    public long Ticks { get; init; }
    public long Sends { get; init; }
    public long Underruns { get; init; }
    public long GatedTicks { get; init; }
    public long Dropped { get; init; }
    public double MaxLateMs { get; init; }
}

/// <summary>The feed's Program picture counters (<c>zoomFeed.videoFrames</c>).</summary>
public sealed record MediaCoreZoomFeedVideoFrames
{
    public long Written { get; init; }
    public long Sent { get; init; }
    public long Dropped { get; init; }
}

public sealed class NativeMediaCoreAudioRouteControl
{
    public string AuthorityEpoch { get; init; } = string.Empty;
    public long Revision { get; init; }
    public NativeMediaCoreAudioRouteResult? LastResult { get; init; }
    public IReadOnlyList<NativeMediaCoreAudioRouteResult> RecentResults { get; init; } = [];
}

public sealed class NativeMediaCoreAudioRouteResult
{
    public string OperationId { get; init; } = string.Empty;
    public string Status { get; init; } = string.Empty;
    public string AuthorityEpoch { get; init; } = string.Empty;
    public long Revision { get; init; }
    public long ExpectedRevision { get; init; }
}

public sealed class RawCaptureSnapshot
{
    public required string MeetingState { get; init; }
    public string? RosterEpoch { get; init; }
    public string? CaptureGeneration { get; init; }
    public long RosterRevision { get; init; }
    public IReadOnlyList<RawParticipantEvent> Participants { get; init; } = [];
    public string? ActiveSpeakerId { get; init; }
    public string? Caption { get; init; }
    public int Tick { get; init; }
    public IReadOnlyList<string>? Warnings { get; init; }

    /// <summary>
    /// Engine-reported raw-media state (the engine's raw_media_status events,
    /// mirrored by the core). True while Zoom raw recording is running (the
    /// participant-facing recording indicator is up); false once the engine
    /// confirmed StopRawRecording. Null when the core did not report it
    /// (stub core / older engine binary).
    /// </summary>
    public bool? RawMediaActive { get; init; }
}

public sealed class RawParticipantEvent
{
    public required string UserId { get; init; }
    public required string DisplayName { get; init; }
    public string? PersistentId { get; init; }
    public long SourceGeneration { get; init; }
    public string? Role { get; init; }
    public string? Title { get; init; }
    public string? BreakoutRoomId { get; init; }
    public string? BreakoutRoomName { get; init; }
    public bool? Muted { get; init; }
    public bool? VideoOn { get; init; }
    public bool? Talking { get; init; }
    public bool? SharingScreen { get; init; }
    public bool DirectorExcluded { get; init; }
    /// <summary>The CoreVideo user's own Zoom video (the SDK's <c>is_me</c>). Its self-view never gets a tile name (P4 final review M1).</summary>
    public bool? IsMe { get; init; }
    /// <summary>Absent until the SDK reports it (core PR #1023); null means "unknown", never "good".</summary>
    public string? NetworkQuality { get; init; }
}

public sealed class NativeMediaCoreWireState
{
    public bool? ProgramBlackout { get; init; }
    public double ProgramBlackoutOpacity { get; init; }
    public System.Text.Json.JsonElement? ProgramBuffer { get; init; }
    public NativeMediaCoreProgramFrame? ProgramFrame { get; init; }
    public NativeMediaCorePreviewFrame? PreviewFrame { get; init; }
    public NativeMediaCorePlacement? PreviewPlacement { get; init; }
    public NativeMediaCorePlacement? ProgramPlacement { get; init; }
    public NativeMediaCoreTallyPreview? TallyPreview { get; init; }
    public NativeMediaCorePreviewScene? PreviewScene { get; init; }
    public string? SceneId { get; init; }
    public string? OnAirSceneId { get; init; }
    public NativeTakeTransitionState? TakeTransition { get; init; }
    public int? RouteCount { get; init; }
    public int? OverlayCount { get; init; }
    public IReadOnlyList<string>? Outputs { get; init; }
    public IReadOnlyList<string>? IsoParticipantIds { get; init; }
    public IReadOnlyList<NativeZoomGuestAvSyncSetting>? ZoomGuestAvSync { get; init; }
    public long? ZoomGuestAvSyncRevision { get; init; }
    public int? ProgramFrameCount { get; init; }
    /// <summary>The core's actual program output profile (snapshot node "outputProfile").</summary>
    public NativeMediaCoreOutputProfile? OutputProfile { get; init; }
    public string? RenderPlanId { get; init; }
    public string? CompositorRenderer { get; init; }
    public NativeMediaCoreEncoderSession? EncoderSession { get; init; }
    public NativeMediaCoreOutputSenderSession? OutputSenderSession { get; init; }
    public NativeMediaCoreVirtualCamera? VirtualCamera { get; init; }
    public NativeMediaCoreRecordingSession? Recording { get; init; }
    public NativeMediaCoreWireHealth? Health { get; init; }
    public NativeMediaCoreProfile? Profile { get; init; }
    public NativeMediaCoreAudioMixSession? AudioMixSession { get; init; }
    public AudioOwnerObservation? AudioObservation { get; init; }
    public long? AppliedControlRevision { get; init; }
    public NativeMediaCoreAudioRoutingMatrix? AudioRoutingMatrix { get; init; }
    public NativeMediaCoreCaptureAudioSources? CaptureAudioSources { get; init; }
    public NativeMediaCoreCaptionTrack? CaptionTrack { get; init; }
    public NativeMediaCoreBrandKit? BrandKit { get; init; }
    public NativeMediaCoreOverlayState? OverlayState { get; init; }
    public NativeGraphicsState? Graphics { get; init; }
    /// <summary>The eyedropper's frozen Program thumbnail and last pick (graphics styles slice 3).</summary>
    public NativeColourSampleState? ColourSample { get; init; }
    /// <summary>The core's deterministic director recommendation (snapshot node "autoProduction":
    /// ruleId, recommendedSceneId, confidence, rationale, slotBindings). #761: this was never bound,
    /// so Set &amp; Forget and Magic Scene only ever saw the shell's count-only fallback, whose
    /// SlotBindings are always empty, and never acted. Null means the core published no node.</summary>
    public NativeMediaCoreAutoProduction? AutoProduction { get; init; }
    public NativeMediaCoreMediaPlaybackState? MediaPlayback { get; init; }
    /// <summary>The core's per-source media transport rows (#535 slice 3b, snapshot node
    /// "mediaSources"). Published unconditionally by the core, so null here means an OLD core,
    /// not "no media" — the mapper keeps the base snapshot's value in that case.</summary>
    public IReadOnlyList<NativeMediaCoreMediaSource>? MediaSources { get; init; }
    public NativeMediaCoreProgramFramePreview? ProgramFramePreview { get; init; }
    public NativeMediaCoreCompositorState? Compositor { get; init; }
    public NativeMediaCoreProgramSharedTexture? ProgramSharedTexture { get; init; }
    public string? MeetingState { get; init; }
    public string? BreakoutRoomId { get; init; }
    public string? BreakoutRoomName { get; init; }
    public string? ActiveSpeakerId { get; init; }
    public NativeSpeakerControlState? SpeakerControl { get; init; }
    public NativeScreenShareState? ScreenShare { get; init; }
    /// <summary>The Zoom feed (#1538 phase 2, docs/reference/zoom-feed.md): snapshot node "zoomFeed". Null = a core without it.</summary>
    public MediaCoreZoomFeedState? ZoomFeed { get; init; }
    /// <summary>#1562: snapshot node "operatorAlerts". Null = a core without it.</summary>
    public MediaCoreOperatorAlerts? OperatorAlerts { get; init; }
    /// <summary>The Studio footer's RENDER cell: snapshot node "renderTiming". Null = a core without it.</summary>
    public MediaCoreRenderTiming? RenderTiming { get; init; }
    /// <summary>Snapshot node "browserSources" (OGraf lane 1 Task 6, #1571). Not bound by the serializer (a malformed
    /// row must not drop the whole sync): <c>CoreProtocolParser.ParseBrowserSources</c> sets it, row by row. Null = the
    /// state carried no array.</summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public IReadOnlyList<NativeMediaCoreBrowserSource>? BrowserSources { get; set; }
    public IReadOnlyList<RawParticipantEvent>? Participants { get; init; }
    /// <summary>The roster authority of the participants above (top-level snapshot keys
    /// "rosterEpoch" = "&lt;engine process&gt;:&lt;meeting generation&gt;:&lt;token&gt;" and
    /// "rosterRevision"). #766: these were never bound, so every sync snapshot reached
    /// <see cref="Services.ZoomRosterSnapshotPolicy"/> with no epoch, was rejected against the
    /// capture-merged barrier, and RosterStaleSnapshots climbed on every poll. Null/0 means the
    /// core published no roster fact (idle engine, or no roster yet for this epoch).</summary>
    public string? RosterEpoch { get; init; }
    public long? RosterRevision { get; init; }

    /// <summary>The core's capture-device list (snapshot node "captureDevices": UVC, screens,
    /// SRT/RTMP/NDI ingest, with per-device connection, signal, decode and RTT facts). Not bound
    /// by the serializer — the node nests resolution and needs
    /// <c>CoreProtocolParser.ParseCaptureDevices</c> — so the parser sets it. Null means the
    /// state carried no such node.</summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public IReadOnlyList<NativeCaptureDeviceStatus>? CaptureDevices { get; set; }
}

/// <summary>One strip or bus in an <c>audio-meters</c> event (fast meters channel, remote A1). Every value is what the
/// core measured over the frame's window (peak, RMS, true peak) or its sliding loudness window (LUFS), or null when the
/// core could not measure it. dB / LUFS, quantized to 1/64 dB.</summary>
public sealed record CoreAudioMeterReading(
    string Id,
    double? PeakDbfs,
    double? RmsDbfs,
    double? LufsM,
    double? LufsS,
    double? LufsI,
    double? TruePeakDbfs,
    double? InputPeakDbfs = null,
    double? InputRmsDbfs = null);

/// <summary>The core's <c>audio-meters</c> event (~26 Hz): per-strip meters (post-fader; the pre-fader input as
/// <c>input*</c>), per-bus meters, and what the remote monitor bus <c>rmon</c> carried (<c>pgm</c>, <c>bus:&lt;id&gt;</c> or
/// <c>pfl:&lt;sourceId&gt;</c>).</summary>
public sealed record CoreAudioMetersEvent(
    long Seq,
    double WindowMs,
    IReadOnlyList<CoreAudioMeterReading> Strips,
    IReadOnlyList<CoreAudioMeterReading> Buses,
    string MonitorSource,
    string? PflSourceId,
    bool PflLive)
{
    public string Type => "audio-meters";
}
