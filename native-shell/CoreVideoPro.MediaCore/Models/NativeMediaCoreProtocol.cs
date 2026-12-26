using System.Text.Json;
using System.Text.Json.Serialization;

namespace CoreVideoPro.MediaCore.Models;

public sealed class NativeMediaCoreProfile
{
    public required string Name { get; init; }
    public required string Renderer { get; init; }
    public required string MaxProgramResolution { get; init; }
    public int MaxProgramFps { get; init; }
    public int MaxParticipantFeeds { get; init; }
    public int MaxIsoRecordings { get; init; }
    public IReadOnlyList<string> Capabilities { get; init; } = [];
    // Factory-time admission state. A name in an older capabilities list is
    // insufficient when this record says its adapter/runtime was omitted.
    public IReadOnlyDictionary<string, NativeMediaCoreCapabilityState> CapabilityStates { get; init; }
        = new Dictionary<string, NativeMediaCoreCapabilityState>();

    public bool HasAvailableCapability(string capability) => CapabilityStates.Count > 0
        ? CapabilityStates.TryGetValue(capability, out var status) &&
          string.Equals(status.State, "available", StringComparison.OrdinalIgnoreCase)
        : Capabilities.Contains(capability, StringComparer.OrdinalIgnoreCase);
}

public sealed class NativeMediaCoreCapabilityState
{
    public string State { get; init; } = "omitted";
    public string Detail { get; init; } = "";
    public string? FailureScope { get; init; }
}

public sealed class NativeMediaCoreCommand
{
    [JsonPropertyName("type")]
    public required string Type { get; init; }

    [JsonExtensionData]
    public Dictionary<string, JsonElement>? ExtensionData { get; init; }
}

public sealed class MediaCoreHealth
{
    public int RestartCount { get; init; }
    public bool Recovering { get; init; }
    public bool Stopped { get; init; }

    /// <summary>
    /// Bounded, most-recent-last history of media-core child exits. Mirrors the
    /// React shell's SupportBundleCrashEvent[] (src/engine/supportBundle.ts).
    /// </summary>
    public IReadOnlyList<MediaCoreCrashEvent> CrashEvents { get; init; } = [];
}

/// <summary>How a media-core stop ended (T1.8, #461: the app-exit stop reports it so the
/// shutdown log says whether the core left on its own or had to be killed).</summary>
public enum MediaCoreExitOutcome
{
    /// <summary>There was no child process to stop.</summary>
    NotRunning,

    /// <summary>The core exited by itself after its stdin closed (or had already exited).</summary>
    ExitedOnItsOwn,

    /// <summary>The core was still running (no grace, or the grace ran out); the tree was killed.</summary>
    Killed,
    /// <summary>The console detached; EngineHost and production remain running.</summary>
    Detached
}

/// <summary>
/// A single media-core child process exit captured by the supervisor. Mirrors
/// the React shell's SupportBundleCrashEvent (src/domain/production.ts).
/// </summary>
public sealed record MediaCoreCrashEvent
{
    /// <summary>ISO-8601 (UTC) timestamp of the observed child exit.</summary>
    public required string At { get; init; }

    /// <summary>Child process exit code, or null when it could not be read.</summary>
    public int? ExitCode { get; init; }

    /// <summary>Cumulative restart count after this exit was observed.</summary>
    public int RestartCount { get; init; }
}

public sealed class NativeMediaCoreColorGrade
{
    public string Lut { get; init; } = "none";
    public double Exposure { get; init; }
    public double Contrast { get; init; }
    public double Saturation { get; init; }
    public double Temperature { get; init; }
}

