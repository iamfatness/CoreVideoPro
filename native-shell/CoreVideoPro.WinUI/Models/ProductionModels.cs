using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.Models;

public enum ParticipantRole
{
    Host,
    Guest,
    Presenter,
    Panelist
}

public enum FeedHealth
{
    Live,
    LowResolution,
    Recovering,
    VideoOff
}

public enum ProductionMode
{
    Manual,
    SetAndForget
}

public enum CaptureConnectionState
{
    Disconnected,
    Detected,
    Connected,
    FormatMismatch,
    Error
}

public sealed class Participant
{
    public string Id { get; init; } = string.Empty;
    public string Name { get; init; } = string.Empty;
    /// <summary>Zoom SDK persistent id when the engine provided one (#479). Empty for non-Zoom.</summary>
    public string? PersistentId { get; init; }
    public long SourceGeneration { get; init; }
    public string Title { get; init; } = string.Empty;
    public ParticipantRole Role { get; init; }
    public string BreakoutRoomId { get; init; } = string.Empty;
    public string BreakoutRoomName { get; init; } = string.Empty;
    public bool IsActiveSpeaker { get; init; }
    public bool IsMuted { get; init; }
    public bool IsScreenSharing { get; init; }
    /// <summary>The CoreVideo user's own Zoom video (the SDK's <c>is_me</c>): its self-view never gets a tile name.</summary>
    public bool IsMe { get; init; }
    public FeedHealth Health { get; init; }

    public string RoleBadge => Role switch
    {
        ParticipantRole.Host => "HOST",
        ParticipantRole.Presenter => "SPEAKER",
        ParticipantRole.Guest => "GUEST",
        ParticipantRole.Panelist => "PANEL",
        _ => Role.ToString().ToUpperInvariant()
    };

    public string RoleLabel => Role.ToString();

    public string HealthLabel => Health switch
    {
        FeedHealth.Live => "Live",
        FeedHealth.LowResolution => "Low res",
        FeedHealth.Recovering => "Recovering",
        FeedHealth.VideoOff => "Video off",
        _ => Health.ToString()
    };

    public string Initials
    {
        get
        {
            var parts = Name.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            return string.Concat(parts.Select(part => part[0]));
        }
    }
}

public sealed class Scene
{
    public string Id { get; init; } = string.Empty;
    public string Name { get; init; } = string.Empty;
    public string Layout { get; init; } = string.Empty;
    public string Automation { get; init; } = string.Empty;
    public string DurationLabel { get; init; } = "—";
    public DynamicGallerySettings? DynamicGallery { get; init; }
}

/// <summary>
/// First-class settings for a CoreVideo Tiles scene. Keeping these values on
/// the scene lets the wall reflow when the Zoom roster changes without losing
/// the operator's styling choices.
/// </summary>
public sealed class DynamicGallerySettings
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
    public bool AutoFill { get; set; } = true;
    public string MembershipMode { get; set; } = "eligible";
    public List<string?> ManualSlots { get; set; } = [];
    public List<string> ExcludedSourceIds { get; set; } = [];
    public List<string> OmittedSourceIds { get; set; } = [];
    /// <summary>Meeting number the Zoom identities were saved in. Legacy session ids are only valid in this meeting.</summary>
    public string? BoundMeetingId { get; set; }
    public int MaxTiles { get; set; } = 16;
    /// <summary>Hands wall: people seated first (Host, Reader) by display name, ahead of raised hands.</summary>
    public List<PinnedPerson> PinnedPeople { get; set; } = [];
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
    /// <summary>#1073: one name line per member tile (the source's lower-third name,
    /// top line only) in the scene's lower-third style. The core places and draws it;
    /// this is only the switch, persisted with the scene.</summary>
    public bool NameEachTile { get; set; }

    public DynamicGallerySettings Clone() => new()
    {
        WallRect = WallRect.Clone(), WallOrder = WallOrder, WallOpacity = WallOpacity,
        WallVisible = WallVisible, WallLocked = WallLocked, TransparentBackground = TransparentBackground,
        AutoFill = AutoFill,
        MembershipMode = MembershipMode,
        BackgroundColor = BackgroundColor,
        BackgroundSourceId = BackgroundSourceId,
        Overrides = Overrides.ToDictionary(p => p.Key, p => p.Value.Clone(), StringComparer.Ordinal),
        ManualSlots = [.. ManualSlots],
        ExcludedSourceIds = [.. ExcludedSourceIds],
        OmittedSourceIds = [.. OmittedSourceIds],
        BoundMeetingId = BoundMeetingId,
        MaxTiles = MaxTiles,
        PinnedPeople = PinnedPeople.Select(p => p.Clone()).ToList(),
        TileAspect = TileAspect,
        CustomAspectRatio = CustomAspectRatio,
        GutterPercent = GutterPercent,
        MarginPercent = MarginPercent,
        BorderShape = BorderShape,
        BorderColor = BorderColor,
        BorderThickness = BorderThickness,
        CornerRadius = CornerRadius,
        GlowColor = GlowColor,
        GlowSize = GlowSize,
        GlowIntensity = GlowIntensity,
        GlowSoftness = GlowSoftness,
        AnimateLayout = AnimateLayout,
        AnimationDurationMs = AnimationDurationMs,
        NameEachTile = NameEachTile
    };
}

public sealed class PinnedPerson
{
    public string Label { get; set; } = "Host";
    public string DisplayName { get; set; } = "";
    public PinnedPerson Clone() => new() { Label = Label, DisplayName = DisplayName };
}

public sealed class TilesMemberOverride
{
    public NormalizedCanvasRect? Rect { get; set; }
    public double CropLeftPercent { get; set; }
    public double CropRightPercent { get; set; }
    public int? Z { get; set; }
    public TilesMemberOverride Clone() => new() { Rect = Rect is null ? null : new NormalizedCanvasRect
        { X = Rect.X, Y = Rect.Y, Width = Rect.Width, Height = Rect.Height },
        CropLeftPercent = CropLeftPercent, CropRightPercent = CropRightPercent, Z = Z };
}

public enum StudioViewMode
{
    Program,
    Preview,
    ProgramPreview,
    Multiview
}

public enum StudioTab
{
    Studio,
    Settings,
    Sources,
    Inputs,
    Routing,
    Overlays,
    Audio,
    Media,
    Automation,
    Comms
}

// C5a: one slot in the selected channel's visible insert rack. Built-ins run
// in the core; VST3 slots report isolated-host processing or fail-open bypass.
public sealed class InsertSlotItem
{
    private static readonly Microsoft.UI.Xaml.Media.Brush LiveBrush =
        new Microsoft.UI.Xaml.Media.SolidColorBrush(Windows.UI.Color.FromArgb(255, 46, 210, 116));

    private static readonly Microsoft.UI.Xaml.Media.Brush PendingBrush =
        new Microsoft.UI.Xaml.Media.SolidColorBrush(Windows.UI.Color.FromArgb(255, 199, 154, 46));

    public required string Name { get; init; }
    public required string SlotLabel { get; init; }
    public bool IsBuiltIn { get; init; }
    public bool IsProcessing { get; init; }
    public string StatusLabel { get; init; } = "";
    public string StatusTooltip { get; init; } = "";
    // A3: the plugin's reported latency badge ("+12.4 ms"), empty for
    // built-ins and zero-latency plugins.
    public string LatencyLabel { get; init; } = "";
    public bool HasLatency => LatencyLabel.Length > 0;
    public Microsoft.UI.Xaml.Media.Brush StatusBrush => IsBuiltIn || IsProcessing ? LiveBrush : PendingBrush;
}

