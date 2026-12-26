namespace CoreVideoPro.Control;

/// <summary>One Show Input's feedback state. <paramref name="Online"/>: a source is assigned and present (a Zoom
/// guest in the meeting, a capture device connected, a media file found). <paramref name="Tally"/>: "pgm" when the
/// core rendered the source on Program, "pvw" when on Preview (and not Program), else "none" (remote protocol v0).</summary>
public sealed record ControlInputState(int Slot, bool InShow, string Kind, string? SourceId, string Name, bool Online = false, string Tally = ControlTally.None);

/// <summary>Tally words for <see cref="ControlInputState.Tally"/>.</summary>
public static class ControlTally
{
    public const string Program = "pgm";
    public const string Preview = "pvw";
    public const string None = "none";
}

/// <summary>Live native meter state for one independently mixed source. #1469: <paramref name="PeakDbfs"/> is the
/// core's sample peak and <paramref name="RmsDbfs"/> its RMS, both post-fader, null when the core has not measured
/// the source (waiting for PCM, no core). Never LUFS, never a floor.</summary>
public sealed record ControlAudioSourceState(
    string SourceId,
    string Name,
    int Level,
    double? PeakDbfs,
    double? RmsDbfs,
    bool Muted,
    string Status);

/// <summary><c>state.transition</c>: the Take transition (cut | fade | dip | wipe | smart-move) and its time.</summary>
public sealed record ControlTransitionState(string Type, int DurationMs)
{
    public static ControlTransitionState Default { get; } = new("fade", 300);
}

/// <summary>One A1 strip (<c>state.audioStrips[]</c>). <paramref name="TrimDb"/> is null: the mixer has one gain
/// stage (the fader). <paramref name="Locked"/> is true for screen-share audio, which is always in the mix.</summary>
/// <summary>One A1 strip. <see cref="AudioStatus"/> (#1577): on a media strip, why its clip is silent
/// ("none" | "converting" | "unavailable"); null when there is nothing to say.</summary>
public sealed record ControlAudioStripState(string SourceId, string Name, double FaderDb, bool Mute, bool Solo, double Pan, double? TrimDb, bool Locked, string? AudioStatus = null);

/// <summary><c>state.audioMonitor</c>: what the LOCAL monitor (the CVP machine's own monitor output) carries (pgm |
/// pfl:&lt;sourceId&gt; | aux-1 | aux-2 | another bus id) and its level in dB (null when the monitor volume is 0, which has no
/// dB value). Only local-origin requests change it.</summary>
public sealed record ControlAudioMonitorState(string Source, double? VolumeDb)
{
    public static ControlAudioMonitorState Program { get; } = new("pgm", null);
}

/// <summary><c>state.remoteMonitor</c> (owner ruling 2026-12-19): the REMOTE monitor bus <paramref name="BusId"/>
/// (<c>rmon</c>), driven only by remote clients' <c>audio.monitor.source.set</c>. <paramref name="Source"/> is pgm |
/// pfl:&lt;sourceId&gt; | aux-1 | aux-2 | a bus id; <paramref name="PflSourceId"/> the pre-fader listen source (null = none);
/// <paramref name="PflLive"/> the engine's report that the PFL source delivered audio in the newest meter frame (null while
/// no meter frame flows, or no PFL). No volume: the listener sets its own.</summary>
public sealed record ControlRemoteMonitorState(string BusId, string Source, string? PflSourceId, bool? PflLive)
{
    public const string RemoteMonitorBusId = "rmon";
    public static ControlRemoteMonitorState Program { get; } = new(RemoteMonitorBusId, "pgm", null, null);
}

/// <summary>One Q&amp;A question (<c>state.qa.items[]</c>). <paramref name="Approved"/> is false only for a Mukana
/// question waiting for the operator's approval (owner ruling 2026-11-14); typed questions are the operator's own.</summary>
public sealed record ControlQaItem(string Id, string Text, string Who, bool Approved);