public sealed class NativeMediaCoreOutputProfile
{
    public required string ProfileId { get; init; }
    public required string Resolution { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int Fps { get; init; }
    public double TargetBitrateMbps { get; init; }
}

public sealed class NativeMediaCoreFrame
{
    public required string SourceId { get; init; }
    public string? ParticipantId { get; init; }
    public required string Kind { get; init; }
    public int FrameNumber { get; init; }
    public double TimestampMs { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int Fps { get; init; }
    public required string Health { get; init; }
}

public sealed class NativeMediaCoreFrameSourceSnapshot
{
    public required string AdapterId { get; init; }
    public required string Kind { get; init; }
    public required string Status { get; init; }
    public int SubscribedSourceCount { get; init; }
    public int LiveFrameCount { get; init; }
    public int StaleFrameCount { get; init; }
    public int DroppedFrameCount { get; init; }
    public int LowResolutionFrameCount { get; init; }
    public double? LastFrameTimestampMs { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed record NativeMediaCoreProgramFramePreview
{
    public int FrameNumber { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public string? RenderPlanId { get; init; }
    public string Renderer { get; init; } = "software";
    public string Health { get; init; } = "live";
    public string PixelFormat { get; init; } = "bgra";
    public byte[]? Bgra { get; init; }
    public string? BgraBase64 { get; init; }
    public NativeMediaCoreProgramSharedTexture? SharedTexture { get; init; }
}

public sealed record NativeMediaCoreProgramSharedTexture
{
    public string SharedHandleHex { get; init; } = string.Empty;
    public int Width { get; init; }
    public int Height { get; init; }
    public string Format { get; init; } = "B8G8R8A8_UNORM";
    public int FrameNumber { get; init; }
}

public sealed record NativeMediaCoreRenderedVideoSource
{
    public string LayerId { get; init; } = string.Empty;
    public string SourceId { get; init; } = string.Empty;
    public string ParticipantId { get; init; } = string.Empty;
    public string Kind { get; init; } = string.Empty;
}

public sealed record NativeMediaCoreProgramFrame
{
    public int FrameNumber { get; init; }
    public double TimestampMs { get; init; }
    public required string RenderPlanId { get; init; }
    public string? SceneId { get; init; }
    // Moves only when VideoSources' bindings move (#1426); compare per core epoch.
    public long Revision { get; init; }
    public IReadOnlyList<NativeMediaCoreRenderedVideoSource>? VideoSources { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int Fps { get; init; }
    public int LayerCount { get; init; }
    public NativeMediaCoreColorGrade ColorGrade { get; init; } = new();
    public required string Health { get; init; }
    public string? Warning { get; init; }
}

// What the core put on the Preview plan it last built (snapshot previewFrame, #1426).
public sealed record NativeMediaCorePreviewFrame
{
    public string? SceneId { get; init; }
    public long Revision { get; init; }
    public IReadOnlyList<NativeMediaCoreRenderedVideoSource>? VideoSources { get; init; }
}

// Where the core drew each video layer of the last plan it built for a bus (snapshot previewPlacement / programPlacement):
// canvas-relative 0..1, layout-placed routes and Tiles members included. Null on an older core.
public sealed record NativeMediaCorePlacement
{
    public string? SceneId { get; init; }
    public IReadOnlyList<NativeMediaCorePlacedBox>? Boxes { get; init; }
}

public sealed record NativeMediaCorePlacedBox
{
    public string LayerId { get; init; } = string.Empty;
    public string SourceId { get; init; } = string.Empty;
    public int Order { get; init; }
    public double X { get; init; }
    public double Y { get; init; }
    public double W { get; init; }
    public double H { get; init; }
    public double CropLeftPercent { get; init; }
    public double CropRightPercent { get; init; }
}

// The panelist tally's Preview bus (snapshot tallyPreview, #1426 fix round 1): the rendered Preview plus a pending
// Take's incoming sources until the delivered Program shows them. Same bus and revision as program-tally-fact.preview.
public sealed record NativeMediaCoreTallyPreview
{
    public string? SceneId { get; init; }
    public long Revision { get; init; }
    public IReadOnlyList<string>? Sources { get; init; }
}

public sealed record NativeMediaCoreProgramFrameTransport
{
    public string TransportId { get; init; } = "in-process-preview";
    public required string Status { get; init; }
    public int? FrameNumber { get; init; }
    public string? RenderPlanId { get; init; }
    public double? TimestampMs { get; init; }
    public double LatencyMs { get; init; }
    public string? Warning { get; init; }
}

public sealed record NativeMediaCoreCompositorState
{
    public required string Status { get; init; }
    public string? RenderPlanId { get; init; }
    public int ProgramFrameCount { get; init; }
    public int DroppedFrameCount { get; init; }
    public int DegradedFrameCount { get; init; }
    public string? LastReconfigureReason { get; init; }
    public NativeMediaCoreProgramFrame? LastFrame { get; init; }

    /// <summary><c>compositor.remoteVideoOutput</c>: the CVP Remote WHIP publisher (always present
    /// in cores with PR #1476; null from older cores).</summary>
    public NativeRemoteVideoOutputState? RemoteVideoOutput { get; init; }

    /// <summary><c>compositor.outputWatermark</c> (platform phase 2, contract P2): the trial output watermark's state.
    /// Always present in cores with P2; null from older cores.</summary>
    public OutputWatermarkFact? OutputWatermark { get; init; }
}

/// <summary>The core's trial output watermark (contract P2, docs/reference/output-watermark.md). <see cref="State"/> is
/// <c>off</c> | <c>on</c> | <c>unavailable</c> | <c>unsupported</c>; <see cref="Reason"/> is
/// <c>output-watermark-unavailable</c> when the stage failed open (outputs clean, loud warning).</summary>
public sealed record OutputWatermarkFact
{
    public string State { get; init; } = "off";
    public string? Reason { get; init; }
}

/// <summary>The fields of <c>compositor.remoteVideoOutput</c> the shell shows
/// (docs/reference/remote-video-whip.md). The core never puts the bearer token here.</summary>
public sealed record NativeRemoteVideoOutputState
{
    /// <summary>The set-remote-video-output revision this status describes (0 from an older core).</summary>
    public long Revision { get; init; }
    /// <summary>A parked failure the core says can clear by waiting (WhipPolicy isRetryableParkedReason).</summary>
    public bool Retryable { get; init; }
    public bool Enabled { get; init; }
    public bool Available { get; init; }
    /// <summary>off | starting | connecting | live | reconnecting | failed.</summary>
    public string State { get; init; } = "off";
    public string? Reason { get; init; }
    public string? Error { get; init; }
    public int Fps { get; init; }
    public int VideoKbps { get; init; }
    public double VideoKbpsOut { get; init; }
}

/// <summary>Answer to <c>set-remote-video-output</c>: accepted (with the status the core returned
/// at once), or refused with the core's reason id.</summary>
/// <param name="RequestRevision">Accepted: the revision the core gave this request (null from an older core).</param>
public sealed record RemoteVideoOutputAck(bool Accepted, string? Reason, string? Message, NativeRemoteVideoOutputState? Status, long? RequestRevision = null);

public sealed class NativeMediaCoreResolvedRoute
{
    public required string RouteId { get; init; }
    public required string Mode { get; init; }
    public required string AudioRole { get; init; }
    public string? SourceId { get; init; }
    public string? ParticipantId { get; init; }
    public string? Kind { get; init; }
    public required string Status { get; init; }
    public string? FitMode { get; init; }
    public double? SourceScale { get; init; }
    public double? SourceOffsetX { get; init; }
    public double? SourceOffsetY { get; init; }
    public NativeMediaCorePtz? Ptz { get; init; }
    public string? Warning { get; init; }
}

public sealed class NativeMediaCoreRenderPlanLayer
{
    public required string LayerId { get; init; }
    public required string Kind { get; init; }
    public string? SourceId { get; init; }
    public string? ParticipantId { get; init; }
    public string? OverlayId { get; init; }
    public int Order { get; init; }
    public string? RouteId { get; init; }
    public string? FitMode { get; init; }
    public double? SourceScale { get; init; }
    public double? SourceOffsetX { get; init; }
    public double? SourceOffsetY { get; init; }
    public NativeMediaCorePtz? Ptz { get; init; }
    public string? Position { get; init; }
}

public sealed class NativeMediaCorePtz
{
    public double Zoom { get; init; } = 1;
    public double Pan { get; init; }
    public double Tilt { get; init; }
}

public sealed class NativeMediaCoreRenderPlan
{
    public required string RenderPlanId { get; init; }
    public string? SceneId { get; init; }
    public NativeMediaCoreOutputProfile OutputProfile { get; init; } = new()
    {
        ProfileId = "1080p60",
        Resolution = "1920x1080"
    };
    public NativeMediaCoreColorGrade ColorGrade { get; init; } = new();
    public int SourceCount { get; init; }
    public int ResolvedRouteCount { get; init; }
    public IReadOnlyList<NativeMediaCoreRenderPlanLayer> Layers { get; init; } = [];
    public IReadOnlyList<NativeMediaCoreResolvedRoute> Routes { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed class NativeMediaCoreEncoderLifecycle
{
    public required string Status { get; init; }
    public double? PreparedAtMs { get; init; }
    public double? StartedAtMs { get; init; }
    public double? StoppedAtMs { get; init; }
    public required string LastTransition { get; init; }
}

public sealed class NativeMediaCoreEncoderTarget
{
    public required string TargetId { get; init; }
    public required string Destination { get; init; }
    public required string StreamKind { get; init; }
    public string? ParticipantId { get; init; }
    public required string Status { get; init; }
    public int AttachedFrameCount { get; init; }
    public string? Warning { get; init; }
}

public sealed class NativeMediaCoreEncoderSession
{
    public required string Status { get; init; }
    public string? RenderPlanId { get; init; }
    public int ProgramFrameCount { get; init; }
    public long EncoderQueueDroppedVideoFrames { get; init; }
    public long EncoderQueueDroppedAudioPackets { get; init; }
    public IReadOnlyList<NativeMediaCoreEncoderTarget> Targets { get; init; } = [];
    public NativeMediaCoreEncoderLifecycle Lifecycle { get; init; } = new() { Status = "idle", LastTransition = "idle" };
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed class NativeMediaCoreOutputHealth
{
    public required string Destination { get; init; }
    public required string Status { get; init; }
    public required string Message { get; init; }
    public int DroppedFrames { get; init; }
}

public sealed class NativeMediaCoreOutputSender
{
    public required string SenderId { get; init; }
    public required string Destination { get; init; }
    public required string Status { get; init; }
    public double? StartedAtMs { get; init; }
    public double? StoppedAtMs { get; init; }
    public int? LastFrameNumber { get; init; }
    public int FramesSent { get; init; }
    public int RetryCount { get; init; }
    public double BitrateMbps { get; init; }
    public long AudioFramesSent { get; init; }
    public long AudioBytesSent { get; init; }
    public int AudioChannels { get; init; }
    public int AudioSampleRate { get; init; }
    public string? Warning { get; init; }
    public string? LastError { get; init; }
    public string? LastResultCode { get; init; }
    public string? RuntimeDetail { get; init; }
    /// <summary>
    /// PR22: the destination's truthful lifecycle and terminal outcome. Absent on
    /// a core that predates it — treat absence as unknown, never as healthy.
    /// </summary>
    public CoreVideoPro.MediaCore.Contracts.OutputLifecycle? Lifecycle { get; init; }
    public NativeMediaCoreSenderBackpressure? Backpressure { get; init; }
    /// <summary>#1612: does the encoded video carry Program (GPU-direct senders)? Null from a core without it.</summary>
    public NativeMediaCoreSenderVideoPicture? VideoPicture { get; init; }
    /// <summary>The encode path the last start took (null until a start decided it).</summary>
    public NativeMediaCoreSenderEncodePath? EncodePath { get; init; }
}

/// <summary>The sender's <c>encodePath</c> node (Phase 4 O4e; #1612 adds source and sizes).</summary>
public sealed class NativeMediaCoreSenderEncodePath
{
    /// <summary>gpu-direct | cpu-fallback.</summary>
    public string Path { get; init; } = "";
    public string Reason { get; init; } = "";
    public string Codec { get; init; } = "";
    /// <summary>program (the Program texture, any size) | tap (the 1920x1080 NV12 tap, scaled by FFmpeg).</summary>
    public string Source { get; init; } = "";
    public int SourceWidth { get; init; }
    public int SourceHeight { get; init; }
    public int EncodeWidth { get; init; }
    public int EncodeHeight { get; init; }
}

/// <summary>The sender's <c>videoPicture</c> node (#1612, native EncodedPictureWatch over the last 3 s).</summary>
public sealed class NativeMediaCoreSenderVideoPicture
{
    /// <summary>unknown | ok | static | blank. Only "blank" is a failure: under the floor while Program moved.</summary>
    public string State { get; init; } = "unknown";
    public double BytesPerFrame { get; init; }
    public double FloorBytesPerFrame { get; init; }
    public int EncodeWidth { get; init; }
    public int EncodeHeight { get; init; }
}

public sealed class NativeMediaCoreSenderBackpressure
{
    /// <summary>The destination's own pressure recommendation (1 = none). Since #538 the
    /// compositor no longer applies it; <see cref="AppliedDivisor"/> is the real export rate.</summary>
    public int Divisor { get; init; } = 1;
    public int AppliedDivisor { get; init; }
    public int Level { get; init; }
    /// <summary>Wall-clock age (ms) of the oldest chunk still queued for send at the observation
    /// that drove the last decision; 0 between stalls.</summary>
    public double BufferedMs { get; init; }
    public string? LastReason { get; init; }
}

/// <summary>One row of the core's <c>sources</c> node: the source bus's own per-source health
/// (<c>producing</c> | <c>warming</c> | <c>stalled</c> | <c>failed</c> | <c>idle</c>). The bus calls a
/// source <c>stalled</c> 200 ms after its last NEW frame: a fast diagnostic signal, not the 1.5 s
/// on-air cut. Bound typed for #1074 (the network-congestion status line); before that it was
/// only reachable from <see cref="NativeMediaCoreStateSnapshot.RawJson"/>.</summary>
public sealed class NativeMediaCoreSourceHealth
{
    public required string SourceId { get; init; }
    /// <summary>zoom | capture | media | still | composed | test.</summary>
    public string Kind { get; init; } = "";
    public string Health { get; init; } = "idle";
    public bool HasVideo { get; init; }
    public bool HasAudio { get; init; }
    public string? DisplayName { get; init; }
    /// <summary>Milliseconds since this source's last NEW frame on the bus's own clock; null before
    /// the first frame, and on a core that predates the field (#1074 review). Compare against the
    /// 1.5 s on-air stall rule, not <see cref="Health"/>'s 200 ms diagnostic.</summary>
    public double? SinceLastNewFrameMs { get; init; }
    public string Liveness { get; init; } = "";
    public string OnAir { get; init; } = "";
    public double? LastSampleAgeMs { get; init; }
    public string LossReason { get; init; } = "";
    public double? FailInMs { get; init; }
    public bool DropoutPolicyApplies { get; init; }
    public string DropoutPolicy { get; init; } = "hold";

}

public sealed class NativeMediaCoreOutputSenderSession
{
    public required string Status { get; init; }
    public int ActiveSenderCount { get; init; }
    public IReadOnlyList<NativeMediaCoreOutputSender> Senders { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

// Read model for the virtual-camera snapshot block (virtual-camera-spec V2/V4).
// Mirrors MediaCore::virtualCameraState(). status: off | starting | live | failed.
public sealed class NativeMediaCoreVirtualCameraResolution
{
    public int Width { get; init; }
    public int Height { get; init; }
}

public sealed class NativeMediaCoreVirtualCamera
{
    public bool FramerEnabled { get; init; }
    public string FramerState { get; init; } = "off";
    public string FramerWarning { get; init; } = string.Empty;
    public long FramerFrames { get; init; }
    public long FramerFailures { get; init; }
    public bool Enabled { get; init; }
    public string Status { get; init; } = "off";
    public string DeviceName { get; init; } = "CoreVideo Pro Camera";
    public NativeMediaCoreVirtualCameraResolution Resolution { get; init; } = new();
    public int Fps { get; init; }
    public long FramesPublished { get; init; }
    public string Warning { get; init; } = string.Empty;
}

public sealed class NativeMediaCoreRecordingWriteQueue
{
    public string? LastOverflowReason { get; init; }
    public long Depth { get; init; }
    public long HighWater { get; init; }
    public long Queued { get; init; }
    public long Accepted { get; init; }
    public long CompletedCalls { get; init; }
    public long Dropped { get; init; }
    public long StartupDropped { get; init; }
    public long DroppedAudio { get; init; }
    public long StartupDroppedAudio { get; init; }
    public long QueuedAudioSamples { get; init; }
    public long HighWaterBytes { get; init; }
    public long OldestQueuedAgeMs { get; init; }
}

public sealed class NativeMediaCoreRecordingStream
{
    public NativeMediaCoreRecordingWriteQueue? WriteQueue { get; init; }
    public required string Kind { get; init; }
    /// <summary>Canonical ISO source id (`zoom:&lt;pid&gt;` / `capture:&lt;id&gt;`); ISO streams only.</summary>
    public string? SourceId { get; init; }
    public string? ParticipantId { get; init; }
    /// <summary>Sanitized roster/display name used for the on-disk ISO file (ISO streams).</summary>
    public string? DisplayName { get; init; }
    public required string Path { get; init; }
    public required string Status { get; init; }
    public int FramesWritten { get; init; }
    public long? MuxVideoFrameCount { get; init; }
    /// <summary>1-based ISO number (matches ISO-NN in the file name); ISO streams only, absent otherwise.</summary>
    public int? IsoIndex { get; init; }
    /// <summary>Cumulative video encode work for this writer, microseconds; absent until measured.</summary>
    public long? VideoWorkUs { get; init; }
    /// <summary>Writer frame rate as reported by the core; absent when not reported (never defaulted).</summary>
    public double? FrameRate { get; init; }
    /// <summary>Per-source audio sample-frames muxed into this ISO's raw-stem AAC track (ISO-2).</summary>
    public long AudioSamples { get; init; }
    public int DroppedFrames { get; init; }
    public long BytesWritten { get; init; }
    public string? EncoderPath { get; init; }
    public string? FallbackReason { get; init; }
    /// <summary>True when this ISO carries an audio track (a paired capture mic / Zoom stem).</summary>
    public bool HasAudio { get; init; }
    public string? Warning { get; init; }
}

public sealed record NativeMediaCoreRecordingSession
{
    public int WriteQueueDepth { get; init; }
    public string? QueueSettingWarning { get; init; }
    public CoreVideoPro.MediaCore.Contracts.OutputLifecycle? Lifecycle { get; init; }
    public required string SessionId { get; init; }
    public bool Active { get; init; }
    public required string Status { get; init; }
    public required string WriterStatus { get; init; }
    public double StartedAtMs { get; init; }
    public double? StoppedAtMs { get; init; }
    public double ElapsedMs { get; init; }
    public required string TargetFolder { get; init; }
    public required string FilenamePrefix { get; init; }
    public required string Format { get; init; }
    public required string Quality { get; init; }
    public NativeMediaCoreRecordingEncoder Encoder { get; init; } = new();
    public double EstimatedDiskRateMBps { get; init; }
    public required string ProgramPath { get; init; }
    public IReadOnlyList<NativeMediaCoreRecordingStream> Streams { get; init; } = [];
    public NativeMediaCoreRecordingProof? Proof { get; init; }
    public int TotalFramesWritten { get; init; }
    public int TotalDroppedFrames { get; init; }
    public long TotalBytesWritten { get; init; }
    public string? Warning { get; init; }
    public string? Error { get; init; }
    /// <summary>Structured ISO encoder-placement verdict (#935); absent when no ISO was selected.</summary>
    public NativeMediaCoreIsoAdmission? IsoAdmission { get; init; }
    /// <summary>Why Record has not opened yet (#1042), e.g. "waiting for encoder capacity probe"; absent otherwise.</summary>
    public string? Detail { get; init; }
}

public sealed record NativeMediaCoreIsoAdmission
{
    public string? Decision { get; init; }
    public string? Code { get; init; }
    public string? Message { get; init; }
    public int HardwareCount { get; init; }
    public int SoftwareCount { get; init; }
    public int UnplacedCount { get; init; }
    public int? AdmissibleIsoCount { get; init; }
    public bool Probed { get; init; }
    public string? ProbeStatus { get; init; }
    public string? Capacity { get; init; }
    public string? Workload { get; init; }
    /// <summary>#1042: ms arm blocked for an in-flight capacity probe.</summary>
    public long ArmWaitMs { get; init; }
    /// <summary>#1042: not-started | cached | timed-out | discarded.</summary>
    public string? ArmWaitOutcome { get; init; }
}

public sealed class NativeMediaCoreRecordingProof
{
    public double DurationMs { get; init; }
    public int ProgramFrameCount { get; init; }
    public int IsoFrameCount { get; init; }
    public long AudioPacketsObserved { get; init; }
    public bool AudioPresent { get; init; }
    public long AudioSampleCount { get; init; }
    public int AudioChannels { get; init; }
    public int AudioSampleRate { get; init; }
    public long EncoderQueueDroppedVideoFrames { get; init; }
    public long EncoderQueueDroppedAudioPackets { get; init; }
    public bool MetadataValid { get; init; }
    public string? ContainerFormat { get; init; }
    public string? VideoCodec { get; init; }
    public string? AudioCodec { get; init; }
    public int AudioBitrateKbps { get; init; }
    public double TargetBitrateMbps { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public int FrameRate { get; init; }
    public int FailureCount { get; init; }
    public int RecoveryCount { get; init; }
}

public sealed class NativeMediaCoreRecordingEncoder
{
    public string Codec { get; init; } = "h264";
    /// <summary>#935: MEASURED. True only when the Program writer's instantiated encoder MFT is hardware.</summary>
    public bool HardwareAccelerated { get; init; }
    /// <summary>Hardware MFTs were requested. Not evidence of what Program uses.</summary>
    public bool HardwareRequested { get; init; }
    /// <summary>#935: measured "hardware" | "software"; null until Program began writing.</summary>
    public string? EncoderPath { get; init; }
    public double TargetBitrateMbps { get; init; }
}

public sealed class NativeMediaCoreParticipantAudioChannel
{
    public required string ParticipantId { get; init; }
    public int InputLevel { get; init; }
    public int OutputLevel { get; init; }
    public double GainDb { get; init; }
    public double RmsDbfs { get; init; } = -60;
    public double PeakDbfs { get; init; } = -60;
    // #481: PRE-MUTE input meters (measured before mute/fader in the core).
    // RmsDbfs/PeakDbfs above are the honest OUTPUT meters and read silence
    // when muted by design - these let the A1 see a muted guest is talking.
    public double InputRmsDbfs { get; init; } = -60;
    public double InputPeakDbfs { get; init; } = -60;
    // C7b: live compressor gain reduction in dB (0 = idle/not engaged).
    public double GainReductionDb { get; init; }
    public double? ManualGainDb { get; init; }
    public double? Pan { get; init; }
    public bool Solo { get; init; }
    public IReadOnlyList<NativeMediaCoreAudioPluginInsert> PluginInserts { get; init; } = [];
    public bool NoiseSuppression { get; init; }
    public bool LimiterActive { get; init; }
    public bool Muted { get; init; }
    public required string Status { get; init; }
}

public sealed class NativeMediaCoreAudioPluginInsert
{
    public required string Name { get; init; }
    public required string Format { get; init; }
    public required string Status { get; init; }
    public bool ProcessingEnabled { get; init; }
}

// VST host P1 (docs/vst-host-spec.md): out-of-process plugin discovery state.
// System.Text.Json camelCase auto-binds pluginHost/plugins from the snapshot.
public sealed class NativeMediaCorePluginHost
{
    public string Status { get; init; } = "absent";
    public IReadOnlyList<NativeMediaCorePluginInfo> Plugins { get; init; } = [];
    public NativeMediaCorePluginHostServe Serve { get; init; } = new();
}

public sealed class NativeMediaCorePluginHostServe
{
    public bool Running { get; init; }
    public long Exchanges { get; init; }
    public long DeadlineMisses { get; init; }
    public string ActivePlugin { get; init; } = string.Empty;
    public int StatusCode { get; init; }
    public string LastError { get; init; } = string.Empty;
    public int EditorStatusCode { get; init; }
    public string EditorActivePlugin { get; init; } = string.Empty;
    public string EditorLastError { get; init; } = string.Empty;
    // A3: the active plugin's reported latency (0 = none). Feeds the
    // per-insert latency badge; the core compensates the mix + recording PTS.
    public long LatencySamples { get; init; }
    public double LatencyMs { get; init; }
    // A2: generic parameter surface for the ACTIVE selection. Params carries
    // the first 64 by controller index; ParamTotalCount is the plugin's real
    // total ("64 of 511 shown"). ParamValuesGeneration moves whenever any
    // published value changed (editor knob turns) — the shell's state-capture
    // debounce keys off it.
    public string ParamPluginClass { get; init; } = string.Empty;
    public int ParamTotalCount { get; init; }
    public long ParamListGeneration { get; init; }
    public long ParamValuesGeneration { get; init; }
    public IReadOnlyList<NativeMediaCoreVstParam> Params { get; init; } = [];
    // A1: serve respawn backoff telemetry. GaveUp means the isolated host
    // crashed repeatedly and the insert stays auto-bypassed (audio flows
    // unprocessed) until the operator re-selects the plug-in or reopens its
    // controls.
    public NativeMediaCorePluginHostRespawn Respawn { get; init; } = new();
}

public sealed class NativeMediaCoreVstParam
{
    public long Id { get; init; }
    public string Title { get; init; } = string.Empty;
    public string Units { get; init; } = string.Empty;
    public string Display { get; init; } = string.Empty;
    public int StepCount { get; init; }
    public double Normalized { get; init; }
}

public sealed class NativeMediaCorePluginHostRespawn
{
    public int Attempts { get; init; }
    public bool GaveUp { get; init; }
}

public sealed class NativeMediaCorePluginInfo
{
    public string Id { get; init; } = string.Empty;
    public string Name { get; init; } = string.Empty;
    public string Vendor { get; init; } = string.Empty;
    public string Probe { get; init; } = "pending";
    public IReadOnlyList<string> ClassNames { get; init; } = [];

    /// <summary>Probe verdict in operator words (U1a). Core emits pending|pass|fail.</summary>
    public string ProbeLabel => Probe switch
    {
        "pass" => "Ready",
        "fail" => "Failed validation",
        _ => "Not validated yet",
    };
}

/// <summary>
/// BS.1770 loudness + true-peak of the POST-mastering master bus (the core
/// meters the routed master AFTER processMasteringChain ran — B2 rack meters).
/// Values are LUFS/dBTP; -120 = meter not primed yet.
/// </summary>
public sealed class NativeMediaCoreMasterMeter
{
    public double MomentaryLufs { get; init; } = -120.0;
    public double ShortTermLufs { get; init; } = -120.0;
    public double IntegratedLufs { get; init; } = -120.0;
    public double TruePeakDbfs { get; init; } = -120.0;
    public int WindowMs { get; init; }
}

public sealed class NativeMediaCoreAudioMixSession
{
    public required string Status { get; init; }
    public int MasterLevel { get; init; }
    public double LoudnessLufs { get; init; }
    public NativeMediaCoreMasterMeter MasterMeter { get; init; } = new();
    public NativeMediaCorePluginHost PluginHost { get; init; } = new();
    public bool LimiterEnabled { get; init; } = true;
    public bool LimiterActive { get; init; }
    public bool MasteringEnabled { get; init; }
    public double MasteringRideDb { get; init; }
    public int MixedFrameCount { get; init; }
    public bool MonitorEnabled { get; init; }
    public string? MonitorStatus { get; init; }
    public string? MonitorDeviceId { get; init; }
    public string? MonitorDeviceName { get; init; }
    public double MonitorVolume { get; init; }
    public NativeMediaCoreMonitorControl? MonitorControl { get; init; }
    public int MonitorFramesPlayed { get; init; }
    public long MonitorQueueDroppedFrames { get; init; }
    public long MonitorIntentRevision { get; init; }
    public IReadOnlyList<NativeMediaCoreParticipantAudioChannel> Participants { get; init; } = [];
    public required string Summary { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed class NativeMediaCoreMonitorControl
{
    public string AuthorityEpoch { get; init; } = string.Empty;
    public long Revision { get; init; }
    public NativeMediaCoreMonitorControlResult? LastResult { get; init; }
    public IReadOnlyList<NativeMediaCoreMonitorControlResult> RecentResults { get; init; } = [];
}

public sealed class NativeMediaCoreMonitorControlResult
{
    public string OperationId { get; init; } = string.Empty;
    public string Status { get; init; } = string.Empty;
    public string AuthorityEpoch { get; init; } = string.Empty;
    public long Revision { get; init; }
    public long ExpectedRevision { get; init; }
}

public sealed class NativeMediaCoreCaptionCue
{
    public required string Text { get; init; }
    public string? Speaker { get; init; }
    public double AtMs { get; init; }
}

public sealed class NativeMediaCoreCaptionTrack
{
    public bool Enabled { get; init; }
    public required string Status { get; init; }
    public NativeMediaCoreCaptionCue? CurrentCue { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed class NativeMediaCoreBrandKit
{
    public required string Name { get; init; }
    public required string BrandColor { get; init; }
    public required string AccentColor { get; init; }
    public required string BackgroundColor { get; init; }
    public required string FontFamily { get; init; }
    public int AppliedOverlayCount { get; init; }
    public required string Summary { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed class NativeMediaCoreOverlayAssetState
{
    public required string OverlayId { get; init; }
    public required string Kind { get; init; }
    public required string Position { get; init; }
    public string? SourceId { get; init; }
    public string? SourceName { get; init; }
    public string? Title { get; init; }
    public string? Org { get; init; }
    public string? Text { get; init; }
    public required string KeyPosition { get; init; }
    public required string KeyPhase { get; init; }
    public double KeyProgress { get; init; }
    public required string Keyer { get; init; }
    public int BuildInMs { get; init; }
    public int BuildOutMs { get; init; }
    public bool Visible { get; init; }
}

public sealed class NativeMediaCoreOverlayState
{
    public required string Status { get; init; }
    public int OverlayCount { get; init; }
    public int LowerThirdCount { get; init; }
    public int OnAirCount { get; init; }
    public int BuildingCount { get; init; }
    public int HiddenCount { get; init; }
    public IReadOnlyList<NativeMediaCoreOverlayAssetState> Overlays { get; init; } = [];
    public required string Summary { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

/// <summary>
/// One media source's TRANSPORT state, as the core publishes it in the snapshot's
/// <c>mediaSources</c> node (#535 slice 3b). This is the shell's ONLY source of truth for
/// whether a clip is rolling: there is no playback key, no go-live generation and no
/// shell-side paused set any more.
///
/// <see cref="SourceId"/> is <c>media:&lt;assetId&gt;</c> for a routed asset or
/// <c>background:&lt;assetId&gt;</c> for a scene background. <see cref="State"/> is
/// "cued" | "live" | "paused" | "ended". <see cref="DurationMs"/> is -1 when unknown.
/// The node is published UNCONDITIONALLY (empty array when nothing is routed), so an absent
/// row means "not routed", never "the core did not say".
/// </summary>
public sealed record NativeMediaCoreMediaSource
{
    public required string SourceId { get; init; }
    public string? MediaAssetId { get; init; }
    public required string State { get; init; }
    public bool Loop { get; init; }
    public bool OnProgram { get; init; }
    public bool OnPreview { get; init; }
    public double PositionMs { get; init; }
    public double DurationMs { get; init; } = -1;

    // #701 frame-delivery trace. Null on a core older than 2026-10-03. Ages are
    // milliseconds at the core's snapshot time; -1 means never.
    public double? DecodedVideoFrames { get; init; }
    public double? LastDecodedAgeMs { get; init; }
    public double? PresentedVideoFrames { get; init; }
    public double? LastPresentedAgeMs { get; init; }
    public double? VideoQueued { get; init; }
    public double? DecoderRestarts { get; init; }

    /// <summary>#1577: the clip's audio: "ok", "none" (no audio track), "converting" (an FFmpeg copy of audio
    /// Media Foundation refused is being made), "unavailable" (nothing can play it) or "unknown" (the decoder
    /// cannot say). Null on an older core.</summary>
    public string? AudioStatus { get; init; }

    /// <summary>#1590: how the clip's picture is decoded: "hardware" (GPU decode, GPU frames to the compositor),
    /// "software" (CPU decode and colour conversion) or "unknown" (nothing decoded yet, a still, or the decoder
    /// cannot say). Null on an older core.</summary>
    public string? VideoDecode { get; init; }

    /// <summary>#1590: why <see cref="VideoDecode"/> is "software" (for example "residency-budget: ..." or "no GPU
    /// compositor"); empty when hardware. Null on an older core.</summary>
    public string? VideoDecodeReason { get; init; }
}

public sealed class NativeMediaCoreMediaPlaybackState
{
    public required string Status { get; init; }
    public string? MediaAssetId { get; init; }
    public string? MediaAssetName { get; init; }
    public string? MediaAssetKind { get; init; }
    public string? MediaAssetPath { get; init; }
    public string? MediaPlaybackKey { get; init; }
    public bool Playing { get; init; }
    public required string Summary { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public sealed class NativeMediaCoreOperatorAction
{
    public required string ActionId { get; init; }
    public required string Severity { get; init; }
    public required string Area { get; init; }
    public required string Title { get; init; }
    public required string Detail { get; init; }
    public string? Command { get; init; }
    public string? RelatedId { get; init; }
}

public sealed class NativeMediaCoreEvent
{
    public required string EventId { get; init; }
    public double AtMs { get; init; }
    public required string Severity { get; init; }
    public required string Area { get; init; }
    public required string Title { get; init; }
    public required string Detail { get; init; }
    public string? RelatedId { get; init; }
    public string? CommandType { get; init; }
}

public sealed record NativeMediaCoreDiagnosticsSnapshot
{
    public AudioOwnerObservation? AudioObservation { get; init; }
    public long AppliedControlRevision { get; init; }
    public double GeneratedAtMs { get; init; }
    public string? SceneId { get; init; }
    public int RouteCount { get; init; }
    public int FrameCount { get; init; }
    public int ProgramFrameCount { get; init; }
    public IReadOnlyList<string> Outputs { get; init; } = [];
    public NativeMediaCoreOutputProfile OutputProfile { get; init; } = new()
    {
        ProfileId = "1080p60",
        Resolution = "1920x1080"
    };
    public IReadOnlyList<NativeMediaCoreOutputHealth> OutputHealth { get; init; } = [];
    public NativeMediaCoreOutputSenderSession OutputSenderSession { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreFrameSourceSnapshot SourceSnapshot { get; init; } = new()
    {
        AdapterId = "idle",
        Kind = "zoom-sdk",
        Status = "idle"
    };
    public NativeMediaCoreRenderPlan RenderPlan { get; init; } = new() { RenderPlanId = "idle" };
    public NativeMediaCoreCompositorState Compositor { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreProgramFrame? ProgramFrame { get; init; }
    public NativeMediaCoreProgramFramePreview? ProgramFramePreview { get; init; }
    public NativeMediaCoreProgramFrameTransport ProgramTransport { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreEncoderSession EncoderSession { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreRecordingSession? Recording { get; init; }
    public NativeMediaCoreAudioMixSession AudioMixSession { get; init; } = new() { Status = "idle", Summary = "Idle" };
    public NativeMediaCoreAudioRoutingMatrix AudioRoutingMatrix { get; init; } = new()
    {
        Status = "idle",
        Summary = "Audio routing matrix idle."
    };
    public NativeMediaCoreCaptureAudioSources CaptureAudioSources { get; init; } = new()
    {
        Status = "idle",
        Summary = "Capture audio source pairing idle."
    };
    public NativeMediaCoreCaptionTrack CaptionTrack { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreBrandKit BrandKit { get; init; } = new()
    {
        Name = "Default",
        BrandColor = "#111111",
        AccentColor = "#3366ff",
        BackgroundColor = "#000000",
        FontFamily = "Inter",
        Summary = "Idle"
    };
    public NativeMediaCoreOverlayState OverlayState { get; init; } = new()
    {
        Status = "idle",
        Summary = "No overlays."
    };
    public NativeMediaCoreMediaPlaybackState MediaPlayback { get; init; } = new()
    {
        Status = "idle",
        Summary = "No media asset selected."
    };
    public IReadOnlyList<NativeMediaCoreOperatorAction> OperatorActions { get; init; } = [];
    public IReadOnlyList<NativeMediaCoreEvent> EventLog { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
    public IReadOnlyList<string> LastCommandTypes { get; init; } = [];
}

/// <summary>
/// Deterministic on-device AI director recommendation, surfaced by the native
/// core in the snapshot. Mirrors the C++ Director kernel (native/src/core/Director.h)
/// and the TS protocol type MediaCoreAutoProduction.
/// </summary>
public sealed record NativeMediaCoreAutoProduction
{
    public NativeDirectorPolicy? Policy { get; init; }
    public string RuleId { get; init; } = string.Empty;
    public string RecommendedSceneId { get; init; } = string.Empty;
    public int Confidence { get; init; }
    public string Rationale { get; init; } = string.Empty;
    public IReadOnlyList<NativeDirectorSlotBinding> SlotBindings { get; init; } = [];
}

public sealed record NativeDirectorPolicy
{
    public bool PreferScreenShare { get; init; } = true;
    public int PanelGuestThreshold { get; init; } = 4;
}

public sealed record NativeDirectorSlotBinding
{
    public int SlotIndex { get; init; }
    public string PersonId { get; init; } = string.Empty;
    public string SourceId { get; init; } = string.Empty;
}

public sealed record NativeMediaCorePreviewScene
{
    public long Revision { get; init; }
    public string? SceneId { get; init; }
    public int RouteCount { get; init; }
    public int LayerCount { get; init; }
    public bool Composite { get; init; }
}

public sealed record NativeZoomGuestAvSyncSetting
{
    public string ParticipantId { get; init; } = string.Empty;
    public int OffsetMs { get; init; }
}

public sealed record NativeZoomGuestAvSyncAck
{
    public int OffsetMs { get; init; }
    public long Revision { get; init; }
}

public sealed record NativeGraphicsKeyPreview
{
    public string State { get; init; } = "";
    public int Width { get; init; }
    public int Height { get; init; }
}

/// <summary>The snapshot's "takeTransition" node (core <c>CoreStateCapture</c>): the last Take's operation.
/// <c>Status</c> is "idle", "warming" (a cold Take holds the outgoing shot until the clip is ready),
/// "active" or "completed".</summary>
public sealed record NativeTakeTransitionState
{
    public string OperationId { get; init; } = "";
    public string Mode { get; init; } = "";
    public double DurationMs { get; init; }
    public double Progress { get; init; }
    public string Status { get; init; } = "";
    /// <summary>The cold sources the hold still waits for ("media:&lt;assetId&gt;", "background:&lt;assetId&gt;"),
    /// in the core's order. Empty unless <see cref="Status"/> is "warming"; absent on an older core.</summary>
    public IReadOnlyList<string> ColdSourceIds { get; init; } = [];
    public bool IsWarming => string.Equals(Status, "warming", StringComparison.Ordinal);
}

public sealed record NativeMediaCoreStateSnapshot
{
    public bool? ProgramBlackout { get; init; }
    public double ProgramBlackoutOpacity { get; init; }
    /// <summary>Latest admitted engine capture observation; absent peers remain unknown.</summary>
    public bool? RawMediaActive { get; init; }
    public AudioOwnerObservation? AudioObservation { get; init; }
    public long AppliedControlRevision { get; init; }
    public IReadOnlyList<NativeCaptureDeviceStatus> CaptureDevices { get; init; } = [];
    /// <summary>Browser sources and their frame counters (OGraf lane 1 Task 6, #1571). Not bound by the serializer:
    /// <c>CoreProtocolParser.ParseBrowserSources</c> parses each row on its own, so a malformed row never costs the
    /// whole snapshot.</summary>
    [JsonIgnore]
    public IReadOnlyList<NativeMediaCoreBrowserSource> BrowserSources { get; init; } = [];
    public JsonElement? ProgramBuffer { get; init; }
    public CoreVideoPro.MediaCore.Contracts.DeliveryEvidenceObservation? DeliveryEvidence { get; init; }
    public NativeMediaCorePreviewScene? PreviewScene { get; init; }
    public string? SceneId { get; init; }
    /// <summary>The scene actually on Program (snapshot "onAirSceneId", lossless cold cut Task 6). It is the
    /// OUTGOING scene while a cold Take holds the old shot, then the same as <see cref="SceneId"/>. Null on an
    /// older core; the shell then treats <c>ActiveSceneId</c> as on air.</summary>
    public string? OnAirSceneId { get; init; }
    /// <summary>The last Take's operation (snapshot "takeTransition"). Status "warming" while the core holds
    /// the outgoing shot for a cold clip, then "active" / "completed". Null on a core that sends none.</summary>
    public NativeTakeTransitionState? TakeTransition { get; init; }
    public int RouteCount { get; init; }
    public int FrameCount { get; init; }
    public IReadOnlyList<NativeMediaCoreFrame> Frames { get; init; } = [];
    public NativeMediaCoreFrameSourceSnapshot SourceSnapshot { get; init; } = new()
    {
        AdapterId = "idle",
        Kind = "zoom-sdk",
        Status = "idle"
    };
    public NativeMediaCoreProgramFrame? ProgramFrame { get; init; }
    public NativeMediaCorePreviewFrame? PreviewFrame { get; init; }
    public NativeMediaCorePlacement? PreviewPlacement { get; init; }
    public NativeMediaCorePlacement? ProgramPlacement { get; init; }
    public NativeMediaCoreTallyPreview? TallyPreview { get; init; }
    public NativeMediaCoreProgramFramePreview? ProgramFramePreview { get; init; }
    public int ProgramFrameCount { get; init; }
    public NativeMediaCoreProgramFrameTransport ProgramTransport { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreCompositorState Compositor { get; init; } = new() { Status = "idle" };
    public int OverlayCount { get; init; }
    public IReadOnlyList<string> Outputs { get; init; } = [];
    public IReadOnlyList<string> IsoParticipantIds { get; init; } = [];
    public IReadOnlyList<NativeZoomGuestAvSyncSetting> ZoomGuestAvSync { get; init; } = [];
    public long ZoomGuestAvSyncRevision { get; init; }
    public NativeMediaCoreOutputProfile OutputProfile { get; init; } = new()
    {
        ProfileId = "1080p60",
        Resolution = "1920x1080"
    };
    public IReadOnlyList<NativeMediaCoreOutputHealth> OutputHealth { get; init; } = [];
    public NativeMediaCoreOutputSenderSession OutputSenderSession { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreVirtualCamera VirtualCamera { get; init; } = new();
    public int SourceCount { get; init; }
    public int ResolvedRouteCount { get; init; }
    public NativeMediaCoreRenderPlan RenderPlan { get; init; } = new() { RenderPlanId = "idle" };
    public NativeMediaCoreEncoderSession EncoderSession { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreRecordingSession? Recording { get; init; }
    public NativeMediaCoreAudioMixSession AudioMixSession { get; init; } = new() { Status = "idle", Summary = "Idle" };
    public NativeMediaCoreAudioRoutingMatrix AudioRoutingMatrix { get; init; } = new()
    {
        Status = "idle",
        Summary = "Audio routing matrix idle."
    };
    public NativeMediaCoreCaptureAudioSources CaptureAudioSources { get; init; } = new()
    {
        Status = "idle",
        Summary = "Capture audio source pairing idle."
    };
    public NativeMediaCoreCaptionTrack CaptionTrack { get; init; } = new() { Status = "idle" };
    public NativeMediaCoreBrandKit BrandKit { get; init; } = new()
    {
        Name = "Default",
        BrandColor = "#111111",
        AccentColor = "#3366ff",
        BackgroundColor = "#000000",
        FontFamily = "Inter",
        Summary = "Idle"
    };
    public NativeMediaCoreOverlayState OverlayState { get; init; } = new()
    {
        Status = "idle",
        Summary = "No overlays."
    };
    public NativeMediaCoreMediaPlaybackState MediaPlayback { get; init; } = new()
    {
        Status = "idle",
        Summary = "No media asset selected."
    };
    /// <summary>Per-source media transport rows (#535 slice 3b). Empty, never null.</summary>
    public IReadOnlyList<NativeMediaCoreMediaSource> MediaSources { get; init; } = [];
    /// <summary>The source bus's per-source health rows (the core's <c>sources</c> node, #1074).
    /// Empty, never null; empty also when the core predates the typed binding.</summary>
    public IReadOnlyList<NativeMediaCoreSourceHealth> Sources { get; init; } = [];
    public IReadOnlyList<NativeMediaCoreOperatorAction> OperatorActions { get; init; } = [];
    public IReadOnlyList<NativeMediaCoreEvent> EventLog { get; init; } = [];
    public NativeMediaCoreDiagnosticsSnapshot Diagnostics { get; init; } = new();
    public IReadOnlyList<string> LastCommandTypes { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
    /// <summary>Deterministic on-device AI director scene recommendation from the native core.</summary>
    public NativeGraphicsState? Graphics { get; init; }
    /// <summary>The leased Studio key preview's state: unsupported, off, starting or live (W4 Task 4.4).</summary>
    public NativeGraphicsKeyPreview? GraphicsKeyPreview { get; init; }
    /// <summary>The eyedropper node (graphics styles slice 3); null from an older core.</summary>
    public NativeColourSampleState? ColourSample { get; init; }
    public NativeMediaCoreAutoProduction? AutoProduction { get; init; }
    /// <summary>Optional wire field: Zoom meeting state (e.g. in_meeting, idle). Stub until native core publishes it.</summary>
    public string? MeetingState { get; init; }
    public string? RosterEpoch { get; init; }
    public long RosterRevision { get; init; }
    /// <summary>Optional wire field: active breakout room id. Stub until native core publishes it.</summary>
    public string? BreakoutRoomId { get; init; }
    /// <summary>Optional wire field: active breakout room label.</summary>
    public string? BreakoutRoomName { get; init; }
    public NativeScreenShareState? ScreenShare { get; init; }
    /// <summary>The Zoom feed (#1538 phase 2): the core's <c>zoomFeed</c> node; null = a core without it.</summary>
    public MediaCoreZoomFeedState? ZoomFeed { get; init; }
    /// <summary>The core's operator alerts (#1562): <c>operatorAlerts</c>; null = a core without it.</summary>
    public MediaCoreOperatorAlerts? OperatorAlerts { get; init; }
    /// <summary>The Studio footer's RENDER cell: the core's <c>renderTiming</c>; null = a core without it.</summary>
    public MediaCoreRenderTiming? RenderTiming { get; init; }
    public NativeSpeakerControlState? SpeakerControl { get; init; }
    /// <summary>Live Zoom roster from media-core sync when the engine is connected.</summary>
    public string? ActiveSpeakerId { get; init; }
    public IReadOnlyList<RawParticipantEvent> Participants { get; init; } = [];
    /// <summary>Latest per-source Zoom SDK subscription evidence, retained for
    /// operator-facing source diagnostics instead of being collapsed into only
    /// aggregate frame counters.</summary>
    public IReadOnlyList<ZoomMediaSpineSubscription> ZoomSubscriptions { get; init; } = [];

    /// <summary>The core's OWN session-state JSON for this tick, exactly as it arrived on the
    /// wire (after the recording-lifecycle validation rewrite, which is the same text the typed
    /// properties above were bound from).
    ///
    /// This record binds only the nodes the shell consumes; the core publishes many more
    /// (encoderEvidence, realtimeEvidence, programBuffer, tiles, multiviewer, browserSources,
    /// captureDevices, recording streams, takeTransition, ...) and deserialization silently drops
    /// every one of them. Retaining the text is what lets an observer see what the core said
    /// instead of what the shell found interesting — without a second core or an extra
    /// round-trip to the running one.
    ///
    /// In-process only: <see cref="JsonIgnore"/> keeps it out of every serialization of this
    /// record (support bundle, crash report, control state), so it cannot leak by accident. It is
    /// UNREDACTED here; redaction happens once, at the observation boundary
    /// (<see cref="Services.CoreSnapshotObserver"/>), so the per-tick sync path pays nothing.
    ///
    /// Snapshots synthesized or merged by the shell (Zoom capture / spine merges, generation
    /// fences) carry the ORIGINAL text and <see cref="RawReceivedUtc"/> forward untouched — the
    /// timestamp is what tells a consumer the core evidence is older than the merged record.
    /// </summary>
    [JsonIgnore]
    public string? RawJson { get; init; }

    /// <summary>When the shell received <see cref="RawJson"/> from the core. The shell's own
    /// receipt time, not the core's clock: a consumer subtracts it from its request time to
    /// separate snapshot age from request age.</summary>
    [JsonIgnore]
    public DateTimeOffset? RawReceivedUtc { get; init; }
}

public sealed class NativeMediaCoreValidation
{
    public bool Ready { get; init; }
    public IReadOnlyList<string> MissingCapabilities { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
}

public static class NativeMediaCoreProfileValidator
{
    public static readonly IReadOnlyList<string> RequiredMvpCapabilities =
    [
        "zoom-raw-video",
        "zoom-raw-audio",
        "gpu-compositor",
        "scene-graph-rendering",
        "dynamic-overlays",
        "chroma-key",
        "smart-framing",
        "audio-mixer",
        "local-audio-capture",
        "audio-monitor-output",
        "program-recording",
        "iso-recording",
        "rtmp-output"
    ];

    public static NativeMediaCoreValidation Validate(NativeMediaCoreProfile profile)
    {
        var missing = RequiredMvpCapabilities
            .Where(capability => !profile.HasAvailableCapability(capability))
            .ToList();
        var warnings = new List<string>();

        if (profile.Renderer.Equals("software", StringComparison.Ordinal))
        {
            warnings.Add("Software rendering is not suitable for production 1080p/4K switching.");
        }

        if (profile.MaxParticipantFeeds < 8)
        {
            warnings.Add("MVP target expects at least 8 clean Zoom participant feeds.");
        }

        if (profile.MaxIsoRecordings < 8)
        {
            warnings.Add("MVP target expects program recording plus up to 8 selected Zoom ISO recovery paths.");
        }

        if (!profile.MaxProgramResolution.Equals("3840x2160", StringComparison.Ordinal))
        {
            warnings.Add("4K output will be unavailable on this media core profile.");
        }

        return new NativeMediaCoreValidation
        {
            Ready = missing.Count == 0 &&
                    !profile.Renderer.Equals("software", StringComparison.Ordinal) &&
                    profile.MaxParticipantFeeds >= 8 &&
                    profile.MaxIsoRecordings >= 8,
            MissingCapabilities = missing,
            Warnings = warnings
        };
    }
}

public sealed record NativeScreenShareState(string? LiveFrameKey, string? HeldSceneId, bool Holding);

public sealed record NativeSpeakerControlState(long Serial, string Error, string HeldGuest, string RawSpeaker,
    string DirectedSpeaker, string Candidate, string LastSpeaker, int SensitivityMs, int HoldMs);
