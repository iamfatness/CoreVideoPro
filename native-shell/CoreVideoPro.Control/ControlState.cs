namespace CoreVideoPro.Control;

/// <summary>One Show Input's feedback state.</summary>
public sealed record ControlInputState(int Slot, bool InShow, string Kind, string? SourceId, string Name);

/// <summary>Live native meter state for one independently mixed source.</summary>
public sealed record ControlAudioSourceState(
    string SourceId,
    string Name,
    int Level,
    double PeakDbfs,
    double RmsDbfs,
    bool Muted,
    string Status);

public sealed record ControlAudioRouteState(string SourceId, string BusId, double GainDb);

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
/// (off | connecting | sending | unreachable | key-rejected | taken-over | misconfigured); <see cref="SentStatus"/> is the wire
/// status last handed to the page (live | no-core | no-meeting | off).</summary>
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