/// <summary>How Zoom audio reaches the program buses (owner decision 2026-08-09,
/// superseding Z1's fixed topology). ProgramMix = Zoom's own mixed bus (echo-cancelled,
/// continuous) rides to master; stems stay unrouted. PerGuestIso = each guest's isolated
/// stem routes through their own strip, so faders/mutes/EQ shape program per guest, and
/// zoom-mix is removed from program buses (summing both doubles every voice).</summary>
public enum ZoomAudioMode
{
    ProgramMix,
    PerGuestIso,
}

public sealed class FeedHealthRow
{
    public required string ParticipantId { get; init; }
    public required string Name { get; init; }
    public required string Role { get; init; }
    // R1: assigned production role id ("" = none) — drives the roster dropdown.
    public string ProductionRoleId { get; init; } = string.Empty;
    // #535 slice 4a: operator's per-source "on dropout" choice ("hold" | "black").
    public string DropoutPolicy { get; init; } = "hold";
    public required string StatusLabel { get; init; }
    public required string BadgeColor { get; init; }
    public string? Detail { get; init; }
    public bool NeedsAttention { get; init; }
    public string VideoSubscriptionStatus { get; init; } = "not-requested";
    public string VideoResultCode { get; init; } = "pending";
    public string DeliveredVideo { get; init; } = "No frames";
    public int VideoFramesReceived { get; init; }
    public string AudioSubscriptionStatus { get; init; } = "not-requested";
    public int AudioPacketsReceived { get; init; }
    public double LastFrameAgeMs { get; init; } = -1;
    public int StaleFrameCount { get; init; }
    public int MalformedFrameCount { get; init; }
    public string DiagnosticSummary { get; init; } = "No Zoom subscription evidence yet.";
    public string RecommendedAction { get; init; } = string.Empty;
    public bool HasRecommendedAction => !string.IsNullOrWhiteSpace(RecommendedAction);
}

public sealed class CaptureDeviceInput
{
    public required string Id { get; init; }
    public required string Label { get; init; }
}

public sealed class AudioCaptureDevice
{
    public required string Id { get; init; }
    public required string NativeDeviceId { get; init; }
    public required string Name { get; init; }
    public string SourceKind { get; init; } = "wasapi-input";
    public string DriverName { get; init; } = "WASAPI";
    public string? LinkedCaptureDeviceId { get; init; }
    public bool IsAvailable { get; init; } = true;
    public bool IsDefault { get; init; }

    public bool IsEmbeddedCaptureAudio => SourceKind.Equals("embedded-capture-audio", StringComparison.OrdinalIgnoreCase);

    public string KindLabel => SourceKind switch
    {
        "wasapi-input" => "Mic / line input",
        "wasapi-loopback" => "System loopback",
        "asio-input" => "ASIO",
        "embedded-capture-audio" => "Embedded capture audio",
        "local-machine-audio" => "Local machine audio",
        "loopback" => "System loopback",
        _ => SourceKind
    };

    public string DisplayLabel
    {
        get
        {
            var label = $"{Name} - {KindLabel}";
            return IsDefault ? $"{label} - Default" : label;
        }
    }
}

public sealed class AudioRenderDevice
{
    public required string Id { get; init; }
    // Empty = "system default": the core's WASAPI monitor adapter resolves an
    // empty device id to the current OS default render endpoint.
    public required string NativeDeviceId { get; init; }
    public required string Name { get; init; }
    public bool IsDefault { get; init; }
}

public partial class CaptureDevice : ObservableObject
{
    public required string Id { get; init; }
    public required string NativeDeviceId { get; init; }
    public required string Vendor { get; init; }
    public required string Name { get; init; }
    public required IReadOnlyList<CaptureDeviceInput> Inputs { get; init; }
    public required string SelectedInputId { get; set; }

    private bool _isBrowserOverlayOnAir;
    public bool IsBrowserOverlayOnAir
    {
        get => _isBrowserOverlayOnAir;
        set
        {
            if (SetProperty(ref _isBrowserOverlayOnAir, value))
            {
                OnPropertyChanged(nameof(BrowserOverlayActionLabel));
                OnPropertyChanged(nameof(BrowserOverlayStatusLabel));
            }
        }
    }

    public string BrowserOverlayActionLabel => IsBrowserOverlayOnAir ? "DSK out" : "DSK in";

    public string BrowserOverlayStatusLabel => IsBrowserOverlayOnAir ? "On Program" : "Off air";

    private bool _isBrowserOverlayInPreview;
    public bool IsBrowserOverlayInPreview
    {
        get => _isBrowserOverlayInPreview;
        set
        {
            if (SetProperty(ref _isBrowserOverlayInPreview, value))
            {
                OnPropertyChanged(nameof(BrowserOverlayPreviewActionLabel));
                OnPropertyChanged(nameof(BrowserOverlayPreviewStatusLabel));
            }
        }
    }

    public string BrowserOverlayPreviewActionLabel => IsBrowserOverlayInPreview ? "Clear PVW" : "Preview";

    public string BrowserOverlayPreviewStatusLabel => IsBrowserOverlayInPreview ? "Staged on Preview" : "Not staged";

    // #535 slice 4a: what this capture source shows on Program when it stops
    // delivering ("hold" | "black"). Populated from StudioViewModel's
    // _sourceDropoutPolicies (keyed "capture:<Id>") in ApplyDiscoveredCaptureDevices
    // and updated directly on the operator's own combo selection, so the row never
    // shows a stale value on the FIRST look either.
    private string _dropoutPolicy = "hold";
    public string DropoutPolicy
    {
        get => _dropoutPolicy;
        set => SetProperty(ref _dropoutPolicy, value);
    }

    private string? _assignedAudioDeviceId;
    public string? AssignedAudioDeviceId
    {
        get => _assignedAudioDeviceId;
        set => SetProperty(ref _assignedAudioDeviceId, value);
    }

    private string? _assignedAudioDeviceName;
    public string? AssignedAudioDeviceName
    {
        get => _assignedAudioDeviceName;
        set
        {
            if (SetProperty(ref _assignedAudioDeviceName, value))
            {
                OnPropertyChanged(nameof(AssignedAudioLabel));
            }
        }
    }

    private int _width;
    public int Width
    {
        get => _width;
        set
        {
            if (SetProperty(ref _width, value))
            {
                OnPropertyChanged(nameof(ResolutionLabel));
                OnPropertyChanged(nameof(FormatLabel));
            }
        }
    }

    private int _height;
    public int Height
    {
        get => _height;
        set
        {
            if (SetProperty(ref _height, value))
            {
                OnPropertyChanged(nameof(ResolutionLabel));
                OnPropertyChanged(nameof(FormatLabel));
            }
        }
    }

    private int _frameRate;
    public int FrameRate
    {
        get => _frameRate;
        set
        {
            if (SetProperty(ref _frameRate, value))
            {
                OnPropertyChanged(nameof(FormatLabel));
            }
        }
    }

    private int _observedFrameWidth;
    public int ObservedFrameWidth
    {
        get => _observedFrameWidth;
        set
        {
            if (SetProperty(ref _observedFrameWidth, value))
            {
                OnPropertyChanged(nameof(ObservedSignalLabel));
            }
        }
    }

