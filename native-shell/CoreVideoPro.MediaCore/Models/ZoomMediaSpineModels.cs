namespace CoreVideoPro.MediaCore.Models;

public sealed class ZoomMediaSpineParticipant
{
    public string SdkUserId { get; init; } = string.Empty;
    public string DisplayName { get; init; } = string.Empty;
    public string? PersistentId { get; init; }
    public long SourceGeneration { get; init; }
    public string Role { get; init; } = "guest";
    public bool VideoOn { get; init; }
    public bool Muted { get; init; }
    public bool Talking { get; init; }
    public bool SharingScreen { get; init; }
    public bool DirectorExcluded { get; init; }
    /// <summary>The CoreVideo user's own Zoom video (the SDK's <c>is_me</c>).</summary>
    public bool IsMe { get; init; }
    /// <summary>Absent until the SDK reports it; null means unknown, never "good".</summary>
    public string? NetworkQuality { get; init; }
}

public sealed class ZoomMediaSpineSubscription
{
    public string ParticipantId { get; init; } = string.Empty;
    public long SourceGeneration { get; init; }
    public string Kind { get; init; } = string.Empty;
    public string Purpose { get; init; } = string.Empty;
    public int Priority { get; init; }
    public string SubscriptionId { get; init; } = string.Empty;
    public string? DisplayName { get; init; }
    public string Status { get; init; } = "subscribed";
    public string LastResultCode { get; init; } = "ok";
    public int FramesReceived { get; init; }
    public int AudioPacketsReceived { get; init; }
    public int DeliveredWidth { get; init; }
    public int DeliveredHeight { get; init; }
    public int DeliveredFps { get; init; }
    public double FirstFrameAtMs { get; init; } = -1;
    public double FirstFrameDelayMs { get; init; } = -1;
    public double LastFrameAtMs { get; init; } = -1;
    public double LastFrameAgeMs { get; init; } = -1;
    public int LastFrameId { get; init; }
    public bool FrameFresh { get; init; }
    public int StaleFrameCount { get; init; }
    public int MalformedFrameCount { get; init; }
    public string? Warning { get; init; }
}

public sealed class ZoomMediaSpineNativeSnapshot
{
    public bool? RawMediaActive { get; init; }
    public string? RosterEpoch { get; init; }
    public string? CaptureGeneration { get; init; }
    public long RosterRevision { get; init; }
    public string MeetingState { get; init; } = "idle";
    public string SdkVersion { get; init; } = string.Empty;
    public int ParticipantCount { get; init; }
    public string? ActiveSpeakerId { get; init; }
    public string? ScreenShareParticipantId { get; init; }
    public IReadOnlyList<ZoomMediaSpineParticipant> Participants { get; init; } = [];
    public IReadOnlyList<ZoomMediaSpineSubscription> Subscriptions { get; init; } = [];
    public IReadOnlyList<string> Warnings { get; init; } = [];
    public IReadOnlyList<string> Events { get; init; } = [];
}