/// <summary><c>state.qa</c>: the questions, the one on the Q&amp;A row and the next approved one. <paramref name="Current"/>
/// is the question on the row (also after it went on air and left the waiting list), so a client can show its text.</summary>
public sealed record ControlQaState(IReadOnlyList<ControlQaItem> Items, string? CurrentId, string? NextId, ControlQaItem? Current = null)
{
    public static ControlQaState Empty { get; } = new([], null, null);
}

/// <summary>One route of a scene for remote framing (<c>state.scenes[].routes[]</c>). <paramref name="RouteIndex"/> is what
/// <c>scene.route.framing.set</c> takes. X/Y/W/H are the canvas-relative box (0..1), null when the scene layout places the
/// route itself (no authored box). <paramref name="SourceId"/> is the source the route shows now (null when it follows a
/// speaker or share, or is empty). <paramref name="FramingGlideMs"/> is a glide still riding the scene graph, else null.</summary>
public sealed record ControlSceneRouteState(
    int RouteIndex,
    string RouteId,
    string? SourceId,
    double? X,
    double? Y,
    double? W,
    double? H,
    double Scale,
    double OffsetX,
    double OffsetY,
    int? FramingGlideMs);

/// <summary>One box the core composited for a scene on Preview or Program (<c>state.scenes[].placed[]</c>): where it drew
/// the picture, canvas-relative 0..1, in draw order (last on top). <paramref name="Kind"/> is <c>route</c> (a scene route;
/// <paramref name="RouteIndex"/> is what <c>scene.route.framing.set</c> takes) or <c>tile</c> (a Tiles member; RouteIndex
/// null). The crop is the member's left/right source crop in percent (0 for routes).</summary>
public sealed record ControlPlacedBox(
    string Kind,
    int? RouteIndex,
    string LayerId,
    string SourceId,
    double X,
    double Y,
    double W,
    double H,
    double CropLeftPercent,
    double CropRightPercent);

/// <summary>One scene on the rail (<c>state.scenes[]</c>), with its routes, pushed so a remote scene list and the Framing
/// page follow edits without calling scene.list. <paramref name="Placed"/> is what the core drew for the scene while it is
/// on Preview (else Program): null for a scene on neither bus, or on a core that does not report placement. The list is in the
/// operator's rail order (#1610). <paramref name="Key"/> is the scene's Remote TD hotkey (q..p), bound to the scene rather than
/// its place in the list; "" for a scene without one, null from a caller that does not hand keys out.</summary>
public sealed record ControlSceneSummary(string Id, string Name, string Layout, IReadOnlyList<ControlSceneRouteState>? Routes = null,
    IReadOnlyList<ControlPlacedBox>? Placed = null, string? Key = null);

/// <summary>CVP's multiview layout as the remote pages need it to lay their tap targets, tally and labels over the
/// multiview video (rehearsal 2026-12-20): the canvas size (its aspect) and each tile's normalized rect
/// (<see cref="ControlMultiviewTileState"/>).</summary>
public sealed record ControlMultiviewState(int Width, int Height, IReadOnlyList<ControlMultiviewTileState> Tiles);

/// <summary>One multiview cell: <paramref name="Role"/> pgm | pvw | source; <paramref name="Slot"/> the Show Input slot of
/// a source tile (null for Program/Preview); the rect is 0..1 of the canvas.</summary>
public sealed record ControlMultiviewTileState(string Role, int? Slot, string? SourceId, string Label, double X, double Y, double W, double H, string Tally);

public sealed record ControlAudioRouteState(string SourceId, string BusId, double GainDb);

/// <summary>One audio return bus (<c>state.audioReturns[]</c>, #1538): <paramref name="BusId"/> ret-1..ret-4,
/// <paramref name="Mode"/> program-minus | manual, its level in dB, mute, and the strip ids it excludes (Program-minus only).
/// Read-only remotely; the meters are the <c>buses[]</c> entries with the same id on the meters channel.</summary>
public sealed record ControlAudioReturnState(string BusId, string Mode, double LevelDb, bool Muted, IReadOnlyList<string> Exclude);