    private int _observedFrameHeight;
    public int ObservedFrameHeight
    {
        get => _observedFrameHeight;
        set
        {
            if (SetProperty(ref _observedFrameHeight, value))
            {
                OnPropertyChanged(nameof(ObservedSignalLabel));
            }
        }
    }

    private int _observedFrameRate;
    public int ObservedFrameRate
    {
        get => _observedFrameRate;
        set
        {
            if (SetProperty(ref _observedFrameRate, value))
            {
                OnPropertyChanged(nameof(ObservedSignalLabel));
            }
        }
    }

    [ObservableProperty]
    private CaptureConnectionState _connectionState;

    [ObservableProperty]
    private bool _signalPresent;

    private int _audioSyncOffsetMs;
    public int AudioSyncOffsetMs
    {
        get => _audioSyncOffsetMs;
        set
        {
            if (SetProperty(ref _audioSyncOffsetMs, value))
            {
                OnPropertyChanged(nameof(AudioSyncLabel));
            }
        }
    }

    public string AudioSyncLabel => AudioSyncOffsetMs == 0
        ? "Audio sync 0 ms"
        : AudioSyncOffsetMs > 0
            ? $"Audio delayed +{AudioSyncOffsetMs} ms"
            : $"Audio advanced {AudioSyncOffsetMs} ms";

    public string AssignedAudioLabel =>
        string.IsNullOrWhiteSpace(AssignedAudioDeviceName)
            ? "Audio source: none"
            : $"Audio source: {AssignedAudioDeviceName}";

    public void NotifyAudioAssignmentChanged()
    {
        OnPropertyChanged(nameof(AssignedAudioDeviceId));
        OnPropertyChanged(nameof(AssignedAudioDeviceName));
        OnPropertyChanged(nameof(AssignedAudioLabel));
    }

    private int EffectiveWidth => Width > 0 ? Width : ObservedFrameWidth;

    private int EffectiveHeight => Height > 0 ? Height : ObservedFrameHeight;

    private int EffectiveFrameRate => FrameRate > 0 ? FrameRate : ObservedFrameRate;

    public string ResolutionLabel => EffectiveWidth > 0 && EffectiveHeight > 0 ? $"{EffectiveWidth}x{EffectiveHeight}" : "Format pending";

    public string FormatLabel =>
        EffectiveWidth > 0 && EffectiveHeight > 0 && EffectiveFrameRate > 0
            ? $"{EffectiveWidth}x{EffectiveHeight} · {EffectiveFrameRate} fps"
            : EffectiveWidth > 0 && EffectiveHeight > 0
                ? $"{EffectiveWidth}x{EffectiveHeight} · fps pending"
                : "Format pending";

    // Browser sources (OGraf lane 1 Task 6, #1571): the core's frame-counter health
    // (BrowserSourceHealthTracker) replaces the connection word on the Sources row and
    // sets the multiview tile's health. Null for every other device.
    private string? _healthLabel;
    public string? HealthLabel
    {
        get => _healthLabel;
        set
        {
            if (SetProperty(ref _healthLabel, value)) OnPropertyChanged(nameof(ConnectionLabel));
        }
    }

    private FeedHealth? _sourceHealth;
    public FeedHealth? SourceHealth
    {
        get => _sourceHealth;
        set => SetProperty(ref _sourceHealth, value);
    }

    public string ConnectionLabel => HealthLabel ?? ConnectionState switch
    {
        CaptureConnectionState.Connected => "connected",
        CaptureConnectionState.Detected => "detected",
        CaptureConnectionState.Disconnected => "disconnected",
        CaptureConnectionState.FormatMismatch => "format mismatch",
        CaptureConnectionState.Error => "error",
        _ => ConnectionState.ToString().ToLowerInvariant()
    };

    public string SignalLabel => SignalPresent ? "Signal present" : "No signal";

    public string ObservedSignalLabel =>
        ObservedFrameWidth > 0 && ObservedFrameHeight > 0 && ObservedFrameRate > 0
            ? $"Signal {ObservedFrameWidth}x{ObservedFrameHeight} · {ObservedFrameRate} fps"
            : ObservedFrameWidth > 0 && ObservedFrameHeight > 0
                ? $"Signal {ObservedFrameWidth}x{ObservedFrameHeight}"
                : SignalLabel;

    public bool IsConnected => ConnectionState == CaptureConnectionState.Connected;

    public bool ShowConnectButton => !IsConnected;

    public void ApplyFrameTelemetry(int width, int height, int frameRate)
    {
        ApplyObservedFrameTelemetry(width, height, frameRate);

        if (width <= 0 || height <= 0)
        {
            return;
        }

        if (Width <= 0 || Height <= 0 || (FrameRate <= 0 && frameRate > 0))
        {
            ApplyFormatTelemetry(width, height, frameRate);
        }

        SignalPresent = true;
        if (ConnectionState != CaptureConnectionState.Connected)
        {
            ConnectionState = CaptureConnectionState.Connected;
        }
    }

    public void ApplyObservedFrameTelemetry(int width, int height, int frameRate)
    {
        if (width > 0)
        {
            ObservedFrameWidth = width;
            OnPropertyChanged(nameof(ResolutionLabel));
            OnPropertyChanged(nameof(FormatLabel));
        }

        if (height > 0)
        {
            ObservedFrameHeight = height;
            OnPropertyChanged(nameof(ResolutionLabel));
            OnPropertyChanged(nameof(FormatLabel));
        }

        if (frameRate > 0)
        {
            ObservedFrameRate = frameRate;
            OnPropertyChanged(nameof(FormatLabel));
        }
    }

    public void ApplyFormatTelemetry(int width, int height, int frameRate)
    {
        if (width > 0)
        {
            Width = width;
        }

        if (height > 0)
        {
            Height = height;
        }

        if (frameRate > 0)
        {
            FrameRate = frameRate;
        }
    }

    partial void OnConnectionStateChanged(CaptureConnectionState value)
    {
        OnPropertyChanged(nameof(IsConnected));
        OnPropertyChanged(nameof(ConnectionLabel));
        OnPropertyChanged(nameof(ShowConnectButton));
    }

    partial void OnSignalPresentChanged(bool value)
    {
        OnPropertyChanged(nameof(SignalLabel));
        OnPropertyChanged(nameof(ObservedSignalLabel));
    }
}

public partial class GraphicOverlay : ObservableObject
{
    public required string Id { get; init; }
    public required string Name { get; init; }
    public required string Kind { get; init; }
    public required string Position { get; init; }
    public required string Accent { get; init; }

    [ObservableProperty]
    private bool _enabled;

    public string PositionLabel => Position.Replace('-', ' ');

    public string StatusLabel => Enabled ? "On" : "Off";

    partial void OnEnabledChanged(bool value) => OnPropertyChanged(nameof(StatusLabel));
}

public sealed record LowerThirdKeyState
{
    public string SourceId { get; init; } = string.Empty;
    public string SourceName { get; init; } = string.Empty;
    public string Title { get; init; } = string.Empty;
    public string Org { get; init; } = string.Empty;
    public string Position { get; init; } = "lower-left";
    public string Phase { get; init; } = "hidden";
    public int BuildInMs { get; init; } = 250;
    public int BuildOutMs { get; init; } = 200;
    public bool Enabled { get; init; }

    public bool IsVisible => Enabled && !string.IsNullOrWhiteSpace(SourceName) && Phase != "hidden";

