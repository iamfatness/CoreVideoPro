namespace CoreVideoPro.MediaCore.Models;

public sealed record GradePreviewObservation
{
    public string Type { get; init; } = "";
    public string InstanceId { get; init; } = "";
    public string SourceId { get; init; } = "";
    public long Revision { get; init; }
    public long AppliedRevision { get; init; }
    public long SourceAgeMs { get; init; }
    public ulong SourceEpoch { get; init; }
    public long SourceFrameId { get; init; }
    public long CaptureTimestamp100ns { get; init; }
    public string Status { get; init; } = "unavailable";
    public string Reason { get; init; } = "";
    public ProgramSharedTexture? Texture { get; init; }
    public GradeScopeObservation? Scopes { get; init; }
    /// <summary>Designer canvas timing for this revision (authored previews only; diagnostics, never shown as a claim).</summary>
    public GradePreviewTiming? Timing { get; init; }
}
public sealed record GradePreviewTiming
{
    public double PrepareMs { get; init; }
    public double AdmittedToReadyMs { get; init; }
    public double WorkerMs { get; init; }
    public double CompileMs { get; init; }
    public double RasterMs { get; init; }
}
public sealed record GradeScopeObservation
{
    public GradeScopeRoi Roi { get; init; } = new();
    public int RoiPixelX { get; init; }
    public int RoiPixelY { get; init; }
    public int RoiPixelWidth { get; init; }
    public int RoiPixelHeight { get; init; }
    public long CompletionObservedAtUnixMs { get; init; }
    public int View { get; init; }
    public string Reason { get; init; } = "";
    public long SourceAgeMs { get; init; }
    public string Status { get; init; } = "unavailable";
    public long Revision { get; init; }
    public ulong SourceEpoch { get; init; }
    public long SourceFrameId { get; init; }
    public long CaptureTimestamp100ns { get; init; }
    public bool Original { get; init; }
    public int SampleWidth { get; init; }
    public int SampleHeight { get; init; }
    public int SampleCount { get; init; }
    public string ColorSpace { get; init; } = "";
    public string Units { get; init; } = "";
    public ProgramSharedTexture? Texture { get; init; }
}