/// <summary>The Zoom feed (<c>state.zoomFeed</c>, #1538 phase 2, docs/reference/zoom-feed.md): CVP's own join of a second
/// meeting, sending Program and the return bus <paramref name="ReturnBusId"/>. <paramref name="Status"/> off | joining |
/// waiting_room | live | error (<paramref name="Error"/> the reason); the sent picture size and rate (0 until sending);
/// <paramref name="AudioBack"/> off | waiting | receiving; the audio pacer's underruns and the video frames sent. Read-only
/// remotely: Join and Leave are local only in phase 2.</summary>
public sealed record ControlZoomFeedState(string Status, string? Error, string? ReturnBusId, int SendWidth, int SendHeight,
    double SendFps, string AudioBack, long AudioUnderruns, long VideoSent)
{
    public static ControlZoomFeedState Off { get; } = new("off", null, null, 0, 0, 0, "off", 0, 0);
}

/// <summary>One chip on the graphics on-air strip (issue #1076). Owner is "playlist" (an
/// instance the playlist created), "auto" (targeted by a native automation rule) or "design".
/// RowId/SourceId are empty for non-playlist instances.</summary>
public sealed record ControlGraphicsStripItem(string InstanceId, string RowId, string SourceId, string Label, string Owner, string Visibility);

/// <summary>Graphics strip truth as the shell derives it from native instances only: Program =
/// program revision > 0 and not hidden/building-out, Preview = a cue is held. Never a locally
/// accepted command.</summary>
public sealed record ControlGraphicsStrip
{
    public IReadOnlyList<ControlGraphicsStripItem> OnProgram { get; init; } = [];
    public IReadOnlyList<ControlGraphicsStripItem> OnPreview { get; init; } = [];
    public IReadOnlyList<ControlGraphicsStripItem> Auto { get; init; } = [];
    public string AutomationMode { get; init; } = "manual";
    public bool AutomationArmed { get; init; }
    public static ControlGraphicsStrip Empty { get; } = new();
}

/// <summary>One graphics playlist row, enough for a surface to render a button: id (the
/// graphics.playIn/toPreview/playOut rowId), kind (guest|title|logo|liveBug|sponsor), name,
/// hotkey ("" or F1..F12), the auto Play Out delay (0 = stays on), whether an instance of the row is on
/// Program or Preview, whether Update on air has edits to carry (UpdatePending), and the slot its next Show claims
/// (graphics operate P2: the row's choice or family default; "free" for Stack instead or no slot), and whether an instance of the row is
/// held off air (suspended under a Full screen, or waiting for a slot: never OnProgram).</summary>
public sealed record ControlGraphicsPlaylistRow(string Id, string Kind, string Name, string Hotkey, int PlayOutAfterMs, bool OnProgram = false, bool OnPreview = false, bool UpdatePending = false, string Slot = "free", bool Held = false, string TieMode = "", IReadOnlyList<string>? TieSceneIds = null, bool Armed = false);

/// <summary>One shot layout (#1076 slice 2), enough for a surface to render a button: id (the
/// graphics.layout.cue/take layoutId), name, the scene it cues ("" = no scene change) and its
/// hotkey ("" or Shift+F1..Shift+F11).</summary>
public sealed record ControlGraphicsLayout(string Id, string Name, string SceneId, string Hotkey);