    public string PhaseLabel => Phase switch
    {
        "building-in" => "Building in",
        "building-out" => "Building out",
        "on-air" => "On air",
        _ => "Key off"
    };

    public string SourceLabel => IsVisible ? SourceName : "No source keyed";

    public static LowerThirdKeyState Hidden(string position = "lower-left") =>
        new()
        {
            SourceId = string.Empty,
            SourceName = string.Empty,
            Position = position,
            Phase = "hidden",
            Enabled = false
        };
}

public sealed class BrandKit
{
    public required string Name { get; init; }
    public string? LogoAssetId { get; init; }
    public string? LogoAssetName { get; init; }
    public string? LogoAssetPath { get; init; }
    public required string BrandColor { get; init; }
    public required string AccentColor { get; init; }
    public required string BackgroundColor { get; init; }
    public required string FontFamily { get; init; }
    public CoreVideoPro.MediaCore.Models.LowerThirdAppearance? LowerThirdAppearance { get; init; }
    /// <summary>Applied shell-side (StudioViewModel.ApplyBrandOverlayDefaults); never sent to the core.</summary>
    public required string DefaultOverlayBehavior { get; init; }

    public string LogoAssetLabel =>
        string.IsNullOrWhiteSpace(LogoAssetName) ? "No logo asset selected" : LogoAssetName;

    public string Summary =>
        $"{Name} · {FontFamily} · {LogoAssetLabel}";
    public BrandKit WithAppearance(CoreVideoPro.MediaCore.Models.LowerThirdAppearance? appearance) => new() {
        Name=Name,LogoAssetId=LogoAssetId,LogoAssetName=LogoAssetName,LogoAssetPath=LogoAssetPath,
        BrandColor=BrandColor,AccentColor=AccentColor,BackgroundColor=BackgroundColor,FontFamily=FontFamily,
        LowerThirdAppearance=appearance,DefaultOverlayBehavior=DefaultOverlayBehavior
    };
}

public sealed class CaptionTranscriptEntry
{
    public required string Id { get; init; }
    public required string SpeakerName { get; init; }
    public required string Role { get; init; }
    public required string Text { get; init; }
}

public sealed class AudioParticipantRow : ObservableObject
{
    private string _id = string.Empty;
    private string _name = string.Empty;
    private string _subtitle = string.Empty;
    private int _outputLevel;
    private int _meterLevel;
    private double _manualGainDb;
    private double _pan;
    private double _lufs;
    private double _truePeakDb;
    private bool _muted;
    private bool _sourceMuted;
    private bool _effectiveMuted;
    private bool _meterShowsInputWhileMuted;
    private bool _isSolo;
    private string _gainLabel = string.Empty;
    private string _panLabel = string.Empty;
    private string _lufsLabel = string.Empty;
    private string _truePeakLabel = string.Empty;
    private string _busLabel = string.Empty;
    private string _insertLabel = string.Empty;
    private string _muteButtonLabel = string.Empty;
    private string _muteStateLabel = string.Empty;
    private bool _isSelected;

    public string Id { get => _id; set => SetProperty(ref _id, value); }
    public string Name
    {
        get => _name;
        set
        {
            if (SetProperty(ref _name, value))
            {
                OnPropertyChanged(nameof(ZoomMutedIndicatorAutomationName));
            }
        }
    }
    public string Subtitle { get => _subtitle; set => SetProperty(ref _subtitle, value); }
    public int OutputLevel { get => _outputLevel; set => SetProperty(ref _outputLevel, value); }
    public int MeterLevel { get => _meterLevel; set => SetProperty(ref _meterLevel, value); }
    public double ManualGainDb { get => _manualGainDb; set => SetProperty(ref _manualGainDb, value); }
    public double Pan { get => _pan; set => SetProperty(ref _pan, value); }
    public double Lufs { get => _lufs; set => SetProperty(ref _lufs, value); }
    public double TruePeakDb { get => _truePeakDb; set => SetProperty(ref _truePeakDb, value); }
    public bool Muted { get => _muted; set => SetProperty(ref _muted, value); }
    // #481: the Zoom mute, kept distinct from the A1's own Muted so the strip
    // can show a "muted in Zoom" indicator separate from the console mute.
    // Review round 1 (advisory): plain bool, no Visibility here - the model stays
    // XAML-free; AudioPage.xaml converts it with the existing {StaticResource BoolToVis}.
    public bool SourceMuted
    {
        get => _sourceMuted;
        set
        {
            if (SetProperty(ref _sourceMuted, value))
            {
                OnPropertyChanged(nameof(ZoomMutedIndicatorAutomationName));
            }
        }
    }
    public bool EffectiveMuted { get => _effectiveMuted; set => SetProperty(ref _effectiveMuted, value); }
    // #481: true when MeterLevel is showing the pre-mute INPUT level (the strip
    // is muted). The view dims the meter fill in this state so it stays visibly
    // distinct from a live, unmuted meter at the same level.
    public bool MeterShowsInputWhileMuted { get => _meterShowsInputWhileMuted; set => SetProperty(ref _meterShowsInputWhileMuted, value); }
    public string ZoomMutedIndicatorAutomationName => $"{Name} is muted in Zoom";
    public bool IsSolo { get => _isSolo; set => SetProperty(ref _isSolo, value); }
    public string GainLabel { get => _gainLabel; set => SetProperty(ref _gainLabel, value); }
    public string PanLabel { get => _panLabel; set => SetProperty(ref _panLabel, value); }
    public string LufsLabel { get => _lufsLabel; set => SetProperty(ref _lufsLabel, value); }
    public string TruePeakLabel { get => _truePeakLabel; set => SetProperty(ref _truePeakLabel, value); }
    public string BusLabel { get => _busLabel; set => SetProperty(ref _busLabel, value); }
    public string InsertLabel { get => _insertLabel; set => SetProperty(ref _insertLabel, value); }
    public string MuteButtonLabel { get => _muteButtonLabel; set => SetProperty(ref _muteButtonLabel, value); }
    public string MuteStateLabel { get => _muteStateLabel; set => SetProperty(ref _muteStateLabel, value); }
    public bool IsSelected { get => _isSelected; set => SetProperty(ref _isSelected, value); }

    private string _audioStatusLabel = string.Empty;
    /// <summary>#1577: why a media strip is silent ("No audio", "Converting audio", "Audio unavailable");
    /// empty when there is nothing to say. Written in place from the snapshot's <c>mediaSources</c>.</summary>
    public string AudioStatusLabel
    {
        get => _audioStatusLabel;
        set
        {
            if (SetProperty(ref _audioStatusLabel, value))
            {
                OnPropertyChanged(nameof(HasAudioStatus));
            }
        }
    }
    public bool HasAudioStatus => AudioStatusLabel.Length > 0;
}