/// <summary>The <c>tally</c> node of control state (#1426, spec 5.2). <see cref="Status"/> is the publisher's link status
/// (off | connecting | sending | unreachable | key-rejected | taken-over | misconfigured); <see cref="SentStatus"/> is the
/// last status handed to the publisher (live | no-core | no-meeting | off).</summary>
/// <summary>The <c>performance</c> node of control state: the Studio footer's RENDER, CPU, GPU and MEMORY cells and the DROPPED
/// warning (docs/reference/studio-status-strip.md), so remote pages can show the same strip. Each level is <c>ok</c>,
/// <c>warning</c>, <c>error</c> or <c>unknown</c> (not measured yet). Values are null until measured. Rides along in every state
/// read; only a level change pushes a frame.</summary>
public sealed record ControlPerformanceState(
    ControlRenderPerformance Render,
    ControlCpuPerformance Cpu,
    ControlGpuPerformance Gpu,
    ControlMemoryPerformance Memory,
    string DroppedLevel)
{
    public static ControlPerformanceState Unknown { get; } = new(
        new(null, null, 0, "unknown"), new(null, null, "unknown"), new(null, null, null, "unknown"), new(null, null, "unknown"), "ok");
}

/// <summary>RENDER: the p95 of the core's display ticks over about 1 s, the frame budget and the deadline misses in that second.</summary>
public sealed record ControlRenderPerformance(double? P95Ms, double? BudgetMs, int DeadlineMisses, string Level);

/// <summary>CPU: CoreVideo Pro's processes (the shell and its children) and the whole PC, each as a share of all logical CPUs.</summary>
public sealed record ControlCpuPerformance(double? ProcessPercent, double? SystemPercent, string Level);

/// <summary>GPU: the busiest engine of the adapter CoreVideo renders on, and its dedicated video memory in use and in total.</summary>
public sealed record ControlGpuPerformance(double? Percent, double? UsedMb, double? TotalMb, string Level);

/// <summary>MEMORY: free and total commit, from the core's system-memory monitor.</summary>
public sealed record ControlMemoryPerformance(double? FreeMb, double? LimitMb, string Level);

public sealed record ControlTallyState(
    bool Enabled,
    string Status,
    string SentStatus,
    int? Viewers,
    long? LastSentAgeMs,
    IReadOnlyList<int> Program,
    IReadOnlyList<int> Preview,
    IReadOnlyList<int> Known)
{
    public static ControlTallyState Off { get; } = new(false, "off", "off", null, null, [], [], []);
}

/// <summary>The <c>alerts</c> node of control state (#1562): the core's classified commit-memory level
/// (ok | low | critical | unknown), the free commit in MB once measured (null before), and the Program
/// sources the core has drawn without a picture for 30 frames or more. Empty lists and "ok" when nothing is wrong.</summary>
public sealed record ControlAlertsState(
    string MemoryLevel,
    int? CommitAvailableMb,
    IReadOnlyList<ControlAlertSource> ProgramSourcesNotDrawing)
{
    public static ControlAlertsState None { get; } = new("unknown", null, []);

    /// <summary>#1612: the running destinations (rtmp, srt, hls) whose encoded video carries no Program picture
    /// while Program moves (the core's <c>operatorAlerts.outputsWithoutPicture</c>). Empty when every output carries Program.</summary>
    public IReadOnlyList<string> OutputsWithoutPicture { get; init; } = [];
}

/// <summary>One Program source without a picture: its id, shown name ("" when none) and the core's reason.</summary>
public sealed record ControlAlertSource(string SourceId, string Name, string Reason);

/// <summary>The organisation or show the machine is signed in to (<c>account.org</c>, <c>account.show</c>). Names and ids only.</summary>
public sealed record ControlAccountRef(string Id, string Name);

/// <summary>How the last renewal ended (<c>account.lastRenewal</c>): <see cref="At"/> is RFC 3339 UTC, <see cref="Outcome"/> one of
/// renewed | unreachable | quarantined | refused | signed-out | not-signed-in | account-locked | failed | busy.</summary>
public sealed record ControlAccountRenewal(string At, string Outcome);