public sealed class ParticipantAudioMix
{
    public required string ParticipantId { get; init; }
    public required int OutputLevel { get; init; }
    public required double GainDb { get; init; }
    public double ManualGainDb { get; set; }
    public double Pan { get; set; }
    public bool Solo { get; set; }
    public required bool NoiseSuppression { get; init; }
    // Upstream source state (for example Zoom's microphone mute). Kept
    // separate from Muted, which is the operator's console/mix mute.
    public bool SourceMuted { get; set; }
    public bool Muted { get; set; }
    public required string Status { get; init; }
    // NOTE (#1469): despite their names, Lufs carries the core's post-fader RMS (dBFS) and TruePeakDb its sample
    // peak (dBFS); the strip meters draw them. Measurements for the control API use the Measured* fields below.
    public double Lufs { get; set; } = -60;
    public double TruePeakDb { get; set; } = -60;
    /// <summary>#1469: the core's post-fader RMS in dBFS, set only from a native channel; null = not measured.</summary>
    public double? MeasuredRmsDbfs { get; set; }
    /// <summary>#1469: the core's post-fader sample peak in dBFS (not true peak), set only from a native channel; null = not measured.</summary>
    public double? MeasuredPeakDbfs { get; set; }
    // #481: PRE-MUTE input meters, so the strip can show the A1 a muted guest
    // is talking. Lufs/TruePeakDb above stay the honest OUTPUT meters.
    public double InputLufs { get; set; } = -60;
    public double InputTruePeakDb { get; set; } = -60;
    // C7b: live compressor gain reduction (dB, 0 = idle) from the core chain.
    public double GainReductionDb { get; set; }
    public List<string> PluginInserts { get; set; } = [];

    // C5b: per-insert parameter overrides {insertName -> {param -> value}}.
    // Missing entries mean the core's defaults (gate -48dB, EQ 90Hz/+2dB,
    // comp -18dB 4:1). Rides the mixer wire as `insertSettings`.
    public Dictionary<string, Dictionary<string, double>> InsertSettings { get; set; } = new(StringComparer.OrdinalIgnoreCase);
}

public sealed class AudioMixState
{
    public required IReadOnlyList<ParticipantAudioMix> Participants { get; init; }
    public required double LoudnessLufs { get; init; }
    public required bool LimiterEnabled { get; init; }
    public required bool LimiterActive { get; init; }
    public required string Summary { get; init; }
}

public sealed class ColorGrade
{
    public required string Lut { get; init; }
    public int Exposure { get; init; }
    public int Contrast { get; init; }
    public int Saturation { get; init; }
    public int Temperature { get; init; }
    public CoreVideoPro.MediaCore.Models.AdvancedGradeDocument? Advanced { get; init; }

    public string Summary =>
        $"Look {Lut} · exposure {FormatAxis(Exposure)} · contrast {FormatAxis(Contrast)} · saturation {FormatAxis(Saturation)}";

    private static string FormatAxis(int value) => value > 0 ? $"+{value}" : value.ToString();
}

/// <summary>
/// One media-bin row. Every field is immutable EXCEPT <see cref="IsPlaying"/>, which the core's
/// snapshot updates in place (#535 slice 3b): the bin must reflect a clip's real transport state
/// at snapshot rate, and replacing the bound <c>MediaBinGroups</c> collection that often is the
/// 0xc000027b churn this codebase keeps paying for. So the row is observable and the scalar is
/// written through, never rebuilt. The GPU copy's progress and the core's decode path (#1670)
/// are written through the same way.
/// </summary>
public sealed class MediaAsset : ObservableObject
{
    private readonly string? _playbackPath;

    public required string Id { get; init; }
    public required string Name { get; init; }
    public required string Kind { get; init; }
    public int? DurationMs { get; init; }
    public int? NaturalWidth { get; init; }
    public int? NaturalHeight { get; init; }
    public string RelativePath { get; init; } = string.Empty;
    /// <summary>The asset's own file in the library: removed, renamed and probed as itself. Never rewritten by a conversion.</summary>
    public string FilePath { get; init; } = string.Empty;
    public string FileType { get; init; } = string.Empty;
    public bool IsSelected { get; init; }

    /// <summary>
    /// #1670: the file the core and the local preview play: the clip's GPU copy once one is ready (and not held while the clip
    /// is on Program), else <see cref="FilePath"/>. The asset id stays the original's, so scenes and Inputs keep their reference.
    /// </summary>
    [System.Diagnostics.CodeAnalysis.AllowNull]
    public string PlaybackPath
    {
        get => _playbackPath ?? FilePath;
        init => _playbackPath = string.IsNullOrWhiteSpace(value) ? null : value;
    }

    /// <summary>True when <see cref="PlaybackPath"/> is a GPU copy rather than the asset's own file.</summary>
    public bool UsesGpuCopy => _playbackPath is not null && !string.Equals(_playbackPath, FilePath, StringComparison.OrdinalIgnoreCase);

    /// <summary>#1670: whether the asset's own file can play on the GPU decode path, from its header.</summary>
    public MediaGpuDecodeClass GpuDecode { get; init; } = MediaGpuDecodeClass.Unknown;

    /// <summary>#1670: the asset's video track as its header states it (null when unreadable or not MP4 / MOV).</summary>
    public MediaVideoTrackInfo? VideoTrack { get; init; }

    /// <summary>#1670: a GPU copy is ready but the clip is on Program; it is used once the clip leaves Program (never a jump on air).</summary>
    public bool GpuCopyHeld { get; init; }

    private MediaGpuCopyPhase _gpuCopyPhase;
    private double _gpuCopyProgress;
    private string? _gpuCopyError;
    private bool _coreSoftwareDecode;
    private string? _coreVideoDecodeReason;

    public MediaGpuCopyPhase GpuCopyPhase
    {
        get => _gpuCopyPhase;
        set => SetDecodeField(ref _gpuCopyPhase, value);
    }

    public double GpuCopyProgress
    {
        get => _gpuCopyProgress;
        set => SetDecodeField(ref _gpuCopyProgress, value);
    }

    public string? GpuCopyError
    {
        get => _gpuCopyError;
        set => SetDecodeField(ref _gpuCopyError, value);
    }

    /// <summary>The core's <c>mediaSources[].videoDecode</c> for this asset is "software".</summary>
    public bool CoreSoftwareDecode
    {
        get => _coreSoftwareDecode;
        set => SetDecodeField(ref _coreSoftwareDecode, value);
    }

    /// <summary>The core's <c>mediaSources[].videoDecodeReason</c> for this asset.</summary>
    public string? CoreVideoDecodeReason
    {
        get => _coreVideoDecodeReason;
        set => SetDecodeField(ref _coreVideoDecodeReason, value);
    }

    /// <summary>
    /// The row's decode status (labels and values only): "Queued", "Converting 42%", "Convert failed", "Copy ready" (held while
    /// on Program), "Software" (the clip plays on the software path), or nothing when it plays on the GPU.
    /// </summary>
    public string DecodeLabel => GpuCopyPhase switch
    {
        MediaGpuCopyPhase.Queued => "Queued",
        MediaGpuCopyPhase.Converting => $"Converting {(int)Math.Round(GpuCopyProgress * 100)}%",
        MediaGpuCopyPhase.Failed => "Convert failed",
        _ when GpuCopyHeld => "Copy ready",
        _ when CoreSoftwareDecode => "Software",
        _ when UsesGpuCopy => string.Empty,
        _ when GpuDecode is MediaGpuDecodeClass.NeedsConversion or MediaGpuDecodeClass.SoftwareAlpha => "Software",
        _ => string.Empty,
    };

    public bool HasDecodeLabel => DecodeLabel.Length > 0;

    /// <summary>The failure's own words for the row's tooltip; null otherwise.</summary>
    public string? DecodeDetail => GpuCopyPhase == MediaGpuCopyPhase.Failed ? GpuCopyError
        : CoreSoftwareDecode ? CoreVideoDecodeReason
        : null;

    /// <summary>The clip's menu offers Convert: it plays in software for a reason a copy fixes, has no copy, and keeps no alpha.</summary>
    public bool CanConvertForGpu =>
        SupportsPlayback && !UsesGpuCopy && !GpuCopyHeld &&
        GpuCopyPhase is not (MediaGpuCopyPhase.Queued or MediaGpuCopyPhase.Converting) &&
        GpuDecode != MediaGpuDecodeClass.SoftwareAlpha &&
        (GpuDecode == MediaGpuDecodeClass.NeedsConversion ||
         (CoreSoftwareDecode && MediaGpuDecodePolicy.CoreReasonNeedsConversion(CoreVideoDecodeReason)));

    private void SetDecodeField<T>(ref T field, T value)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return;
        }

        field = value;
        OnPropertyChanged(nameof(GpuCopyPhase));
        OnPropertyChanged(nameof(GpuCopyProgress));
        OnPropertyChanged(nameof(GpuCopyError));
        OnPropertyChanged(nameof(CoreSoftwareDecode));
        OnPropertyChanged(nameof(CoreVideoDecodeReason));
        OnPropertyChanged(nameof(DecodeLabel));
        OnPropertyChanged(nameof(HasDecodeLabel));
        OnPropertyChanged(nameof(DecodeDetail));
        OnPropertyChanged(nameof(CanConvertForGpu));
    }

    private bool _isPlaying;

    /// <summary>Set in place from the core's <c>mediaSources</c> row on snapshot apply.</summary>
    public bool IsPlaying
    {
        get => _isPlaying;
        set
        {
            if (_isPlaying == value)
            {
                return;
            }

            _isPlaying = value;
            OnPropertyChanged();
            OnPropertyChanged(nameof(PlaybackLabel));
        }
    }

    public string DurationLabel =>
        DurationMs is { } ms ? $"{Math.Round(ms / 100.0) / 10.0:0.#}s" : string.Empty;

    public string ResolutionLabel =>
        NaturalWidth is > 0 && NaturalHeight is > 0 ? $"{NaturalWidth}x{NaturalHeight}" : string.Empty;

    public string DetailLabel =>
        string.Join(" - ", new[] { Kind, FileType, ResolutionLabel, RelativePath }.Where(part => !string.IsNullOrWhiteSpace(part)));

    public string SelectionLabel => IsSelected ? "Selected" : "Select";

    public bool IsStillImage =>
        Path.GetExtension(FilePath) is { } extension &&
        (extension.Equals(".png", StringComparison.OrdinalIgnoreCase) ||
         extension.Equals(".jpg", StringComparison.OrdinalIgnoreCase) ||
         extension.Equals(".jpeg", StringComparison.OrdinalIgnoreCase) ||
         extension.Equals(".gif", StringComparison.OrdinalIgnoreCase));

    public bool SupportsPlayback => !IsStillImage;

    public string PlaybackLabel => SupportsPlayback ? IsPlaying ? "Pause" : "Play" : "Still";
}

public sealed class MediaBinGroup
{
    public required string Kind { get; init; }
    public required string Label { get; init; }
    public required IReadOnlyList<MediaAsset> Assets { get; init; }
}

public sealed class AutoProductionState
{
    public required string RecommendedSceneId { get; init; }
    public required int Confidence { get; init; }
    public required string Reason { get; init; }
    public required string Action { get; init; }
    public IReadOnlyList<NativeDirectorSlotBinding> SlotBindings { get; init; } = [];
}

/// <summary>Static production templates and UI defaults — no fabricated meeting or device data.</summary>
public static class ProductionCatalog
{
    public static IReadOnlyList<Scene> Scenes { get; } =
    [
        new() { Id = "intro", Name = "Intro", Layout = "host-focus", Automation = "Host lower-third + countdown" },
        new() { Id = "interview", Name = "Interview", Layout = "two-up", Automation = "Two-up speaker hold" },
        new() { Id = "speaker-slides", Name = "Speaker + Slides", Layout = "speaker-slides", Automation = "Presenter priority + captions" },
        new() { Id = "panel", Name = "Panel", Layout = "smart-grid", Automation = "Active speaker plus gallery" },
        new() { Id = "closing", Name = "Closing", Layout = "outro", Automation = "Host outro + CTA" }
    ];

    public static BrandKit BrandKit { get; } = new()
    {
        Name = "CoreVideo",
        BrandColor = "#44c1a1",
        AccentColor = "#f0a85c",
        BackgroundColor = "#0c1118",
        FontFamily = "Inter",
        DefaultOverlayBehavior = "all-off"
    };

    public static ColorGrade ColorGrade { get; } = new()
    {
        Lut = "none",
        Exposure = 0,
        Contrast = 0,
        Saturation = 0,
        Temperature = 0
    };

    public static IReadOnlyList<GraphicOverlay> DefaultGraphics { get; } = [];
}

public static class ProductionStateHelper
{
    public static string CaptureFleetSummary(IReadOnlyList<CaptureDevice> devices)
    {
        if (devices.Count == 0)
        {
            return "No video capture devices detected";
        }

        var connected = devices.Count(d => d.ConnectionState == CaptureConnectionState.Connected);
        var detected = devices.Count(d => d.ConnectionState == CaptureConnectionState.Detected);
        return $"{connected} connected · {detected} detected";
    }

    public static string CaptureDevicesEmptyGuidance() =>
        "Connect a webcam, capture card, or SDI/HDMI interface, then select Refresh. " +
        "Windows enumerates real devices only — no simulated DeckLink or AJA hardware is shown.";

    public static bool DualCaptureLive(IReadOnlyList<CaptureDevice> devices) =>
        devices.Count(d => d.ConnectionState == CaptureConnectionState.Connected) >= 2;

    public static string FeedHealthSummary(IReadOnlyList<Participant> participants)
    {
        if (participants.Count == 0)
        {
            return "No Zoom feeds — join a meeting";
        }

        var attention = participants.Count(p =>
            p.Health is FeedHealth.Recovering or FeedHealth.LowResolution or FeedHealth.VideoOff);
        return attention == 0
            ? $"{participants.Count} feeds · all healthy"
            : $"{participants.Count} feeds · {attention} need attention";
    }