/// <summary>
/// The <c>account</c> node of control state (contract P3, docs/reference/cvp-licence.md). Exactly these keys:
/// <c>{signedIn, org, show, product, kind, tier, leaseExpires, renewAfter, lastRenewal:{at, outcome}, runningTier, watermark, enforcement}</c>.
/// It never holds a key, proof, access token, refresh credential, device code, user code, enrolment token or lease JWS.
/// <list type="bullet">
/// <item><see cref="Tier"/>: none | trial | licensed, the stored lease's tier (what the app last verified).</item>
/// <item><see cref="RunningTier"/>: trial | licensed, the tier this process runs with (decided at launch, only ever improved while
/// running); null when not enforced (a dev build).</item>
/// <item><see cref="Watermark"/>: the core's fact, <c>compositor.outputWatermark.state</c> (off | on | unavailable | unsupported); null
/// until a core reported one. Never the shell's intent (honest reporting).</item>
/// <item><see cref="Enforcement"/>: enforced | dev | mismatch, this build's licence policy.</item>
/// </list>
/// </summary>
public sealed record ControlAccountState(
    bool SignedIn,
    ControlAccountRef? Org,
    ControlAccountRef? Show,
    string Product,
    string? Kind,
    string Tier,
    string? LeaseExpires,
    string? RenewAfter,
    ControlAccountRenewal? LastRenewal,
    string? RunningTier,
    string? Watermark,
    string Enforcement)
{
    /// <summary>No licence service (it could not start): signed out, nothing known.</summary>
    public static ControlAccountState Unavailable { get; } = new(false, null, null, "pro", null, "none", null, null, null, null, null, "dev");
}

/// <summary>Flat, serializable feedback snapshot for control-surface button state (Companion
/// feedbacks, WS clients). Built by the WinUI adapter from ViewModel state + the core snapshot,
/// and emitted (coalesced) on change. Field names are the stable feedback contract — keep them
/// aligned with the OSC feedback address space (see <see cref="ControlManifest"/>).</summary>
public sealed record ControlState
{
    public bool Recording { get; init; }
    public bool Streaming { get; init; }
    public bool EngineOn { get; init; }
    public bool CanTake { get; init; }
    public bool ProgramBlackout { get; init; }
    public bool LowerThirdOnAir { get; init; }

    public string ZoomStatus { get; init; } = string.Empty;
    public string EngineStatus { get; init; } = string.Empty;
    public string CommandStatus { get; init; } = string.Empty;

    public string ActiveSceneId { get; init; } = string.Empty;
    public string PreviewSceneId { get; init; } = string.Empty;
    /// <summary>#1073, P4 ruling 10 and solo names (2026-11-30): "Name people on screen" for the Preview scene (<c>scene.tiles.names.set</c>):
    /// the Tile names row's "Only in" ties list it. Any scene, Tiles or solo.</summary>
    public bool PreviewTilesNamesOn { get; init; }
    // Native observations are nullable when no running core snapshot is available.
    // The original fields above remain operator/local state for compatibility.
    public string? NativeActiveSceneId { get; init; }
    // Actual last-rendered frame evidence; may lag acknowledged scene state.
    public string? NativeRenderedSceneId { get; init; }
    public string? NativeRenderPlanId { get; init; }
    public IReadOnlyList<ControlProgramVideoSource>? NativeProgramVideoSources { get; init; }
    public string? NativeLowerThirdSourceId { get; init; }
    public string? NativePreviewSceneId { get; init; }
    public string? NativeLowerThirdPhase { get; init; }
    public bool? NativeLowerThirdVisible { get; init; }
    public int? NativeProgramFrameCount { get; init; }
    public System.Text.Json.JsonElement? NativeProgramBuffer { get; init; }
    private Lazy<System.Text.Json.JsonElement?>? _nativeObservation;
    /// <summary>Complete redacted core observation. Flat native fields above remain for
    /// existing feedback clients; new evidence should be read from this generated view.</summary>
    public System.Text.Json.JsonElement? NativeObservation
    {
        get => _nativeObservation?.Value;
        init => _nativeObservation = value.HasValue ? new(() => value) : null;
    }
    /// <summary>Keep diagnostic projection off ordinary button feedback. The
    /// immutable result is evaluated once, only when read or serialized.</summary>
    public ControlState WithNativeObservation(Func<System.Text.Json.JsonElement?> observe) =>
        this with { _nativeObservation = new(observe) };
    public int? ProgramBufferRequestedFrames { get; init; }
    public int? ProgramBufferSessionRequestedFrames { get; init; }
    public bool? ProgramBufferRestartRequired { get; init; }
    public string ViewMode { get; init; } = string.Empty;