    public static IReadOnlyList<FeedHealthRow> BuildFeedHealthRows(
        IReadOnlyList<Participant> participants,
        IReadOnlyDictionary<string, string>? productionRoles = null,
        IReadOnlyList<ZoomMediaSpineSubscription>? subscriptions = null,
        IReadOnlyDictionary<string, string>? dropoutPolicies = null) =>
        participants.Select(p =>
        {
            var (label, color, detail, attention) = p.Health switch
            {
                FeedHealth.Recovering => ("Reconnecting", "amber", "No frames recently", true),
                FeedHealth.LowResolution => ("Low res", "amber", "Bitrate constrained", true),
                FeedHealth.VideoOff => ("Video off", "red", "Camera disabled", true),
                _ when p.IsMuted => ("Muted", "muted", null, false),
                _ => ("Healthy", "green", null, false)
            };

            // R1: the assigned production role (session-only) is what the
            // operator thinks in — show it over the Zoom-derived role.
            var productionRoleId = productionRoles is not null &&
                                   productionRoles.TryGetValue(p.Id, out var assigned)
                ? assigned
                : null;

            var participantSubscriptions = (subscriptions ?? [])
                .Where(subscription => string.Equals(subscription.ParticipantId, p.Id, StringComparison.Ordinal))
                .ToList();
            var video = participantSubscriptions.FirstOrDefault(subscription =>
                subscription.Kind is "participant-video" or "screen-share");
            var audio = participantSubscriptions.FirstOrDefault(subscription =>
                subscription.Kind == "participant-audio");
            var deliveredVideo = video is { DeliveredWidth: > 0, DeliveredHeight: > 0 }
                ? $"{video.DeliveredWidth}x{video.DeliveredHeight} @ {video.DeliveredFps}fps"
                : "No frames";
            var videoStatus = video?.Status ?? "not-requested";
            var videoResult = video?.LastResultCode ?? "pending";
            var action = video switch
            {
                { Warning.Length: > 0 } => video.Warning,
                { Status: "failed" } => $"Reassign or resubscribe this source ({videoResult}).",
                { FramesReceived: 0 } when p.Health != FeedHealth.VideoOff => "Capture is on but no video frame has arrived; verify Zoom recording permission and resubscribe.",
                { FrameFresh: false, FramesReceived: > 0 } => "The last Zoom frame is stale; resubscribe or reduce requested feed load.",
                _ => string.Empty
            };
            var diagnosticSummary =
                $"Video {videoStatus} · {deliveredVideo} · {video?.FramesReceived ?? 0} frames · " +
                $"Audio {audio?.Status ?? "not-requested"} · {audio?.AudioPacketsReceived ?? 0} packets";

            return new FeedHealthRow
            {
                ParticipantId = p.Id,
                Name = p.Name,
                Role = productionRoleId is null ? p.RoleLabel : Services.ProductionRoleService.RoleLabel(productionRoleId),
                ProductionRoleId = productionRoleId ?? string.Empty,
                DropoutPolicy = ResolveSourceDropoutPolicy("zoom:" + p.Id, dropoutPolicies),
                StatusLabel = label,
                BadgeColor = color,
                Detail = detail,
                NeedsAttention = attention || !string.IsNullOrWhiteSpace(action),
                VideoSubscriptionStatus = videoStatus,
                VideoResultCode = videoResult,
                DeliveredVideo = deliveredVideo,
                VideoFramesReceived = video?.FramesReceived ?? 0,
                AudioSubscriptionStatus = audio?.Status ?? "not-requested",
                AudioPacketsReceived = audio?.AudioPacketsReceived ?? 0,
                LastFrameAgeMs = video?.LastFrameAgeMs ?? -1,
                StaleFrameCount = video?.StaleFrameCount ?? 0,
                MalformedFrameCount = video?.MalformedFrameCount ?? 0,
                DiagnosticSummary = diagnosticSummary,
                RecommendedAction = action ?? string.Empty
            };
        }).ToList();

    // #535 slice 4a: the one place a canonical source id (zoom:<pid> /
    // capture:<id>) resolves to its persisted "on dropout" choice. Shared by
    // BuildFeedHealthRows (zoom rows) and StudioViewModel's capture-device
    // rows so the two never disagree on the default or the lookup shape.
    public static bool SupportsDropoutPolicy(string? sourceId) =>
        sourceId is not null &&
        ((sourceId.StartsWith("zoom:", StringComparison.Ordinal) && sourceId.Length > "zoom:".Length) ||
         (sourceId.StartsWith("capture:", StringComparison.Ordinal) && sourceId.Length > "capture:".Length));

    public static string ResolveSourceDropoutPolicy(
        string canonicalSourceId, IReadOnlyDictionary<string, string>? dropoutPolicies) =>
        dropoutPolicies is not null && dropoutPolicies.TryGetValue(canonicalSourceId, out var policy)
            ? policy
            : "hold";

    // #535 slice 4a fix round 2: the one place a freshly built or refreshed
    // CaptureDevice row is stamped with its stored "on dropout" policy, via
    // ResolveSourceDropoutPolicy above. TWO callers must both go through this,
    // or a row rebuilt outside StudioViewModel.ApplyDiscoveredCaptureDevices
    // silently reverts to "hold" on screen while the persisted/sent policy
    // stays correct:
    //   1. StudioViewModel.ApplyDiscoveredCaptureDevices (ordinary device
    //      discovery: join/leave, device-watcher events, Inputs-tab visits).
    //   2. StudioViewModel.RefreshVirtualSrtIngestDevice (an SRT ingest row is
    //      rebuilt from scratch via CreateVirtualSrtIngestDevice on every SRT
    //      source property change, e.g. OnSrtIngestSourcePropertyChanged).
    public static void PopulateCaptureDeviceDropoutPolicy(
        CaptureDevice device, IReadOnlyDictionary<string, string>? dropoutPolicies) =>
        device.DropoutPolicy = ResolveSourceDropoutPolicy("capture:" + device.Id, dropoutPolicies);

    // R5 (final review, #535 slice 4a): extracted from StudioViewModel.BuildSourcePolicyWires
    // so it is unit-testable without constructing the (non-constructible-in-tests)
    // StudioViewModel. The failed slate needs a RESOLVED name — the operator
    // override if present, else the same derived roster/device name the Sources
    // page shows — for every zoom:<pid> participant currently in the room and
    // every capture:<id> device, not only ids that already have an override or
    // an explicit policy (the pre-fix behaviour: a never-renamed guest's failed
    // slate carried no name at all).
    public static IReadOnlyDictionary<string, MediaCoreSourcePolicyWire> BuildSourcePolicyWires(
        IReadOnlyList<Participant> roomParticipants,
        IReadOnlyList<CaptureDevice> captureDevices,
        IReadOnlyDictionary<string, string> dropoutPolicies,
        IReadOnlyDictionary<string, string>? displayNameOverrides)
    {
        var ids = new HashSet<string>(StringComparer.Ordinal);
        foreach (var id in dropoutPolicies.Keys)
        {
            ids.Add(id);
        }

        foreach (var participant in roomParticipants)
        {
            ids.Add("zoom:" + participant.Id);
        }

        foreach (var device in captureDevices)
        {
            ids.Add("capture:" + device.Id);
        }

        var wires = new Dictionary<string, MediaCoreSourcePolicyWire>(StringComparer.Ordinal);
        foreach (var id in ids)
        {
            var isZoom = id.StartsWith("zoom:", StringComparison.Ordinal);

            string? derivedName = null;
            if (isZoom)
            {
                var pid = id["zoom:".Length..];
                derivedName = roomParticipants.FirstOrDefault(item =>
                    string.Equals(item.Id, pid, StringComparison.Ordinal))?.Name;
            }
            else if (id.StartsWith("capture:", StringComparison.Ordinal))
            {
                var captureId = id["capture:".Length..];
                derivedName = captureDevices.FirstOrDefault(item =>
                    string.Equals(item.Id, captureId, StringComparison.Ordinal))?.Name;
            }

            string? policy = null;
            if (SupportsDropoutPolicy(id))
            {
                dropoutPolicies.TryGetValue(id, out var storedPolicy);
                policy = storedPolicy ?? "hold";
            }

            var name = ShowInputRosterService.ResolveDisplayName(displayNameOverrides, id, derivedName ?? string.Empty);
            wires[id] = new MediaCoreSourcePolicyWire(id, policy, string.IsNullOrEmpty(name) ? null : name);
        }

        return wires;
    }

    public static string MediaBinSummary(int assetCount) =>
        assetCount == 0 ? "Media bin is empty" : $"{assetCount} assets in bin";