    public string MultiviewLayoutMode { get; init; } = string.Empty;
    public int MultiviewTileCount { get; init; }

    public bool AutomationOn { get; init; }
    public bool AutoTake { get; init; }
    public bool AutoAssignInputs { get; init; }
    public bool AutoLowerThirds { get; init; }
    public bool AutoCaptions { get; init; }
    public ControlAutomationDiagnostic? AutomationDiagnostic { get; init; }

    public bool AudioMonitorOn { get; init; }
    public double AudioMonitorVolume { get; init; }
    public string AudioMonitorAuthorityEpoch { get; init; } = string.Empty;
    public long AudioMonitorRevision { get; init; }
    public string AudioMonitorLastResult { get; init; } = string.Empty;
    public string AudioRouteAuthorityEpoch { get; init; } = string.Empty;
    public long AudioRouteRevision { get; init; }
    public string AudioRouteLastResult { get; init; } = string.Empty;
    public IReadOnlyList<ControlAudioRouteState> AudioRoutes { get; init; } = [];
    public string ControlRecoverySummary { get; init; } = string.Empty;
    // The Zoom roster as the SHELL holds it, next to /snapshot's core JSON. #725: after a
    // core restart the two disagreed for the rest of the session and nothing exposed it.
    // The core-restart drill compares these against the core's own rosterEpoch/participants.
    public string ZoomRosterEpoch { get; init; } = string.Empty;
    public long ZoomRosterRevision { get; init; }
    public IReadOnlyList<string> ZoomParticipantIds { get; init; } = [];
    public string ZoomAudioMode { get; init; } = string.Empty;
    public bool MasterLimiterOn { get; init; }
    public bool MasteringOn { get; init; }
    public int MasteringTarget { get; init; }
    public int AudioSourceCount { get; init; }
    public double ProgramTruePeakDbfs { get; init; } = -120;
    public double ProgramLoudnessLufs { get; init; } = -120;
    public string AudioValidationSummary { get; init; } = string.Empty;
    public string VstHostStatus { get; init; } = string.Empty;
    public int VstPluginCount { get; init; }
    public string VstHostSummary { get; init; } = string.Empty;

    /// <summary>NDI output selected (independent of streaming), and its status label
    /// (Off / Starting / Live · name / Warning · reason / Unavailable · reason).</summary>
    public bool NdiOutputOn { get; init; }
    public string NdiOutputStatus { get; init; } = string.Empty;

    /// <summary>NDI graphics key (fill+key) selected, and the NDI source name it advertises.
    /// Selection, not delivery: the sender's live state is in /snapshot outputSenderSession.</summary>
    public bool NdiGraphicsKeyOn { get; init; }
    public string NdiGraphicsKeyName { get; init; } = string.Empty;

    public bool VirtualCameraOn { get; init; }
    public string VirtualCameraStatus { get; init; } = string.Empty;
    public string VirtualCameraRawStatus { get; init; } = string.Empty;

    public IReadOnlyList<ControlInputState> Inputs { get; init; } = System.Array.Empty<ControlInputState>();
    /// <summary>Graphics playout (issue #1076): on-air strip and playlist rows, so Companion and
    /// hotkey surfaces can light buttons. Always present; empty when no core or no playlist.</summary>
    public ControlGraphicsStrip GraphicsStrip { get; init; } = ControlGraphicsStrip.Empty;
    public IReadOnlyList<ControlGraphicsPlaylistRow> GraphicsPlaylist { get; init; } = [];
    public IReadOnlyList<ControlGraphicsLayout> GraphicsLayouts { get; init; } = [];
    public IReadOnlyList<ControlAudioSourceState> AudioSources { get; init; } = System.Array.Empty<ControlAudioSourceState>();
    /// <summary>Panelist tally page (#1426): the Settings toggle, the publisher's measured link state
    /// (off | connecting | sending | unreachable | key-rejected | taken-over | misconfigured), the viewer count from the last
    /// accepted publish, the age of that publish, and the PIN lists last handed to the publisher. Loopback only, so PINs are fine.</summary>
    public ControlTallyState Tally { get; init; } = ControlTallyState.Off;