    public static AutoProductionState BuildAutomationRecommendation(
        IReadOnlyList<Participant> participants,
        IReadOnlyList<Scene> scenes,
        bool preferScreenShare = true,
        int panelParticipantThreshold = 4) =>
        WithExistingScene(BuildCatalogRecommendation(participants, preferScreenShare, panelParticipantThreshold), scenes);

    /// <summary>#1070: the show-type presets name catalog ids (intro, speaker-slides, panel,
    /// interview). Any of those can now be removed, so a recommendation whose scene is gone
    /// names the first scene instead of an id the rail no longer has. The fallback is a
    /// suggestion the operator can read, never a cut: confidence 0 and no bindings keep
    /// MagicSceneCoordinator on its hold path (its gates are confidence &gt; 0, then &gt;= 88
    /// for an auto-Take), so Set &amp; Forget cannot Take a scene the operator never chose
    /// with another layout's bindings.</summary>
    private static AutoProductionState WithExistingScene(AutoProductionState state, IReadOnlyList<Scene> scenes)
    {
        var resolved = Services.SceneCatalogPolicy.ResolveRecommendedSceneId(scenes, state.RecommendedSceneId);
        if (string.Equals(resolved, state.RecommendedSceneId, StringComparison.Ordinal))
        {
            return state;
        }

        return new AutoProductionState
        {
            RecommendedSceneId = resolved,
            Confidence = 0,
            Reason = $"{state.Reason} (preferred scene '{state.RecommendedSceneId}' was removed; holding, first scene shown instead)",
            Action = "hold",
            SlotBindings = []
        };
    }

    private static AutoProductionState BuildCatalogRecommendation(
        IReadOnlyList<Participant> participants,
        bool preferScreenShare,
        int panelParticipantThreshold)
    {
        panelParticipantThreshold = Math.Clamp(panelParticipantThreshold, 2, 10);
        if (participants.Count == 0)
        {
            return new AutoProductionState
            {
                RecommendedSceneId = "intro",
                Confidence = 0,
                Reason = "Join a Zoom meeting to enable scene recommendations.",
                Action = "idle"
            };
        }

        var screenSharer = participants.FirstOrDefault(p => p.IsScreenSharing);
        if (preferScreenShare && screenSharer is not null)
        {
            return new AutoProductionState
            {
                RecommendedSceneId = "speaker-slides",
                Confidence = 88,
                Reason = $"{screenSharer.Name} is sharing — speaker + slides fits best.",
                Action = "hold"
            };
        }

        if (participants.Count >= panelParticipantThreshold)
        {
            return new AutoProductionState
            {
                RecommendedSceneId = "panel",
                Confidence = 76,
                Reason = $"{participants.Count} participants — panel layout keeps everyone visible.",
                Action = "suggest"
            };
        }

        if (participants.Count >= 2)
        {
            return new AutoProductionState
            {
                RecommendedSceneId = "interview",
                Confidence = 72,
                Reason = $"{participants.Count} participants — two-up interview layout.",
                Action = "suggest"
            };
        }

        return new AutoProductionState
        {
            RecommendedSceneId = "intro",
            Confidence = 64,
            Reason = "Single participant — host-focus intro works well.",
            Action = "suggest"
        };
    }

    /// <summary>Only a native shot computed with the current operator policy may act.</summary>
    public static AutoProductionState BuildAutomationRecommendation(
        NativeMediaCoreAutoProduction? nativeRecommendation,
        IReadOnlyList<Participant> participants,
        IReadOnlyList<Scene> scenes,
        bool preferScreenShare = true,
        int panelParticipantThreshold = 4) =>
        NativeDirectorRecommendationPolicy.Resolve(nativeRecommendation, scenes,
            preferScreenShare, panelParticipantThreshold);

    public static string BuildSceneIntelligenceSummary(
        IReadOnlyList<Participant> participants,
        ProductionMode mode)
    {
        if (participants.Count == 0)
        {
            return "No meeting activity — scene intelligence idle";
        }

        var speaker = participants.FirstOrDefault(p => p.IsActiveSpeaker);
        var sharing = participants.Any(p => p.IsScreenSharing);
        var modeLabel = mode == ProductionMode.SetAndForget ? "automation on" : "manual control";
        var speakerLabel = speaker?.Name ?? "No active speaker";
        var shareLabel = sharing ? "screen share active" : "no screen share";
        return $"{speakerLabel} · {shareLabel} · {modeLabel}";
    }

    public static string BuildMagicSceneStatus(IReadOnlyList<Participant> participants)
    {
        if (participants.Count == 0)
        {
            return "Join a meeting to enable Magic Scene";
        }

        var cameras = participants.Count(p => p.Health != FeedHealth.VideoOff);
        var sharing = participants.Count(p => p.IsScreenSharing);
        return $"Monitoring {participants.Count} participants · {cameras} on camera · {sharing} sharing";
    }

    public static IReadOnlyList<ParticipantAudioMix> BuildAudioMixChannels(
        IReadOnlyList<Participant> participants,
        IReadOnlyDictionary<string, ParticipantAudioMix>? existing = null,
        IReadOnlySet<string>? zoomSourceParticipantIds = null)
    {
        return participants
            .Where(participant =>
                zoomSourceParticipantIds is null ||
                MixerChannelSetPolicy.DisplayOnMixer(participant.Id, zoomSourceParticipantIds))
            .Select(participant =>
        {
            if (existing is not null && existing.TryGetValue(participant.Id, out var prior))
            {
                return new ParticipantAudioMix
                {
                    ParticipantId = prior.ParticipantId,
                    OutputLevel = 0,  // honest meters: roster activity is not a level
                    GainDb = prior.GainDb,
                    ManualGainDb = prior.ManualGainDb,
                    Pan = prior.Pan,
                    Solo = prior.Solo,
                    NoiseSuppression = prior.NoiseSuppression,
                    SourceMuted = participant.IsMuted,
                    Muted = prior.Muted,
                    Status = prior.Status,
                    Lufs = -120,
                    TruePeakDb = -120,
                    PluginInserts = prior.PluginInserts.ToList()
                };
            }

            return new ParticipantAudioMix
            {
                ParticipantId = participant.Id,
                OutputLevel = 0,  // honest meters: roster activity is not a level
                GainDb = 0,
                ManualGainDb = 0,
                Pan = 0,
                Solo = false,
                // Zoom-garble root cause 3 (2026-07-05): new Zoom rows defaulted to
                // NoiseSuppression=true + EQ+Compressor inserts - every speaker got
                // a flickering gate and processing NOBODY asked for. Channels are
                // CLEAN by default; the operator adds processing deliberately.
                NoiseSuppression = false,
                SourceMuted = participant.IsMuted,
                Muted = false,
                Status = participant.IsMuted ? "muted" : "balanced",
                Lufs = -120,
                TruePeakDb = -120,
                PluginInserts = []
            };
        }).ToList();
    }

    public static string BuildAudioMixSummary(IReadOnlyList<Participant> participants) =>
        participants.Count == 0
            ? "No meeting audio"
            : $"{participants.Count} sources in mix";

    public static string RecommendedSceneName(IReadOnlyList<Scene> scenes, string sceneId) =>
        scenes.FirstOrDefault(scene => scene.Id == sceneId)?.Name ?? "—";

    public static string RecommendedLayout(IReadOnlyList<Scene> scenes, string sceneId) =>
        scenes.FirstOrDefault(scene => scene.Id == sceneId)?.Layout ?? "—";
}