    /// <summary>Operator alerts (#1562): low or critical commit memory and Program sources not drawing.</summary>
    public ControlAlertsState Alerts { get; init; } = ControlAlertsState.None;

    /// <summary>This PC's CoreVideo platform account and licence (contract P3). No secrets; see <see cref="ControlAccountState"/>.</summary>
    /// <summary>The Studio footer's performance strip (RENDER, CPU, GPU, MEMORY, DROPPED); see <see cref="ControlPerformanceState"/>.</summary>
    public ControlPerformanceState Performance { get; init; } = ControlPerformanceState.Unknown;

    public ControlAccountState Account { get; init; } = ControlAccountState.Unavailable;

    // ---- Remote protocol v0 (section 2) --------------------------------------------------------
    /// <summary>The switcher lease holder, or null when free. Overlaid by <see cref="ControlSession"/>.</summary>
    public ControlLeaseState? Lease { get; init; }
    /// <summary>The lease rules this CVP applies (<see cref="ControlLease.RulesVersion"/>), overlaid by <see cref="ControlSession"/>.
    /// The gateway and its pages follow it; a state without it (v1.5.0 and older) means the v1 rules.</summary>
    public int LeaseRules { get; init; }
    public ControlTransitionState Transition { get; init; } = ControlTransitionState.Default;
    public IReadOnlyList<ControlAudioStripState> AudioStrips { get; init; } = [];
    public ControlAudioMonitorState AudioMonitor { get; init; } = ControlAudioMonitorState.Program;
    public ControlRemoteMonitorState RemoteMonitor { get; init; } = ControlRemoteMonitorState.Program;
    /// <summary>The audio return buses (#1538), empty on a CVP without them.</summary>
    public IReadOnlyList<ControlAudioReturnState> AudioReturns { get; init; } = [];
    /// <summary>The Zoom feed (#1538 phase 2), <see cref="ControlZoomFeedState.Off"/> on a CVP without it.</summary>
    public ControlZoomFeedState ZoomFeed { get; init; } = ControlZoomFeedState.Off;
    public ControlQaState Qa { get; init; } = ControlQaState.Empty;
    public IReadOnlyList<ControlSceneSummary> Scenes { get; init; } = [];
    /// <summary>The multiview layout (canvas size and tile rects), or null before the core has drawn one.</summary>
    public ControlMultiviewState? Multiview { get; init; }

    public static ControlState Empty { get; } = new();
}

/// <summary>One video layer of the last Program frame the core actually composed.
///
/// <paramref name="Order"/> is the layer's position in the core's own published draw order — the
/// core sorts the array through <c>sortCompositorRenderPlan</c> before publishing it, so index 0
/// is the bottom-most (background) layer. It is derived from that ordering, not a per-layer order
/// value on the wire.
///
/// GEOMETRY IS ABSENT ON PURPOSE. The core publishes exactly four fields per layer
/// (native/src/core/RenderedProgramSources.h: layerId, sourceId, participantId, kind); rect, fit
/// mode, opacity/alpha and the fill colour for sourceless layers are held on
/// <c>CompositorRenderPlanLayer</c> inside the core and never reach the wire. The one exception is
/// the <c>tiles</c> node, which publishes a rect per member — visible through GET /snapshot.
/// Adding geometry here would require the core to publish it, which is a native change.</summary>
public sealed record ControlProgramVideoSource(
    string LayerId,
    string SourceId,
    string ParticipantId,
    string Kind,
    int Order);
