using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels.Transport;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;
using Microsoft.Windows.AppLifecycle;
using Windows.Storage.Pickers;
using WinRT.Interop;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel : ObservableObject, IAsyncDisposable, ITakeTransitionHost
{
    private const string MultiviewSoloSceneAId = "multiview-solo-a";
    private const string MultiviewSoloSceneBId = "multiview-solo-b";
    private const string ManualOneUpLayout = "full";
    // Owner ruling 2026-11-13: two CoreVideo Edge nodes over SRT = 16 feeds (ports 10000-10015).
    private const int MaxSrtIngestSources = ShowInputRosterService.MaxShowInputs;
    private const double DefaultAudioMonitorVolume = 0.75;

    private readonly MediaCoreBridgeService _bridge;
    private readonly MediaBinService _mediaBinService = new();
    private readonly CaptureDeviceDiscoveryService _captureDiscovery = new();
    private readonly AudioCaptureDeviceDiscoveryService _audioCaptureDiscovery = new();
    private readonly AudioRenderDeviceDiscoveryService _audioRenderDiscovery = new();
    private readonly CaptureDeviceFrameReaderService _captureFrameReader = new();
    private readonly CaptureBridgeLifecycle _captureBridge;
    private readonly VideoSurfaceCoordinator _surfaces = new();

    /// <summary>What <c>state.multiview</c> is built from: the core's CURRENT multiview canvas size, tile rects and the
    /// time of its last picture (Environment.TickCount64 ms), read from the surface coordinator, not the bound
    /// properties (refreshed only on structural change, so their frame time is stale).</summary>
    internal (int Width, int Height, IReadOnlyList<CoreVideoPro.MediaCore.Models.MultiviewTile> Tiles, bool Live) MultiviewGeometrySource
    {
        get
        {
            var surface = _surfaces.MultiviewSurface;
            var health = _remoteCoreHealth;
            var live = CoreVideoPro.WinUI.Services.RemoteControlRules.IsMultiviewLive(
                health is { Stopped: false, Recovering: false }, MultiviewGpuEnabled,
                Volatile.Read(ref _multiviewTextureRestartCount), health?.RestartCount ?? 0);
            return (surface.LastFrame?.Width ?? 0, surface.LastFrame?.Height ?? 0, _surfaces.MultiviewTileRects, live);
        }
    }

    // state.multiview liveness: the latest core health and which core (restart count) sent the multiview texture.
    private volatile MediaCoreHealth? _remoteCoreHealth = new();
    private int _multiviewTextureRestartCount = -1;
    private readonly DispatcherQueue _dispatcher = DispatcherQueue.GetForCurrentThread();
    private readonly ZoomOAuthService _zoomOAuth;
    private readonly ZoomOAuthAppCoordinator _zoomOAuthCoordinator;
    private readonly string _currentRoomId;
    private readonly string _currentRoomName;
    private AudioMixerWindow? _audioMixerWindow;
    private MultiviewPopoutWindow? _multiviewPopoutWindow;
    private ProgramPreviewPopoutWindow? _programPreviewPopoutWindow;
    private ProductionSettingsWindow? _productionSettingsWindow;
    private string _lastProductionSettingsSection = ProductionSettingsSections.Default;
    private DiagnosticsWindow? _diagnosticsWindow;
    private CancellationTokenSource? _lowerThirdKeyTransitionCts;
    // The source the lower third is currently showing OR animating toward. Compared in
    // UpdateProgramLowerThirdKey so a refresh for the same target never restarts the slide
    // (the displayed key lags behind during a build-out). Empty when hidden.
    private string _lowerThirdTargetSourceId = string.Empty;
    private readonly HashSet<ColorGradeEditorViewModel> _openColorGradeEditors = [];
    private IReadOnlyList<AudioCaptureDevice> _lastDiscoveredAudioCaptureDevices = [];
    private DateTimeOffset _lastAudioTelemetryLoggedAt = DateTimeOffset.MinValue;
    private string? _lastAudioTelemetrySignature;
    private readonly Dictionary<string, List<string>> _audioProcessingInserts = new(StringComparer.Ordinal);
    private readonly IProductionOutputPreferencesStore _outputPreferencesStore;
    private readonly StudioStartupBootstrap _startupBootstrap;
    private bool _outputPreferencesLoaded;
    private bool _programLowerThirdAutomationSuppressed;
    private bool _applyingStreamingProfile;
    private bool _suppressMasteringSync;
    private string _masteringCompareSlot = "A";
    private MasteringSettings _masteringCompareA = MasteringPresetCatalog.Neutral;
    private MasteringSettings _masteringCompareB = MasteringPresetCatalog.Neutral;
    // Operator-saved master-rack presets (B2). Mutated only on explicit user
    // actions (save/rename/delete) and once at preferences load — never at
    // snapshot rate, so binding a collection here is outside the 0xc000027b
    // rules.
    public ObservableCollection<MasteringUserPreset> MasteringUserPresets { get; } = [];

    [ObservableProperty]
    private string? _selectedMasteringUserPresetId;

    [ObservableProperty]
    private string _masteringPresetNameInput = string.Empty;

    [ObservableProperty]
    private bool _zoomCaptureSubscribed;

    [ObservableProperty]
    private string _engineStatus = "Join a Zoom meeting to request capture.";

    [ObservableProperty]
    private string _zoomStatus = "Zoom Offline";

    [ObservableProperty]
    private StudioTab _activeTab = StudioTab.Studio;

    [ObservableProperty]
    private StudioViewMode _viewMode = StudioViewMode.ProgramPreview;

    [ObservableProperty]
    private string _activeSceneId = "speaker-slides";

    [ObservableProperty]
    private string _previewSceneId = "speaker-slides";

    // ItemsSource replacement briefly drives the WinUI ComboBox's two-way
    // SelectedValue to null. Keep the last stable scene key so that transient
    // selection loss never invalidates the view model or recursively rebuilds
    // SceneItems until the native stack overflows.
    private string _lastValidPreviewSceneId = "speaker-slides";
    private bool _previewSceneSelectionRestoreScheduled;

    [ObservableProperty]
    private string _sceneBuilderName = "Speaker + Slides";

    [ObservableProperty]
    private string? _selectedParticipantId;

    [ObservableProperty]
    private bool _recording;

    [ObservableProperty]
    private bool _streaming;

    [ObservableProperty]
    private bool _masterLimiterEnabled = true;

    // The right "Video in room" panel is redundant with the Sources tab
    // (owner 2026-07-07: "probably not needed"); HIDDEN by default, revealed
    // via the "Room" toggle in the multiviewer header. Frees the width for
    // the multiviewer.
    [ObservableProperty]
    private bool _showRoomPanel;

    public string RoomPanelToggleLabel => ShowRoomPanel ? "Hide room" : "Show room";

    // Virtual camera (virtual-camera-spec V4): program as a system webcam.
    [ObservableProperty]
    private bool _virtualCameraEnabled;

    // V5: mirror-me self-view (flip the published frame horizontally).
    [ObservableProperty]
    private bool _virtualCameraMirror;

    // V5: operator-set camera display name (blank keeps the default).
    [ObservableProperty]
    private string _virtualCameraDeviceName = string.Empty;

    partial void OnVirtualCameraEnabledChanged(bool value)
    {
        OnPropertyChanged(nameof(VirtualCameraStatusLabel));
        OnPropertyChanged(nameof(VirtualCameraFramerStatusLabel));
        // O1: vcam intent persists across launches (restore sets the backing
        // field directly, so this save only fires on real operator changes).
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnVirtualCameraMirrorChanged(bool value)
    {
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnVirtualCameraDeviceNameChanged(string value)
    {
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    // ── ISO recording (ISO-4, spec §7 — Show-mode progressive disclosure) ──────────
    // The transport-level "Program only" ↔ "Program + ISOs" master switch. OFF (the
    // default) = program-only: NO ISO writers arm and the recording-arm path is
    // behaviorally identical to the pre-ISO product. Persisted in
    // ProductionOutputPreferences (v8); restore sets the backing field directly (the O1
    // vcam pattern), so this handler only fires on real operator changes.
    [ObservableProperty]
    private bool _isoRecordingEnabled;

    // Operator's per-source ISO selection (canonical scheme-qualified source ids `zoom:<pid>` /
    // `capture:<id>`) now lives on the ShowInputsCoordinator (PR3 strangler) as
    // IsoSelectedSourceIds — the ISO × ShowInputs integration moved with the roster cluster.
    partial void OnIsoRecordingEnabledChanged(bool value)
    {
        SaveProductionOutputPreferences();
        ApplyIsoSelectionToEditors();
        RefreshIsoReadouts();
        // Arm/disarm ISO writers if a recording is live; otherwise the next arm picks it up.
        _ = TrySyncMediaCoreAsync();
    }

    // OnShowInputIsoToggled + ApplyIsoSelectionToEditors moved to ShowInputsCoordinator (PR3
    // strangler); ApplyIsoSelectionToEditors keeps a same-named private forwarder in
    // StudioViewModel.ShowInputs.cs so its call sites are unchanged.

    /// <summary>ISO health readouts are scalar computed props notified per snapshot apply
    /// (the WorkspaceCompGrLevel pattern) — never a snapshot-rate bound collection.</summary>
    private void RefreshIsoReadouts()
    {
        OnPropertyChanged(nameof(IsoArmedSummary));
        OnPropertyChanged(nameof(IsoHealthWarning));
        OnPropertyChanged(nameof(IsoHealthWarningVisibility));
        RefreshIsoEncoderPlacement();
    }

    // #935: which ISO is on the CPU software encoder and its measured per-frame cost. The logic is the
    // pure IsoEncoderPlacementReadout; this is only the scalar bound projection. Notified only when
    // the text/severity changes so a steady snapshot stream raises nothing.
    private PlacementReadout _isoEncoderPlacement = PlacementReadout.Empty;

    private void RefreshIsoEncoderPlacement()
    {
        var recording = _bridge.LastSnapshot?.Recording;
        var next = IsoEncoderPlacementReadout.Describe(recording, recording?.Encoder.HardwareAccelerated ?? true);
        if (next.Severity == _isoEncoderPlacement.Severity && next.Lines.SequenceEqual(_isoEncoderPlacement.Lines))
        {
            return;
        }

        _isoEncoderPlacement = next;
        OnPropertyChanged(nameof(IsoEncoderPlacementMessage));
        OnPropertyChanged(nameof(IsoEncoderPlacementSeverity));
        OnPropertyChanged(nameof(IsoEncoderPlacementVisibility));
    }

    public string IsoEncoderPlacementMessage => string.Join(Environment.NewLine, _isoEncoderPlacement.Lines);

    public Microsoft.UI.Xaml.Controls.InfoBarSeverity IsoEncoderPlacementSeverity =>
        _isoEncoderPlacement.Severity == PlacementSeverity.Warning
            ? Microsoft.UI.Xaml.Controls.InfoBarSeverity.Warning
            : Microsoft.UI.Xaml.Controls.InfoBarSeverity.Informational;

    public Microsoft.UI.Xaml.Visibility IsoEncoderPlacementVisibility =>
        _isoEncoderPlacement.Severity == PlacementSeverity.None
            ? Microsoft.UI.Xaml.Visibility.Collapsed
            : Microsoft.UI.Xaml.Visibility.Visible;

    /// <summary>"Program only" / "Program + N ISO(s)" readout for the transport/record area.
    /// While recording, counts the live ISO streams from the snapshot; otherwise the armed
    /// selection.</summary>
    public string IsoArmedSummary
    {
        get
        {
            if (!IsoRecordingEnabled)
            {
                return "Program only";
            }

            int armed;
            var streams = _bridge.LastSnapshot?.Recording?.Streams;
            if (Recording && streams is { Count: > 0 })
            {
                armed = streams.Count(stream =>
                    !string.Equals(stream.Kind, "program", StringComparison.OrdinalIgnoreCase));
            }
            else
            {
                armed = IsoSourceSelectionResolver
                    .Resolve(true, _showInputsCoordinator.IsoSelectedSourceIds, ComputeEligiblePresentIsoSourceIds())
                    .Count;
            }

            return armed == 0
                ? "Program + ISOs (no sources selected)"
                : $"Program + {armed} ISO{(armed == 1 ? string.Empty : "s")}";
        }
    }

    /// <summary>First per-stream ISO warning from the recording snapshot (reuses the loud
    /// recording-warning channel), or null when every ISO is healthy.</summary>
    public string? IsoHealthWarning
    {
        get
        {
            // #470 / T3.7 FIRST, because it is the case with no stream to warn
            // on: an ISO writer opens lazily at its first frame, so sources that
            // never produce one leave nothing behind to carry a warning. Armed
            // with capture off, all 7 ISOs recorded nothing and said nothing.
            var capture = IsoCapturePreflight.Describe(
                IsoRecordingEnabled,
                BuildIsoSourceTargets().SourceIds.Count(id => id.StartsWith("zoom:", StringComparison.Ordinal)),
                Settings.RawMediaActive);
            if (capture is not null)
            {
                return capture;
            }

            var streams = _bridge.LastSnapshot?.Recording?.Streams;
            if (streams is null)
            {
                return null;
            }

            foreach (var stream in streams)
            {
                if (string.Equals(stream.Kind, "program", StringComparison.OrdinalIgnoreCase) ||
                    string.IsNullOrWhiteSpace(stream.Warning))
                {
                    continue;
                }

                var name = string.IsNullOrWhiteSpace(stream.DisplayName)
                    ? stream.SourceId ?? stream.ParticipantId ?? "ISO"
                    : stream.DisplayName;
                return $"{name}: {stream.Warning}";
            }

            return null;
        }
    }

    public Microsoft.UI.Xaml.Visibility IsoHealthWarningVisibility =>
        string.IsNullOrWhiteSpace(IsoHealthWarning)
            ? Microsoft.UI.Xaml.Visibility.Collapsed
            : Microsoft.UI.Xaml.Visibility.Visible;

    // ISO-4 (spec §6): a persistent low-disk-space warning set by the recording-arm
    // pre-flight (survives the transient "start requested" status). Null when disk is ample.
    [ObservableProperty]
    private string? _recordingDiskWarning;

    partial void OnRecordingDiskWarningChanged(string? value) =>
        OnPropertyChanged(nameof(RecordingDiskWarningVisibility));

    public Microsoft.UI.Xaml.Visibility RecordingDiskWarningVisibility =>
        string.IsNullOrWhiteSpace(RecordingDiskWarning)
            ? Microsoft.UI.Xaml.Visibility.Collapsed
            : Microsoft.UI.Xaml.Visibility.Visible;

    // An in-show input pointing at a source that no longer exists (a display that was
    // unplugged, a camera that changed id). The slot is dropped from the multiview
    // silently, so without this the operator only ever sees an unexplained placeholder
    // tile — the owner rig sat like that for a week on "screen:3". Null when every
    // in-show assignment resolves.
    [ObservableProperty]
    private string? _showInputWarning;

    partial void OnShowInputWarningChanged(string? value) =>
        OnPropertyChanged(nameof(ShowInputWarningVisibility));

    public Microsoft.UI.Xaml.Visibility ShowInputWarningVisibility =>
        string.IsNullOrWhiteSpace(ShowInputWarning)
            ? Microsoft.UI.Xaml.Visibility.Collapsed
            : Microsoft.UI.Xaml.Visibility.Visible;

    /// <summary>ISO-4 (spec §6): evaluate free space on the recording target volume against
    /// the program + selected-ISO write rate. Returns false (skip — never block) when the
    /// volume can't be measured. Shell-side by design: no core protocol/snapshot field is
    /// needed — the shell already owns the folder, program bitrate, and ISO selection.</summary>
    private bool TryEvaluateRecordingDiskPreflight(out IsoDiskPreflightResult result)
    {
        result = null!;
        var folder = NormalizeOutputText(RecordingTargetFolder, ResolveDefaultRecordingFolder());
        if (!TryGetVolumeFreeBytes(folder, out var freeBytes))
        {
            return false;
        }

        var programBitrateMbps = NormalizeOutputTargetBitrateMbps(RecordingTargetBitrateMbps);
        var isoCount = BuildIsoSourceTargets().SourceIds.Count;
        result = IsoDiskPreflight.Evaluate(programBitrateMbps, isoCount, freeBytes);
        return true;
    }

    /// <summary>Free bytes on the volume that holds <paramref name="folder"/>. Walks up to an
    /// existing ancestor so a not-yet-created target folder still resolves its drive.</summary>
    private static bool TryGetVolumeFreeBytes(string folder, out long freeBytes)
    {
        freeBytes = 0;
        try
        {
            var dir = folder;
            while (!string.IsNullOrEmpty(dir) && !System.IO.Directory.Exists(dir))
            {
                var parent = System.IO.Path.GetDirectoryName(dir);
                if (string.IsNullOrEmpty(parent) || string.Equals(parent, dir, StringComparison.Ordinal))
                {
                    dir = parent ?? string.Empty;
                    break;
                }

                dir = parent;
            }

            var root = System.IO.Path.GetPathRoot(string.IsNullOrEmpty(dir) ? folder : dir);
            if (string.IsNullOrEmpty(root))
            {
                return false;
            }

            var drive = new System.IO.DriveInfo(root);
            if (!drive.IsReady)
            {
                return false;
            }

            freeBytes = drive.AvailableFreeSpace;
            return true;
        }
        catch
        {
            return false;
        }
    }

    public string VirtualCameraStatusLabel
    {
        get
        {
            // Reflect operator intent first: if the operator enabled it, the pill
            // must never read "off" just because the snapshot hasn't reported
            // "live" yet (it reads "on"/"starting" until the core confirms).
            if (!VirtualCameraEnabled)
            {
                return "Virtual camera off";
            }
            var vc = _bridge.LastSnapshot?.VirtualCamera;
            return vc?.Status switch
            {
                "live" => $"Virtual camera live ({vc.Resolution.Width}x{vc.Resolution.Height})",
                "failed" => string.IsNullOrEmpty(vc.Warning) ? "Virtual camera failed" : vc.Warning,
                _ => "Virtual camera on"
            };
        }
    }

    /// <summary>Raw virtual-camera status from the core snapshot (off/starting/live/failed),
    /// for the control-API read model and diagnostics - distinct from the intent-aware label.</summary>
    public string VirtualCameraRawStatus => _bridge.LastSnapshot?.VirtualCamera?.Status ?? "(none)";

    partial void OnShowRoomPanelChanged(bool value) => OnPropertyChanged(nameof(RoomPanelToggleLabel));

    [ObservableProperty]
    private bool _masteringEnabled;

    [ObservableProperty]
    private int _masteringTargetIndex;  // 0=-14 streaming, 1=-16 podcast, 2=-23 broadcast

    [ObservableProperty]
    private double _masteringGlueAmount = 0.5;

    [ObservableProperty]
    private double _masteringCeilingDbfs = -1.3;

    [ObservableProperty]
    private double _masteringMaxRideDb = 12.0;

    [ObservableProperty]
    private double _masteringInputGainDb;

    [ObservableProperty]
    private double _masteringHighPassHz;

    [ObservableProperty]
    private double _masteringLowPassHz;

    [ObservableProperty]
    private double _masteringLowShelfDb;

    [ObservableProperty]
    private double _masteringPresenceDb;

    [ObservableProperty]
    private double _masteringHighShelfDb;

    [ObservableProperty]
    private double _masteringStereoWidth = 1.0;

    // B1 glue dynamics (master-vst-round2-spec §B1). Defaults are the pre-B1
    // fixed values, so an untouched panel is bit-identical to old behavior.
    [ObservableProperty]
    private double _masteringGlueRatio = 2.0;

    [ObservableProperty]
    private double _masteringGlueAttackMs = 30.0;

    [ObservableProperty]
    private double _masteringGlueReleaseMs = 250.0;

    [ObservableProperty]
    private double _masteringGlueMakeupDb;

    [ObservableProperty]
    private bool _masteringGlueMultiband;

    [ObservableProperty]
    private double _masteringGlueBandLowDb;

    [ObservableProperty]
    private double _masteringGlueBandMidDb;

    [ObservableProperty]
    private double _masteringGlueBandHighDb;

    [ObservableProperty]
    private bool _audioMonitoringEnabled;

    [ObservableProperty]
    private string _selectedAudioMonitorDeviceId = string.Empty;

    [ObservableProperty]
    private double _audioMonitorVolume = 0.75;

    [ObservableProperty]
    private bool _localAudioSourceEnabled;

    [ObservableProperty]
    private string _selectedLocalAudioCaptureDeviceId = string.Empty;

    [ObservableProperty]
    private string _selectedAudioProcessingTargetId = "bus:master";

    [ObservableProperty]
    private string _ffmpegBinDirectory = Environment.GetEnvironmentVariable("COREVIDEO_FFMPEG_BIN_DIR") ??
        Environment.GetEnvironmentVariable("FFMPEG_BIN_DIR") ??
        string.Empty;

    [ObservableProperty]
    private bool _streamRtmpEnabled = true;

    [ObservableProperty]
    private bool _ndiOutputEnabled;

    /// <summary>The last reason NDI output was refused or turned off; cleared when NDI turns on.
    /// Not persisted.</summary>
    [ObservableProperty]
    private string? _ndiOutputStatusReason;

    // Set while NDI output is flipped by code that saves and syncs on its own.
    private bool _applyingNdiOutput;

    // NDI senders from the latest applied snapshot; feeds NdiOutputStatusLabel.
    private IReadOnlyList<NativeMediaCoreOutputSender> _ndiStatusSenders = [];

    /// <summary>NDI's own status (Off / Starting / Live / Warning / Unavailable), independent of Streaming.</summary>
    public string NdiOutputStatusLabel =>
        StudioOutputTelemetry.NdiStatus(NdiOutputEnabled, _ndiStatusSenders, StreamNdiProgramName, NdiOutputStatusReason);

    partial void OnNdiOutputStatusReasonChanged(string? value) => RefreshNdiOutputStatusLabel();

    private void ForgetNdiStatusSenders()
    {
        _ndiStatusSenders = [];
        RefreshNdiOutputStatusLabel();
    }

    // The label text last announced; snapshot apply runs on the UI thread every tick, so the
    // label (and the control-state publish it triggers) notifies only when its text changes.
    private string? _ndiOutputStatusLabelAnnounced;

    private void RefreshNdiOutputStatusLabel()
    {
        if (AdvanceNdiStatusLabel(ref _ndiOutputStatusLabelAnnounced, NdiOutputStatusLabel))
        {
            OnPropertyChanged(nameof(NdiOutputStatusLabel));
        }
    }

    /// <summary>True (and <paramref name="last"/> updated) when <paramref name="next"/> differs
    /// from the label text last announced.</summary>
    internal static bool AdvanceNdiStatusLabel(ref string? last, string next)
    {
        if (string.Equals(last, next, StringComparison.Ordinal)) return false;
        last = next;
        return true;
    }

    [ObservableProperty]
    private bool _streamSrtEnabled;

    public HlsOutputSettingsViewModel Hls { get; } = new();

    [ObservableProperty]
    private string _streamRtmpProtocol = "rtmps";

    [ObservableProperty]
    private string _streamRtmpServerUrl = string.Empty;

    [ObservableProperty]
    private string _streamRtmpStreamKey = string.Empty;

    [ObservableProperty]
    private string _streamNdiProgramName = "CoreVideo Pro Program";

    [ObservableProperty]
    private string _streamNdiGroupName = "public";

    // NDI graphics key (titler spec Phase 1): a second NDI source carrying only
    // the on-air graphics, BGRA with straight alpha. Rides with NDI output.
    [ObservableProperty]
    private bool _streamNdiGraphicsKeyEnabled;

    // Blank = "<NDI program name> Graphics" (StudioStreamOutputValidation.ResolveNdiGraphicsKeyName).
    [ObservableProperty]
    private string _streamNdiGraphicsName = string.Empty;

    [ObservableProperty]
    private string _streamSrtMode = "caller";

    [ObservableProperty]
    private string _streamSrtHost = string.Empty;

    [ObservableProperty]
    private string _streamSrtPort = "9000";

    [ObservableProperty]
    private string _streamSrtLatencyMs = "120";

    [ObservableProperty]
    private string _streamSrtStreamId = string.Empty;

    [ObservableProperty]
    private string _streamSrtKeyLength = "0";

    [ObservableProperty]
    private string _streamSrtPassphrase = string.Empty;

    [ObservableProperty]
    private string _canvasResolution = MediaCoreProductionSyncContext.DefaultCanvasOutputProfile.Resolution;

    [ObservableProperty]
    private string _canvasFps = MediaCoreProductionSyncContext.DefaultCanvasOutputProfile.Fps.ToString();

    [ObservableProperty]
    private string _streamRenderResolution = MediaCoreProductionSyncContext.DefaultStreamOutputProfile.Resolution;

    [ObservableProperty]
    private string _streamRenderFps = MediaCoreProductionSyncContext.DefaultStreamOutputProfile.Fps.ToString();

    [ObservableProperty]
    private string _streamVideoCodec = MediaCoreProductionSyncContext.DefaultStreamOutputProfile.Codec;

    [ObservableProperty]
    private double _streamTargetBitrateMbps = MediaCoreProductionSyncContext.DefaultStreamOutputProfile.TargetBitrateMbps;

    [ObservableProperty]
    private double _streamAudioBitrateKbps = MediaCoreProductionSyncContext.DefaultStreamOutputProfile.AudioBitrateKbps;

    [ObservableProperty]
    private string _streamEncoderMode = "auto";

    [ObservableProperty]
    private string _streamPlatformProfileId = StreamingProfileCatalog.CustomProfileId;

    [ObservableProperty]
    private double _streamKeyframeIntervalSeconds = 2;

    [ObservableProperty]
    private string _streamRateControl = "cbr";

    [ObservableProperty]
    private string _streamH264Profile = "high";

    [ObservableProperty]
    private double _streamBFrames = 2;

    [ObservableProperty]
    private bool _streamAllowEnhancedRtmp;

    [ObservableProperty]
    private string _recordingRenderResolution = MediaCoreProductionSyncContext.DefaultRecordingOutputProfile.Resolution;

    [ObservableProperty]
    private string _recordingRenderFps = MediaCoreProductionSyncContext.DefaultRecordingOutputProfile.Fps.ToString();

    [ObservableProperty]
    private string _recordingVideoCodec = MediaCoreProductionSyncContext.DefaultRecordingOutputProfile.Codec;

    [ObservableProperty]
    private double _recordingTargetBitrateMbps = MediaCoreProductionSyncContext.DefaultRecordingOutputProfile.TargetBitrateMbps;

    [ObservableProperty]
    private double _recordingAudioBitrateKbps = MediaCoreProductionSyncContext.DefaultRecordingOutputProfile.AudioBitrateKbps;

    [ObservableProperty]
    private string _recordingTargetFolder = ResolveDefaultRecordingFolder();

    [ObservableProperty]
    private double _recordingWriteQueueDepth = 10;

    // Absolute default so recordings land somewhere the operator can find
    // (Videos\CoreVideo Pro) rather than the relative "Recordings/CoreVideo Pro" that
    // resolved next to the core exe. Overridable via the settings Browse picker.
    internal static string ResolveDefaultRecordingFolder() =>
        RecordingFolderPolicy.Resolve(null, UserVideosFolder());

    // Null when the profile has no Videos folder. RecordingFolderPolicy still
    // returns an absolute path in that case; the OLD fallback here was the
    // RELATIVE wire default, which is the value that caused #469.
    private static string? UserVideosFolder() => RecordingFolderPolicy.DefaultVideosFolder();

    [ObservableProperty]
    private string _recordingFilenamePrefix = MediaCoreProductionSyncContext.DefaultRecordingTargets.FilenamePrefix;

    [ObservableProperty]
    private string _recordingFormat = MediaCoreProductionSyncContext.DefaultRecordingTargets.Format;

    [ObservableProperty]
    private string _recordingQuality = MediaCoreProductionSyncContext.DefaultRecordingTargets.Quality;

    // Multiviewer operator preferences. These drive the configure-multiviewer command; the overlay
    // and core agents bind/consume these exact property names.
    [ObservableProperty]
    private string _multiviewLayoutMode = DefaultMultiviewLayoutMode;

    [ObservableProperty]
    private int _multiviewTileCount = DefaultMultiviewTileCount;

    [ObservableProperty]
    private bool _multiviewShowLabels = true;

    [ObservableProperty]
    private bool _multiviewShowTally = true;

    [ObservableProperty]
    private bool _multiviewShowMeters = true;

    [ObservableProperty]
    private bool _multiviewShowClock;

    [ObservableProperty]
    private string _outputStatus = "Outputs idle";

    [ObservableProperty]
    private string _outputSessionStatus = "Outputs idle";

    [ObservableProperty]
    private string _commandStatus = "Program ready";

    [ObservableProperty]
    private string _captionSpeaker = string.Empty;

    [ObservableProperty]
    private string _captionText = string.Empty;

    [ObservableProperty]
    private string _lowerThirdName = string.Empty;

    [ObservableProperty]
    private string _lowerThirdTitle = string.Empty;

    [ObservableProperty]
    private string _lowerThirdOrg = string.Empty;

    [ObservableProperty]
    private LowerThirdKeyState _programLowerThirdKey = LowerThirdKeyState.Hidden();

    [ObservableProperty]
    private bool _programLowerThirdEnabled;

    [ObservableProperty]
    private double _lowerThirdBuildInMs = 220;

    [ObservableProperty]
    private double _lowerThirdBuildOutMs = 160;

    [ObservableProperty]
    private string _selectedLowerThirdTimingPreset = "Quick";

    public IReadOnlyList<string> LowerThirdTimingPresetOptions { get; } =
        ["Quick", "Smooth", "Gentle", "Custom"];

    [ObservableProperty]
    private VideoSurfaceState _programSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Program, "program", "Program");

    [ObservableProperty]
    private VideoSurfaceState _previewSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Preview, "preview", "Preview");

    [ObservableProperty]
    private IReadOnlyList<ParticipantSurfaceTile> _multiviewTiles = [];

    [ObservableProperty]
    private IReadOnlyList<ParticipantSurfaceTile> _multiviewGridTiles = [];

    // The ONE core-composited GPU multiview shared-texture surface + its normalized tile rects
    // (for the transparent click overlay). Replaces the per-tile CPU multiview path.
    [ObservableProperty]
    private VideoSurfaceState _multiviewSurface =
        VideoSurfaceState.Slate(VideoSurfaceKind.Multiview, "multiview", "Multiview");

    [ObservableProperty]
    private IReadOnlyList<CoreVideoPro.MediaCore.Models.MultiviewTile> _multiviewTileRects = [];

    // Pop-out: the multiviewer is a SINGLE-consumer keyed-mutex GPU texture, so when it is
    // popped out to its own window the main view must UNBIND it (present null) — only the pop-out
    // window may present it, or the texture wedges (the old preview-freeze/CoreMessagingXP class).
    [ObservableProperty]
    private bool _multiviewPoppedOut;

    // The surface the MAIN Studio multiviewer presents: null while popped out.
    public VideoSurfaceState? StudioMultiviewSurface => MultiviewPoppedOut ? null : MultiviewSurface;

    public Microsoft.UI.Xaml.Visibility MultiviewPoppedOutVisibility =>
        MultiviewPoppedOut ? Microsoft.UI.Xaml.Visibility.Visible : Microsoft.UI.Xaml.Visibility.Collapsed;

    partial void OnMultiviewSurfaceChanged(VideoSurfaceState value) =>
        OnPropertyChanged(nameof(StudioMultiviewSurface));

    partial void OnMultiviewPoppedOutChanged(bool value)
    {
        OnPropertyChanged(nameof(StudioMultiviewSurface));
        OnPropertyChanged(nameof(MultiviewPoppedOutVisibility));
    }

    public ObservableCollection<ShowInputSlot> ShowInputs { get; } =
        new(ShowInputRosterService.CreateDefaultSlots());

    // The projected editor rows are OWNED by ShowInputsCoordinator (PR3 strangler). This stays a
    // property named ShowInputEditors so XAML x:Bind is unchanged; it forwards onto the
    // coordinator's stable collection instance (diff-updated in place, never replaced).
    public ObservableCollection<ShowInputSlotViewModel> ShowInputEditors => _showInputsCoordinator.ShowInputEditors;
    public void SetInputPreviewVisible(bool visible) => _showInputsCoordinator.SetPreviewVisible(visible);


    public ObservableCollection<SrtIngestSource> SrtIngestSources { get; } =
    [
        CreateSrtIngestSource(1)
    ];

    [ObservableProperty]
    private string _takeTransitionMode = "fade";

    /// <summary>Smart move's own time (300, 500, 750 or 1000 ms). Kept for the session.</summary>
    [ObservableProperty]
    private int _smartMoveDurationMs = TakeTransitionChoice.DefaultSmartMoveMs;

    /// <summary>Fade / Dip / Wipe time, 0-5000 ms (default 300; remote protocol v0 <c>transport.transition.set</c>). Kept for the session.</summary>
    [ObservableProperty]
    private int _transitionDurationMs = TakeTransitionChoice.FixedDurationMs;

    public static IReadOnlyList<int> SmartMoveTimes => TakeTransitionChoice.SmartMoveTimes;

    [ObservableProperty]
    private ColorGrade _colorGrade = ProductionCatalog.ColorGrade;

    [ObservableProperty]
    private string _mediaBinSummary = "Media bin is empty";

    [ObservableProperty]
    private string _mediaBinGuidance = string.Empty;

    [ObservableProperty]
    private string? _selectedMediaAssetId;

    [ObservableProperty]
    private string? _selectedMediaAssetName;

    [ObservableProperty]
    private string? _selectedMediaAssetPath;

    [ObservableProperty]
    private string? _selectedMediaAssetKind;

    [ObservableProperty]
    private bool _selectedMediaAssetPlaying;

    [ObservableProperty]
    private string _mediaPlaybackStatus = "No media asset playing";

    [ObservableProperty]
    private string _captureFleetSummary = "No video capture devices detected";

    [ObservableProperty]
    private string _captureDevicesEmptyGuidance = ProductionStateHelper.CaptureDevicesEmptyGuidance();

    [ObservableProperty]
    private bool _dualCaptureLive;

    [ObservableProperty]
    private IReadOnlyList<ShowInputSourceOption> _dualCaptureSourceOptions = [];

    [ObservableProperty]
    private string? _primaryCaptureDeviceId;

    [ObservableProperty]
    private string? _secondaryCaptureDeviceId;

    [ObservableProperty]
    private string _dualCaptureSummary = "Choose capture sources to enable dual capture.";

    [ObservableProperty]
    private string _feedHealthSummary = "No Zoom feeds — join a meeting";

    [ObservableProperty]
    private string _previewSceneParticipants = "No sources assigned";

    private readonly Dictionary<string, List<SourceRoute>> _sceneRoutes = new(StringComparer.Ordinal);
    private readonly Dictionary<string, string> _sceneBackgroundAssetIds = new(StringComparer.Ordinal);
    // Operator-overridden source display names keyed by canonical source id
    // (zoom:<pid> / capture:<id> / media:<id>). Feeds the auto lower-thirds and
    // multiview labels; absent keys fall back to the derived Zoom/UVC/asset name.
    private readonly Dictionary<string, string> _sourceDisplayNames = new(StringComparer.Ordinal);
    // #535 slice 4a: operator's per-source "on dropout" choice ("hold" |
    // "black"), keyed by the SAME canonical source id as _sourceDisplayNames.
    // Absent key = default "hold" — never stored, so the map stays empty for
    // the common case.
    private readonly Dictionary<string, string> _sourceDropoutPolicies = new(StringComparer.Ordinal);
    // Per-source color grades keyed by participant id or capture:<deviceId>.
    private readonly Dictionary<string, ColorGrade> _sourceColorGrades = new(StringComparer.Ordinal);
    private bool _previewRoutingRefreshScheduled;
    private bool _showInputRefreshScheduled;
    // Go-live policy: a clip's playback key advances only when it ENTERS Program, so a clip
    // already on air survives a Take. Replaces the old per-Take version that restarted every
    // Program clip on every Take. Pause/Play on an already-live clip never advances it (T1.2:
    // pause is a clock state on the core's one decoder, not a shell-side restart).
    // #535 slice 3b: the shell keeps NO media play state. The core publishes one transport
    // row per media source, and this is the shell's single read point for them.
    private IReadOnlyList<NativeMediaCoreMediaSource> LatestMediaSources =>
        _bridge.LastSnapshot?.MediaSources ?? [];

    // The set of LIVE media ids the bin was last projected against. A snapshot that does not
    // change it costs nothing: the bin's IsPlaying scalars are only written when this moves.
    private string _lastLiveMediaSignature = string.Empty;

    // The core transport state the SELECTED asset's status line was last written from, so a
    // paused -> ended move rewrites it even though the playing boolean did not change.
    // ONE scalar for the whole bin, deliberately: it is not keyed by asset id, so selecting away
    // from a clip and back can carry a stale state across and cost one extra status rewrite. That
    // rewrite is idempotent and writes the same string the row already implies, so keying it per
    // asset would only buy a per-selection dictionary.
    private string? _lastSelectedMediaTransportState;
    // ShowInputs roster store + loaded-flag + editor-signature + ISO selection moved to
    // ShowInputsCoordinator (PR3 strangler). The coordinator is constructed in the ctor (it needs
    // `this` as its IShowInputsHost) before the first LoadShowInputRoster/InitializeShowInputEditors.
    private global::CoreVideoPro.WinUI.ViewModels.ShowInputs.ShowInputsCoordinator _showInputsCoordinator = null!;
    private bool _multiviewGridRefreshScheduled;
    // True while Engine is ON but Zoom has not yet granted raw media (recording
    // permission pending) — drives the loud waiting status in ApplyMeetingFields.
    private bool _awaitingRecordingPrivilege;

    // Zoom→program audio topology (owner decision 2026-08-09). Persists via
    // ProductionOutputPreferences.ZoomAudioMode (prefs v9) and is restored into
    // this backing field by ApplyProductionOutputPreferences; v10 makes
    // independently routed ISO stems the product default.
    private ZoomAudioMode _zoomAudioMode = ZoomAudioMode.PerGuestIso;
    // #1460 review: the operator's routing of the zoom-share-audio row once they have touched
    // it (persisted as ProductionOutputPreferences.ZoomShareAudioRouting); null = never
    // touched, so the default Program sends are seeded.
    private List<PersistedAudioRoutingSend>? _zoomShareAudioRouting;
    private bool _zoomShareAudioRoutingRestorePending;
    public ZoomAudioMode ZoomAudioMode => _zoomAudioMode;
    public bool IsPerGuestIsoAudio => _zoomAudioMode == ZoomAudioMode.PerGuestIso;

    public void SetZoomAudioMode(bool perGuestIso)
    {
        var mode = perGuestIso ? ZoomAudioMode.PerGuestIso : ZoomAudioMode.ProgramMix;
        if (mode == _zoomAudioMode)
        {
            return;
        }
        _zoomAudioMode = mode;
        OnPropertyChanged(nameof(ZoomAudioMode));
        OnPropertyChanged(nameof(IsPerGuestIsoAudio));
        CommandStatus = perGuestIso
            ? "Per-guest ISO audio: each guest routes to program through their own fader (Zoom's combined mix is off program)."
            : "Zoom program mix: Zoom's combined, echo-cancelled mix routes to program; guest strips meter only.";
        // v9: the topology is operator intent — it survives the launch.
        SaveProductionOutputPreferences();
        // The seeded sends change shape — push the new routing to the core now.
        _ = TrySyncMediaCoreAsync();
    }
    private bool _canvasInteractionActive;
    private bool _refreshingSceneBackgroundSelection;
    private bool _applyingDualCaptureSelection;
    // Transport in-flight guards moved to TransportCoordinator (PR2 strangler); CanToggle*
    // predicates read them via _transportCoordinator.
    private readonly HashSet<string> _captureAutoConnectInFlight = new(StringComparer.Ordinal);
    private readonly SemaphoreSlim _captureConnectGate = new(1, 1);

    public SettingsViewModel Settings { get; }

    /// <summary>Settings → Account (platform phase 2). Built by MainWindow from <c>LicenceComposition</c>; all behaviour lives in the sub-VM.
    /// It raises PropertyChanged when replaced, so the Studio's licence bars (x:Bind <c>ViewModel.Account.…</c>) follow it.</summary>
    public AccountViewModel Account { get => _account; internal set => SetProperty(ref _account, value); }
    private AccountViewModel _account = AccountViewModel.Unavailable("The account service has not started.");

    public TransportViewModel Transport { get; }

    public OverlaysViewModel Overlays { get; }

    public ObservableCollection<GraphicOverlay> Graphics { get; } = [];

    public ObservableCollection<CaptureDevice> CaptureDevices { get; } = [];

    public IReadOnlyList<CaptureDevice> BrowserCaptureDevices => CaptureDevices
        .Where(device => device.Id.StartsWith("browser:", StringComparison.Ordinal))
        .ToList();

    public bool HasBrowserCaptureDevices => BrowserCaptureDevices.Count > 0;

    private readonly HashSet<string> _onAirBrowserOverlayIds = new(StringComparer.Ordinal);
    private readonly HashSet<string> _previewBrowserOverlayIds = new(StringComparer.Ordinal);
    private string? _primaryBrowserOverlayId;

    private CaptureDevice? PrimaryBrowserOverlay =>
        BrowserCaptureDevices.FirstOrDefault(device =>
            string.Equals(device.Id, _primaryBrowserOverlayId, StringComparison.Ordinal)) ??
        BrowserCaptureDevices.FirstOrDefault();

    public string StudioBrowserOverlayButtonLabel =>
        PrimaryBrowserOverlay?.IsBrowserOverlayOnAir == true ? "DSK out" : "DSK in";

    public string StudioBrowserOverlayPreviewButtonLabel =>
        PrimaryBrowserOverlay?.IsBrowserOverlayInPreview == true ? "Clear PVW" : "Preview";

    public string StudioBrowserOverlayPreviewStatus =>
        PrimaryBrowserOverlay?.IsBrowserOverlayInPreview == true ? "Staged" : "Off";

    public string StudioBrowserOverlayStatus =>
        PrimaryBrowserOverlay?.IsBrowserOverlayOnAir == true ? "On air" : "Ready";

    public string StudioBrowserOverlayToolTip => PrimaryBrowserOverlay is { } overlay
        ? $"DSK browser overlay: {overlay.Name}"
        : "Add a browser overlay source first";

    public ObservableCollection<AudioCaptureDevice> AudioCaptureDevices { get; } = [];

    public ObservableCollection<AudioRenderDevice> AudioRenderDevices { get; } = [];

    public IReadOnlyList<ShowInputSourceOption> AudioCaptureSourceOptions =>
        ShowInputRosterService.BuildAudioSourceOptions(AudioCaptureDevices);

    public IReadOnlyList<FeedHealthRow> FeedHealthRows { get; private set; } = [];

    [ObservableProperty]
    private BrandKit _brandKit = ProductionCatalog.BrandKit;

    public IReadOnlyList<CaptionTranscriptEntry> CaptionTranscript { get; private set; } = [];

    private readonly List<GraphicsOverlaySync.CaptionTranscriptEntryPatch> _captionTranscriptPatches = [];

    public IReadOnlyList<MediaBinGroup> MediaBinGroups { get; private set; } = [];

    public void SetBrandKit(BrandKit brandKit)
    {
        BrandKit = brandKit;
        ApplyBrandOverlayDefaults(brandKit.DefaultOverlayBehavior);
        Overlays?.NotifyBrandKitChanged();
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    public void NotifyLowerThirdPresentationChanged()
    {
        SaveProductionOutputPreferences();
        RefreshProgramLowerThirdKeyPosition();
    }

    public bool ApplySelectedMediaAssetAsBrandLogo()
    {
        if (SelectedMediaAssetId is null || FindMediaAsset(SelectedMediaAssetId) is not { } asset)
        {
            return false;
        }

        SetBrandKit(new BrandKit
        {
            Name = BrandKit.Name,
            LogoAssetId = asset.Id,
            LogoAssetName = asset.Name,
            LogoAssetPath = asset.FilePath,
            BrandColor = BrandKit.BrandColor,
            AccentColor = BrandKit.AccentColor,
            BackgroundColor = BrandKit.BackgroundColor,
            FontFamily = BrandKit.FontFamily,
            LowerThirdAppearance = BrandKit.LowerThirdAppearance,
            DefaultOverlayBehavior = BrandKit.DefaultOverlayBehavior
        });
        CommandStatus = $"{asset.Name} assigned as brand logo";
        return true;
    }

    private void ApplyBrandOverlayDefaults(string behavior)
    {
        if (string.Equals(behavior, "manual", StringComparison.Ordinal))
        {
            return;
        }

        foreach (var graphic in Graphics)
        {
            graphic.Enabled = behavior switch
            {
                "all-off" => false,
                _ => graphic.Enabled
            };
        }

        OnPropertyChanged(nameof(EnabledGraphics));
    }

    // REFERENCE-SWAP ONLY — never mutate this list in place. RefreshAudioMixChannels
    // is called from BuildProductionSyncContext, which runs on BACKGROUND sync
    // threads (spine timer, transport retries, ConfigureAwait(false) continuations)
    // as well as the dispatcher. In-place Clear+AddRange raced every UI-thread
    // enumeration: it planted the null that crashed the app at 19:00 and then threw
    // "Source array was not long enough" four times a second once the consumers
    // were guarded (2026-08-09). The writer builds a complete new list and swaps
    // the reference; readers capture the reference once and enumerate a list that
    // is never subsequently mutated. `volatile` orders the publish.
    private volatile List<ParticipantAudioMix> _audioMixChannels = [];
    // A1 settings for Zoom guests who left the source set this meeting (#485).
    // Reference-swap only: this rebuild runs on background sync threads.
    private volatile Dictionary<string, ParticipantAudioMix> _audioMixChannelSettings = new(StringComparer.Ordinal);
    private IReadOnlyList<string> _stickyAudioParticipantIds = [];
    private IReadOnlySet<string> _zoomAudioSourceIds = new HashSet<string>(StringComparer.Ordinal);

    public ObservableCollection<AudioParticipantRow> AudioParticipantRows { get; } = [];

    public IReadOnlyList<AudioProcessingTargetOption> AudioProcessingTargetOptions { get; private set; } = [];
    private string _audioProcessingTargetsSignature = string.Empty;

    public ObservableCollection<SceneCanvasLayerViewModel> PreviewCanvasLayers { get; } = [];

    /// <summary>
    /// "Add source" picker for the scene canvas (§4 IA): Inputs 1-16 plus the auto roles
    /// (Active Speaker / Screen Share / Media). Sourced from <see cref="SceneRoutingService"/>
    /// so the layer references an Input directly.
    /// </summary>
    public IReadOnlyList<RouteSelectOption> AddSourceOptions { get; } = SceneRoutingService.AddSourceOptions;

    public IReadOnlyList<RouteSelectOption> SuperSourceBackgroundOptions =>
        new[]
            {
                new RouteSelectOption { Value = SceneBackgroundSelectionService.NoBackgroundValue, Label = "No background" }
            }
            .Concat(MediaBinGroups
                .SelectMany(group => group.Assets)
                .Where(IsVisualMediaAsset)
                .OrderBy(asset => asset.Name, StringComparer.OrdinalIgnoreCase)
                .Select(asset => new RouteSelectOption
                {
                    Value = asset.Id,
                    Label = $"{asset.Name} ({asset.Kind})"
                }))
            .ToList();

    [ObservableProperty]
    private string _previewSceneBackgroundAssetId = SceneBackgroundSelectionService.NoBackgroundValue;

    public MediaAsset? PreviewSceneBackgroundAsset => _workspacePreviewScene?.Id==PreviewSceneId ? FindMediaAsset(WorkspaceBackgroundId) : ResolveSceneBackgroundAsset(PreviewSceneId);

    public MediaAsset? ProgramSceneBackgroundAsset => ResolveSceneBackgroundAsset(ActiveSceneId);

    public string SuperSourceBackgroundSummary =>
        PreviewSceneBackgroundAsset is { } asset
            ? $"{asset.Name} is behind {PreviewScene.Name}"
            : $"No SuperSource background for {PreviewScene.Name}";

    private IReadOnlyList<MediaAsset> VisualMediaAssets =>
        MediaBinGroups
            .SelectMany(group => group.Assets)
            .Where(IsVisualMediaAsset)
            .ToList();

    // POS-2: the Add-overlay flyouts (Studio preview header + Scenes tab) list the
    // visual media assets directly — logos/bugs are the primary overlay case.
    public IReadOnlyList<MediaAsset> OverlayMediaAssets => VisualMediaAssets;

    public AudioRoutingMatrixViewModel AudioRoutingMatrix { get; } = new();

    public VideoRoutingMatrixViewModel VideoRoutingMatrix { get; } = new();

    // U2 consolidation: the Routing tab is video-only; audio routing lives
    // solely on the Audio tab's SETUP surface. The old "audio"/"video"
    // RoutingMatrixMode plumbing is gone with the dual-hosting.

    public IReadOnlyList<SourceRoute> PreviewSceneRoutes { get; private set; } = [];

    public IReadOnlyList<SourceRoute> ProgramSceneRoutes { get; private set; } = [];

    public IReadOnlyList<string> PreviewRouteWarnings { get; private set; } = [];

    public bool HasPreviewRouteWarnings => PreviewRouteWarnings.Count > 0;

    public IReadOnlyList<ParticipantSurfaceTile> PreviewSceneTiles { get; private set; } = [];

    public IReadOnlyList<ParticipantSurfaceTile> ProgramSceneTiles { get; private set; } = [];

    public string ProgramSceneSummary => ResolveOnAirSceneLabel(ActiveSceneId);

    public string PreviewSceneSummary => ResolveOnAirSceneLabel(PreviewSceneId);

    public string LowerThirdKeyStatus =>
        LowerThirdPhaseSyncPending ? "Lower third sync pending — media core has not confirmed the key" :
        $"{ProgramLowerThirdKey.PhaseLabel} - {ProgramLowerThirdKey.SourceLabel}";

    public string LowerThirdKeySummary =>
        LowerThirdPhaseSyncPending ? "Lower third requested; waiting for media core confirmation." :
        ProgramLowerThirdKey.IsVisible
            ? $"{ProgramLowerThirdKey.SourceName} keyed from program source"
            : "Lower-third key follows the active program source.";

    public string StudioLowerThirdButtonLabel =>
        FormatStudioLowerThirdActionLabel(ProgramLowerThirdKey.IsVisible);

    public string StudioLowerThirdCompactLabel =>
        FormatStudioLowerThirdActionLabel(ProgramLowerThirdKey.IsVisible);

    public string StudioLowerThirdCompactStatus =>
        LowerThirdPhaseSyncPending ? "Sync pending" :
        ProgramLowerThirdKey.IsVisible
            ? FormatLowerThirdPhaseLabel(ProgramLowerThirdKey.Phase)
            : ResolveProgramLowerThirdSource(ProgramSceneRoutes) is not null
                ? "Ready"
                : "No source";

    public string StudioLowerThirdSourceLabel =>
        LowerThirdPhaseSyncPending ? "Lower third sync pending; waiting for media core" :
        ProgramLowerThirdKey.IsVisible
            ? $"{ProgramLowerThirdKey.SourceName} - {ProgramLowerThirdKey.PhaseLabel}"
            : ResolveProgramLowerThirdSource(ProgramSceneRoutes) is { } source
                ? $"Ready: {source.SourceName}"
                : "Take a scene with a source first";

    public string StudioLowerThirdToolTip =>
        $"{StudioLowerThirdSourceLabel} - {LowerThirdTimingSummary}";

    public string NativeLowerThirdStatus =>
        _bridge.LastSnapshot?.OverlayState is { } overlay
            ? FormatNativeLowerThirdStatus(overlay)
            : "Native lower-third state waiting for media core.";

    public string LowerThirdTimingSummary =>
        $"{SelectedLowerThirdTimingPreset} · in {LowerThirdBuildInMs:0} ms / out {LowerThirdBuildOutMs:0} ms";

    public string LoudnessTargetLabel => "target -16 LUFS";

    public string LoudnessLevelLabel =>
        AudioObservationPolicy.MeterWarning(_bridge.LastSnapshot) is { } warning ? warning :
        _bridge.LastSnapshot?.AudioMixSession is { } audio
            ? audio.LimiterActive
                ? "limiting"
                : audio.LoudnessLufs <= -59
                    ? "awaiting audio"
                    : audio.LoudnessLufs < -18
                        ? "below target"
                        : audio.LoudnessLufs > -14
                            ? "above target"
                            : "on target"
            : "awaiting audio";

    // B2: real post-mastering true peak from the core's streaming detector
    // (masterMeter rides the audio snapshot; -120 = meter not primed yet).
    public string TruePeakLabel =>
        _bridge.LastSnapshot?.AudioMixSession.MasterMeter is { TruePeakDbfs: > -119.0 } meter
            ? $"{meter.TruePeakDbfs:0.0} dBTP"
            : "—";

    public string GainAdjustLabel => SelectedGainLabel;

    public string ClipTrimSummary => "No clip selected";

    public string ChapterSummary => "No chapters";

    public string SceneIntelligenceSummary =>
        ProductionStateHelper.BuildSceneIntelligenceSummary(RoomVideoParticipants, ProductionMode);

    public string RecommendedSceneName =>
        ProductionStateHelper.RecommendedSceneName(Scenes, MagicScene.Recommendation.RecommendedSceneId);

    public string RecommendedLayout =>
        ProductionStateHelper.RecommendedLayout(Scenes, MagicScene.Recommendation.RecommendedSceneId);

    public string RecommendedConfidence =>
        MagicScene.Recommendation.Confidence > 0 ? $"{MagicScene.Recommendation.Confidence}%" : "—";

    public string AutoSwitchLabel => ProductionMode == ProductionMode.SetAndForget ? "Auto" : "Manual";

    public string AutomationPolicySummary =>
        $"{(AutomationAutoTakeEnabled ? "Auto-take" : "Queue preview")} - " +
        MagicScene.TimingSummary;

    public string AutomationScenePolicySummary =>
        $"{(AutomationPreferScreenShare ? "Prefer screen share" : "Ignore screen share")} - " +
        $"panel eligible at {AutomationPanelParticipantThreshold:0}+ guests; talk history chooses the shot";

    public string AutomationOverlayPolicySummary =>
        $"{(AutomationLowerThirdsEnabled ? "Lower thirds on" : "Lower thirds off")} - " +
        "Captions controlled separately";

    public string AutomationTakeModeLabel => AutomationAutoTakeEnabled ? "Take to program" : "Queue on preview";

    public int CamerasOnCount => RoomVideoParticipants.Count;

    public string ScreenShareLabel => RoomParticipantsForInputs.Any(p => p.IsScreenSharing) ? "Active" : "Off";

    public string AutoProductionReason => MagicScene.Recommendation.Reason;

    public AudioMixState AudioMix => new()
    {
        Participants = _audioMixChannels,
        LoudnessLufs = _bridge.LastSnapshot?.AudioMixSession.LoudnessLufs ?? -16,
        LimiterEnabled = MasterLimiterEnabled,
        LimiterActive = _bridge.LastSnapshot?.AudioMixSession.LimiterActive ?? false,
        Summary = ProductionStateHelper.BuildAudioMixSummary(RoomVideoParticipants)
    };

    public string MasterLimiterModeLabel => MasterLimiterEnabled ? "Limiter enabled" : "Limiter bypassed";

    public string MasterLimiterActivityLabel =>
        !MasterLimiterEnabled ? "Bypassed" : AudioMix.LimiterActive ? "Reducing peaks" : "Standing by";

    public double MasteringTargetLufs => MasteringTargetIndex switch { 1 => -16.0, 2 => -23.0, _ => -14.0 };

    public string MasteringActivityLabel =>
        !MasteringEnabled
            ? "Bypassed"
            : $"Riding {_bridge.LastSnapshot?.AudioMixSession.MasteringRideDb ?? 0:+0.0;-0.0} dB toward {MasteringTargetLufs:0} LUFS";

    public string MasteringCompareSlot => _masteringCompareSlot;

    public bool IsMasteringCompareA => string.Equals(_masteringCompareSlot, "A", StringComparison.Ordinal);

    public bool IsMasteringCompareB => string.Equals(_masteringCompareSlot, "B", StringComparison.Ordinal);

    public string MasterLimiterSummary =>
        MasterLimiterEnabled
            ? "Master protection is armed; activity only lights when peaks reach the ceiling."
            : "Master protection is bypassed; no limiting is applied.";

    // ---- B2 rack meters: POST-mastering integrated LUFS + true peak --------
    // Scalar props notified per snapshot apply (RefreshAudioReadoutBindings) —
    // the sanctioned meter pattern (WorkspaceCompGrLevel); never a collection.

    public double MasteringMeterIntegratedLufs =>
        _bridge.LastSnapshot?.AudioMixSession.MasterMeter.IntegratedLufs ?? -120.0;

    public double MasteringMeterTruePeakDbfs =>
        _bridge.LastSnapshot?.AudioMixSession.MasterMeter.TruePeakDbfs ?? -120.0;

    public string MasteringMeterIntegratedLabel =>
        MasteringMeterIntegratedLufs > -119.0 ? $"{MasteringMeterIntegratedLufs:0.0} LUFS" : "—";

    public string MasteringMeterTruePeakLabel =>
        MasteringMeterTruePeakDbfs > -119.0 ? $"{MasteringMeterTruePeakDbfs:0.0} dBTP" : "—";

    public string MasteringMeterTargetLabel => $"target {MasteringTargetLufs:0} LUFS";

    public string MasteringMeterCeilingLabel => $"ceiling {MasteringCeilingDbfs:0.0} dBTP";

    // ---- B2 rack stage engagement (bright = the core is processing the stage,
    // dim = neutral/bypassed — the DspResponseCurve IsEngaged convention).
    // Each mirrors the exact neutral-value bypass conditions in
    // processMasteringChain (AudioMastering.h), so a dim stage IS a no-op.

    public bool MasteringStageInputEngaged => MasteringEnabled && MasteringInputGainDb != 0.0;

    public bool MasteringStageFilterEngaged =>
        MasteringEnabled && (MasteringHighPassHz > 0.0 || MasteringLowPassHz > 0.0);

    public bool MasteringStageToneEngaged =>
        MasteringEnabled &&
        (MasteringLowShelfDb != 0.0 || MasteringPresenceDb != 0.0 || MasteringHighShelfDb != 0.0);

    public bool MasteringStageRideEngaged => MasteringEnabled && MasteringMaxRideDb > 0.0;

    public bool MasteringStageGlueEngaged => MasteringEnabled && MasteringGlueAmount > 0.0;

    public bool MasteringStageWidthEngaged => MasteringEnabled && MasteringStereoWidth != 1.0;

    // The mastering true-peak ceiling always runs while MASTER IN is on (it is
    // the chain's safety stage) — honesty rule: brightness reflects processing.
    public bool MasteringStageCeilingEngaged => MasteringEnabled;

    private const double StageDimOpacity = 0.55;

    public double MasteringStageInputOpacity => MasteringStageInputEngaged ? 1.0 : StageDimOpacity;
    public double MasteringStageFilterOpacity => MasteringStageFilterEngaged ? 1.0 : StageDimOpacity;
    public double MasteringStageToneOpacity => MasteringStageToneEngaged ? 1.0 : StageDimOpacity;
    public double MasteringStageRideOpacity => MasteringStageRideEngaged ? 1.0 : StageDimOpacity;
    public double MasteringStageGlueOpacity => MasteringStageGlueEngaged ? 1.0 : StageDimOpacity;
    public double MasteringStageWidthOpacity => MasteringStageWidthEngaged ? 1.0 : StageDimOpacity;
    public double MasteringStageCeilingOpacity => MasteringStageCeilingEngaged ? 1.0 : StageDimOpacity;

    private void RefreshMasteringStageBindings()
    {
        OnPropertyChanged(nameof(MasteringStageInputEngaged));
        OnPropertyChanged(nameof(MasteringStageFilterEngaged));
        OnPropertyChanged(nameof(MasteringStageToneEngaged));
        OnPropertyChanged(nameof(MasteringStageRideEngaged));
        OnPropertyChanged(nameof(MasteringStageGlueEngaged));
        OnPropertyChanged(nameof(MasteringStageWidthEngaged));
        OnPropertyChanged(nameof(MasteringStageCeilingEngaged));
        OnPropertyChanged(nameof(MasteringStageInputOpacity));
        OnPropertyChanged(nameof(MasteringStageFilterOpacity));
        OnPropertyChanged(nameof(MasteringStageToneOpacity));
        OnPropertyChanged(nameof(MasteringStageRideOpacity));
        OnPropertyChanged(nameof(MasteringStageGlueOpacity));
        OnPropertyChanged(nameof(MasteringStageWidthOpacity));
        OnPropertyChanged(nameof(MasteringStageCeilingOpacity));
        OnPropertyChanged(nameof(MasteringTargetLufs));
        OnPropertyChanged(nameof(MasteringMeterTargetLabel));
        OnPropertyChanged(nameof(MasteringMeterCeilingLabel));
    }

    public string SelectedAudioMonitorDeviceName =>
        AudioRenderDevices.FirstOrDefault(device =>
            string.Equals(device.Id, SelectedAudioMonitorDeviceId, StringComparison.Ordinal))?.Name ??
        "No monitor output selected";

    private string SelectedAudioMonitorNativeDeviceId =>
        AudioRenderDevices.FirstOrDefault(device =>
            string.Equals(device.Id, SelectedAudioMonitorDeviceId, StringComparison.Ordinal))?.NativeDeviceId ??
        string.Empty;

    public string AudioMonitorVolumeLabel => $"{AudioMonitorVolume * 100:0}%";

    public string AudioMonitorStatus =>
        !string.IsNullOrWhiteSpace(_audioMonitorControlNotice)
            ? _audioMonitorControlNotice
            : AudioMonitoringEnabled
            ? $"Monitor target - {SelectedAudioMonitorDeviceName}"
            : "Monitor muted";

    public string AudioMonitorEngineStatus =>
        _bridge.LastSnapshot is { } snapshot
            ? FormatAudioMonitorEngineStatus(snapshot.AudioMixSession, snapshot.CaptureAudioSources)
            : "Waiting for media engine audio telemetry.";

    public string AudioProofSummary =>
        _bridge.LastSnapshot is { } snapshot
            ? FormatAudioProofSummary(
                snapshot.AudioMixSession,
                snapshot.CaptureAudioSources,
                snapshot.OutputSenderSession,
                snapshot.Recording)
            : "Audio proof waiting for media core.";

    public string AudioValidationSummary =>
        _bridge.LastSnapshot is { } snapshot
            ? AudioValidationChecklistBuilder.SummarizeAcceptance(
                snapshot.AudioMixSession,
                snapshot.CaptureAudioSources,
                snapshot.OutputSenderSession,
                snapshot.Recording)
            : "Audio validation waiting for media core.";

    public string AudioValidationChecklist =>
        _bridge.LastSnapshot is { } snapshot
            ? AudioValidationChecklistBuilder.Format(
                snapshot.AudioMixSession,
                snapshot.CaptureAudioSources,
                snapshot.OutputSenderSession,
                snapshot.Recording)
            : "CAPTURE idle | PGM wait PCM | MON off | STREAM idle | RECORD idle";

    public string AudioValidationFirstIssue =>
        _bridge.LastSnapshot is { } snapshot
            ? AudioValidationChecklistBuilder.FindFirstBlockingStage(
                snapshot.AudioMixSession,
                snapshot.CaptureAudioSources,
                snapshot.OutputSenderSession,
                snapshot.Recording)
            : "First audio block: waiting for media core.";

    public string AudioFullChainValidationSummary =>
        _bridge.LastSnapshot is { } snapshot
            ? AudioValidationChecklistBuilder.SummarizeFullChain(
                snapshot.AudioMixSession,
                snapshot.CaptureAudioSources,
                snapshot.OutputSenderSession,
                snapshot.Recording)
            : "Full audio chain incomplete: media core not yet proven.";

    public string AudioMeterSourceSummary =>
        _bridge.LastSnapshot is { } snapshot
            ? BuildAudioMeterSourceSummary(snapshot.AudioMixSession, snapshot.CaptureAudioSources)
            : "Meters show media-core program/master bus telemetry when the engine is running.";

    public string CaptureAudioSignalSummary =>
        _bridge.LastSnapshot?.CaptureAudioSources is { SourceCount: > 0 } capture
            ? BuildCaptureAudioSignalSummary(capture)
            : _bridge.LastSnapshot?.CaptureAudioSources is { } idle
                ? idle.Summary
                : "Capture audio telemetry waiting for media core.";

    public string AudioBusTapSummary =>
        _bridge.LastSnapshot?.AudioRoutingMatrix is { } matrix
            ? BuildAudioBusTapSummary(matrix)
            : "Audio bus tap telemetry waiting for media core.";

    public string CaptureAudioSourceSummary =>
        _bridge.LastSnapshot?.CaptureAudioSources is { Sources.Count: > 0 } capture
            ? string.Join(" | ", capture.Sources.Take(3).Select(FormatCaptureAudioSourceStatus))
            : "No paired local/capture audio sources reported by native core.";

    public string NativeCoreRuntimeStatus =>
        FormatNativeCoreRuntimeStatus(MediaCorePaths.ResolveNativeCoreExecutable(), _bridge.Profile);

    public string NativeAudioRuntimeStatus =>
        FormatNativeAudioRuntimeStatus(_bridge.Profile);

    public string StudioMonitorSummary =>
        _bridge.LastSnapshot is { } snapshot
            ? FormatStudioMonitorSummary(
                snapshot.AudioMixSession,
                snapshot.CaptureAudioSources,
                AudioMonitoringEnabled,
                SelectedAudioMonitorDeviceName)
            : "Monitor waiting for media engine";

    public string SelectedLocalAudioCaptureDeviceName =>
        AudioCaptureDevices.FirstOrDefault(device =>
            string.Equals(device.Id, SelectedLocalAudioCaptureDeviceId, StringComparison.Ordinal))?.DisplayLabel ??
        "No local audio input selected";

    public string LocalAudioSourceStatus =>
        LocalAudioSourceEnabled
            ? ResolveLocalAudioSourceStatus()
            : "Local machine audio source disabled";

    public string LocalAudioOperatorStatus =>
        LocalAudioSourceEnabled
            ? ResolveLocalAudioOperatorStatus()
            : "Local audio source off";

    public string LocalAudioSourceRecommendation =>
        LocalAudioSourceEnabled
            ? FormatLocalAudioSourceRecommendation(
                SelectedLocalAudioCaptureDeviceId,
                SelectedLocalAudioCaptureDeviceName,
                AudioCaptureDevices,
                _bridge.LastSnapshot?.CaptureAudioSources)
            : "Enable Source to capture local machine audio.";

    public string FfmpegRuntimeStatus
    {
        get
        {
            var executable = StudioStreamOutputValidation.ResolveFfmpegExecutable(FfmpegBinDirectory);
            if (!string.IsNullOrWhiteSpace(executable))
            {
                return $"FFmpeg runtime found: {executable}";
            }

            if (!Directory.Exists(FfmpegBinDirectory))
            {
                return string.IsNullOrWhiteSpace(FfmpegBinDirectory)
                    ? "FFmpeg not configured. RTMP/RTMPS needs ffmpeg.exe in the app folder, PATH, or a selected bin folder."
                    : "FFmpeg folder not found. Choose the bin folder that contains ffmpeg.exe.";
            }

            return "Folder must contain ffmpeg.exe. Choose the FFmpeg bin folder, not the install root.";
        }
    }

    public string FfmpegOperatorStatus =>
        StudioStreamOutputValidation.ResolveFfmpegExecutable(FfmpegBinDirectory) is not null
            ? "Streaming encoder ready."
            : "Streaming encoder not found. Choose the folder containing ffmpeg.exe.";

    /// <summary>The app's Studio, with the licence decided at launch (platform phase 2, Task 9; App.OnLaunched).</summary>
    public StudioViewModel(CoreVideoPro.Licensing.LaunchLicence licence) : this(StudioStartupBootstrap.Create(CreateProductionOutputPreferencesStore(), licence))
    {
    }

    internal StudioViewModel(StudioStartupBootstrap startup)
    {
        _startupBootstrap = startup;
        _bridge = startup.Bridge;
        _captureBridge = new CaptureBridgeLifecycle(_captureFrameReader,
            mapping => _bridge.RegisterCaptureShmAsync(mapping.DeviceId, mapping.ShmName, mapping.Width, mapping.Height),
            id => _bridge.UnregisterCaptureShmAsync(id));
        _captureFrameReader.ReaderLost += OnCaptureBridgeReaderLost;
        InitializeGuestAvSync();
        _outputPreferencesStore = startup.Store;
        Hls.PropertyChanged += (_, change) =>
        {
            if (change.PropertyName is nameof(HlsOutputSettingsViewModel.Enabled) or
                nameof(HlsOutputSettingsViewModel.PlaylistUrl)) OnStreamOutputOptionChanged();
        };
        _startupProgramBufferFrames = _programBufferFrames = startup.ProgramBufferFrames;
        ExternalUriLauncher.BindDispatcher(Microsoft.UI.Dispatching.DispatcherQueue.GetForCurrentThread());
        AudioRoutingMatrix.RouteChanged += OnAudioRoutingMatrixChanged;
        AudioRoutingMatrix.BusOutputsChanged += () => _ = TrySyncMediaCoreAsync();
        AudioRoutingMatrix.ReturnsChanged += OnAudioReturnsChanged;
        WireAudioReturnOutputs();
        VideoRoutingMatrix.RouteChanged += OnVideoRoutingMatrixChanged;
        SrtIngestSources.CollectionChanged += OnSrtIngestSourcesChanged;
        foreach (var source in SrtIngestSources)
        {
            source.PropertyChanged += OnSrtIngestSourcePropertyChanged;
        }

        _currentRoomId = "main";
        _currentRoomName = "Main room";

        _scenes = new ObservableCollection<Scene>(ProductionCatalog.Scenes);
        RoomVideoParticipants = [];
        CurrentRoomLabel = "No meeting";
        _multiviewTiles = _surfaces.BuildMultiviewTiles(RoomVideoParticipants);
        // PR3 strangler: the ShowInputs roster/projection/auto-assign/ISO cluster is owned by
        // ShowInputsCoordinator. Construct it (with `this` as its IShowInputsHost) BEFORE the first
        // roster load/projection so the same-named forwarders route through it.
        _showInputsCoordinator = new global::CoreVideoPro.WinUI.ViewModels.ShowInputs.ShowInputsCoordinator(
            _bridge, startup.StartInteractiveServices ? CreateShowInputRosterStore() : new InMemoryShowInputRosterStore(), this,
            id => _captureBridge.StopAsync(id, BridgeCaptureStopReason.OperatorDisconnect));
        _rtmpIngestCoordinator = new global::CoreVideoPro.WinUI.ViewModels.ShowInputs.RtmpIngestSourcesCoordinator(startup.StartInteractiveServices ? CreateRtmpIngestSourceStore() : new InMemoryRtmpIngestSourceStore());
        _rtmpIngestCoordinator.Changed += OnRtmpIngestSourcesChanged;
        LoadShowInputRoster();
        InitializeShowInputEditors();
        RefreshMultiviewGridTiles();
        RefreshParticipantListItems();
        RefreshSceneItems();
        RefreshAudioParticipantRows();

        _zoomOAuth = new ZoomOAuthService(
            // S4 secrets-at-rest: DPAPI (CurrentUser) encrypt/decrypt delegates.
            // Legacy plaintext token files pass through decrypt unchanged and the
            // store re-saves them encrypted on first load.
            new FileZoomTokenStore(
                FileZoomTokenStore.DefaultTokenStorePath(),
                encrypt: DpapiSecretProtector.Protect,
                decrypt: DpapiSecretProtector.Unprotect),
            openUrl: ExternalUriLauncher.OpenAsync);
        _zoomOAuthCoordinator = new ZoomOAuthAppCoordinator(
            _zoomOAuth,
            Microsoft.UI.Dispatching.DispatcherQueue.GetForCurrentThread());
        // #1538 phase 2: the Zoom feed's own account, attached before the coordinator drains a launch callback.
        InitializeZoomFeed(_zoomOAuthCoordinator, startup.StartInteractiveServices);
        if (startup.StartInteractiveServices && Environment.ProcessPath is { } exePath)
        {
            if (_zoomOAuthCoordinator.TryRegisterProtocolHandler(exePath, out var protocolError))
            {
                LaunchLog.Write($"oauth: registered callback protocols for {Path.GetFileName(exePath)}");
            }
            else
            {
                LaunchLog.Write($"oauth: callback protocol registration failed: {protocolError}");
            }
        }
        if (startup.StartInteractiveServices) _zoomOAuthCoordinator.Initialize();

        Settings = new SettingsViewModel(
            _bridge,
            () => ZoomCaptureSubscribed,
            _zoomOAuth,
            drainOAuthCallback: () => _zoomOAuthCoordinator.TryDrainPendingCallback(),
            // These callbacks update data-bound VM state and may be invoked by the
            // SettingsViewModel from a background thread; updating a bound property
            // off the UI thread crashes WinUI (RPC_E_WRONG_THREAD / 0xc000027b).
            onMeetingPresenceChanged: () => RunOnUiThread(() =>
            {
                OnPropertyChanged(nameof(CanToggleCapture));
                OnPropertyChanged(nameof(CanToggleRecording));
                OnPropertyChanged(nameof(CaptureEngineHint));
                NotifyShowReadinessChanged();
                ToggleEngineCommand.NotifyCanExecuteChanged();
                ToggleRecordingCommand.NotifyCanExecuteChanged();
            }),
            onBeforeLeaveMeeting: () =>
            {
                RunOnUiThread(() =>
                {
                    if (ZoomCaptureSubscribed)
                    {
                        UnsubscribeZoomCapture("Engine off — leaving meeting");
                    }
                });

                return Task.CompletedTask;
            },
            zoomStatusChanged: status => RunOnUiThread(() => ZoomStatus = status),
            onMeetingJoined: (tier, fps) => RunOnUiThread(() => OnZoomCameraMeetingJoined(tier, fps)),
            cameraMaxResolutionTier: () => ZoomCameraResolutionPreference.ToSdkTier(ZoomCameraMaxResolution),
            cameraMaxFps: () => ZoomCameraMaxFps);
        InitializeZoomCameraResolution();
        Settings.ConfigureOutputDestinations(BuildSupportBundleOutputDestinations);
        _zoomOAuthCoordinator.SetStatusChangedHandler(message =>
        {
            Settings.OauthStatusMessage = message;
            _ = Settings.RefreshOAuthStatusAsync();
        });
        if(startup.StartInteractiveServices)_zoomOAuthCoordinator.TryDrainPendingCallback();
        Transport = new TransportViewModel();
        _transportCoordinator = new global::CoreVideoPro.WinUI.ViewModels.Transport.TransportCoordinator(_bridge, this, this);
        Overlays = new OverlaysViewModel(this);
        MagicScene = new global::CoreVideoPro.WinUI.ViewModels.MagicScene.MagicSceneCoordinator(this);
        MagicScene.PropertyChanged += OnMagicScenePropertyChanged;
        BackUpBeforeTheFirst130Launch(); // programme final review I2: before anything can migrate or write a 1.3-only row
        LoadProductionOutputPreferences();
        InitializeGraphicsCatalog();
        _ = MigrateLegacyOverlaysAsync();
        InitializeSceneRoutes();
        RefreshPreviewRoutingState();
        RefreshMediaBin();
        RefreshProductionReadouts();
        RefreshTransportState();

        _bridge.HealthChanged += OnBridgeHealthChanged;
        _bridge.RecoveryCompleted += OnBridgeRecoveryCompleted;
        _bridge.StatusChanged += OnBridgeStatusChanged;
        _bridge.ProfileChanged += OnBridgeProfileChanged;
        _cpuPreviewDemand = new(_bridge);
        _snapshotDelivery = new(action => _dispatcher.TryEnqueue(() =>
            UiDispatch.Run(_dispatcher, action, "ApplySnapshotChanged")), ApplySnapshotChanged);
        _bridge.SnapshotChanged += OnSnapshotChanged;
        InitializePanelistTally();
        InitializeComms();
        _bridge.ZoomVideoFrameReceived += OnZoomVideoFrameReceived;
        _bridge.ProgramFramePreviewReceived += OnProgramFramePreviewReceived;
        _bridge.ProgramSharedTextureReceived += OnProgramSharedTextureReceived;
        _bridge.PreviewSharedTextureReceived += OnPreviewSharedTextureReceived;
        _bridge.ParticipantSharedTextureReceived += OnParticipantSharedTextureReceived;
        _bridge.MultiviewSharedTextureReceived += OnMultiviewSharedTextureReceived;
        InitializeMonitorPflUpkeep();
        CaptureDeviceFrameRouter.FrameReceived += OnCaptureDeviceFrameReceived;
        _surfaces.SurfacesChanged += OnSurfacesChanged;

        MediaBinGuidance = MediaBinClassifier.BuildEmptyGuidanceMessage();
        if(startup.StartInteractiveServices)
        {
        _captureDiscovery.StartWatching(() => _ = RefreshCaptureDevicesAsync());
        _audioCaptureDiscovery.StartWatching(() => _ = RefreshAudioCaptureDevicesAsync());
        _audioRenderDiscovery.StartWatching(() =>
        {
            _ = RefreshAudioRenderDevicesAsync();
            _ = RefreshAudioCaptureDevicesAsync();
        });
        _ = RefreshCaptureDevicesAsync();
        _ = RefreshAudioCaptureDevicesAsync();
        _ = RefreshAudioRenderDevicesAsync();
        GraphicsFeeds.Start();
        _ = StartMediaCoreOnLaunchAsync();
        }
    }

    private readonly ObservableCollection<Scene> _scenes;

    public IReadOnlyList<Scene> Scenes => _scenes;

    public IReadOnlyList<SceneDisplayItem> SceneItems { get; private set; } = [];

    public IReadOnlyList<RouteSelectOption> GalleryTileAspectOptions { get; } =
    [
        new() { Value = "16:9", Label = "16:9" },
        new() { Value = "4:3", Label = "4:3" },
        new() { Value = "5:4", Label = "5:4" },
        new() { Value = "1:1", Label = "Square" },
        new() { Value = "3:4", Label = "Portrait 3:4" },
        new() { Value = "9:16", Label = "Portrait 9:16" },
        new() { Value = "custom", Label = "Custom" }
    ];

    public IReadOnlyList<RouteSelectOption> GalleryBorderShapeOptions { get; } =
    [
        new() { Value = "square", Label = "Square" },
        new() { Value = "rounded", Label = "Rounded" }
    ];

    public bool IsPreviewDynamicGallery => PreviewScene.DynamicGallery is not null;
    public double GalleryMaxTiles { get => PreviewScene.DynamicGallery?.MaxTiles ?? 16; set => UpdateGallery(s => s.MaxTiles = (int)Math.Clamp(Math.Round(value), 1, 64)); }
    public string GalleryTileAspect { get => PreviewScene.DynamicGallery?.TileAspect ?? "16:9"; set => UpdateGallery(s => s.TileAspect = DynamicGalleryLayoutService.NormalizeAspectPreset(value)); }
    public double GalleryCustomAspectRatio { get => PreviewScene.DynamicGallery?.CustomAspectRatio ?? 16.0 / 9.0; set => UpdateGallery(s => s.CustomAspectRatio = Math.Clamp(value, 0.25, 4)); }
    public double GalleryGutterPercent { get => PreviewScene.DynamicGallery?.GutterPercent ?? 0.741; set => UpdateGallery(s => s.GutterPercent = Math.Clamp(value, 0, 10)); }
    public double GalleryMarginPercent { get => PreviewScene.DynamicGallery?.MarginPercent ?? 0.741; set => UpdateGallery(s => s.MarginPercent = Math.Clamp(value, 0, 20)); }
    public string GalleryBorderShape { get => PreviewScene.DynamicGallery?.BorderShape ?? "square"; set => UpdateGallery(s => s.BorderShape = value == "rounded" ? "rounded" : "square"); }
    public string GalleryBorderColor { get => PreviewScene.DynamicGallery?.BorderColor ?? "#000000"; set => UpdateGallery(s => s.BorderColor = SceneRoutingService.NormalizeBorderColor(value)); }
    public double GalleryBorderThickness { get => PreviewScene.DynamicGallery?.BorderThickness ?? 0; set => UpdateGallery(s => s.BorderThickness = Math.Clamp(value, 0, 32)); }
    public string GalleryGlowColor { get => PreviewScene.DynamicGallery?.GlowColor ?? "#FFFFFF"; set => UpdateGallery(s => s.GlowColor = SceneRoutingService.NormalizeBorderColor(value)); }
    public double GalleryGlowSize { get => PreviewScene.DynamicGallery?.GlowSize ?? 0; set => UpdateGallery(s => s.GlowSize = Math.Clamp(value, 0, 64)); }
    public double GalleryGlowIntensity { get => PreviewScene.DynamicGallery?.GlowIntensity ?? 100; set => UpdateGallery(s => s.GlowIntensity = Math.Clamp(value, 0, 100)); }
    public double GalleryGlowSoftness { get => PreviewScene.DynamicGallery?.GlowSoftness ?? 0; set => UpdateGallery(s => s.GlowSoftness = Math.Clamp(value, 0, 100)); }
    public bool GalleryAnimateLayout { get => PreviewScene.DynamicGallery?.AnimateLayout ?? false; set => UpdateGallery(s => s.AnimateLayout = value); }
    public double GalleryAnimationDurationMs { get => PreviewScene.DynamicGallery?.AnimationDurationMs ?? 350; set => UpdateGallery(s => s.AnimationDurationMs = (int)Math.Clamp(Math.Round(value), 100, 2000)); }
    // #1073: per-tile name line, the Tiles option "Name each tile". Same
    // UpdateGallery path as every other wall option (persisted with the scene,
    // re-sent to the core on the next sync as style.nameEachTile).
    /// <summary>P4 ruling 10: "the Preview scene is in the Tile names row's Only ties". Setting it adds or removes that tie (never <c>NameEachTile</c>).</summary>
    public bool GalleryNameEachTile
    {
        get => _graphicsPlayout is not null && PreviewScene.DynamicGallery is not null && TileNamesSceneMigration.Tied(_graphicsPlayout.Playlist, PreviewSceneId);
        set { if (value == GalleryNameEachTile) return; _ = SetTilesNamesFromUiAsync(value); }
    }

    /// <summary>Solo names (2026-11-30): "Name people on screen" for the Preview scene, Tiles or solo (<c>previewTilesNamesOn</c>).</summary>
    internal bool PreviewNamesOn => _graphicsPlayout is not null && TileNamesSceneMigration.Tied(_graphicsPlayout.Playlist, PreviewSceneId);

    public IReadOnlyList<Participant> RoomVideoParticipants { get; private set; }

    // All in-room participants (incl. video-off) for the Sources/Inputs picker.
    public IReadOnlyList<Participant> RoomParticipantsForInputs { get; private set; } = [];

    public IReadOnlyList<Participant> SceneParticipants => RoomVideoParticipants;

    // Mirrors PreviewScene's fallback chain below. This was a bare
    // Scenes.First(predicate), which throws InvalidOperationException the moment
    // ActiveSceneId names a scene that is not in the list — the same failure
    // shape that put "Sequence contains no matching element" in launch.log on
    // 2026-08-15. PreviewScene was hardened against it; this was not, and it is
    // a property read from XAML, so the throw surfaces as an unhandled crash on
    // a binding thread. The final Scenes.First() keeps the non-null contract.
    public Scene ProgramScene =>
        Scenes.FirstOrDefault(s => string.Equals(s.Id, ActiveSceneId, StringComparison.Ordinal)) ??
        Scenes.FirstOrDefault(s => string.Equals(s.Id, PreviewSceneId, StringComparison.Ordinal)) ??
        Scenes.First();

    public Scene PreviewScene => WorkspacePreviewScene;

    private Scene StoredPreviewScene =>
        Scenes.FirstOrDefault(s => string.Equals(s.Id, PreviewSceneId, StringComparison.Ordinal)) ??
        Scenes.FirstOrDefault(s => string.Equals(s.Id, _lastValidPreviewSceneId, StringComparison.Ordinal)) ??
        Scenes.FirstOrDefault(s => string.Equals(s.Id, ActiveSceneId, StringComparison.Ordinal)) ??
        Scenes.First();

    [ObservableProperty]
    private string _currentRoomLabel;

    // Match the established OBS plugin language; the pill's colour + dot show on/off.
    public string EngineRunningLabel => "Engine";

    public bool CanToggleCapture => Settings.IsInMeeting;

    // #1009: Program recording is a local output; it does not need a Zoom meeting or an
    // active capture subscription. See RecordingControlPolicy.
    public bool CanToggleRecording => RecordingControlPolicy.CanToggle(_transportCoordinator.RecordingToggleInFlight, _outputsClosing);

    public string CaptureEngineHint => CanToggleCapture
        ? "Turn the CoreVideo engine on or off for this Zoom meeting."
        : "Join a Zoom meeting before turning the engine on.";

    public string RecordingLabel => Recording ? "Recording" : RecordingRequested ? "Preparing…" : "Record";

    public string StreamingLabel => Streaming ? "Streaming" : StreamingRequested ? "Starting…" : "Stream";

    public IReadOnlyList<string> StreamRtmpProtocolOptions { get; } = ["rtmps", "rtmp"];

    public IReadOnlyList<RouteSelectOption> StreamPlatformProfileOptions { get; } =
        StreamingProfileCatalog.Profiles
            .Select(profile => new RouteSelectOption { Value = profile.Id, Label = profile.Label })
            .ToList();

    public IReadOnlyList<RouteSelectOption> StreamRateControlOptions { get; } =
    [
        new() { Value = "cbr", Label = "CBR (constant bitrate)" },
        new() { Value = "vbr", Label = "VBR (variable bitrate)" }
    ];

    public IReadOnlyList<RouteSelectOption> StreamH264ProfileOptions { get; } =
    [
        new() { Value = "auto", Label = "Auto" },
        new() { Value = "baseline", Label = "Baseline" },
        new() { Value = "main", Label = "Main" },
        new() { Value = "high", Label = "High" }
    ];

    public IReadOnlyList<string> StreamSrtModeOptions { get; } = ["caller", "listener", "rendezvous"];

    public IReadOnlyList<string> StreamSrtKeyLengthOptions { get; } = ["0", "16", "24", "32"];

    public IReadOnlyList<string> SrtIngestModeOptions { get; } = ["listener", "caller", "rendezvous"];

    public string SrtIngestSummary =>
        SrtIngestSources.Count == 1
            ? SrtIngestSources[0].Summary
            : $"{SrtIngestSources.Count}/{MaxSrtIngestSources} SRT sources configured";

    public string SrtIngestCountSummary =>
        $"{SrtIngestSources.Count} of {MaxSrtIngestSources} SRT sources";

    public bool CanAddSrtIngestSource => SrtIngestSources.Count < MaxSrtIngestSources;

    public string SrtIngestRuntimeSummary =>
        "Configured SRT sources are available in Show inputs and Routing.";

    public IReadOnlyList<RouteSelectOption> OutputResolutionOptions { get; } =
    [
        new() { Value = "1280x720", Label = "1280x720 (720p)" },
        new() { Value = "1920x1080", Label = "1920x1080 (1080p)" },
        new() { Value = "2560x1440", Label = "2560x1440 (1440p)" },
        new() { Value = "3840x2160", Label = "3840x2160 (4K)" }
    ];

    public IReadOnlyList<RouteSelectOption> OutputFpsOptions => OutputFpsChoices;

    internal static IReadOnlyList<RouteSelectOption> OutputFpsChoices { get; } =
    [
        new() { Value = "24", Label = "24 fps" },
        new() { Value = "30", Label = "30 fps" },
        new() { Value = "60", Label = "60 fps" }
    ];

    // #1310: Program runs on a 60 Hz clock, so a 50 fps output took five of every
    // six pictures (uneven motion, not a 50 Hz output). 50 is not offered until a
    // real 50 Hz Program clock exists (the Mac's ruling, 2026-12-03); a saved or
    // requested 50 becomes 60, the rate those outputs actually ran at.
    internal static int NormalizeOutputFps(int fps) => fps == 50 ? 60 : fps;

    internal static string? NormalizeOutputFps(string? fps) =>
        int.TryParse(fps, out var value) && value == 50 ? "60" : fps;

    public IReadOnlyList<RouteSelectOption> VideoCodecOptions { get; } =
    [
        new() { Value = "h264", Label = "H.264 / AVC" },
        new() { Value = "h265", Label = "H.265 / HEVC" },
        new() { Value = "av1", Label = "AV1" }
    ];

    public IReadOnlyList<RouteSelectOption> StreamEncoderModeOptions { get; } =
    [
        new() { Value = "auto", Label = "Auto" },
        new() { Value = "nvenc", Label = "NVIDIA NVENC" },
        new() { Value = "qsv", Label = "Intel QuickSync" },
        new() { Value = "amf", Label = "AMD AMF" },
        new() { Value = "cpu", Label = "CPU / software" }
    ];

    public IReadOnlyList<RouteSelectOption> RecordingFormatOptions { get; } =
    [
        new() { Value = "mp4", Label = "MP4" },
        new() { Value = "mov", Label = "QuickTime MOV" },
        new() { Value = "mkv", Label = "Matroska MKV" }
    ];

    public IReadOnlyList<RouteSelectOption> RecordingQualityOptions { get; } =
    [
        new() { Value = "high", Label = "High" },
        new() { Value = "standard", Label = "Standard" },
        new() { Value = "archive", Label = "Archive" }
    ];

    public IReadOnlyList<RouteSelectOption> MultiviewLayoutOptions { get; } =
    [
        new() { Value = "grid", Label = "Grid" },
        new() { Value = "pgmPvwTop", Label = "Program/Preview + row" },
        new() { Value = "pgmPvwLarge", Label = "Program/Preview + grid" },
        new() { Value = "pgmPvwSide", Label = "Program/Preview + side strip" }
    ];

    // #1612: the canvas Program is RUNNING at (the composed frame), never the saved setting. A change applies live, so the
    // two agree within a frame or two; this line never shows a size that is not running.
    private string _canvasProfileSummary = "Not running";
    public string CanvasProfileSummary => _canvasProfileSummary;

    private void ApplyRunningCanvasSnapshot(NativeMediaCoreStateSnapshot? snapshot)
    {
        var next = TransportStatusFormatter.RunningCanvasSummary(snapshot);
        if (next != _canvasProfileSummary)
        {
            _canvasProfileSummary = next;
            OnPropertyChanged(nameof(CanvasProfileSummary));
        }
        // #1612 (review of #1615): the running stream's encode path, e.g. "CPU · H.264 · 1080p source · 3840x2160".
        var encode = snapshot is null ? "" : StudioOutputTelemetry.StreamEncodeStatus(snapshot.OutputSenderSession.Senders);
        if (encode == _streamEncodeStatus) return;
        _streamEncodeStatus = encode;
        OnPropertyChanged(nameof(StreamEncodeStatus));
        OnPropertyChanged(nameof(StreamEncodeStatusVisibility));
    }

    /// <summary>
    /// Control API <c>output.canvas.set</c> (#1612): the same live change as the Settings canvas picker. Refused (with the reason)
    /// for a size the picker does not offer on this machine.
    /// </summary>
    internal string? SetCanvasFromControl(string? resolution)
    {
        var wanted = resolution?.Trim();
        if (string.IsNullOrEmpty(wanted)) return "Canvas size missing.";
        if (!CanvasResolutionOptions.Any(option => string.Equals(option.Value, wanted, StringComparison.Ordinal)))
            return $"Canvas size {wanted} is not offered on this machine.";
        CanvasResolution = wanted;
        return null;
    }

    private string _streamEncodeStatus = "";
    public string StreamEncodeStatus => _streamEncodeStatus;
    public Visibility StreamEncodeStatusVisibility => _streamEncodeStatus.Length > 0 ? Visibility.Visible : Visibility.Collapsed;

    public string StreamRenderProfileSummary =>
        $"{StreamRenderResolution} - {NormalizeFpsText(StreamRenderFps)} fps - {FormatVideoCodec(StreamVideoCodec)} - {NormalizeStreamTargetBitrateMbps(StreamTargetBitrateMbps):0.0} Mbps - {FormatStreamEncoderMode(StreamEncoderMode)}";

    public string StreamPlatformProfileSummary =>
        StreamingProfileCatalog.Find(StreamPlatformProfileId).Summary;

    public string StreamBitrateSummary =>
        FormatStreamBitrateSummary(StreamTargetBitrateMbps);

    public string CompactStreamOutputLabel =>
        FormatTransportStreamConfigLabel(StreamTargetBitrateMbps);

    public string RecordingBitrateSummary =>
        FormatStreamBitrateSummary(RecordingTargetBitrateMbps);

    public string CompactRecordingOutputLabel =>
        FormatTransportRecordingConfigLabel(RecordingFormat, RecordingTargetBitrateMbps);

    public string RecordingRenderProfileSummary =>
        $"{RecordingRenderResolution} - {NormalizeFpsText(RecordingRenderFps)} fps - {FormatVideoCodec(RecordingVideoCodec)} - {NormalizeOutputTargetBitrateMbps(RecordingTargetBitrateMbps):0.0} Mbps";

    public string StreamDestinationSummary
    {
        get
        {
            var destinations = BuildSelectedStreamDestinations();
            return destinations.Count == 0
                ? "No stream destinations selected"
                : string.Join(" + ", destinations.Select(destination => destination.ToUpperInvariant()));
        }
    }

    public string StreamConfigurationSummary
    {
        get
        {
            var configured = BuildConfiguredStreamDestinationLabels();
            return configured.Count == 0
                ? $"No stream destinations configured - {StreamRenderProfileSummary}"
                : $"{string.Join(" + ", configured)} - {StreamRenderProfileSummary}";
        }
    }

    public string StreamRtmpSummary =>
        StreamRtmpEnabled
            ? ValidateRtmpSettings() is null
                ? $"{StudioStreamOutputValidation.NormalizeRtmpProtocol(StreamRtmpProtocol).ToUpperInvariant()} ready - {StudioStreamOutputValidation.BuildRtmpUrl(StreamRtmpProtocol, StreamRtmpServerUrl)}"
                : "RTMP/RTMPS needs matching protocol, server URL, and stream key"
            : "RTMP disabled";

    public string StreamNdiSummary =>
        NdiOutputEnabled
            ? _bridge.Profile is not null && !HasNativeOutputCapability(_bridge.Profile, "ndi-output")
                ? "NDI unavailable in this native core build"
                : IsNdiConfigured()
                ? $"NDI ready - {NormalizeOutputText(StreamNdiProgramName, string.Empty)}" + StreamNdiGraphicsKeySuffix
                : "NDI needs a program name"
            : "NDI disabled";

    private string StreamNdiGraphicsKeySuffix =>
        !StreamNdiGraphicsKeyEnabled
            ? string.Empty
            : StudioStreamOutputValidation.NdiGraphicsKeyRefusal(true, CoreHasNdiGraphicsKey(), StreamNdiProgramName, StreamNdiGraphicsName) is { } refusal
                ? $" (graphics key not sent: {refusal})"
                : $" + graphics key - {StudioStreamOutputValidation.ResolveNdiGraphicsKeyName(StreamNdiProgramName, StreamNdiGraphicsName)}";

    /// <summary>Null until the core's profile is known (the core's own sender then reports).</summary>
    private bool? CoreHasNdiGraphicsKey() =>
        _bridge.Profile is null ? null : HasNativeOutputCapability(_bridge.Profile, "ndi-graphics-output");

    private bool IncludeNdiGraphicsKeyDestination() =>
        StudioStreamOutputValidation.IncludeNdiGraphicsKeyDestination(
            NdiOutputEnabled, StreamNdiGraphicsKeyEnabled, CoreHasNdiGraphicsKey(), StreamNdiProgramName, StreamNdiGraphicsName);

    /// <summary>Control action: one validated edit, one save, one output sync.</summary>
    internal ControlInvokeResult SetNdiGraphicsKey(bool on, string? name) =>
        NdiGraphicsKeyControl.Set(on, name, NdiOutputEnabled, CoreHasNdiGraphicsKey(), StreamNdiProgramName,
            StreamNdiGraphicsName, (nextOn, nextName) =>
            {
                _applyingStreamDestination = true;
                try
                {
                    if (nextName is not null) StreamNdiGraphicsName = nextName;
                    StreamNdiGraphicsKeyEnabled = nextOn;
                }
                finally
                {
                    _applyingStreamDestination = false;
                }
                OnNdiOutputOptionChanged();
            });

    private string? ValidateNdiOutput() =>
        StudioStreamOutputValidation.ValidateNdiOutput(
            StreamNdiProgramName,
            StreamNdiGraphicsName,
            StreamNdiGraphicsKeyEnabled,
            _bridge.Profile is null ? null : HasNativeOutputCapability(_bridge.Profile, "ndi-output"),
            CoreHasNdiGraphicsKey());

    /// <summary>The NDI toggle (UI and control API). Validates first: a refusal returns the reason
    /// and changes nothing but <see cref="NdiOutputStatusReason"/>. Otherwise sets
    /// <see cref="NdiOutputEnabled"/>, which saves and runs one output sync. Never touches Stream
    /// or Record.</summary>
    internal string? SetNdiOutput(bool on)
    {
        if (on && ValidateNdiOutput() is { } refusal)
        {
            LaunchLog.Write($"ndi: on refused ({refusal})");
            NdiOutputStatusReason = refusal;
            return refusal;
        }

        if (on) NdiOutputStatusReason = null;
        NdiOutputEnabled = on;
        return null;
    }

    /// <summary>Turns NDI output off with the reason and saves; the caller runs the one sync.
    /// Never touches Stream or Record.</summary>
    private void TurnNdiOutputOff(string reason)
    {
        LaunchLog.Write($"ndi: turned off ({reason})");
        NdiOutputStatusReason = reason;
        _applyingNdiOutput = true;
        try
        {
            NdiOutputEnabled = false;
        }
        finally
        {
            _applyingNdiOutput = false;
        }

        OnPropertyChanged(nameof(StreamNdiSummary));
        SaveProductionOutputPreferences();
    }

    /// <summary>NDI settings (name, group, key, key name) changed: save; while NDI is on, an
    /// invalid setting turns NDI off alone, otherwise one sync re-applies the NDI senders. Stream
    /// validation is never consulted.</summary>
    private void OnNdiOutputOptionChanged()
    {
        if (_applyingStreamDestination) return;
        OnPropertyChanged(nameof(StreamNdiSummary));
        SaveProductionOutputPreferences();
        if (!NdiOutputEnabled) return;

        if (ValidateNdiOutput() is { } reason)
        {
            TurnNdiOutputOff(reason);
            RunNdiOutputSync("ndi-off");
            return;
        }

        RunNdiOutputSync("ndi-settings");
    }

    private async void RunNdiOutputSync(string reason)
    {
        if (!_bridge.Running) return;
        try
        {
            await SyncActiveSceneAsync(reason).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"ndi: sync {reason} failed ({ex.Message})");
            RunOnUiThread(() =>
            {
                OutputStatus = $"NDI output update failed: {ex.Message}";
                OutputSessionStatus = OutputStatus;
            });
        }
    }

    public string StreamSrtSummary =>
        StreamSrtEnabled
            ? _bridge.Profile is not null && !HasNativeOutputCapability(_bridge.Profile, "srt-output")
                ? "SRT unavailable in this native core build"
                : ValidateSrtSettings() is null
                ? $"SRT ready - {StudioStreamOutputValidation.NormalizeSrtMode(StreamSrtMode)} {NormalizeOutputText(StreamSrtHost, string.Empty)}:{NormalizeOutputText(StreamSrtPort, string.Empty)} - {NormalizeOutputText(StreamSrtLatencyMs, "120")} ms ({BuildSrtEncryptionSummary()})"
                : "SRT needs mode, host, port, latency, and valid encryption settings"
            : "SRT disabled";

    public string RecordingOptionsSummary =>
        $"{NormalizeRecordingFormat(RecordingFormat).ToUpperInvariant()} - {FormatRecordingQuality(RecordingQuality)} - {RecordingRenderProfileSummary} - {RecordingFilenamePrefix}";

    public string OutputStatusBrief => FormatOutputStatusBrief(OutputStatus);

    public string OutputOperatorStatus =>
        ShouldShowOutputStatusDetails(OutputStatus)
            ? $"{OutputStatusBrief}. Open Health for technical details."
            : OutputStatusBrief;

    public string OutputStatusDetailsLabel =>
        ShouldShowOutputStatusDetails(OutputStatus) ? "Show error" : "Details";

    public Visibility OutputStatusDetailsVisibility =>
        ShouldShowOutputStatusDetails(OutputStatus) ? Visibility.Visible : Visibility.Collapsed;

    public Visibility AudioMixerEmptyStateVisibility =>
        AudioParticipantRows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;

    public Visibility AudioMixerRowsVisibility =>
        AudioParticipantRows.Count == 0 ? Visibility.Collapsed : Visibility.Visible;

    public Brush RecordButtonBackground => Recording
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 229, 72, 77))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 32, 38, 40));

    public Brush RecordButtonBorder => Recording
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 229, 72, 77))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 43, 51, 55));

    public Brush RecordButtonForeground => Recording
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 255, 248, 248))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 232, 240, 236));

    public Brush StreamButtonBackground => Streaming
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 61, 220, 151))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 32, 38, 40));

    public Brush StreamButtonBorder => Streaming
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 61, 220, 151))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 43, 51, 55));

    public Brush StreamButtonForeground => Streaming
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 7, 17, 14))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 232, 240, 236));

    public Visibility RecordingLiveDotVisibility => Recording ? Visibility.Visible : Visibility.Collapsed;

    public Visibility RecordIconVisibility => Recording ? Visibility.Collapsed : Visibility.Visible;

    public bool IsStudioTab => ActiveTab == StudioTab.Studio;

    public bool IsSettingsTab => ActiveTab == StudioTab.Settings;

    public bool IsSourcesTab => ActiveTab == StudioTab.Sources;

    public bool IsInputsTab => ActiveTab == StudioTab.Inputs;

    public bool IsRoutingTab => ActiveTab == StudioTab.Routing;

    public bool IsOverlaysTab => ActiveTab == StudioTab.Overlays;

    public bool IsAudioTab => ActiveTab == StudioTab.Audio;

    public bool IsMediaTab => ActiveTab == StudioTab.Media;

    public bool IsAutomationTab => ActiveTab == StudioTab.Automation;

    public string ActiveTabKey => ActiveTab.ToString();

    private static readonly TabChrome SelectedTabChrome = new()
    {
        Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 26, 61, 46)),
        BorderBrush = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 61, 220, 151)),
        Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 232, 240, 236))
    };

    private static readonly TabChrome DefaultTabChrome = new()
    {
        Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 14, 20, 28)),
        BorderBrush = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 42, 52, 60)),
        Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 184, 200, 192))
    };

    public TabChrome StudioTabChrome => ChromeFor(ActiveTab, StudioTab.Studio);

    public TabChrome SettingsTabChrome => ChromeFor(ActiveTab, StudioTab.Settings);

    public TabChrome SourcesTabChrome => ChromeFor(ActiveTab, StudioTab.Sources);

    public TabChrome InputsTabChrome => ChromeFor(ActiveTab, StudioTab.Inputs);

    public TabChrome RoutingTabChrome => ChromeFor(ActiveTab, StudioTab.Routing);

    public TabChrome OverlaysTabChrome => ChromeFor(ActiveTab, StudioTab.Overlays);

    public TabChrome AudioTabChrome => ChromeFor(ActiveTab, StudioTab.Audio);

    public TabChrome MediaTabChrome => ChromeFor(ActiveTab, StudioTab.Media);

    public TabChrome AutomationTabChrome => ChromeFor(ActiveTab, StudioTab.Automation);


    /// <summary>The chrome selector, extracted so the "selected tab is highlighted" rule is one
    /// place rather than one ternary per tab. Pure apart from the two shared static brushes.</summary>
    internal static TabChrome ChromeFor(StudioTab active, StudioTab tab)
        => active == tab ? SelectedTabChrome : DefaultTabChrome;

    public Participant? SelectedParticipant =>
        SelectedParticipantId is not null
            ? RoomVideoParticipants.FirstOrDefault(p => p.Id == SelectedParticipantId)
            : null;

    public ParticipantAudioMix? SelectedAudioMix =>
        SelectedParticipantId is not null
            ? AudioMix.Participants.FirstOrDefault(m => m.ParticipantId == SelectedParticipantId)
            : null;

    public string SelectedGainLabel
    {
        get
        {
            var mix = SelectedAudioMix;
            if (mix is null)
            {
                return "0 dB";
            }

            var gain = mix.GainDb;
            return $"{(gain > 0 ? "+" : "")}{gain:0} dB";
        }
    }

    public string SelectedManualGainLabel
    {
        get
        {
            var mix = SelectedAudioMix;
            if (mix is null || mix.ManualGainDb == 0)
            {
                return "Auto";
            }

            return $"{(mix.ManualGainDb > 0 ? "+" : "")}{mix.ManualGainDb:0} dB";
        }
    }

    public string SelectedMuteButtonLabel =>
        SelectedAudioMix?.Muted == true ? "Unmute in mix" : "Mute in mix";

    // #765: the only level is the one the core measures per mixer channel.
    public int SelectedOutputLevel => SelectedAudioMix?.OutputLevel ?? 0;

    public string SelectedInsertChainLabel =>
        SelectedAudioMix is { PluginInserts.Count: > 0 } mix
            ? string.Join(" -> ", mix.PluginInserts)
            : "No inserts";

    // ---- C5a: the visible insert rack (LV1-style slot chain). Each applied
    // insert is a SLOT in chain order; built-ins process today (#178),
    // third-party VST3 slots report isolated-host processing or bypass — never
    // faked. Signature-gated rebuild (bound-collection churn is the
    // 0xc000027b crash class).
    private IReadOnlyList<InsertSlotItem> _selectedChannelInsertSlots = [];
    private string _insertSlotsSignature = "";

    public IReadOnlyList<InsertSlotItem> SelectedChannelInsertSlots => _selectedChannelInsertSlots;

    private static readonly string[] BuiltInInsertNames = ["Noise Gate", "Built-in EQ", "Compressor", "Limiter"];

    private static bool IsBuiltInInsert(string name) =>
        !name.StartsWith("VST:", StringComparison.OrdinalIgnoreCase) &&
        (BuiltInInsertNames.Any(builtIn => string.Equals(builtIn, name, StringComparison.OrdinalIgnoreCase)) ||
         name.Contains("gate", StringComparison.OrdinalIgnoreCase) ||
         name.Contains("eq", StringComparison.OrdinalIgnoreCase) ||
         name.Contains("compressor", StringComparison.OrdinalIgnoreCase) ||
         name.Contains("limiter", StringComparison.OrdinalIgnoreCase));

    private static bool IsVstInsert(string name) =>
        name.StartsWith("VST:", StringComparison.OrdinalIgnoreCase) ||
        name.Contains("VST3", StringComparison.OrdinalIgnoreCase);

    private NativeMediaCorePluginHostServe VstServeState =>
        _bridge.LastSnapshot?.AudioMixSession.PluginHost.Serve ?? new();

    private bool IsVstInsertProcessing(string name)
    {
        var serve = VstServeState;
        var query = name.StartsWith("VST:", StringComparison.OrdinalIgnoreCase)
            ? name[4..].Trim()
            : name;
        return serve.Running && serve.StatusCode == 1 && serve.Exchanges > 0 &&
               (string.Equals(serve.ActivePlugin, query, StringComparison.OrdinalIgnoreCase) ||
                query.Contains(serve.ActivePlugin, StringComparison.OrdinalIgnoreCase) ||
                serve.ActivePlugin.Contains(query, StringComparison.OrdinalIgnoreCase));
    }

    private void RefreshSelectedChannelInsertSlots()
    {
        var inserts = SelectedAudioMix?.PluginInserts ?? [];
        var serve = VstServeState;
        var signature = (SelectedParticipantId ?? "") + "|" + string.Join("", inserts) +
                        $"|host:{serve.Running}:{serve.StatusCode}:{serve.ActivePlugin}:{serve.LastError}:" +
                        $"{serve.EditorStatusCode}:{serve.EditorActivePlugin}:{serve.EditorLastError}:{serve.LatencySamples}:" +
                        $"{serve.Respawn.Attempts}:{serve.Respawn.GaveUp}";
        if (string.Equals(signature, _insertSlotsSignature, StringComparison.Ordinal))
        {
            return;
        }

        _insertSlotsSignature = signature;
        _selectedChannelInsertSlots = inserts
            .Select((name, index) =>
            {
                var builtIn = IsBuiltInInsert(name);
                var processing = !builtIn && IsVstInsertProcessing(name);
                // A1: a respawn give-up is an auto-bypass — as loud as a load
                // failure on every VST chip.
                var failed = !builtIn && IsVstInsert(name) &&
                             ((serve.StatusCode == 2 && !string.IsNullOrWhiteSpace(serve.LastError)) ||
                              serve.Respawn.GaveUp);
                var editorText = !builtIn && IsVstInsert(name) &&
                                 InsertMatchesVstPlugin(name, serve.EditorActivePlugin)
                    ? FormatVstEditorStatus(serve)
                    : string.Empty;
                var tooltip = builtIn
                    ? "Processing active."
                    : processing
                        ? "Plug-in active. Click to open its controls."
                        : failed
                            ? serve.Respawn.GaveUp
                                ? "Plug-in host crashed repeatedly; bypassed. Re-select the plug-in to retry."
                                : "Plug-in bypassed; audio continues unchanged. Open Health for details."
                            : "Plug-in starting; audio continues unchanged.";
                return new InsertSlotItem
                {
                    // Keep the canonical value: removal/reordering use it as
                    // the insert-chain identity.
                    Name = name,
                    SlotLabel = $"{index + 1}",
                    IsBuiltIn = builtIn,
                    IsProcessing = processing,
                    StatusLabel = builtIn || processing ? "LIVE" : failed ? "BYPASS" : "START",
                    StatusTooltip = editorText.Length == 0 ? tooltip : $"{tooltip} {editorText}",
                    LatencyLabel = processing ? FormatVstLatencyLabel(serve) : "",
                };
            })
            .ToList();
        OnPropertyChanged(nameof(SelectedChannelInsertSlots));
    }

    /// <summary>Add-insert options for the rack flyout: built-ins + every scanned VST3.</summary>
    public IReadOnlyList<string> BuiltInInsertOptions => BuiltInInsertNames;

    public void RemoveSelectedChannelInsert(string insertName) => ToggleSelectedRackInsert(insertName);

    // ---- C6 workspace: TwoWay parameter properties over the insertSettings
    // map, one per visible slider. Getters show the core default until the
    // operator moves something; setters ride Set…InsertParam (sync + clamp in
    // the core). Notified by NotifySelectedRackChanged on selection/chain change.
    public double WorkspaceGateThresholdDb
    {
        get => GetSelectedChannelInsertParam("Noise Gate", "thresholdDb", -48);
        set => SetSelectedChannelInsertParam("Noise Gate", "thresholdDb", value, -48);
    }

    public double WorkspaceGateReleaseMs
    {
        get => GetSelectedChannelInsertParam("Noise Gate", "releaseMs", 120);
        set => SetSelectedChannelInsertParam("Noise Gate", "releaseMs", value, 120);
    }

    // C7: competitive gate — attack, hold (stays open between words), and
    // range (ducks to a floor instead of hard silence).
    public double WorkspaceGateAttackMs
    {
        get => GetSelectedChannelInsertParam("Noise Gate", "attackMs", 5);
        set => SetSelectedChannelInsertParam("Noise Gate", "attackMs", value, 5);
    }

    public double WorkspaceGateHoldMs
    {
        get => GetSelectedChannelInsertParam("Noise Gate", "holdMs", 50);
        set => SetSelectedChannelInsertParam("Noise Gate", "holdMs", value, 50);
    }

    public double WorkspaceGateRangeDb
    {
        get => GetSelectedChannelInsertParam("Noise Gate", "rangeDb", -60);
        set => SetSelectedChannelInsertParam("Noise Gate", "rangeDb", value, -60);
    }

    // C7: competitive compressor — envelope times, soft knee, makeup.
    public double WorkspaceCompAttackMs
    {
        get => GetSelectedChannelInsertParam("Compressor", "attackMs", 10);
        set => SetSelectedChannelInsertParam("Compressor", "attackMs", value, 10);
    }

    public double WorkspaceCompReleaseMs
    {
        get => GetSelectedChannelInsertParam("Compressor", "releaseMs", 120);
        set => SetSelectedChannelInsertParam("Compressor", "releaseMs", value, 120);
    }

    public double WorkspaceCompKneeDb
    {
        get => GetSelectedChannelInsertParam("Compressor", "kneeDb", 6);
        set => SetSelectedChannelInsertParam("Compressor", "kneeDb", value, 6);
    }

    public double WorkspaceCompMakeupDb
    {
        get => GetSelectedChannelInsertParam("Compressor", "makeupDb", 0);
        set => SetSelectedChannelInsertParam("Compressor", "makeupDb", value, 0);
    }

    // C7b: live gain-reduction readout for the selected channel. 0..24 dB
    // mapped to a 0..100 meter level; notified per snapshot apply.
    public int WorkspaceCompGrLevel =>
        (int)Math.Clamp((SelectedAudioMix?.GainReductionDb ?? 0) / 24.0 * 100.0, 0, 100);

    public string WorkspaceCompGrLabel =>
        SelectedAudioMix is { GainReductionDb: > 0.05 } mix
            ? $"GR −{mix.GainReductionDb:0.0} dB"
            : "GR —";

    public double WorkspaceEqHighpassHz
    {
        get => GetSelectedChannelInsertParam("Built-in EQ", "highpassHz", 90);
        set => SetSelectedChannelInsertParam("Built-in EQ", "highpassHz", value, 90);
    }

    // C6b: the 8 band gains (63…8k, keys band1Db..band8Db, default 0 = flat).
    private double GetEqBand(int band) =>
        GetSelectedChannelInsertParam("Built-in EQ", $"band{band}Db", 0);

    private void SetEqBand(int band, double value)
    {
        SetSelectedChannelInsertParam("Built-in EQ", $"band{band}Db", value, 0);
        OnPropertyChanged(nameof(WorkspaceEqBandsCsv));
    }

    public double WorkspaceEqBand1 { get => GetEqBand(1); set => SetEqBand(1, value); }
    public double WorkspaceEqBand2 { get => GetEqBand(2); set => SetEqBand(2, value); }
    public double WorkspaceEqBand3 { get => GetEqBand(3); set => SetEqBand(3, value); }
    public double WorkspaceEqBand4 { get => GetEqBand(4); set => SetEqBand(4, value); }
    public double WorkspaceEqBand5 { get => GetEqBand(5); set => SetEqBand(5, value); }
    public double WorkspaceEqBand6 { get => GetEqBand(6); set => SetEqBand(6, value); }
    public double WorkspaceEqBand7 { get => GetEqBand(7); set => SetEqBand(7, value); }
    public double WorkspaceEqBand8 { get => GetEqBand(8); set => SetEqBand(8, value); }

    /// <summary>All 8 band gains as csv for the response-curve control.</summary>
    public string WorkspaceEqBandsCsv =>
        string.Join(",", Enumerable.Range(1, 8).Select(band =>
            GetEqBand(band).ToString("0.##", System.Globalization.CultureInfo.InvariantCulture)));

    public double WorkspaceCompThresholdDb
    {
        get => GetSelectedChannelInsertParam("Compressor", "thresholdDb", -18);
        set => SetSelectedChannelInsertParam("Compressor", "thresholdDb", value, -18);
    }

    public double WorkspaceCompRatio
    {
        get => GetSelectedChannelInsertParam("Compressor", "ratio", 4);
        set => SetSelectedChannelInsertParam("Compressor", "ratio", value, 4);
    }

    private void NotifyWorkspaceParamsChanged()
    {
        OnPropertyChanged(nameof(WorkspaceGateThresholdDb));
        OnPropertyChanged(nameof(WorkspaceGateReleaseMs));
        OnPropertyChanged(nameof(WorkspaceGateAttackMs));
        OnPropertyChanged(nameof(WorkspaceGateHoldMs));
        OnPropertyChanged(nameof(WorkspaceGateRangeDb));
        OnPropertyChanged(nameof(WorkspaceCompAttackMs));
        OnPropertyChanged(nameof(WorkspaceCompReleaseMs));
        OnPropertyChanged(nameof(WorkspaceCompKneeDb));
        OnPropertyChanged(nameof(WorkspaceCompMakeupDb));
        OnPropertyChanged(nameof(WorkspaceEqHighpassHz));
        for (var band = 1; band <= 8; band++)
        {
            OnPropertyChanged($"WorkspaceEqBand{band}");
        }

        OnPropertyChanged(nameof(WorkspaceEqBandsCsv));
        OnPropertyChanged(nameof(WorkspaceCompThresholdDb));
        OnPropertyChanged(nameof(WorkspaceCompRatio));
    }

    // C5d: the rack header name must work for EVERY channel — local audio and
    // media are audio rows, not Zoom participants, so SelectedParticipant.Name
    // showed "—" while a chain was clearly loaded (owner screenshot).
    public string SelectedChannelDisplayName =>
        AudioParticipantRows.FirstOrDefault(row =>
            string.Equals(row.Id, SelectedParticipantId, StringComparison.Ordinal))?.Name
        ?? SelectedParticipant?.Name
        ?? "Select a channel";

    // ---- C5b: built-in insert parameters. Missing key = the core's default;
    // the slider flyout reads via Get (showing the default) and writes via Set,
    // which syncs the whole insertSettings map on the mixer wire.
    public double GetSelectedChannelInsertParam(string insertName, string paramKey, double fallback) =>
        SelectedAudioMix?.InsertSettings.TryGetValue(insertName, out var parameters) == true &&
        parameters.TryGetValue(paramKey, out var value)
            ? value
            : fallback;

    public void SetSelectedChannelInsertParam(string insertName, string paramKey, double value, double? defaultValue = null)
    {
        if (SelectedAudioMix is not { } mix)
        {
            return;
        }

        if (!mix.InsertSettings.TryGetValue(insertName, out var parameters))
        {
            parameters = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
            mix.InsertSettings[insertName] = parameters;
        }

        // No-op guard. CRITICAL blind spot fixed: when the key is NOT stored
        // yet, the getter had returned the DEFAULT and TwoWay bindings write
        // that default straight back on every notify - without comparing
        // against the default, enabling an insert cascaded ~20 writes, each
        // notifying all workspace params and syncing the core (the gate-
        // enable burst). A missing key equals its default.
        var current = parameters.TryGetValue(paramKey, out var stored) ? stored : defaultValue;
        if (current is { } comparable && Math.Abs(comparable - value) < 0.001)
        {
            return;
        }

        parameters[paramKey] = value;
        CommandStatus = $"{insertName}: {paramKey} = {value:0.#}";
        // C7c (owner: "the UI is still not reflected when you make changes"):
        // the response curves bind the Workspace* properties OneWay — without
        // this notify a slider drag never re-drew its curve.
        NotifyWorkspaceParamsChanged();
        _ = TrySyncMediaCoreAsync();
    }

    public void AddVstInsertToSelectedChannel(string pluginClassName)
    {
        if (SelectedAudioMix is not { } mix || string.IsNullOrWhiteSpace(pluginClassName))
        {
            return;
        }

        var insertName = pluginClassName.StartsWith("VST:", StringComparison.OrdinalIgnoreCase)
            ? pluginClassName.Trim()
            : $"VST:{pluginClassName.Trim()}";

        if (mix.PluginInserts.Any(insert => string.Equals(insert, insertName, StringComparison.OrdinalIgnoreCase)))
        {
            CommandStatus = $"{pluginClassName} is already on {SelectedParticipant?.Name ?? "selected channel"}";
            return;
        }

        mix.PluginInserts.Add(insertName);
        CommandStatus = $"{pluginClassName} added to {SelectedParticipant?.Name ?? "selected channel"}.";
        RefreshMixerValueBindings(mix.ParticipantId);
        RefreshAudioProcessingTargets();
        NotifySelectedRackChanged();
        _ = TrySyncMediaCoreAsync();
    }

    public string VstBridgeStatusLabel =>
        SelectedAudioMix?.PluginInserts.Any(IsVstInsert) == true
            ? FormatVstServeStatus(VstServeState)
            : "No VST3 insert on selected channel";

    private int _openVstControlsGeneration;

    public async Task OpenVstControlsAsync(string insertName)
    {
        if (!IsVstInsert(insertName))
        {
            CommandStatus = "Select a VST3 insert to open its controls.";
            return;
        }

        var label = insertName.StartsWith("VST:", StringComparison.OrdinalIgnoreCase)
            ? insertName[4..].Trim()
            : insertName;
        CommandStatus = $"Opening {label} controls…";
        var pollGeneration = ++_openVstControlsGeneration;
        try
        {
            await _bridge.OpenVstEditorAsync(insertName);
        }
        catch (Exception ex)
        {
            // A1: a rejected/failed command is status text, never a silent no-op.
            CommandStatus = $"Could not open plug-in controls: {ex.Message}";
            return;
        }

        // The editor verdict lands via serve telemetry (the host may load the
        // plug-in first — Waves shells take seconds). Poll briefly so the
        // operator always gets a verdict in the status line, loud either way.
        for (var attempt = 0; attempt < 20; attempt++)
        {
            await Task.Delay(500);
            if (pollGeneration != _openVstControlsGeneration)
            {
                return;  // a newer click owns the status line
            }

            var serve = VstServeState;
            if (serve.EditorStatusCode != 0 &&
                InsertMatchesVstPlugin(insertName, serve.EditorActivePlugin))
            {
                CommandStatus = FormatVstEditorStatus(serve);
                return;
            }
        }

        CommandStatus = $"No verdict opening {label} controls — see the processing rack status line.";
    }

    public Task OpenSelectedAudioProcessingVstControlsAsync()
    {
        var insert = ResolveAudioProcessingInserts(
                NormalizeAudioProcessingTargetId(SelectedAudioProcessingTargetId))
            .FirstOrDefault(IsVstInsert);
        if (string.IsNullOrWhiteSpace(insert))
        {
            CommandStatus = "Add a VST3 plug-in to this processing target first.";
            return Task.CompletedTask;
        }

        return OpenVstControlsAsync(insert);
    }

    public void RemoveAudioProcessingInsert(string insertName)
    {
        var targetId = NormalizeAudioProcessingTargetId(SelectedAudioProcessingTargetId);
        var inserts = ResolveAudioProcessingInsertList(targetId);
        var removed = inserts.RemoveAll(candidate =>
            string.Equals(candidate, insertName, StringComparison.OrdinalIgnoreCase));
        if (removed == 0) return;

        CommandStatus = $"Removed {insertName} from {ResolveAudioProcessingTargetName(targetId)}";
        RefreshAudioProcessingTargets();
        RefreshSelectedAudioProcessingSlots();
        RefreshAudioParticipantRows();
        RefreshAudioReadoutBindings();
        _ = TrySyncMediaCoreAsync();
    }

    public AudioProcessingTargetOption? SelectedAudioProcessingTarget =>
        AudioProcessingTargetOptions.FirstOrDefault(target =>
            string.Equals(target.Id, SelectedAudioProcessingTargetId, StringComparison.Ordinal));

    public string SelectedAudioProcessingTargetLabel =>
        SelectedAudioProcessingTarget?.Label ?? "No processing target selected";

    public string SelectedAudioProcessingTargetKindLabel =>
        SelectedAudioProcessingTarget?.Kind ?? "Target";

    public string SelectedAudioProcessingTargetDetail =>
        SelectedAudioProcessingTarget?.Detail ?? "Choose a channel, bus, aux, or master path before adding processing.";

    public string SelectedAudioProcessingInsertLabel =>
        SelectedAudioProcessingTarget?.InsertLabel ?? "No inserts";

    private IReadOnlyList<InsertSlotItem> _selectedAudioProcessingSlots = [];
    private string _audioProcessingSlotsSignature = string.Empty;

    public IReadOnlyList<InsertSlotItem> SelectedAudioProcessingSlots => _selectedAudioProcessingSlots;

    private void RefreshSelectedAudioProcessingSlots()
    {
        var inserts = ResolveAudioProcessingInserts(NormalizeAudioProcessingTargetId(SelectedAudioProcessingTargetId));
        var serve = VstServeState;
        var signature = (SelectedAudioProcessingTargetId ?? string.Empty) + "|" + string.Join("\u0001", inserts) +
                        $"|host:{serve.Running}:{serve.StatusCode}:{serve.ActivePlugin}:{serve.LastError}:" +
                        $"{serve.EditorStatusCode}:{serve.EditorActivePlugin}:{serve.EditorLastError}:{serve.LatencySamples}:" +
                        $"{serve.Respawn.Attempts}:{serve.Respawn.GaveUp}";
        if (string.Equals(signature, _audioProcessingSlotsSignature, StringComparison.Ordinal)) return;

        _audioProcessingSlotsSignature = signature;
        _selectedAudioProcessingSlots = inserts.Select((name, index) =>
        {
            var builtIn = IsBuiltInInsert(name);
            var processing = !builtIn && IsVstInsertProcessing(name);
            // A1: a respawn give-up is an auto-bypass — as loud as a load failure.
            var failed = !builtIn && IsVstInsert(name) &&
                         ((serve.StatusCode == 2 && !string.IsNullOrWhiteSpace(serve.LastError)) ||
                          serve.Respawn.GaveUp);
            var editorText = !builtIn && IsVstInsert(name) &&
                             InsertMatchesVstPlugin(name, serve.EditorActivePlugin)
                ? FormatVstEditorStatus(serve)
                : string.Empty;
            var tooltip = builtIn
                ? "Processing active."
                : processing
                    ? "Plug-in active. Click to open its controls."
                    : failed
                        ? serve.Respawn.GaveUp
                            ? "Plug-in host crashed repeatedly; bypassed. Re-select the plug-in to retry."
                            : "Plug-in bypassed; audio continues unchanged. Open Health for details."
                        : "Plug-in starting; audio continues unchanged. Click to open its controls.";
            return new InsertSlotItem
            {
                Name = name,
                SlotLabel = $"{index + 1:00}",
                IsBuiltIn = builtIn,
                IsProcessing = processing,
                StatusLabel = builtIn || processing ? "LIVE" : failed ? "BYPASS" : "START",
                StatusTooltip = editorText.Length == 0 ? tooltip : $"{tooltip} {editorText}",
                LatencyLabel = processing ? FormatVstLatencyLabel(serve) : ""
            };
        }).ToList();
        OnPropertyChanged(nameof(SelectedAudioProcessingSlots));
    }

    public string ProcessingBridgeStatusLabel =>
        ResolveAudioProcessingInserts(NormalizeAudioProcessingTargetId(SelectedAudioProcessingTargetId)).Any(IsVstInsert)
            ? FormatVstServeStatus(VstServeState)
            : "Built-in processing settings are synced with the native media core metadata.";

    // A1: the rack status line — audio state first, then the editor state so a
    // controls failure is visible text, never a silent no-op. Public static for
    // unit tests (the StudioViewModelAudioStatusTests pattern).
    public static string FormatVstServeStatus(NativeMediaCorePluginHostServe serve)
    {
        if (serve.Respawn.GaveUp)
        {
            return "VST3 host crashed repeatedly — plug-in bypassed, audio continues unprocessed. " +
                   "Re-select the plug-in or reopen its controls to retry.";
        }

        var audioStatus = serve.Running && serve.StatusCode == 1 && serve.Exchanges > 0
            ? $"Processing {serve.ActivePlugin} in the isolated VST3 host."
            : serve.StatusCode == 2 && !string.IsNullOrWhiteSpace(serve.LastError)
                ? $"Bypassed safely: {serve.LastError}"
                : serve.DeadlineMisses > 0
                    ? $"Host starting or missed its deadline ({serve.DeadlineMisses}); audio remains bypassed."
                    : "Isolated VST3 host starting; audio remains bypassed until the first processed block returns.";
        var editorStatus = FormatVstEditorStatus(serve);
        return editorStatus.Length == 0 ? audioStatus : $"{audioStatus} {editorStatus}";
    }

    /// <summary>
    /// A3: the latency badge text for a processing VST slot — "+2.7 ms" from
    /// the host's reported latencySamples, "" for zero-latency plugins.
    /// Public static for unit tests.
    /// </summary>
    public static string FormatVstLatencyLabel(NativeMediaCorePluginHostServe serve) =>
        serve.LatencySamples > 0 ? $"+{serve.LatencyMs:0.#} ms" : "";

    /// <summary>
    /// A1: operator words for pluginHost.serve.editor{StatusCode,ActivePlugin,
    /// LastError}. Empty when the editor is idle. The createView-null case is
    /// called out verbatim per spec: "This plugin has no editor."
    /// </summary>
    public static string FormatVstEditorStatus(NativeMediaCorePluginHostServe serve) =>
        serve.EditorStatusCode switch
        {
            1 => $"Controls open: {serve.EditorActivePlugin}.",
            2 => serve.EditorLastError.Contains("does not provide a native editor",
                                                StringComparison.OrdinalIgnoreCase)
                ? "This plugin has no editor."
                : $"Controls failed: {(string.IsNullOrWhiteSpace(serve.EditorLastError) ? "unknown editor error" : serve.EditorLastError)}",
            _ => string.Empty,
        };

    // Does an insert-chain name ("VST: Curves AQ Stereo", "vst:<bundle>/<class>")
    // refer to the plugin the host is reporting about? Same loose matching the
    // processing badge uses — the host reports the resolved class name.
    public static bool InsertMatchesVstPlugin(string insertName, string pluginName)
    {
        if (string.IsNullOrWhiteSpace(pluginName))
        {
            return false;
        }

        var query = insertName.StartsWith("VST:", StringComparison.OrdinalIgnoreCase)
            ? insertName[4..].Trim()
            : insertName;
        return string.Equals(pluginName, query, StringComparison.OrdinalIgnoreCase) ||
               query.Contains(pluginName, StringComparison.OrdinalIgnoreCase) ||
               pluginName.Contains(query, StringComparison.OrdinalIgnoreCase);
    }

    // Status-pill design language: a pill is GREEN (dot + tint + text) when its
    // thing is on/live, RED when off/offline. Capture and Zoom share this so the
    // operator reads state by colour + dot, not by wording. Green #22C86E, red
    // #E5433F (StudioAccent / StudioAir).
    private static SolidColorBrush PillBackground(bool on) => new(on
        ? Windows.UI.Color.FromArgb(31, 34, 200, 110)
        : Windows.UI.Color.FromArgb(28, 229, 67, 63));
    private static SolidColorBrush PillBorder(bool on) => new(on
        ? Windows.UI.Color.FromArgb(150, 34, 200, 110)
        : Windows.UI.Color.FromArgb(150, 229, 67, 63));
    private static SolidColorBrush PillForeground(bool on) => new(on
        ? Windows.UI.Color.FromArgb(255, 174, 242, 223)
        : Windows.UI.Color.FromArgb(255, 247, 176, 174));
    private static SolidColorBrush PillDot(bool on) => new(on
        ? Windows.UI.Color.FromArgb(255, 34, 200, 110)
        : Windows.UI.Color.FromArgb(255, 229, 67, 63));

    public Brush EngineToggleBackground => PillBackground(ZoomCaptureSubscribed);
    public Brush EngineToggleBorder => PillBorder(ZoomCaptureSubscribed);
    public Brush EngineToggleForeground => PillForeground(ZoomCaptureSubscribed);
    public Brush CaptureDotBrush => PillDot(ZoomCaptureSubscribed);

    // Zoom connection pill: just "Zoom", red until a meeting is live then green.
    public bool ZoomOnline => ZoomStatus == "Zoom Live";
    public Brush ZoomPillBackground => PillBackground(ZoomOnline);
    public Brush ZoomPillBorder => PillBorder(ZoomOnline);
    public Brush ZoomPillForeground => PillForeground(ZoomOnline);
    public Brush ZoomPillDot => PillDot(ZoomOnline);

    public IReadOnlyList<ParticipantListItem> ParticipantListItems { get; private set; } = [];

    private string _programResolutionLabel = "1080p60";
    public string ProgramResolutionLabel
    {
        get => _programResolutionLabel;
        private set => SetProperty(ref _programResolutionLabel, value);
    }

    private string ProgramFrameResolutionLabel =>
        ProgramSurface.LastFrame is { Width: > 0, Height: > 0 } frame
            ? $"{frame.Width}×{frame.Height} {frame.Fps:0.#}"
            : "1920×1080 60";

    public string CurrentRoomHeader => $"Video in room ({RoomVideoParticipants.Count})";

    public string ViewModeLabel => ViewMode switch
    {
        StudioViewMode.Multiview => "MULTIVIEW",
        StudioViewMode.Preview => "PREVIEW",
        StudioViewMode.ProgramPreview => "PROGRAM + PREVIEW",
        _ => "PROGRAM"
    };

    public bool ShowProgram => ViewMode is StudioViewMode.Program or StudioViewMode.ProgramPreview;

    public bool ShowPreview => ViewMode is StudioViewMode.Preview or StudioViewMode.ProgramPreview;

    public bool ShowProgramPreviewSplit => ViewMode == StudioViewMode.ProgramPreview;

    public bool ShowProgramSolo => ShowProgram && !ShowPreview;

    public bool ShowPreviewSolo => ShowPreview && !ShowProgram;

    public bool ShowProgramInSplit => ShowProgram && ShowPreview;

    public bool ShowMultiview => ViewMode == StudioViewMode.Multiview;

    public bool ShowMultiviewStrip => ViewMode != StudioViewMode.Multiview;

    public string MultiviewHeader
    {
        get
        {
            var displayed = MultiviewGridTiles.Count(tile => !tile.IsEmpty);
            var inputLabel = displayed == 1 ? "input" : "inputs";
            return $"{displayed} live {inputLabel}";
        }
    }

    public string ShowInputSummary
    {
        get
        {
            var assigned = ShowInputs.Count(slot => slot.IsAssigned);
            var inShow = ShowInputs.Count(slot => slot.InShow && slot.IsAssigned);
            return $"{inShow} in show · {assigned} assigned";
        }
    }

    public string SetupProgressSummary
    {
        get
        {
            var inShow = ShowInputs.Count(slot => slot.InShow && slot.IsAssigned);
            var inputLabel = inShow == 1 ? "input" : "inputs";
            var guestLabel = RoomVideoParticipants.Count == 1 ? "guest" : "guests";
            return $"{inShow} {inputLabel} · {RoomVideoParticipants.Count} Zoom {guestLabel}";
        }
    }

    public string ShowStatusSummary
    {
        get
        {
            var assigned = ShowInputs.Count(slot => slot.IsAssigned);
            var inShow = ShowInputs.Count(slot => slot.InShow && slot.IsAssigned);
            if (assigned == 0)
            {
                return "Add sources";
            }

            if (inShow == 0)
            {
                return "Choose inputs for the show";
            }

            return Recording || Streaming ? "On air" : "Ready";
        }
    }

    public string ShowReadinessSummary
    {
        get
        {
            var assigned = ShowInputs.Count(slot => slot.IsAssigned);
            var inShow = ShowInputs.Count(slot => slot.InShow && slot.IsAssigned);
            // #1009: a show of local sources (camera, screen, media) needs no Zoom meeting,
            // so Zoom is one way to start, not a step every show must take before Record.
            if (assigned == 0)
            {
                return Settings.IsInMeeting
                    ? "Zoom is live. Next: open Sources and assign guests, media, or a camera to Inputs 1-16."
                    : "Start by joining Zoom or adding a camera, screen, or media source, then assign sources to Inputs 1-16.";
            }

            if (inShow == 0)
            {
                return "Inputs are assigned. Toggle In show for the sources you want on the multiview and in scenes.";
            }

            if (!Recording && !Streaming)
            {
                return "Ready to produce. Pick a scene, Take it to Program, then start Record or Stream.";
            }

            return $"Live output active. {OutputStatus}";
        }
    }

    public string MultiviewConfigureHint =>
        "Build scenes in Sources · assign show inputs for multiview";

    public string SceneBuilderHint =>
        "Open the Scenes tab to drag sources on the 16:9 canvas";

    public int PreviewSlotCount => PreviewCanvasLayers.Count;

    public bool HasPreviewSlotEditors => PreviewCanvasLayers.Count > 0;

    public string SceneBuilderSlotSummary =>
        PreviewCanvasLayers.Count == 0
            ? "No sources on canvas — pick a scene on Studio first"
            : $"{PreviewCanvasLayers.Count} sources on canvas for {PreviewScene.Name}";

    public string MultiviewCapLabel =>
        $"UP TO {ShowInputRosterService.MaxMultiviewBoxes} LIVE";

    private static readonly TabChrome SelectedViewModeChrome = new()
    {
        Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 26, 61, 46)),
        BorderBrush = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 61, 220, 151)),
        Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 232, 240, 236))
    };

    private static readonly TabChrome DefaultViewModeChrome = new()
    {
        Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 12, 18, 24)),
        BorderBrush = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 36, 46, 54)),
        Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 184, 200, 192))
    };

    public TabChrome ProgramModeChrome =>
        ViewMode == StudioViewMode.Program ? SelectedViewModeChrome : DefaultViewModeChrome;

    public TabChrome PreviewModeChrome =>
        ViewMode == StudioViewMode.Preview ? SelectedViewModeChrome : DefaultViewModeChrome;

    public TabChrome SplitModeChrome =>
        ViewMode == StudioViewMode.ProgramPreview ? SelectedViewModeChrome : DefaultViewModeChrome;

    public TabChrome MultiviewModeChrome =>
        ViewMode == StudioViewMode.Multiview ? SelectedViewModeChrome : DefaultViewModeChrome;

    partial void OnViewModeChanged(StudioViewMode value)
    {
        OnPropertyChanged(nameof(ViewModeLabel));
        OnPropertyChanged(nameof(ShowProgram));
        OnPropertyChanged(nameof(ShowPreview));
        OnPropertyChanged(nameof(ShowProgramSolo));
        OnPropertyChanged(nameof(ShowPreviewSolo));
        OnPropertyChanged(nameof(ShowProgramInSplit));
        OnPropertyChanged(nameof(ShowMultiview));
        OnPropertyChanged(nameof(ShowMultiviewStrip));
        OnPropertyChanged(nameof(ShowProgramPreviewSplit));
        OnPropertyChanged(nameof(ProgramModeChrome));
        OnPropertyChanged(nameof(PreviewModeChrome));
        OnPropertyChanged(nameof(SplitModeChrome));
        OnPropertyChanged(nameof(MultiviewModeChrome));
    }

    partial void OnMultiviewTilesChanged(IReadOnlyList<ParticipantSurfaceTile> value)
    {
        OnPropertyChanged(nameof(MultiviewHeader));
    }

    partial void OnMultiviewGridTilesChanged(IReadOnlyList<ParticipantSurfaceTile> value)
    {
        OnPropertyChanged(nameof(MultiviewHeader));
    }

    // Multiviewer preferences: layout mode + tile count + overlay toggles. On any change, clamp,
    // persist, and (debounced) push a configure-multiviewer command to the core.
    // The Studio center IS the unified multiviewer, so it defaults to a Program/Preview
    // layout (PGM + PVW cells on top over the source-feed tiles) rather than a bare source grid,
    // so it ALWAYS shows Preview/Program plus the enabled sources.
    public const string DefaultMultiviewLayoutMode = "pgmPvwTop";
    // Tile capacity matches the 16 Show Input slots (ShowInputRosterService.MaxMultiviewBoxes),
    // so every enabled input can be on the wall at once. A fresh profile takes the GPU tier's
    // default (GpuTierPolicy.EffectiveDefaultTileCount); this is the fallback.
    public const int DefaultMultiviewTileCount = ShowInputRosterService.MaxMultiviewBoxes;
    public const int MinMultiviewTileCount = 1;
    public const int MaxMultiviewTileCount = ShowInputRosterService.MaxMultiviewBoxes;

    public static int ClampMultiviewTileCount(int value) =>
        Math.Clamp(value, MinMultiviewTileCount, MaxMultiviewTileCount);

    // Const-only body (no static-field access) so this stays callable from the headless test host
    // without triggering the StudioViewModel type initializer (which needs the WinUI runtime).
    public static string NormalizeMultiviewLayoutMode(string? value) => value switch
    {
        "grid" or "pgmPvwTop" or "pgmPvwLarge" or "pgmPvwSide" => value,
        _ => DefaultMultiviewLayoutMode
    };

    partial void OnMultiviewLayoutModeChanged(string value)
    {
        var normalized = NormalizeMultiviewLayoutMode(value);
        if (!string.Equals(value, normalized, StringComparison.Ordinal))
        {
            MultiviewLayoutMode = normalized;
            return;
        }

        OnMultiviewerConfigChanged();
    }

    partial void OnMultiviewTileCountChanged(int value)
    {
        OnPropertyChanged(nameof(MultiviewTileMaximum));
        var clamped = ClampMultiviewTileCount(value);
        if (clamped != value)
        {
            MultiviewTileCount = clamped;
            return;
        }

        OnMultiviewerConfigChanged();
    }

    partial void OnMultiviewShowLabelsChanged(bool value) => OnMultiviewerConfigChanged();

    partial void OnMultiviewShowTallyChanged(bool value) => OnMultiviewerConfigChanged();

    partial void OnMultiviewShowMetersChanged(bool value) => OnMultiviewerConfigChanged();

    partial void OnMultiviewShowClockChanged(bool value) => OnMultiviewerConfigChanged();

    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _multiviewerConfigTimer;

    private void OnMultiviewerConfigChanged()
    {
        OnPropertyChanged(nameof(MultiviewerConfigSummary));
        SaveProductionOutputPreferences();
        ScheduleMultiviewerConfigResend();
    }

    // Debounce rapid toggling (e.g. dragging the tile-count spinner) into a single send. Also
    // the backpressure-retry hook: ConfigureMultiviewerAsync re-arms this when a send is dropped
    // because a production sync was in flight, so the operator's saved layout eventually reaches
    // the core instead of being silently lost.
    private void ScheduleMultiviewerConfigResend()
    {
        if (_multiviewerConfigTimer is null)
        {
            _multiviewerConfigTimer = _dispatcher.CreateTimer();
            _multiviewerConfigTimer.IsRepeating = false;
            _multiviewerConfigTimer.Tick += (_, _) => _ = ConfigureMultiviewerAsync();
        }

        _multiviewerConfigTimer.Interval = TimeSpan.FromMilliseconds(150);
        _multiviewerConfigTimer.Start();
    }

    public string MultiviewerConfigSummary
    {
        get
        {
            var layoutLabel = MultiviewLayoutMode switch
            {
                "pgmPvwTop" => "Program/Preview + row",
                "pgmPvwLarge" => "Program/Preview + grid",
                "pgmPvwSide" => "Program/Preview + side strip",
                _ => "Grid"
            };
            return $"{layoutLabel} - {MultiviewTileCount} tiles";
        }
    }

    private async Task ConfigureMultiviewerAsync()
    {
        if (!_bridge.Running || _bridge.Profile is null)
        {
            return;
        }

        var command = MediaCoreCommandBuilder.BuildConfigureMultiviewerCommand(
            NormalizeMultiviewLayoutMode(MultiviewLayoutMode),
            ClampMultiviewTileCount(MultiviewTileCount),
            MultiviewShowLabels,
            MultiviewShowTally,
            MultiviewShowMeters,
            MultiviewShowClock);

        try
        {
            // Standalone sync — does not apply the response snapshot, so it cannot re-trigger the
            // production-sync path.
            await _bridge.SyncAsync([command]).ConfigureAwait(false);
        }
        catch (MediaCoreSyncInFlightException)
        {
            // A production sync was already in flight (common during the startup burst), so this
            // command was dropped for backpressure. Re-arm the debounce to retry once the in-flight
            // sync clears — otherwise the operator's saved multiviewer layout silently never reaches
            // the core (observed: layout stayed "grid" despite a persisted pgmPvw choice).
            RunOnUiThread(ScheduleMultiviewerConfigResend);
        }
        catch
        {
            // Other transient errors: the next change / startup re-apply retries.
        }
    }

    partial void OnPrimaryCaptureDeviceIdChanged(string? value) => ApplyDualCaptureSelection();

    partial void OnSecondaryCaptureDeviceIdChanged(string? value) => ApplyDualCaptureSelection();

    partial void OnZoomCaptureSubscribedChanged(bool value)
    {
        ToggleEngineCommand.NotifyCanExecuteChanged();
        ToggleRecordingCommand.NotifyCanExecuteChanged();
        OnPropertyChanged(nameof(CanToggleRecording));
        OnPropertyChanged(nameof(EngineRunningLabel));
        OnPropertyChanged(nameof(EngineToggleBackground));
        OnPropertyChanged(nameof(EngineToggleBorder));
        OnPropertyChanged(nameof(EngineToggleForeground));
        OnPropertyChanged(nameof(CaptureDotBrush));
        if (_bridge.LastSnapshot is { } snapshot)
        {
            ApplyMeetingFieldsFromSnapshot(snapshot);
        }

        OnPropertyChanged(nameof(CurrentRoomHeader));
        RefreshTransportState();
    }

    partial void OnZoomStatusChanged(string value)
    {
        OnPropertyChanged(nameof(ZoomOnline));
        OnPropertyChanged(nameof(ZoomPillBackground));
        OnPropertyChanged(nameof(ZoomPillBorder));
        OnPropertyChanged(nameof(ZoomPillForeground));
        OnPropertyChanged(nameof(ZoomPillDot));
    }

    partial void OnRecordingChanged(bool value)
    {
        OnPropertyChanged(nameof(RecordingLabel));
        OnPropertyChanged(nameof(RecordButtonBackground));
        OnPropertyChanged(nameof(RecordButtonBorder));
        OnPropertyChanged(nameof(RecordButtonForeground));
        OnPropertyChanged(nameof(RecordingLiveDotVisibility));
        OnPropertyChanged(nameof(RecordIconVisibility));
        OnPropertyChanged(nameof(ShowStatusSummary));
        RefreshTransportState();
    }

    partial void OnStreamingChanged(bool value)
    {
        OnPropertyChanged(nameof(StreamingLabel));
        OnPropertyChanged(nameof(StreamButtonBackground));
        OnPropertyChanged(nameof(StreamButtonBorder));
        OnPropertyChanged(nameof(StreamButtonForeground));
        OnPropertyChanged(nameof(ShowStatusSummary));
        RefreshTransportState();
    }

    partial void OnMasterLimiterEnabledChanged(bool value)
    {
        if (_suppressMasteringSync)
        {
            return;
        }

        RefreshAudioReadoutBindings();
        RefreshMasteringStageBindings();
        RefreshTransportState();
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnMasteringEnabledChanged(bool value)
    {
        if (_suppressMasteringSync)
        {
            return;
        }

        RefreshAudioReadoutBindings();
        RefreshMasteringStageBindings();
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnMasteringTargetIndexChanged(int value) => SyncMasteringControlChange();

    partial void OnMasteringGlueAmountChanged(double value) => SyncMasteringControlChange();

    partial void OnMasteringCeilingDbfsChanged(double value) => SyncMasteringControlChange();

    partial void OnMasteringMaxRideDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringInputGainDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringHighPassHzChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringLowPassHzChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringLowShelfDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringPresenceDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringHighShelfDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringStereoWidthChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueRatioChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueAttackMsChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueReleaseMsChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueMakeupDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueMultibandChanged(bool value) => SyncMasteringControlChange();
    partial void OnMasteringGlueBandLowDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueBandMidDbChanged(double value) => SyncMasteringControlChange();
    partial void OnMasteringGlueBandHighDbChanged(double value) => SyncMasteringControlChange();

    private void SyncMasteringControlChange()
    {
        if (_suppressMasteringSync)
        {
            return;
        }

        RefreshAudioReadoutBindings();
        RefreshMasteringStageBindings();
        // B2: every rack tweak persists (schema v6) so mastering survives a
        // restart; the load-time restore rides the initial full sync.
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    [RelayCommand]
    private void SelectMasteringCompareSlot(string? slotId)
    {
        var normalized = string.Equals(slotId, "B", StringComparison.OrdinalIgnoreCase) ? "B" : "A";
        if (string.Equals(normalized, _masteringCompareSlot, StringComparison.Ordinal))
        {
            // A checked ToggleButton can still receive a click. Re-assert the
            // one-way state so comparison always has exactly one active slot.
            OnPropertyChanged(normalized == "A" ? nameof(IsMasteringCompareA) : nameof(IsMasteringCompareB));
            return;
        }

        if (IsMasteringCompareA)
        {
            _masteringCompareA = CaptureMasteringSettings();
        }
        else
        {
            _masteringCompareB = CaptureMasteringSettings();
        }

        _masteringCompareSlot = normalized;
        OnPropertyChanged(nameof(MasteringCompareSlot));
        OnPropertyChanged(nameof(IsMasteringCompareA));
        OnPropertyChanged(nameof(IsMasteringCompareB));
        ApplyMasteringSettings(IsMasteringCompareA ? _masteringCompareA : _masteringCompareB);
        CommandStatus = $"Master processor recalled comparison {_masteringCompareSlot}.";
    }

    [RelayCommand]
    private void ApplyMasteringPreset(string? presetId)
    {
        if (string.IsNullOrWhiteSpace(presetId))
        {
            return;
        }

        var settings = MasteringPresetCatalog.Create(presetId);
        ApplyMasteringSettings(settings);
        CommandStatus = $"{CultureInfo.InvariantCulture.TextInfo.ToTitleCase(presetId)} mastering starting point applied to comparison {_masteringCompareSlot}.";
    }

    [RelayCommand]
    private void ResetMasteringStage(string? stageId)
    {
        if (string.IsNullOrWhiteSpace(stageId))
        {
            return;
        }

        ApplyMasteringSettings(MasteringPresetCatalog.ResetStage(CaptureMasteringSettings(), stageId));
        CommandStatus = $"{CultureInfo.InvariantCulture.TextInfo.ToTitleCase(stageId)} stage reset to neutral.";
    }

    private MasteringSettings CaptureMasteringSettings() => new(
        MasteringEnabled,
        MasteringTargetIndex,
        MasteringGlueAmount,
        MasteringCeilingDbfs,
        MasteringMaxRideDb,
        MasteringInputGainDb,
        MasteringHighPassHz,
        MasteringLowPassHz,
        MasteringLowShelfDb,
        MasteringPresenceDb,
        MasteringHighShelfDb,
        MasteringStereoWidth,
        MasterLimiterEnabled,
        MasteringGlueRatio,
        MasteringGlueAttackMs,
        MasteringGlueReleaseMs,
        MasteringGlueMakeupDb,
        MasteringGlueMultiband,
        MasteringGlueBandLowDb,
        MasteringGlueBandMidDb,
        MasteringGlueBandHighDb);

    private void ApplyMasteringSettings(MasteringSettings settings)
    {
        _suppressMasteringSync = true;
        try
        {
            MasteringEnabled = settings.Enabled;
            MasteringTargetIndex = settings.TargetIndex;
            MasteringGlueAmount = settings.GlueAmount;
            MasteringCeilingDbfs = settings.CeilingDbfs;
            MasteringMaxRideDb = settings.MaxRideDb;
            MasteringInputGainDb = settings.InputGainDb;
            MasteringHighPassHz = settings.HighPassHz;
            MasteringLowPassHz = settings.LowPassHz;
            MasteringLowShelfDb = settings.LowShelfDb;
            MasteringPresenceDb = settings.PresenceDb;
            MasteringHighShelfDb = settings.HighShelfDb;
            MasteringStereoWidth = settings.StereoWidth;
            MasterLimiterEnabled = settings.LimiterEnabled;
            MasteringGlueRatio = settings.GlueRatio;
            MasteringGlueAttackMs = settings.GlueAttackMs;
            MasteringGlueReleaseMs = settings.GlueReleaseMs;
            MasteringGlueMakeupDb = settings.GlueMakeupDb;
            MasteringGlueMultiband = settings.GlueMultiband;
            MasteringGlueBandLowDb = settings.GlueBandLowDb;
            MasteringGlueBandMidDb = settings.GlueBandMidDb;
            MasteringGlueBandHighDb = settings.GlueBandHighDb;
        }
        finally
        {
            _suppressMasteringSync = false;
        }

        if (IsMasteringCompareA)
        {
            _masteringCompareA = settings;
        }
        else
        {
            _masteringCompareB = settings;
        }

        RefreshAudioReadoutBindings();
        RefreshMasteringStageBindings();
        RefreshTransportState();
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    // ---- B2 operator-saved presets (save/rename/delete beside the built-ins) ----

    private MasteringUserPreset? FindSelectedMasteringUserPreset() =>
        MasteringUserPresets.FirstOrDefault(preset =>
            string.Equals(preset.Id, SelectedMasteringUserPresetId, StringComparison.Ordinal));

    [RelayCommand]
    private void SaveMasteringUserPreset()
    {
        if (MasteringPresetLibrary.Save(
                MasteringUserPresets.ToList(), MasteringPresetNameInput, CaptureMasteringSettings())
            is not { } result)
        {
            CommandStatus = MasteringPresetLibrary.IsBuiltInName(MasteringPresetNameInput)
                ? "That name belongs to a built-in starting point — pick another."
                : "Preset not saved — enter a short name (built-in names are reserved).";
            return;
        }

        ReplaceMasteringUserPresets(result.Presets);
        SelectedMasteringUserPresetId = result.Saved.Id;
        SaveProductionOutputPreferences();
        CommandStatus = $"Master preset \"{result.Saved.Name}\" saved.";
    }

    [RelayCommand]
    private void ApplyMasteringUserPreset(string? presetId)
    {
        var preset = MasteringUserPresets.FirstOrDefault(candidate =>
            string.Equals(candidate.Id, presetId ?? SelectedMasteringUserPresetId, StringComparison.Ordinal));
        if (preset is null)
        {
            CommandStatus = "Select a saved master preset first.";
            return;
        }

        SelectedMasteringUserPresetId = preset.Id;
        ApplyMasteringSettings(preset.Settings);
        CommandStatus = $"Master preset \"{preset.Name}\" applied to comparison {_masteringCompareSlot}.";
    }

    [RelayCommand]
    private void RenameMasteringUserPreset()
    {
        if (FindSelectedMasteringUserPreset() is not { } selected)
        {
            CommandStatus = "Select a saved master preset to rename.";
            return;
        }

        if (MasteringPresetLibrary.Rename(MasteringUserPresets.ToList(), selected.Id, MasteringPresetNameInput)
            is not { } result)
        {
            CommandStatus = "Rename failed — the new name is empty, reserved, or already in use.";
            return;
        }

        ReplaceMasteringUserPresets(result.Presets);
        SelectedMasteringUserPresetId = result.Renamed.Id;
        SaveProductionOutputPreferences();
        CommandStatus = $"Master preset renamed to \"{result.Renamed.Name}\".";
    }

    [RelayCommand]
    private void DeleteMasteringUserPreset()
    {
        if (FindSelectedMasteringUserPreset() is not { } selected ||
            MasteringPresetLibrary.Delete(MasteringUserPresets.ToList(), selected.Id) is not { } result)
        {
            CommandStatus = "Select a saved master preset to delete.";
            return;
        }

        ReplaceMasteringUserPresets(result.Presets);
        SelectedMasteringUserPresetId = null;
        SaveProductionOutputPreferences();
        CommandStatus = $"Master preset \"{selected.Name}\" deleted.";
    }

    private void ReplaceMasteringUserPresets(IEnumerable<MasteringUserPreset> presets)
    {
        // User-action rate only (save/rename/delete/load) — never snapshot rate.
        MasteringUserPresets.Clear();
        foreach (var preset in presets)
        {
            MasteringUserPresets.Add(preset);
        }

        OnPropertyChanged(nameof(HasMasteringUserPresets));
    }

    public bool HasMasteringUserPresets => MasteringUserPresets.Count > 0;

    partial void OnAudioMonitoringEnabledChanged(bool value)
    {
        if (value && AudioMonitorVolume <= 0)
        {
            AudioMonitorVolume = DefaultAudioMonitorVolume;
            return;
        }

        OnAudioMonitorSettingsChanged();
    }

    partial void OnSelectedAudioMonitorDeviceIdChanged(string value) => OnAudioMonitorSettingsChanged();

    partial void OnAudioMonitorVolumeChanged(double value) => OnAudioMonitorSettingsChanged();

    private bool _applyingLowerThirdTimingPreset;

    partial void OnSelectedLowerThirdTimingPresetChanged(string value)
    {
        if (string.Equals(value, "Custom", StringComparison.Ordinal)) return;
        var timing = value switch
        {
            "Smooth" => (BuildIn: 420d, BuildOut: 320d),
            "Gentle" => (BuildIn: 700d, BuildOut: 550d),
            _ => (BuildIn: 220d, BuildOut: 160d)
        };
        _applyingLowerThirdTimingPreset = true;
        LowerThirdBuildInMs = timing.BuildIn;
        LowerThirdBuildOutMs = timing.BuildOut;
        _applyingLowerThirdTimingPreset = false;
        ApplyProgramLowerThirdTimingChange();
    }

    partial void OnLowerThirdBuildInMsChanged(double value)
    {
        var normalized = NormalizeLowerThirdTimingMs(value);
        if (!value.Equals(normalized))
        {
            LowerThirdBuildInMs = normalized;
            return;
        }

        if (!_applyingLowerThirdTimingPreset)
        {
            SelectedLowerThirdTimingPreset = "Custom";
            ApplyProgramLowerThirdTimingChange();
        }
    }

    partial void OnLowerThirdBuildOutMsChanged(double value)
    {
        var normalized = NormalizeLowerThirdTimingMs(value);
        if (!value.Equals(normalized))
        {
            LowerThirdBuildOutMs = normalized;
            return;
        }

        if (!_applyingLowerThirdTimingPreset)
        {
            SelectedLowerThirdTimingPreset = "Custom";
            ApplyProgramLowerThirdTimingChange();
        }
    }

    private void ApplyProgramLowerThirdTimingChange()
    {
        OnPropertyChanged(nameof(LowerThirdTimingSummary));
        OnPropertyChanged(nameof(StudioLowerThirdToolTip));
        SaveProductionOutputPreferences();

        if (!ProgramLowerThirdKey.IsVisible)
        {
            return;
        }

        ProgramLowerThirdKey = ProgramLowerThirdKey with
        {
            BuildInMs = NormalizeLowerThirdTimingMs(LowerThirdBuildInMs),
            BuildOutMs = NormalizeLowerThirdTimingMs(LowerThirdBuildOutMs)
        };
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnProgramLowerThirdEnabledChanged(bool value)
    {
        RefreshProgramLowerThirdKeyPosition();
        OnPropertyChanged(nameof(StudioLowerThirdButtonLabel));
        OnPropertyChanged(nameof(StudioLowerThirdCompactLabel));
        OnPropertyChanged(nameof(StudioLowerThirdCompactStatus));
        OnPropertyChanged(nameof(StudioLowerThirdSourceLabel));
        OnPropertyChanged(nameof(StudioLowerThirdToolTip));
    }

    partial void OnPreviewSceneBackgroundAssetIdChanged(string value)
    {
        if (_refreshingSceneBackgroundSelection)
        {
            return;
        }

        if(TrySetWorkspaceBackground(value))return;
        var selection = SceneBackgroundSelectionService.ApplySelection(
            PreviewSceneId,
            value,
            _sceneBackgroundAssetIds,
            FindMediaAsset,
            IsVisualMediaAsset);
        SaveProductionOutputPreferences();
        CommandStatus = selection.HasBackground
            ? $"{selection.AssetName ?? selection.SelectedAssetId} set as SuperSource background for {PreviewScene.Name}"
            : $"SuperSource background cleared for {PreviewScene.Name}";

        NotifySceneBackgroundChanged();
        SchedulePreviewRoutingRefresh();
        if (SceneBackgroundSelectionService.SelectionAffectsProgramScene(PreviewSceneId, ActiveSceneId))
        {
            _ = TrySyncMediaCoreAsync();
        }
    }

    partial void OnLocalAudioSourceEnabledChanged(bool value)
    {
        if (value)
        {
            var resolvedLocalDeviceId = ResolveLocalAudioSourceDeviceId(SelectedLocalAudioCaptureDeviceId, AudioCaptureDevices);
            if (!string.Equals(resolvedLocalDeviceId, SelectedLocalAudioCaptureDeviceId, StringComparison.Ordinal))
            {
                SelectedLocalAudioCaptureDeviceId = resolvedLocalDeviceId;
                return;
            }
        }

        BuildAudioRoutingMatrix();
        RefreshAudioParticipantRows();
        RefreshLocalAudioSourceBindings();
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnSelectedLocalAudioCaptureDeviceIdChanged(string value)
    {
        BuildAudioRoutingMatrix();
        RefreshAudioParticipantRows();
        RefreshLocalAudioSourceBindings();
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    partial void OnSelectedAudioProcessingTargetIdChanged(string value)
    {
        OnPropertyChanged(nameof(SelectedAudioProcessingTarget));
        OnPropertyChanged(nameof(SelectedAudioProcessingTargetLabel));
        OnPropertyChanged(nameof(SelectedAudioProcessingTargetKindLabel));
        OnPropertyChanged(nameof(SelectedAudioProcessingTargetDetail));
        OnPropertyChanged(nameof(SelectedAudioProcessingInsertLabel));
        OnPropertyChanged(nameof(ProcessingBridgeStatusLabel));
        RefreshSelectedAudioProcessingSlots();
    }

    partial void OnFfmpegBinDirectoryChanged(string value)
    {
        ApplyFfmpegRuntimeEnvironment(value);
        OnPropertyChanged(nameof(FfmpegRuntimeStatus));
        OnPropertyChanged(nameof(FfmpegOperatorStatus));
        SaveProductionOutputPreferences();
    }

    partial void OnStreamRtmpEnabledChanged(bool value) => OnStreamOutputOptionChanged();

    partial void OnNdiOutputEnabledChanged(bool value)
    {
        RefreshNdiOutputStatusLabel();
        if (_applyingNdiOutput) return;
        // A direct set (a two-way binding) follows SetNdiOutput's rule: never on while invalid.
        if (value && ValidateNdiOutput() is { } refusal)
        {
            TurnNdiOutputOff(refusal);
            return;
        }

        if (value) NdiOutputStatusReason = null;
        OnPropertyChanged(nameof(StreamNdiSummary));
        SaveProductionOutputPreferences();
        RunNdiOutputSync(value ? "ndi-on" : "ndi-off");
    }

    partial void OnStreamSrtEnabledChanged(bool value) => OnStreamOutputOptionChanged();

    partial void OnStreamRtmpProtocolChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnStreamOutputOptionChanged();
    }

    partial void OnStreamRtmpServerUrlChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamRtmpStreamKeyChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamNdiProgramNameChanged(string value)
    {
        // "Live · {name}" names the program source; a rename must not wait for the next snapshot.
        RefreshNdiOutputStatusLabel();
        OnNdiOutputOptionChanged();
    }

    partial void OnStreamNdiGroupNameChanged(string value) => OnNdiOutputOptionChanged();

    partial void OnStreamNdiGraphicsKeyEnabledChanged(bool value)
    {
        // A core that cannot carry the key: revert ONLY the key toggle and say why. The key is
        // never part of stream validation, so this can never stop the running stream.
        if (value && !_applyingStreamDestination && CoreHasNdiGraphicsKey() == false)
        {
            OutputStatus = "NDI graphics key is not available in this native core build (missing ndi-graphics-output).";
            StreamNdiGraphicsKeyEnabled = false;
            return;
        }
        OnNdiOutputOptionChanged();
    }

    partial void OnStreamNdiGraphicsNameChanged(string value) => OnNdiOutputOptionChanged();

    partial void OnStreamSrtModeChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamSrtHostChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamSrtPortChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamSrtLatencyMsChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamSrtStreamIdChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamSrtKeyLengthChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnStreamSrtPassphraseChanged(string value) => OnStreamOutputOptionChanged();

    partial void OnOutputStatusChanged(string value)
    {
        OnPropertyChanged(nameof(OutputStatusBrief));
        OnPropertyChanged(nameof(OutputOperatorStatus));
        OnPropertyChanged(nameof(OutputStatusDetailsLabel));
        OnPropertyChanged(nameof(OutputStatusDetailsVisibility));
    }

    partial void OnCanvasResolutionChanged(string value)
    {
        if (string.IsNullOrWhiteSpace(value))
        {
            // A ComboBox re-bind can write null; never let it reach the profile.
            // Backing field, not the setter: no save, scene sync or log for an identical profile.
            _canvasResolution = _lastGoodCanvasResolution;
            OnPropertyChanged(nameof(CanvasResolution));
            return;
        }

        _lastGoodCanvasResolution = value;
        if (!_applyingGpuTierDefaults && GpuTierPolicy.FormatCanvasChangeLog(value) is { } line) LaunchLog.Write(line);
        OnOutputProfileChanged();
    }

    partial void OnCanvasFpsChanged(string value) => OnOutputProfileChanged();

    partial void OnStreamRenderResolutionChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamRenderFpsChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamVideoCodecChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamTargetBitrateMbpsChanged(double value)
    {
        var normalized = NormalizeStreamTargetBitrateMbps(value);
        if (!value.Equals(normalized))
        {
            StreamTargetBitrateMbps = normalized;
            return;
        }

        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamAudioBitrateKbpsChanged(double value)
    {
        var normalized = NormalizeAudioBitrateKbps(value);
        if (!value.Equals(normalized))
        {
            StreamAudioBitrateKbps = normalized;
            return;
        }

        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamEncoderModeChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamPlatformProfileIdChanged(string value)
    {
        OnPropertyChanged(nameof(StreamPlatformProfileSummary));
        var profile = StreamingProfileCatalog.Find(value);
        if (_applyingStreamingProfile || profile.Id == StreamingProfileCatalog.CustomProfileId)
        {
            SaveProductionOutputPreferences();
            return;
        }

        _applyingStreamingProfile = true;
        try
        {
            StreamRenderResolution = profile.Resolution;
            StreamRenderFps = profile.Fps;
            StreamVideoCodec = profile.VideoCodec;
            StreamTargetBitrateMbps = profile.TargetBitrateMbps;
            StreamAudioBitrateKbps = profile.AudioBitrateKbps;
            StreamKeyframeIntervalSeconds = profile.KeyframeIntervalSeconds;
            StreamRateControl = profile.RateControl;
            StreamH264Profile = profile.H264Profile;
            StreamBFrames = profile.BFrames;
            StreamAllowEnhancedRtmp = profile.AllowEnhancedRtmp;
        }
        finally
        {
            _applyingStreamingProfile = false;
        }

        OnOutputProfileChanged();
    }

    partial void OnStreamKeyframeIntervalSecondsChanged(double value)
    {
        var normalized = Math.Round(Math.Clamp(value, 0.5, 10), 1);
        if (!value.Equals(normalized))
        {
            StreamKeyframeIntervalSeconds = normalized;
            return;
        }
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamRateControlChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamH264ProfileChanged(string value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamBFramesChanged(double value)
    {
        var normalized = Math.Round(Math.Clamp(value, 0, 4));
        if (!value.Equals(normalized))
        {
            StreamBFrames = normalized;
            return;
        }
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnStreamAllowEnhancedRtmpChanged(bool value)
    {
        if (_applyingStreamingProfile) return;
        MarkStreamingProfileCustom();
        OnOutputProfileChanged();
    }

    partial void OnRecordingRenderResolutionChanged(string value) => OnOutputProfileChanged();

    partial void OnRecordingRenderFpsChanged(string value) => OnOutputProfileChanged();

    partial void OnRecordingVideoCodecChanged(string value) => OnOutputProfileChanged();

    partial void OnRecordingTargetBitrateMbpsChanged(double value)
    {
        var normalized = NormalizeOutputTargetBitrateMbps(value);
        if (!value.Equals(normalized))
        {
            RecordingTargetBitrateMbps = normalized;
            return;
        }

        OnOutputProfileChanged();
    }

    partial void OnRecordingAudioBitrateKbpsChanged(double value)
    {
        var normalized = NormalizeAudioBitrateKbps(value);
        if (!value.Equals(normalized))
        {
            RecordingAudioBitrateKbps = normalized;
            return;
        }

        OnOutputProfileChanged();
    }

    partial void OnRecordingTargetFolderChanged(string value) => OnRecordingOutputOptionChanged();
    partial void OnRecordingWriteQueueDepthChanged(double value)
    {
        var normalized = double.IsFinite(value) ? Math.Floor(Math.Clamp(value, 4, 30)) : 10;
        if (value != normalized) { RecordingWriteQueueDepth = normalized; return; }
        OnRecordingOutputOptionChanged();
    }

    partial void OnRecordingFilenamePrefixChanged(string value) => OnRecordingOutputOptionChanged();

    partial void OnRecordingFormatChanged(string value) => OnRecordingOutputOptionChanged();

    partial void OnRecordingQualityChanged(string value) => OnRecordingOutputOptionChanged();

    partial void OnActiveTabChanged(StudioTab value)
    {
        EditNavigationTabChanged?.Invoke(value);
        foreach (var name in StudioTabPlumbing.ActiveTabDependentProperties)
        {
            OnPropertyChanged(name);
        }
        OnActiveTabChangedForComms(value);

        if (value == StudioTab.Inputs)
        {
            _ = RefreshCaptureDevicesAsync();
        }
        else if (value == StudioTab.Routing)
        {
            BuildAudioRoutingMatrix();
            BuildVideoRoutingMatrix();
        }
        else if (value == StudioTab.Media)
        {
            RefreshMediaBin();
        }
    }

    partial void OnActiveSceneIdChanged(string oldValue, string value)
    {
        if (!_scenes.Any(scene => string.Equals(scene.Id, value, StringComparison.Ordinal)))
        {
            // Never let a transient selection reset poison the program bus.
            if (_scenes.Any(scene => string.Equals(scene.Id, oldValue, StringComparison.Ordinal)))
            {
                ActiveSceneId = oldValue;
            }
            return;
        }
        RefreshSceneItems();
        RefreshMukanaHandsPanel();
        OnPropertyChanged(nameof(ProgramScene));
        OnPropertyChanged(nameof(ProgramSceneSummary));
        OnPropertyChanged(nameof(SceneRailDisplaySummary));
        OnPropertyChanged(nameof(CanTake));
        TakeCommand.NotifyCanExecuteChanged();
        SchedulePreviewRoutingRefresh();
    }

    partial void OnPreviewSceneIdChanged(string value)
    {
        // Replacing SceneItems briefly drives the bound ComboBox selection to
        // null. Never run scene refresh against that transient invalid key.
        if (string.IsNullOrWhiteSpace(value) ||
            !_scenes.Any(scene => string.Equals(scene.Id, value, StringComparison.Ordinal)))
        {
            SchedulePreviewSceneSelectionRestore();
            return;
        }

        LaunchLog.WriteVerbose($"scene-selection phase=begin scene={value} gallery={PreviewScene.DynamicGallery is not null} participants={RoomVideoParticipants.Count}");
        _workspacePreviewScene = null;
        _lastValidPreviewSceneId = value;
        RefreshMukanaHandsPanel(clearMessage: true);
        MagicScene.NotifyPreviewSceneChanged();
        // S2b: cueing a different scene abandons any uncommitted edits to the
        // live scene (the draft belongs to the previously cued scene).
        DiscardLivePreviewDraft();
        RestoreSavedWorkspacePreview(value);
        SceneBuilderName = PreviewScene.Name;
        NotifyDynamicGalleryPropertiesChanged();
        LaunchLog.WriteVerbose($"scene-selection phase=refresh-items scene={value}");
        RefreshSceneItems();
        LaunchLog.WriteVerbose($"scene-selection phase=refresh-background scene={value}");
        RefreshSceneBackgroundSelection();
        OnPropertyChanged(nameof(PreviewScene));
        OnPropertyChanged(nameof(PreviewSceneSummary));
        OnPropertyChanged(nameof(SceneRailDisplaySummary));
        OnPropertyChanged(nameof(CanTake));
        TakeCommand.NotifyCanExecuteChanged();
        LaunchLog.WriteVerbose($"scene-selection phase=schedule-routing scene={value}");
        SchedulePreviewRoutingRefresh();
        // Push the newly-selected PREVIEW scene graph to the core so it composites the
        // multi-layer preview bus (mirrors how program scene changes sync). Discrete user
        // action, so a single sync — no flood. A skip for backpressure re-arms through the
        // production-sync retry worker (see SyncPreviewSceneChangeAsync).
        if (_bridge.Running && _bridge.Profile is not null && _takeMutationDepth == 0)
        {
            LaunchLog.WriteVerbose($"scene-selection phase=sync-start scene={value}");
            _ = SyncPreviewSceneChangeAsync();
        }
        LaunchLog.WriteVerbose($"scene-selection phase=queued scene={value}");
        // #1383: a media layer whose size became known since it was added (or that predates the rule) gets the
        // Fit + blur default now that its scene is on Preview; a live scene's change waits in the draft for Take.
        if (_takeMutationDepth == 0) ApplyMediaFitDefaultsToPreview();
    }

    private void SchedulePreviewSceneSelectionRestore()
    {
        if (_previewSceneSelectionRestoreScheduled)
        {
            return;
        }

        _previewSceneSelectionRestoreScheduled = true;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            _previewSceneSelectionRestoreScheduled = false;
            if (_scenes.Any(scene => string.Equals(scene.Id, PreviewSceneId, StringComparison.Ordinal)))
            {
                return;
            }

            var fallback = _scenes.FirstOrDefault(scene =>
                    string.Equals(scene.Id, _lastValidPreviewSceneId, StringComparison.Ordinal)) ??
                _scenes.FirstOrDefault(scene =>
                    string.Equals(scene.Id, ActiveSceneId, StringComparison.Ordinal)) ??
                _scenes.FirstOrDefault();
            if (fallback is not null)
            {
                PreviewSceneId = fallback.Id;
            }
        }, "scene-selection.restore");
    }

    // A skip for backpressure is NOT delivered, and with Engine off nothing repeats the preview
    // scene (no spine sync; the core poll is empty). Re-arm through the production-sync retry
    // worker, or the operator can Take a scene the core never composited in Preview (T1.5 review).
    private Task SyncPreviewSceneChangeAsync() =>
        SingleSendBackpressure.RunAsync(
            () => SyncActiveSceneAsync("preview-scene-change"),
            onSkipped: () => QueueProductionSyncRetry("preview-scene-change"),
            onFailed: ex => LaunchLog.WriteException("preview-scene sync failed", ex));

    partial void OnSelectedParticipantIdChanged(string? value)
    {
        _surfaces.SetPreviewParticipant(value);
        RefreshParticipantListItems();
        OnPropertyChanged(nameof(SelectedParticipant));
        OnPropertyChanged(nameof(SelectedAudioMix));
        OnPropertyChanged(nameof(SelectedGainLabel));
        OnPropertyChanged(nameof(SelectedManualGainLabel));
        OnPropertyChanged(nameof(SelectedMuteButtonLabel));
        OnPropertyChanged(nameof(SelectedOutputLevel));
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        OnPropertyChanged(nameof(VstBridgeStatusLabel));
        NotifySelectedRackChanged();  // C2 rack follows the selected channel
        RefreshAudioParticipantSelectionRows();
    }

    partial void OnProgramSurfaceChanged(VideoSurfaceState value)
    {
        OnPropertyChanged(nameof(ProgramResolutionLabel));
        RefreshTransportState();
    }

    partial void OnProgramLowerThirdKeyChanged(LowerThirdKeyState value)
    {
        OnPropertyChanged(nameof(LowerThirdKeyStatus));
        OnPropertyChanged(nameof(LowerThirdKeySummary));
        OnPropertyChanged(nameof(StudioLowerThirdButtonLabel));
        OnPropertyChanged(nameof(StudioLowerThirdCompactLabel));
        OnPropertyChanged(nameof(StudioLowerThirdCompactStatus));
        OnPropertyChanged(nameof(StudioLowerThirdSourceLabel));
        OnPropertyChanged(nameof(StudioLowerThirdToolTip));
    }

    partial void OnTakeTransitionModeChanged(string value)
    {
        var normalized = NormalizeTakeTransitionMode(value);
        if (!string.Equals(value, normalized, StringComparison.Ordinal))
        {
            TakeTransitionMode = normalized;
            return;
        }

        OnPropertyChanged(nameof(TakeTransitionLabel));
        OnPropertyChanged(nameof(TakeToolTip));
        OnPropertyChanged(nameof(IsSmartMoveTakeTransition));
    }

    partial void OnSmartMoveDurationMsChanged(int value) => OnPropertyChanged(nameof(TakeToolTip));

    partial void OnTransitionDurationMsChanged(int value) => OnPropertyChanged(nameof(TakeToolTip));

    private static string NormalizeTakeTransitionMode(string? transitionMode) =>
        TakeTransitionChoice.Normalize(transitionMode);

    /// <summary>True while Smart move is the Take transition (the picker shows its Time choices only then).</summary>
    public bool IsSmartMoveTakeTransition => TakeTransitionMode == "smart-move";

    // The top-right toggle controls the Zoom CAPTURE SUBSCRIPTION, not the media core.
    // The media core / compositor is always on (started on join, stopped on leave) so
    // the program/preview surfaces always show the live compositor output. Toggling here
    // only subscribes/unsubscribes the raw Zoom ingest spine sync. Orchestration lives in
    // TransportCoordinator.ToggleEngineAsync (PR2 strangler); this stays the generated
    // [RelayCommand] so XAML x:Bind + the external NotifyCanExecuteChanged pokes are unchanged.
    [RelayCommand(CanExecute = nameof(CanToggleCapture))]
    private Task ToggleEngineAsync() => _transportCoordinator.ToggleEngineAsync();

    [RelayCommand]
    private void SelectScene(string sceneId)
    {
        var scene = Scenes.FirstOrDefault(scene => string.Equals(scene.Id, sceneId, StringComparison.Ordinal));
        if (scene is null)
        {
            CommandStatus = "Select an available scene to queue on preview";
            return;
        }
        MagicScene.NotifyManualSceneSelection();
        PreviewSceneId = sceneId;
        CommandStatus = $"{scene.Name} queued on preview";
        SchedulePreviewRoutingRefresh();
    }

    [RelayCommand]
    private void RemoveScene(string sceneId)
    {
        // #1070: catalog and custom scenes alike; only the on-air scene and the
        // last visible scene are protected.
        if (SceneRemovalRefusal(sceneId) is { } refusal)
        {
            CommandStatus = refusal;
            return;
        }

        var scene = _scenes.FirstOrDefault(item => string.Equals(item.Id, sceneId, StringComparison.Ordinal));
        if (scene is null)
        {
            return;
        }

        PreviewSceneId = SceneCatalogPolicy.PreviewAfterRemoval(sceneId, PreviewSceneId, ActiveSceneId);

        _scenes.Remove(scene);
        _sceneRoutes.Remove(sceneId);
        CommandStatus = SceneCatalogPolicy.IsCatalogScene(sceneId)
            ? $"{scene.Name} removed - New scene or Restore starter scenes brings it back"
            : $"{scene.Name} removed";
        RefreshSceneItems();
        RefreshProductionReadouts();
        SaveProductionOutputPreferences();
    }

    /// <summary>
    /// #1070: re-seed any catalog scene (Intro through Closing) the operator removed. Each
    /// comes back at its catalog position with fresh starter routes; existing scenes, Program
    /// and Preview are untouched. Clears the persisted removal set on save.
    /// </summary>
    [RelayCommand]
    private void RestoreStarterScenes()
    {
        var missing = SceneCatalogPolicy.MissingCatalogScenes(_scenes);
        if (missing.Count == 0)
        {
            CommandStatus = SceneCatalogPolicy.RestoreStatus([]);
            return;
        }

        foreach (var (catalogScene, insertIndex) in missing)
        {
            _scenes.Insert(Math.Min(insertIndex, _scenes.Count), catalogScene);
            _sceneRoutes[catalogScene.Id] = SceneRoutingService
                .GetStarterRoutes(catalogScene)
                .Select(route => route.Clone())
                .ToList();
        }

        CommandStatus = SceneCatalogPolicy.RestoreStatus(missing.Select(entry => entry.Scene.Name).ToList());
        RefreshSceneItems();
        RefreshProductionReadouts();
        SaveProductionOutputPreferences();
    }

    /// <summary>
    /// Launch-time half of #1070: drop the catalog scenes the operator removed in an earlier
    /// session. Runs from ApplyProductionOutputPreferences, before the core is up, so Program
    /// and Preview still sit on their construction defaults; when one of those defaults is in
    /// the removed set it is moved to the first surviving scene through the backing fields
    /// (the O1 vcam pattern: the setters would schedule core syncs the bridge cannot take yet).
    /// </summary>
    private void ApplyPersistedCatalogSceneRemovals(IReadOnlyList<string> removedCatalogSceneIds)
    {
        var removals = SceneCatalogPolicy.RemovalsToApply(_scenes, removedCatalogSceneIds, IsInternalMultiviewSoloScene);
        if (removals.Count == 0)
        {
            return;
        }

        var survivor = SceneCatalogPolicy.SurvivorAfterRemovals(_scenes, removals, IsInternalMultiviewSoloScene);
        if (survivor is null)
        {
            return;
        }

        var relocation = SceneCatalogPolicy.RelocateAfterRemovals(removals, _activeSceneId, _previewSceneId, survivor);
        if (!string.Equals(relocation.ActiveSceneId, _activeSceneId, StringComparison.Ordinal))
        {
            _activeSceneId = relocation.ActiveSceneId;
            OnPropertyChanged(nameof(ActiveSceneId));
        }

        if (!string.Equals(relocation.PreviewSceneId, _previewSceneId, StringComparison.Ordinal))
        {
            _previewSceneId = relocation.PreviewSceneId;
            _lastValidPreviewSceneId = relocation.PreviewSceneId;
            OnPropertyChanged(nameof(PreviewSceneId));
        }

        foreach (var sceneId in removals)
        {
            var scene = _scenes.FirstOrDefault(item => string.Equals(item.Id, sceneId, StringComparison.Ordinal));
            if (scene is not null)
            {
                _scenes.Remove(scene);
            }

            _sceneRoutes.Remove(sceneId);
        }

        LaunchLog.Write($"scenes: {removals.Count} removed catalog scene(s) stay removed ({string.Join(",", removals)})");
        RefreshSceneItems();
    }

    [RelayCommand]
    private void PreviewMultiviewTile(ParticipantSurfaceTile? tile)
    {
        if (tile is not { IsEmpty: false })
        {
            return;
        }

        var sceneId = ActiveSceneId == MultiviewSoloSceneAId
            ? MultiviewSoloSceneBId
            : MultiviewSoloSceneAId;
        var scene = EnsureMultiviewSoloScene(sceneId);
        var routes = GetMutableRoutes(scene.Id);
        routes.Clear();
        routes.Add(BuildSoloRoute(scene.Id, tile));

        var previousPreviewSceneId = PreviewSceneId;
        PreviewSceneId = scene.Id;
        if (string.Equals(previousPreviewSceneId, scene.Id, StringComparison.Ordinal) && _bridge.Running)
        {
            // Re-cue into the SAME solo scene (program isn't on a solo scene, so every click
            // reuses one id): only the ROUTES changed, the PreviewSceneId setter no-oped, and
            // the core sync fires only on a scene-id change — so push the route change
            // explicitly or the PREVIEW bus keeps compositing the previous source.
            _ = SyncPreviewSceneChangeAsync();
        }

        OnPropertyChanged(nameof(PreviewSceneSummary));
        OnPropertyChanged(nameof(SceneRailDisplaySummary));
        CommandStatus = $"{tile.Participant.Name} queued as manual one-up preview";
        SchedulePreviewRoutingRefresh();
    }

    // Multiviewer drag-drop reorder: dragging one source tile onto another swaps the two Show
    // Input SLOT ASSIGNMENTS (the wall order IS the slot order), then the normal show-input
    // change path re-syncs the core layout, persistence, and the overlay tile rects.
    [RelayCommand]
    private void SwapMultiviewTiles(MultiviewTileSwapRequest? request)
    {
        if (request is null || request.FromSlot == request.ToSlot)
        {
            return;
        }

        var from = ShowInputs.FirstOrDefault(slot => slot.SlotNumber == request.FromSlot);
        var to = ShowInputs.FirstOrDefault(slot => slot.SlotNumber == request.ToSlot);
        if (from is null || to is null)
        {
            return;
        }

        ShowInputRosterService.SwapSlotAssignments(from, to);
        // One line per operator gesture — cheap, and invaluable when reconstructing a show.
        LaunchLog.Write($"mv-drag: swapped slot{request.FromSlot}<->slot{request.ToSlot} " +
            $"now slot{from.SlotNumber}={from.Kind}/{from.CaptureDeviceId}{from.ParticipantId} slot{to.SlotNumber}={to.Kind}/{to.CaptureDeviceId}{to.ParticipantId}");
        CommandStatus = $"Inputs {request.FromSlot} and {request.ToSlot} swapped on the multiviewer.";
    }

    public bool CanTake =>
        _transportCoordinator?.GuardedTakePending == true || (_graphicsPlayout?.LayoutPreparing != true &&
        Scenes.Any(scene => string.Equals(scene.Id, PreviewSceneId, StringComparison.Ordinal)) &&
        Scenes.Any(scene => string.Equals(scene.Id, ActiveSceneId, StringComparison.Ordinal)) &&
        (_graphicsPlayout?.PreparedLayout is not null || PreviewSceneId != ActiveSceneId || HasPendingPreviewTake));

    public string TakeTransitionLabel => TakeTransitionChoice.Label(TakeTransitionMode);

    public string TakeToolTip =>
        $"Take Preview to Program using {TakeTransitionLabel}, then swap the previous Program back to Preview.";

    private static string NewCustomSceneId() =>
        $"custom-{Guid.NewGuid():N}".Substring(0, "custom-".Length + 8);

    private Scene EnsureMultiviewSoloScene(string sceneId)
    {
        if (Scenes.FirstOrDefault(scene => scene.Id == sceneId) is { } existing)
        {
            return existing;
        }

        var scene = new Scene
        {
            Id = sceneId,
            Name = "Manual one-up",
            Layout = ManualOneUpLayout,
            Automation = "Manual source selection"
        };

        _scenes.Add(scene);
        _sceneRoutes[scene.Id] = [];
        RefreshSceneItems();
        return scene;
    }

    private static SourceRoute BuildSoloRoute(string sceneId, ParticipantSurfaceTile tile)
    {
        var participantId = tile.Participant.Id;
        var isCaptureDevice = participantId.StartsWith("capture:", StringComparison.Ordinal);
        return new SourceRoute
        {
            Id = $"{sceneId}-1",
            Mode = isCaptureDevice ? SourceRouteMode.CaptureDevice : SourceRouteMode.Fixed,
            ParticipantId = isCaptureDevice ? null : participantId,
            CaptureDeviceId = isCaptureDevice ? participantId["capture:".Length..] : null,
            AudioRole = SourceAudioRole.Isolated,
            CanvasRect = new NormalizedCanvasRect
            {
                X = 0,
                Y = 0,
                Width = 1,
                Height = 1
            },
            ZIndex = 0
        };
    }

    [RelayCommand]
    private void DuplicateScene(string? sceneId)
    {
        var source = _scenes.FirstOrDefault(scene => string.Equals(scene.Id, sceneId, StringComparison.Ordinal));
        if (source is null)
        {
            return;
        }

        var newId = NewCustomSceneId();
        var scene = new Scene
        {
            Id = newId,
            Name = ScenePersistenceService.MakeUniqueSceneName($"{source.Name} copy", _scenes.Select(s => s.Name)),
            Layout = source.Layout,
            Automation = source.DynamicGallery is null ? "Custom canvas" : "Auto-reflow Zoom gallery",
            DynamicGallery = source.DynamicGallery?.Clone()
        };

        _scenes.Add(scene);
        _sceneRoutes[newId] = GetMutableRoutes(source.Id)
            .Select(route => route.Clone())
            .ToList();

        RefreshSceneItems();
        PreviewSceneId = newId;
        CommandStatus = $"{scene.Name} duplicated from {source.Name} and cued on preview";
        SchedulePreviewRoutingRefresh();
        SaveProductionOutputPreferences();
    }

    [RelayCommand]
    private void SaveScene(string? name)
    {
        var trimmed = string.IsNullOrWhiteSpace(name) ? null : name.Trim();
        if (trimmed is null)
        {
            UpdateScene(PreviewScene.Name);
            return;
        }

        var existing = _scenes.FirstOrDefault(
            s => trimmed is not null && string.Equals(s.Name, trimmed, StringComparison.OrdinalIgnoreCase));

        if (existing is not null)
        {
            // No silent clobber (scenes redesign S2): Save used to overwrite a
            // same-named scene's routes without warning. Overwriting is the
            // explicit Update action.
            CommandStatus = $"{existing.Name} already exists - use Update scene to overwrite it, or choose a new name";
            return;
        }

        var sceneNumber = _scenes.Count(s => s.Id.StartsWith("custom-", StringComparison.Ordinal)) + 1;
        var newId = NewCustomSceneId();
        var scene = new Scene
        {
            Id = newId,
            Name = trimmed ?? $"Saved scene {sceneNumber}",
            Layout = PreviewScene.Layout,
            Automation = PreviewScene.DynamicGallery is null ? "Custom canvas" : "Auto-reflow Zoom gallery",
            DynamicGallery = PreviewScene.DynamicGallery?.Clone()
        };

        _scenes.Add(scene);
        _sceneRoutes[newId] = GetPreviewEditableRoutes()
            .Select(route => route.Clone())
            .ToList();

        RefreshSceneItems();
        PreviewSceneId = newId;
        CommandStatus = $"{scene.Name} saved from canvas";
        SchedulePreviewRoutingRefresh();
        SaveProductionOutputPreferences();
    }

    [RelayCommand]
    private void UpdateScene(string? name)
    {
        var scene = PreviewScene;
        var trimmed = string.IsNullOrWhiteSpace(name) ? scene.Name : name.Trim();
        var updatesProgramScene = string.Equals(scene.Id, ActiveSceneId, StringComparison.Ordinal);
        // Snapshot the resolved route LIST before
        // CopyPreviewRoutesToScene rewrites it: the go-live ledger compares before vs after,
        // resolved exactly as the Take path does (a Show Input slot can resolve to media).
        var previousProgramRoutes = updatesProgramScene
            ? GetResolvedProgramRoutes()
            : [];
        var duplicate = _scenes.FirstOrDefault(item =>
            !string.Equals(item.Id, scene.Id, StringComparison.Ordinal) &&
            string.Equals(item.Name, trimmed, StringComparison.OrdinalIgnoreCase));

        if (duplicate is not null)
        {
            CommandStatus = $"{duplicate.Name} already exists - choose a unique scene name";
            SceneBuilderName = scene.Name;
            return;
        }

        CommitWorkspaceScene();
        CopyPreviewRoutesToScene(scene.Id);
        if (updatesProgramScene)
        {
            // Only clips ENTERING Program roll, and only they are promoted: a clip that stayed on
            // Program keeps the operator's play/pause state (same rule as Take).
            var wentLive = MediaRoutePlaybackService.AssetsEnteringProgram(
                previousProgramRoutes, GetResolvedProgramRoutes());
            var promoted = wentLive.Count > 0 && PromoteProgramMediaRouteToPlayback(wentLive);
            // T1.2 task 3 (controller ruling, folded in): a clip that LEFT Program on this
            // Update also needs its bin row refreshed, but only when the Program media SET
            // actually changed and Promote did not already rebuild the bin (same fold-in as
            // TransportCoordinator.TakeAsync — avoids rebuilding on every non-media Update).
            if (!promoted && !string.Equals(
                    BuildProgramMediaRouteSignature(previousProgramRoutes),
                    BuildProgramMediaRouteSignature(GetResolvedProgramRoutes()),
                    StringComparison.Ordinal))
            {
                RefreshMediaBinPlaybackIndicators(previousProgramRoutes);
            }
        }

        if (!string.Equals(scene.Name, trimmed, StringComparison.Ordinal))
        {
            RenameSceneAndRefreshTies(scene.Id, trimmed);
        }

        SceneBuilderName = trimmed;
        CommandStatus = $"{trimmed} updated";
        RefreshSceneItems();
        RefreshProductionReadouts();
        SchedulePreviewRoutingRefresh();
        SaveProductionOutputPreferences();
        if (updatesProgramScene)
        {
            OutputStatus = "Program updated";
            _ = TrySyncMediaCoreAsync();
        }
    }

    // Take promotes Preview → Program. Because the compositor is always on, the program
    // composition + native scene sync must run regardless of whether Zoom capture is
    // subscribed; otherwise the program feed never reflects the new scene.
    // Take orchestration lives in TransportCoordinator.TakeAsync (PR2 strangler). This stays the
    // generated [RelayCommand] (CanExecute = CanTake, shared with Scenes/MagicScene) so XAML and
    // the external TakeCommand.NotifyCanExecuteChanged pokes are unchanged.
    [RelayCommand(CanExecute = nameof(CanTake))]
    private Task TakeAsync()
    {
        MagicScene.NotifyManualSceneSelection();
        return _transportCoordinator.TakeAsync();
    }

    [RelayCommand]
    private void SetTakeTransition(string? transitionMode)
    {
        TakeTransitionChoice.SetMode(this, transitionMode);
    }

    [RelayCommand]
    private void SetTakeTransitionTime(int? ms) => TakeTransitionChoice.SetTime(this, ms);

    internal ControlInvokeResult ApplyTakeTransitionControl(IReadOnlyList<object?> args) =>
        TakeTransitionChoice.ApplyControl(this, args);

    // Recording orchestration (arm/disarm, disk pre-flight, #286 rollback, backpressure retry)
    // lives in TransportCoordinator.ToggleRecordingAsync (PR2 strangler). This stays the
    // generated [RelayCommand] so XAML + external NotifyCanExecuteChanged pokes are unchanged.
    [RelayCommand(CanExecute = nameof(CanToggleRecording))]
    private Task ToggleRecordingAsync()
    {
        _recordingResume.OperatorChose();
        return _transportCoordinator.ToggleRecordingAsync();
    }

    private bool CanToggleStreaming() => !_transportCoordinator.StreamToggleInFlight && !_outputsClosing;

    // Streaming orchestration (validate → arm → health/sender proof → rollback → backpressure
    // retry) lives in TransportCoordinator.ToggleStreamingAsync (PR2 strangler). This stays the
    // generated [RelayCommand] so XAML + external NotifyCanExecuteChanged pokes are unchanged.
    [RelayCommand(CanExecute = nameof(CanToggleStreaming))]
    private Task ToggleStreamingAsync()
    {
        _streamResume.OperatorChose();
        return _transportCoordinator.ToggleStreamingAsync();
    }

    [RelayCommand]
    private void SetViewMode(string mode)
    {
        if (!ViewModeContract.TryNormalize(mode, out var canonical))
        {
            throw new ArgumentException($"Unsupported view mode. Use {ViewModeContract.SupportedModes}.", nameof(mode));
        }
        ViewMode = canonical switch
        {
            "preview" => StudioViewMode.Preview,
            "program-preview" => StudioViewMode.ProgramPreview,
            "multiview" => StudioViewMode.Multiview,
            "program" => StudioViewMode.Program,
            _ => throw new InvalidOperationException("Validated view mode was not mapped.")
        };
    }

    [RelayCommand]
    private void SelectTab(string tab) => ActiveTab = ParseTab(tab);

    /// <summary>The nav key -> tab mapping. Lives in <see cref="StudioTabPlumbing"/> (pure, and
    /// reachable from a test without tripping this class's brush-building static init).</summary>
    internal static StudioTab ParseTab(string? tab) => StudioTabPlumbing.ParseTab(tab);

    private List<RoutingSource> BuildAssignedInputSources()
    {
        var sources = new List<RoutingSource>();
        foreach (var input in ShowInputs.Where(slot => slot.IsAssigned && slot.Kind != ShowInputKind.Unassigned))
        {
            sources.Add(new RoutingSource(
                FormatInputSourceId(input.SlotNumber),
                $"{input.SlotLabel} - {ResolveShowInputSourceLabel(input)}"));
        }

        return sources;
    }

    private void BuildAudioRoutingMatrix()
    {
        var sources = BuildAssignedAudioSources();
        if (IsLocalAudioSourceConfigured(LocalAudioSourceEnabled, SelectedLocalAudioCaptureDeviceId, AudioCaptureDevices))
        {
            AddUniqueRoutingSource(sources, new RoutingSource(
                "local-machine-audio",
                ResolveLocalAudioRoutingSourceLabel(SelectedLocalAudioCaptureDeviceName)));
        }
        AddFixedAudioRoutingSources(sources, _zoomAudioMode, _zoomShareAudioRouting is not null, _zoomFeedRouting is not null);
        AudioRoutingMatrix.Build(sources);
        RestoreZoomShareAudioRoutingIfPending();
        RestoreZoomFeedRoutingIfPending();
        RefreshAudioProcessingTargets();
    }

    /// <summary>The audio routing rows every show has, whatever its Show Inputs.</summary>
    internal static void AddFixedAudioRoutingSources(
        List<RoutingSource> sources, ZoomAudioMode zoomAudioMode, bool zoomShareAudioRoutingOwned = false,
        bool zoomFeedRoutingOwned = false)
    {
        AddUniqueRoutingSource(sources, new RoutingSource(
            "zoom-mix",
            "Zoom meeting mix (fallback mode)",
            DefaultUnrouted: zoomAudioMode == ZoomAudioMode.PerGuestIso));
        // #1460: the share strip ALWAYS exists (even with no share Show Input), because share
        // audio is always in the Program mix while someone shares and the core's FADER LAW
        // drops a source with no strip and no sends. A share Show Input routes to this same row.
        AddUniqueRoutingSource(sources, ZoomShareAudioRowSource(zoomAudioMode, zoomShareAudioRoutingOwned, ZoomShareAudioLabel));
        // #1538 phase 2: the Zoom feed's sound back (meeting B) ALWAYS has its strip, for the same fader-law reason.
        AddUniqueRoutingSource(sources, ZoomFeedRowSource(zoomFeedRoutingOwned, ZoomFeedLabel));
        AddUniqueRoutingSource(sources, new RoutingSource("media", "Media playback"));
    }

    /// <summary>
    /// The zoom-share-audio routing row. Its staged defaults follow the share-audio Program
    /// policy only while the operator has never touched the row (#1460 review); once they have,
    /// the row stages nothing and their routing (restored by
    /// <see cref="RestoreZoomShareAudioRouting"/>) stands.
    /// </summary>
    internal static RoutingSource ZoomShareAudioRowSource(ZoomAudioMode zoomAudioMode, bool owned, string label) =>
        new(MixerChannelSetPolicy.ZoomShareAudioSourceId, label,
            DefaultUnrouted: owned || !SeedsZoomShareAudioProgramSends(zoomAudioMode));

    /// <summary>The operator's routing of the zoom-share-audio row, for persistence.</summary>
    internal static List<PersistedAudioRoutingSend>? CaptureZoomShareAudioRouting(AudioRoutingMatrixViewModel matrix) =>
        matrix.RowSends(MixerChannelSetPolicy.ZoomShareAudioSourceId)?
            .Select(send => new PersistedAudioRoutingSend { BusId = send.BusId, GainDb = send.GainDb })
            .ToList();

    /// <summary>Puts persisted operator routing back on the zoom-share-audio row (a restore,
    /// not an edit: no RouteChanged). False when the row is not built yet.</summary>
    internal static bool RestoreZoomShareAudioRouting(
        AudioRoutingMatrixViewModel matrix, IReadOnlyList<PersistedAudioRoutingSend> routing) =>
        matrix.RestoreRowSends(MixerChannelSetPolicy.ZoomShareAudioSourceId,
            routing.Where(send => !string.IsNullOrWhiteSpace(send.BusId))
                .Select(send => (send.BusId, send.GainDb)).ToList());

    /// <summary>A1 strip and routing-row label for <see cref="MixerChannelSetPolicy.ZoomShareAudioSourceId"/>.</summary>
    public const string ZoomShareAudioLabel = "Zoom screen share";

    /// <summary>
    /// Mixer strips that exist whatever the roster, routes or PCM state. A method, not a
    /// static field: touching a static field runs this class's brush-building type initializer.
    /// </summary>
    internal static IReadOnlyList<string> AlwaysPresentAudioSourceIds() =>
        [MixerChannelSetPolicy.ZoomShareAudioSourceId, MixerChannelSetPolicy.ZoomFeedSourceId];

    /// <summary>
    /// THE share-audio Program policy (#1460). PerGuestIso: zoom-mix has no Program sends, so
    /// the share strip carries share audio to Program. ProgramMix: NOT seeded yet — Zoom's mixed
    /// callback may already contain share audio, and seeding would double it. The live
    /// mixed-audio tap check (plan Task 8: tap-ring-zoom-mix.f32 vs tap-ring-zoom-share-audio.f32)
    /// decides; if the mix does NOT carry share audio, return true for ProgramMix too.
    /// </summary>
    public static bool SeedsZoomShareAudioProgramSends(ZoomAudioMode zoomAudioMode) =>
        zoomAudioMode == ZoomAudioMode.PerGuestIso;

    /// <summary>
    /// Seeds the share strip's Program sends (#1460 owner ruling 2: always in the mix while
    /// someone shares; the A1 fader and mute apply). Deliberately separate from
    /// <see cref="EnsureDefaultZoomAudioRoutingSends"/>, which returns early with no participants.
    /// Completes missing buses at unity; an operator's own gain on a bus survives.
    /// #1460 review: seeds ONLY while the operator has never touched the share row
    /// (<paramref name="operatorOwnsRouting"/> false: a fresh show). Once they have, their
    /// routing stands, so an unrouted bus stays unrouted across syncs and restarts.
    /// </summary>
    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultZoomShareAudioRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends,
        ZoomAudioMode zoomAudioMode,
        bool operatorOwnsRouting)
    {
        if (operatorOwnsRouting || !SeedsZoomShareAudioProgramSends(zoomAudioMode))
        {
            return sends;
        }

        const string sourceId = MixerChannelSetPolicy.ZoomShareAudioSourceId;
        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var completed = sends.ToList();
        foreach (var busId in requiredBusIds)
        {
            if (!completed.Any(send =>
                    string.Equals(send.SourceId, sourceId, StringComparison.Ordinal) &&
                    string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
            {
                completed.Add(new MediaCoreAudioRoutingSendWire(sourceId, busId, 0));
            }
        }

        return completed;
    }

    private List<RoutingSource> BuildAssignedAudioSources()
    {
        var sources = new List<RoutingSource>();
        foreach (var input in ShowInputs.Where(IsShowInputAudioSource))
        {
            if (input.Kind == ShowInputKind.ZoomScreenShare)
            {
                // #1460: the share input names the ONE fixed share strip; no second strip.
                AddUniqueRoutingSource(sources, ZoomShareAudioRowSource(
                    _zoomAudioMode, _zoomShareAudioRouting is not null, $"{input.SlotLabel} - {ZoomShareAudioLabel}"));
                continue;
            }

            if (input.Kind == ShowInputKind.ZoomFeed)
            {
                // #1538 phase 2: the feed input names the ONE fixed zoom-feed strip; no second strip.
                AddUniqueRoutingSource(sources, ZoomFeedRowSource(_zoomFeedRouting is not null, $"{input.SlotLabel} - {ZoomFeedLabel}"));
                continue;
            }

            var sourceId = ResolveAudioRoutingMatrixSourceId(FormatInputSourceId(input.SlotNumber));
            // Product default: each ISO stem reaches Program L/R through its own
            // strip. In explicit ProgramMix mode the stems stage unrouted so the
            // Zoom mix is never summed with delayed duplicates of the same voice.
            AddUniqueRoutingSource(sources, new RoutingSource(
                sourceId,
                $"{input.SlotLabel} - {ResolveShowInputSourceLabel(input)} (ISO)",
                DefaultUnrouted: !IsPerGuestIsoAudio));
        }

        foreach (var captureDevice in CaptureDevices
            .Where(device => !string.Equals(device.Vendor, "srt", StringComparison.OrdinalIgnoreCase))
            .Where(device => !string.IsNullOrWhiteSpace(device.AssignedAudioDeviceId) ||
                !string.IsNullOrWhiteSpace(device.AssignedAudioDeviceName)))
        {
            AddUniqueRoutingSource(sources, new RoutingSource($"capture:{captureDevice.Id}", $"{captureDevice.Name} audio"));
        }

        return sources;
    }

    public static bool IsShowInputAudioSource(ShowInputSlot slot) =>
        slot.IsAssigned && slot.Kind is ShowInputKind.ZoomParticipant or ShowInputKind.ZoomScreenShare or ShowInputKind.ZoomFeed;

    private static void AddUniqueRoutingSource(ICollection<RoutingSource> sources, RoutingSource source)
    {
        if (string.IsNullOrWhiteSpace(source.Id) ||
            sources.Any(existing => string.Equals(existing.Id, source.Id, StringComparison.Ordinal)))
        {
            return;
        }

        sources.Add(source);
    }

    private void BuildVideoRoutingMatrix()
    {
        var sources = BuildAssignedInputSources();
        sources.Add(new RoutingSource("active-speaker", "Active Speaker"));
        sources.Add(new RoutingSource("screen-share", "Screen Share"));
        sources.Add(new RoutingSource("media", "Media"));
        VideoRoutingMatrix.Build(sources);
        foreach (var slot in ShowInputs.Where(slot => slot.IsAssigned && slot.Kind != ShowInputKind.Unassigned))
        {
            VideoRoutingMatrix.SetRoute(FormatInputSourceId(slot.SlotNumber), "multiview", slot.InShow);
        }
    }

    private void OnVideoRoutingMatrixChanged(VideoRoutingCrosspointViewModel cell)
    {
        if (cell.Destination.Id.StartsWith("iso-", StringComparison.OrdinalIgnoreCase))
        {
            _ = TrySyncMediaCoreAsync();
            CommandStatus = $"{cell.SourceLabel} {(cell.IsRouted ? "routed to" : "removed from")} {cell.Destination.Label}";
            return;
        }

        if (!string.Equals(cell.Destination.Id, "multiview", StringComparison.Ordinal) ||
            !TryParseInputSourceId(cell.SourceId, out var slotNumber) ||
            ShowInputs.FirstOrDefault(slot => slot.SlotNumber == slotNumber) is not { } slot)
        {
            return;
        }

        slot.InShow = cell.IsRouted;
        RefreshShowInputEditors();
        RefreshMultiviewGridTiles();
        SchedulePreviewRoutingRefresh();
        CommandStatus = $"{slot.SlotLabel} {(slot.InShow ? "routed to" : "removed from")} multiview";
    }

    private static string FormatInputSourceId(int slotNumber) => $"input-{slotNumber:00}";

    private static bool TryParseInputSourceId(string sourceId, out int slotNumber)
    {
        slotNumber = 0;
        return sourceId is { Length: 8 } &&
            sourceId.StartsWith("input-", StringComparison.OrdinalIgnoreCase) &&
            int.TryParse(sourceId[6..], out slotNumber);
    }

    private string ResolveShowInputSourceLabel(ShowInputSlot slot)
    {
        if (slot.Kind == ShowInputKind.ZoomParticipant &&
            slot.ParticipantId is { Length: > 0 } participantId)
        {
            return RoomVideoParticipants.FirstOrDefault(participant => participant.Id == participantId)?.Name ??
                participantId;
        }

        if (slot.CaptureDeviceId is { Length: > 0 } captureDeviceId)
        {
            return CaptureDevices.FirstOrDefault(device => device.Id == captureDeviceId)?.Name ??
                captureDeviceId;
        }

        return slot.KindLabel;
    }

    [RelayCommand]
    private void OpenSceneBuilder()
    {
        ActiveTab = StudioTab.Sources;
        CommandStatus = $"Editing {PreviewScene.Name} — drag sources on the Scenes canvas";
        OnPropertyChanged(nameof(SceneBuilderSlotSummary));
        OnPropertyChanged(nameof(PreviewSlotCount));
        OnPropertyChanged(nameof(HasPreviewSlotEditors));
    }

    [RelayCommand]
    private void SelectParticipant(string participantId)
    {
        SelectedParticipantId = participantId;
        SelectAudioProcessingTarget(FormatChannelProcessingTargetId(participantId));
    }

    public void SelectAudioProcessingTarget(string targetId)
    {
        if (string.IsNullOrWhiteSpace(targetId))
        {
            return;
        }

        if (AudioProcessingTargetOptions.All(target =>
                !string.Equals(target.Id, targetId, StringComparison.Ordinal)))
        {
            RefreshAudioProcessingTargets();
        }

        if (AudioProcessingTargetOptions.Any(target =>
                string.Equals(target.Id, targetId, StringComparison.Ordinal)))
        {
            SelectedAudioProcessingTargetId = targetId;
        }
    }

    [RelayCommand]
    private void OpenAudioMixer()
    {
        try
        {
            if (_audioMixerWindow is not null)
            {
                _audioMixerWindow.Activate();
                return;
            }

            _audioMixerWindow = new AudioMixerWindow(this);
            _audioMixerWindow.WindowClosed += OnAudioMixerWindowClosed;
            _audioMixerWindow.Activate();
            CommandStatus = "Audio mixer opened.";
        }
        catch (Exception ex)
        {
            if (_audioMixerWindow is not null)
            {
                _audioMixerWindow.WindowClosed -= OnAudioMixerWindowClosed;
                _audioMixerWindow = null;
            }

            CommandStatus = FormatAudioMixerFailureStatus(ex);
        }
    }

    private void OnAudioMixerWindowClosed(object? sender, EventArgs e)
    {
        if (_audioMixerWindow is not null)
        {
            _audioMixerWindow.WindowClosed -= OnAudioMixerWindowClosed;
            _audioMixerWindow = null;
        }
    }

    // Pop the multiviewer out to its own window (drag it to a second display). The MAIN view
    // unbinds the shared texture (StudioMultiviewSurface → null) so only the pop-out presents it.
    [RelayCommand]
    private void PopOutMultiview()
    {
        try
        {
            if (_multiviewPopoutWindow is not null)
            {
                _multiviewPopoutWindow.Activate();
                return;
            }

            MultiviewPoppedOut = true;  // release the texture from the main view FIRST
            _multiviewPopoutWindow = new MultiviewPopoutWindow(this);
            _multiviewPopoutWindow.WindowClosed += OnMultiviewPopoutWindowClosed;
            _multiviewPopoutWindow.Activate();
            CommandStatus = "Multiviewer popped out.";
        }
        catch (Exception ex)
        {
            MultiviewPoppedOut = false;
            if (_multiviewPopoutWindow is not null)
            {
                _multiviewPopoutWindow.WindowClosed -= OnMultiviewPopoutWindowClosed;
                _multiviewPopoutWindow = null;
            }

            CommandStatus = $"Could not pop out the multiviewer: {ex.Message}";
        }
    }

    // Bring the multiviewer back into the main window (also invoked when the pop-out is closed).
    [RelayCommand]
    private void PopInMultiview()
    {
        if (_multiviewPopoutWindow is not null)
        {
            var window = _multiviewPopoutWindow;
            _multiviewPopoutWindow = null;
            window.WindowClosed -= OnMultiviewPopoutWindowClosed;
            try
            {
                window.Close();
            }
            catch
            {
                // best effort
            }
        }

        MultiviewPoppedOut = false;  // re-bind the texture to the main view LAST
    }

    private void OnMultiviewPopoutWindowClosed(object? sender, EventArgs e)
    {
        if (_multiviewPopoutWindow is not null)
        {
            _multiviewPopoutWindow.WindowClosed -= OnMultiviewPopoutWindowClosed;
            _multiviewPopoutWindow = null;
        }

        MultiviewPoppedOut = false;
    }

    // Pop out a dedicated large PROGRAM + PREVIEW view to its own window. It presents the core's
    // dedicated program/preview shared textures (ProgramSurface/PreviewSurface) — SEPARATE textures
    // from the multiview wall, so both can present at once (no unbind needed, unlike the multiview).
    [RelayCommand]
    private void PopOutProgramPreview()
    {
        try
        {
            if (_programPreviewPopoutWindow is not null)
            {
                _programPreviewPopoutWindow.Activate();
                return;
            }

            _programPreviewPopoutWindow = new ProgramPreviewPopoutWindow(this);
            _programPreviewPopoutWindow.WindowClosed += OnProgramPreviewPopoutWindowClosed;
            _programPreviewPopoutWindow.Activate();
            CommandStatus = "Program/Preview popped out.";
        }
        catch (Exception ex)
        {
            if (_programPreviewPopoutWindow is not null)
            {
                _programPreviewPopoutWindow.WindowClosed -= OnProgramPreviewPopoutWindowClosed;
                _programPreviewPopoutWindow = null;
            }

            CommandStatus = $"Could not pop out Program/Preview: {ex.Message}";
        }
    }

    private void OnProgramPreviewPopoutWindowClosed(object? sender, EventArgs e)
    {
        if (_programPreviewPopoutWindow is not null)
        {
            _programPreviewPopoutWindow.WindowClosed -= OnProgramPreviewPopoutWindowClosed;
            _programPreviewPopoutWindow = null;
        }
    }

    public static string FormatAudioMixerFailureStatus(Exception exception)
    {
        var detail = string.IsNullOrWhiteSpace(exception.Message)
            ? exception.GetType().Name
            : exception.Message.Trim();
        return $"Audio mixer failed to open: {detail}";
    }

    public static string FormatAudioMixerActionFailureStatus(Exception exception)
    {
        var detail = string.IsNullOrWhiteSpace(exception.Message)
            ? exception.GetType().Name
            : exception.Message.Trim();
        return $"Audio mixer action failed: {detail}";
    }

    public void ReportAudioMixerFailure(Exception exception)
    {
        CommandStatus = FormatAudioMixerActionFailureStatus(exception);
    }

    [RelayCommand]
    private void OpenProductionSettings()
    {
        // Reopening the window never changes the section it is already showing; a fresh window
        // opens on the last section the operator used this session.
        if (_productionSettingsWindow is not null)
        {
            _productionSettingsWindow.Activate();
            return;
        }

        OpenProductionSettingsSection(_lastProductionSettingsSection);
    }

    /// <summary>The settings section the operator last had open this session (session-only).</summary>
    internal string LastProductionSettingsSection => _lastProductionSettingsSection;

    private void OnProductionSettingsSectionShown(object? sender, string section) =>
        _lastProductionSettingsSection = section;

    [RelayCommand]
    private void OpenProductionSettingsSection(string? section)
    {
        if (_productionSettingsWindow is not null)
        {
            _productionSettingsWindow.ShowSection(section);
            _productionSettingsWindow.Activate();
            return;
        }

        _productionSettingsWindow = new ProductionSettingsWindow(this);
        _productionSettingsWindow.WindowClosed += OnProductionSettingsWindowClosed;
        _productionSettingsWindow.SectionShown += OnProductionSettingsSectionShown;
        _productionSettingsWindow.ShowSection(section);
        _productionSettingsWindow.Activate();
    }

    private void OnProductionSettingsWindowClosed(object? sender, EventArgs e)
    {
        if (_productionSettingsWindow is not null)
        {
            _productionSettingsWindow.WindowClosed -= OnProductionSettingsWindowClosed;
            _productionSettingsWindow.SectionShown -= OnProductionSettingsSectionShown;
            _productionSettingsWindow = null;
        }
    }

    [RelayCommand]
    private void OpenDiagnostics()
    {
        Settings.RefreshDiagnosticsReadout();

        if (_diagnosticsWindow is not null)
        {
            _diagnosticsWindow.Activate();
            return;
        }

        _diagnosticsWindow = new DiagnosticsWindow(this);
        _diagnosticsWindow.WindowClosed += OnDiagnosticsWindowClosed;
        _diagnosticsWindow.Activate();
    }

    private void OnDiagnosticsWindowClosed(object? sender, EventArgs e)
    {
        if (_diagnosticsWindow is not null)
        {
            _diagnosticsWindow.WindowClosed -= OnDiagnosticsWindowClosed;
            _diagnosticsWindow = null;
        }
    }

    public void SetMixerManualGain(string participantId, double gainDb)
    {
        var mix = _audioMixChannels.FirstOrDefault(item =>
            string.Equals(item.ParticipantId, participantId, StringComparison.Ordinal));
        if (mix is null)
        {
            return;
        }

        var normalizedGain = NormalizeMixerGain(gainDb);
        if (Math.Abs(mix.ManualGainDb - normalizedGain) < 0.05)
        {
            return;
        }

        mix.ManualGainDb = normalizedGain;
        RefreshMixerValueBindings(participantId);
        _ = TrySyncMediaCoreAsync();
    }

    public void SetMixerPan(string participantId, double pan)
    {
        var mix = _audioMixChannels.FirstOrDefault(item =>
            string.Equals(item.ParticipantId, participantId, StringComparison.Ordinal));
        if (mix is null)
        {
            return;
        }

        var normalizedPan = NormalizeMixerPan(pan);
        if (Math.Abs(mix.Pan - normalizedPan) < 0.005)
        {
            return;
        }

        mix.Pan = normalizedPan;
        RefreshMixerValueBindings(participantId);
        _ = TrySyncMediaCoreAsync();
    }

    private static double NormalizeMixerGain(double value) =>
        double.IsFinite(value)
            ? Math.Clamp(Math.Round(value, 1), -24, 24)
            : 0;

    private static double NormalizeMixerPan(double value) =>
        double.IsFinite(value)
            ? Math.Clamp(Math.Round(value, 2), -1, 1)
            : 0;

    private static double NormalizeMeterDb(double value) =>
        double.IsFinite(value)
            ? Math.Clamp(value, -120, 12)
            : -120;

    public void ToggleMixerMute(string participantId)
    {
        var mix = _audioMixChannels.FirstOrDefault(item =>
            string.Equals(item.ParticipantId, participantId, StringComparison.Ordinal));
        if (mix is null)
        {
            return;
        }

        SelectedParticipantId = participantId;
        mix.Muted = !mix.Muted;
        RefreshMixerValueBindings(participantId);
        RefreshAudioProcessingTargets();
        OnPropertyChanged(nameof(SelectedMuteButtonLabel));
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        CommandStatus = mix.Muted
            ? $"{SelectedParticipant?.Name} muted in mix"
            : $"{SelectedParticipant?.Name} unmuted in mix";
        _ = TrySyncMediaCoreAsync();
    }

    // B3: Solo has always been supported by the mix wire ("solo") and the core
    // routed-bus DSP — no UI ever exposed it until now.
    // ---- Production roles (scenes redesign R1) ------------------------------
    // Session-only by design: rosters change every show, so roles are assigned
    // fresh each session. Scene routes persist ROLE targets; people don't.
    private readonly Dictionary<string, string> _participantProductionRoles = new(StringComparer.Ordinal);

    public IReadOnlyList<RouteSelectOption> ProductionRoleAssignmentOptions { get; } =
        ProductionRoleService.AssignmentOptions;

    public void SetParticipantProductionRole(string participantId, string? roleId)
    {
        var participant = RoomParticipantsForInputs.FirstOrDefault(item =>
            string.Equals(item.Id, participantId, StringComparison.Ordinal));
        if (participant is null)
        {
            return;
        }

        var normalized = string.IsNullOrWhiteSpace(roleId) ? null : roleId.Trim();
        _participantProductionRoles.TryGetValue(participantId, out var current);
        if (string.Equals(current, normalized, StringComparison.OrdinalIgnoreCase))
        {
            return;
        }

        if (normalized is null)
        {
            _participantProductionRoles.Remove(participantId);
            CommandStatus = $"{participant.Name} role cleared";
        }
        else
        {
            // One holder per role: assigning Host to B strips it from A.
            var previousHolder = _participantProductionRoles
                .FirstOrDefault(pair => string.Equals(pair.Value, normalized, StringComparison.OrdinalIgnoreCase))
                .Key;
            if (previousHolder is not null)
            {
                _participantProductionRoles.Remove(previousHolder);
            }

            _participantProductionRoles[participantId] = normalized;
            CommandStatus = $"{participant.Name} is now {ProductionRoleService.RoleLabel(normalized)}";
        }

        // Role holders changed -> role-targeted routes resolve differently.
        RefreshProductionReadouts();
        SchedulePreviewRoutingRefresh();
        _ = TrySyncMediaCoreAsync();
    }

    // ---- Per-source dropout policy (#535 slice 4a) ---------------------------
    // "hold" (default) or "black" — what a source shows on Program when it
    // stops delivering. Persisted, shipped to the core on every sync as
    // set-source-policy alongside the source's display name.
    public IReadOnlyList<RouteSelectOption> DropoutPolicyOptions { get; } =
    [
        new() { Value = "hold", Label = "Hold last frame" },
        new() { Value = "black", Label = "Black" }
    ];

    public void SetSourceDropoutPolicy(string sourceId, string? policy)
    {
        if (string.IsNullOrWhiteSpace(sourceId))
        {
            return;
        }

        if (!ProductionStateHelper.SupportsDropoutPolicy(sourceId))
        {
            CommandStatus = $"Dropout policy is unavailable for {sourceId}";
            return;
        }

        var normalized = string.IsNullOrWhiteSpace(policy) ? null : policy.Trim().ToLowerInvariant();
        if (normalized is not (null or "hold" or "black"))
        {
            // Unknown value: ignore, same posture as the core's own rejection.
            return;
        }

        _sourceDropoutPolicies.TryGetValue(sourceId, out var current);
        var effectiveNormalized = normalized ?? "hold";
        if (string.Equals(current ?? "hold", effectiveNormalized, StringComparison.Ordinal))
        {
            return;
        }

        if (effectiveNormalized == "hold")
        {
            // "hold" is the default — never store it explicitly.
            _sourceDropoutPolicies.Remove(sourceId);
        }
        else
        {
            _sourceDropoutPolicies[sourceId] = effectiveNormalized;
        }

        SaveProductionOutputPreferences();
        RefreshProductionReadouts();

        // FeedHealthRows (Zoom guests) is rebuilt wholesale by
        // RefreshProductionReadouts above and already carries the new value.

        _ = TrySyncMediaCoreAsync();
    }

    // R5 (final review, #535 slice 4a): "failed slates are named in practice"
    // needs a RESOLVED name — the operator override if present, else the same
    // derived roster/device name the Sources page shows — for every zoom:
    // participant CURRENTLY IN THE ROOM and every capture: device, not just
    // the ids that happen to have an override in _sourceDisplayNames or an
    // explicit policy. An id with neither a policy nor an override used to be
    // dropped entirely, so a never-renamed guest's failed slate carried no
    // name at all. The actual union/resolve logic is the pure
    // ProductionStateHelper.BuildSourcePolicyWires so it is unit-testable
    // without constructing this (non-constructible-in-tests) view model.
    private IReadOnlyDictionary<string, MediaCoreSourcePolicyWire> BuildSourcePolicyWires() =>
        ProductionStateHelper.BuildSourcePolicyWires(
            RoomParticipantsForInputs, CaptureDevices, _sourceDropoutPolicies, EffectiveSourceDisplayNames);

    public void ToggleMixerSolo(string participantId)
    {
        var mix = _audioMixChannels.FirstOrDefault(item =>
            string.Equals(item.ParticipantId, participantId, StringComparison.Ordinal));
        if (mix is null)
        {
            return;
        }

        SelectedParticipantId = participantId;
        mix.Solo = !mix.Solo;
        RefreshMixerValueBindings(participantId);
        RefreshAudioProcessingTargets();
        CommandStatus = mix.Solo
            ? $"{SelectedParticipant?.Name} soloed in mix"
            : $"{SelectedParticipant?.Name} solo cleared";
        _ = TrySyncMediaCoreAsync();
    }

    // ---- C2 rack: quick toggles for the built-in processors the channel
    // insert chain actually runs (spec 4.4 / PR #178). Enabled = the
    // recognized insert name is on the selected channel's chain.
    public bool SelectedRackGateEnabled => SelectedChannelHasInsert("Noise Gate");
    public bool SelectedRackEqEnabled => SelectedChannelHasInsert("Built-in EQ");
    public bool SelectedRackCompressorEnabled => SelectedChannelHasInsert("Compressor");
    public bool SelectedRackLimiterEnabled => SelectedChannelHasInsert("Limiter");

    private bool SelectedChannelHasInsert(string insertName) =>
        SelectedAudioMix?.PluginInserts.Any(insert =>
            string.Equals(insert, insertName, StringComparison.OrdinalIgnoreCase)) == true;

    private void NotifySelectedRackChanged()
    {
        OnPropertyChanged(nameof(SelectedRackGateEnabled));
        OnPropertyChanged(nameof(SelectedRackEqEnabled));
        OnPropertyChanged(nameof(SelectedRackCompressorEnabled));
        OnPropertyChanged(nameof(SelectedRackLimiterEnabled));
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        OnPropertyChanged(nameof(SelectedChannelDisplayName));
        OnPropertyChanged(nameof(HasSelectedAudioChannel));
        OnPropertyChanged(nameof(WorkspaceEnabledOpacity));
        NotifyWorkspaceParamsChanged();  // C6 sliders + curves follow the channel
        RefreshSelectedChannelInsertSlots();  // C5a rack slots follow the chain
    }

    // ---- VST host P1: operator-initiated plugin discovery (spec 4.5). The
    // scan request rides the next sync as a one-shot command; results arrive
    // on the snapshot (audioMixSession.pluginHost).
    private bool _vstScanRequested;

    private bool ConsumeVstScanRequest()
    {
        var requested = _vstScanRequested;
        _vstScanRequested = false;
        return requested;
    }

    public void RequestVstPluginScan()
    {
        _vstScanRequested = true;
        CommandStatus = "Scanning VST3 plugins…";
        if (_applyingProductionPatch)
        {
            QueueProductionSyncRetry("vst-scan-during-snapshot");
            return;
        }
        _ = TrySyncMediaCoreAsync();
    }

    // U1a: the first time a plugin surface is opened this session, scan
    // automatically — a first-time user should never meet an empty browser and
    // a mystery Scan button. Manual Rescan stays for picking up new installs.
    private bool _vstAutoScanKicked;

    public void EnsureVstPluginScan()
    {
        if (_vstAutoScanKicked)
        {
            return;
        }

        var status = _bridge.LastSnapshot?.AudioMixSession.PluginHost.Status ?? "absent";
        if (status is "absent" or "error")
        {
            _vstAutoScanKicked = true;
            RequestVstPluginScan();
        }
    }

    // CACHED between snapshots: the browser's ItemsRepeater must NOT get a new
    // ItemsSource instance per snapshot apply (bound-collection churn is the
    // CoreMessagingXP 0xc000027b fail-fast class — see CLAUDE.md). The list
    // reference only changes when the scan results (or the search filter)
    // actually change.
    private IReadOnlyList<NativeMediaCorePluginInfo> _vstPlugins = [];
    private string _vstPluginHostSignature = "";
    private IReadOnlyList<NativeMediaCorePluginInfo> _filteredVstPlugins = [];
    private string _vstFilteredSignature = "";
    private string _vstServeSignature = "";
    private string _vstPluginFilter = "";
    private DateTime? _vstScanObservedAt;

    public IReadOnlyList<NativeMediaCorePluginInfo> VstPlugins => _vstPlugins;

    /// <summary>U1a: browser search filter (name or vendor, case-insensitive).</summary>
    public string VstPluginFilter
    {
        get => _vstPluginFilter;
        set
        {
            var normalized = value?.Trim() ?? "";
            if (string.Equals(_vstPluginFilter, normalized, StringComparison.Ordinal))
            {
                return;
            }

            _vstPluginFilter = normalized;
            RefreshFilteredVstPlugins();
        }
    }

    public IReadOnlyList<NativeMediaCorePluginInfo> FilteredVstPlugins => _filteredVstPlugins;

    public string VstHostStatus =>
        _bridge.LastSnapshot?.AudioMixSession.PluginHost.Status ?? "absent";

    public string VstPluginHostSummary =>
        (_bridge.LastSnapshot?.AudioMixSession.PluginHost.Status ?? "absent") switch
        {
            "ready" => $"{_vstPlugins.Sum(plugin => plugin.ClassNames.Count)} VST3 plug-in(s) available",
            "probing" => "Checking installed VST3 plug-ins…",
            "scanning" => "Finding installed VST3 plug-ins…",
            "error" => "VST3 scan needs attention — open Health for details",
            _ => "Checking for installed VST3 plug-ins…"
        };

    private void RefreshVstPluginHostFromSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var host = snapshot.AudioMixSession.PluginHost;
        var signature = host.Status + "|" + string.Join(
            "\u001f",
            host.Plugins.Select(plugin =>
                $"{plugin.Id}\u001e{plugin.Probe}\u001e{string.Join("\u001d", plugin.ClassNames)}"));
        if (!string.Equals(signature, _vstPluginHostSignature, StringComparison.Ordinal))
        {
            _vstPluginHostSignature = signature;
            _vstPlugins = host.Plugins;
            if (string.Equals(host.Status, "ready", StringComparison.Ordinal))
            {
                _vstScanObservedAt = DateTime.Now;
            }
            OnPropertyChanged(nameof(VstPlugins));
            OnPropertyChanged(nameof(VstHostStatus));
            OnPropertyChanged(nameof(VstPluginHostSummary));
            RefreshFilteredVstPlugins();
        }

        var serve = host.Serve;
        var serveSignature = $"{serve.Running}|{serve.StatusCode}|{serve.ActivePlugin}|{serve.LastError}|" +
                             $"{serve.DeadlineMisses}|{(serve.Exchanges > 0)}|" +
                             $"{serve.EditorStatusCode}|{serve.EditorActivePlugin}|{serve.EditorLastError}|" +
                             $"{serve.LatencySamples}|{serve.ParamPluginClass}|{serve.ParamTotalCount}|" +
                             $"{serve.Respawn.Attempts}|{serve.Respawn.GaveUp}";
        if (!string.Equals(serveSignature, _vstServeSignature, StringComparison.Ordinal))
        {
            _vstServeSignature = serveSignature;
            OnPropertyChanged(nameof(VstBridgeStatusLabel));
            OnPropertyChanged(nameof(ProcessingBridgeStatusLabel));
            RefreshSelectedChannelInsertSlots();
            RefreshSelectedAudioProcessingSlots();
        }

        // A2: restore-once push + the param-activity state-capture debounce.
        TrackVstStatePersistence(serve);
    }

    // ---- A2: generic VST param surface + component-state persistence -------

    /// <summary>
    /// The host-published params for this insert, when it is the plugin the
    /// host is currently reporting about (one active param surface at a time —
    /// the host instance model). Empty otherwise; the flyout says so.
    /// </summary>
    public IReadOnlyList<NativeMediaCoreVstParam> VstParamsForInsert(string insertName)
    {
        var serve = VstServeState;
        return serve.Params.Count > 0 && InsertMatchesVstPlugin(insertName, serve.ParamPluginClass)
            ? serve.Params
            : [];
    }

    public int VstParamTotalCount => VstServeState.ParamTotalCount;

    /// <summary>Slider edit → core → isolated host setParamNormalized. The host
    /// is the value authority: the applied value flows back through the
    /// published params (and the plugin's own editor follows).</summary>
    public async Task SetVstInsertParamAsync(string insertName, long paramId, double normalized)
    {
        try
        {
            await _bridge.SetVstParamAsync(insertName, paramId, Math.Clamp(normalized, 0.0, 1.0));
        }
        catch (Exception ex)
        {
            CommandStatus = $"Plug-in parameter change failed: {ex.Message}";
        }
    }

    // Persisted VST3 component states, keyed by insert selection name
    // ("vst:<class>"). Loaded from ProductionOutputPreferences v6, pushed to
    // the core once the bridge runs (the core injects them into every host
    // generation, including respawns), and re-captured on a debounce after
    // param/editor activity.
    private readonly Dictionary<string, string> _vstInsertStates = new(StringComparer.OrdinalIgnoreCase);
    private bool _vstStatesRestorePushed;
    private long _vstParamValuesGenerationSeen;
    private string _vstParamPluginClassSeen = string.Empty;
    private DateTime _vstParamPluginClassSince = DateTime.MinValue;
    private CancellationTokenSource? _vstStateCaptureDebounce;

    // Captures scheduled only after the plugin has been the active param
    // surface for a grace window: the first generation bumps after a (re)load
    // are the publish + the saved-state injection themselves — capturing then
    // could persist a DEFAULT state over the operator's saved one.
    private static readonly TimeSpan VstStateCaptureGrace = TimeSpan.FromSeconds(5);

    private void TrackVstStatePersistence(NativeMediaCorePluginHostServe serve)
    {
        if (!_vstStatesRestorePushed && _bridge.Running && _vstInsertStates.Count > 0)
        {
            _vstStatesRestorePushed = true;
            foreach (var pair in _vstInsertStates.ToList())
            {
                _ = PushSavedVstStateAsync(pair.Key, pair.Value);
            }
        }

        if (!string.Equals(serve.ParamPluginClass, _vstParamPluginClassSeen, StringComparison.OrdinalIgnoreCase))
        {
            _vstParamPluginClassSeen = serve.ParamPluginClass;
            _vstParamPluginClassSince = DateTime.UtcNow;
            _vstParamValuesGenerationSeen = serve.ParamValuesGeneration;
            return;
        }

        if (serve.ParamValuesGeneration == _vstParamValuesGenerationSeen)
        {
            return;
        }

        _vstParamValuesGenerationSeen = serve.ParamValuesGeneration;
        if (string.IsNullOrWhiteSpace(serve.ParamPluginClass) ||
            DateTime.UtcNow - _vstParamPluginClassSince < VstStateCaptureGrace)
        {
            return;
        }

        ScheduleVstStateCapture($"vst:{serve.ParamPluginClass}");
    }

    private void ScheduleVstStateCapture(string selection)
    {
        _vstStateCaptureDebounce?.Cancel();
        var debounce = new CancellationTokenSource();
        _vstStateCaptureDebounce = debounce;
        _ = CaptureVstStateAfterDelayAsync(selection, debounce.Token);
    }

    private async Task CaptureVstStateAfterDelayAsync(string selection, CancellationToken token)
    {
        try
        {
            await Task.Delay(2000, token);
        }
        catch (TaskCanceledException)
        {
            return;  // superseded by newer activity
        }

        try
        {
            var stateBase64 = await _bridge.GetVstStateAsync(selection);
            if (!string.IsNullOrEmpty(stateBase64))
            {
                _vstInsertStates[selection] = stateBase64;
                SaveProductionOutputPreferences();
            }
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"vst: state capture for {selection} failed: {ex.Message}");
        }
    }

    private async Task PushSavedVstStateAsync(string selection, string stateBase64)
    {
        try
        {
            await _bridge.SetVstStateAsync(selection, stateBase64);
        }
        catch (Exception ex)
        {
            // LOUD: a failed restore is operator-visible status, never a
            // silently-default plugin.
            LaunchLog.Write($"vst: state restore push for {selection} failed: {ex.Message}");
            CommandStatus = $"Plug-in state restore failed for {selection}: {ex.Message}";
        }
    }

    private void RefreshFilteredVstPlugins()
    {
        var signature = _vstPluginHostSignature + "|filter:" + _vstPluginFilter.ToLowerInvariant();
        if (string.Equals(signature, _vstFilteredSignature, StringComparison.Ordinal))
        {
            return;
        }

        _vstFilteredSignature = signature;
        _filteredVstPlugins = _vstPluginFilter.Length == 0
            ? _vstPlugins
            : _vstPlugins
                .Where(plugin =>
                    plugin.Name.Contains(_vstPluginFilter, StringComparison.OrdinalIgnoreCase) ||
                    plugin.Vendor.Contains(_vstPluginFilter, StringComparison.OrdinalIgnoreCase) ||
                    plugin.ClassNames.Any(className =>
                        className.Contains(_vstPluginFilter, StringComparison.OrdinalIgnoreCase)))
                .ToList();
        OnPropertyChanged(nameof(FilteredVstPlugins));
    }

    // ---- C3/U2c: the Audio tab's three surfaces. SHOW = the console (mix a
    // live show); ROUTING = the full-width bus cards + crosspoint matrix
    // (owner 2026-07-12: routing deserves its own surface, not a squeezed
    // SETUP column); SETUP = devices + processing configuration.
    private string _audioTabMode = "show";

    public bool IsAudioShowMode => string.Equals(_audioTabMode, "show", StringComparison.Ordinal);

    public bool IsAudioRoutingSurface => string.Equals(_audioTabMode, "routing", StringComparison.Ordinal);

    public bool IsAudioSetupMode => string.Equals(_audioTabMode, "setup", StringComparison.Ordinal);

    public void SetAudioTabMode(string mode)
    {
        var normalized = mode?.ToLowerInvariant() switch
        {
            "setup" => "setup",
            "routing" => "routing",
            _ => "show",
        };
        if (string.Equals(_audioTabMode, normalized, StringComparison.Ordinal))
        {
            return;
        }

        _audioTabMode = normalized;
        OnPropertyChanged(nameof(IsAudioShowMode));
        OnPropertyChanged(nameof(IsAudioRoutingSurface));
        OnPropertyChanged(nameof(IsAudioSetupMode));
    }

    public void ToggleSelectedRackInsert(string insertName)
    {
        if (SelectedAudioMix is not { } mix || string.IsNullOrWhiteSpace(insertName))
        {
            return;
        }

        var existing = mix.PluginInserts.FirstOrDefault(insert =>
            string.Equals(insert, insertName, StringComparison.OrdinalIgnoreCase));
        if (existing is not null)
        {
            mix.PluginInserts.Remove(existing);
            CommandStatus = $"{insertName} removed from {SelectedParticipant?.Name ?? "selected channel"}";
        }
        else
        {
            mix.PluginInserts.Add(insertName);
            CommandStatus = $"{insertName} processing {SelectedParticipant?.Name ?? "selected channel"}";
        }

        RefreshMixerValueBindings(mix.ParticipantId);
        RefreshAudioProcessingTargets();
        NotifySelectedRackChanged();
        _ = TrySyncMediaCoreAsync();
    }

    [RelayCommand]
    private void AddSelectedAudioInsert(string insertName)
    {
        if (SelectedAudioMix is not { } mix || string.IsNullOrWhiteSpace(insertName))
        {
            return;
        }

        var normalized = NormalizeAudioInsertName(insertName);
        if (mix.PluginInserts.Any(insert => string.Equals(insert, normalized, StringComparison.OrdinalIgnoreCase)))
        {
            CommandStatus = $"{normalized} is already on {SelectedParticipant?.Name ?? "selected channel"}";
            return;
        }

        mix.PluginInserts.Add(normalized);
        CommandStatus = normalized.StartsWith("VST", StringComparison.OrdinalIgnoreCase)
            ? $"Added {normalized}. The isolated VST3 host will start when audio reaches this insert."
            : $"Added {normalized} to {SelectedParticipant?.Name ?? "selected channel"}";
        RefreshMixerValueBindings(mix.ParticipantId);
        RefreshAudioProcessingTargets();
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        _ = TrySyncMediaCoreAsync();
    }

    [RelayCommand]
    private void ClearSelectedAudioInserts()
    {
        if (SelectedAudioMix is not { } mix)
        {
            return;
        }

        mix.PluginInserts.Clear();
        CommandStatus = $"Insert chain cleared for {SelectedParticipant?.Name ?? "selected channel"}";
        RefreshMixerValueBindings(mix.ParticipantId);
        RefreshAudioProcessingTargets();
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        _ = TrySyncMediaCoreAsync();
    }

    private static string NormalizeAudioInsertName(string insertName) =>
        insertName.Trim().ToLowerInvariant() switch
        {
            "eq" or "built-in eq" => "Built-in EQ",
            "compressor" => "Compressor",
            "vst" or "vst3" or "vst3 bridge" => "VST3 Bridge Slot",
            _ => insertName.Trim()
        };

    [RelayCommand]
    private void AddAudioProcessingInsert(string insertName)
    {
        if (string.IsNullOrWhiteSpace(insertName))
        {
            return;
        }

        var targetId = NormalizeAudioProcessingTargetId(SelectedAudioProcessingTargetId);
        if (string.IsNullOrWhiteSpace(targetId))
        {
            CommandStatus = "Choose an audio processing target first";
            return;
        }

        var normalized = NormalizeAudioInsertName(insertName);
        var inserts = ResolveAudioProcessingInsertList(targetId);
        if (inserts.Any(insert => string.Equals(insert, normalized, StringComparison.OrdinalIgnoreCase)))
        {
            CommandStatus = $"{normalized} is already on {ResolveAudioProcessingTargetName(targetId)}";
            return;
        }

        inserts.Add(normalized);
        CommandStatus = $"{normalized} added to {ResolveAudioProcessingTargetName(targetId)}";
        RefreshAudioProcessingTargets();
        RefreshSelectedAudioProcessingSlots();
        RefreshAudioParticipantRows();
        RefreshAudioReadoutBindings();
        _ = TrySyncMediaCoreAsync();
    }

    public void AddVstInsertToSelectedProcessingTarget(string pluginClassName)
    {
        if (string.IsNullOrWhiteSpace(pluginClassName))
        {
            return;
        }

        var insertName = pluginClassName.StartsWith("VST:", StringComparison.OrdinalIgnoreCase)
            ? pluginClassName.Trim()
            : $"VST:{pluginClassName.Trim()}";
        AddAudioProcessingInsert(insertName);
    }

    [RelayCommand]
    private void ClearAudioProcessingInserts()
    {
        var targetId = NormalizeAudioProcessingTargetId(SelectedAudioProcessingTargetId);
        if (string.IsNullOrWhiteSpace(targetId))
        {
            return;
        }

        ResolveAudioProcessingInsertList(targetId).Clear();
        CommandStatus = $"Insert chain cleared for {ResolveAudioProcessingTargetName(targetId)}";
        RefreshAudioProcessingTargets();
        RefreshSelectedAudioProcessingSlots();
        RefreshAudioParticipantRows();
        RefreshAudioReadoutBindings();
        _ = TrySyncMediaCoreAsync();
    }

    private List<string> ResolveAudioProcessingInsertList(string targetId)
    {
        if (TryParseChannelProcessingTargetId(targetId, out var participantId) &&
            _audioMixChannels.FirstOrDefault(mix =>
                string.Equals(mix.ParticipantId, participantId, StringComparison.Ordinal)) is { } channelMix)
        {
            return channelMix.PluginInserts;
        }

        if (!_audioProcessingInserts.TryGetValue(targetId, out var inserts))
        {
            inserts = [];
            _audioProcessingInserts[targetId] = inserts;
        }

        return inserts;
    }

    private IReadOnlyList<string> ResolveAudioProcessingInserts(string targetId) =>
        ResolveAudioProcessingInsertList(targetId);

    private string ResolveAudioProcessingTargetName(string targetId)
    {
        if (TryParseChannelProcessingTargetId(targetId, out var participantId))
        {
            return RoomVideoParticipants.FirstOrDefault(participant =>
                string.Equals(participant.Id, participantId, StringComparison.Ordinal))?.Name ??
                "selected channel";
        }

        return AudioRoutingMatrix.BusHeaders.FirstOrDefault(bus =>
            string.Equals(FormatBusProcessingTargetId(bus.Id), targetId, StringComparison.Ordinal))?.Label ??
            targetId;
    }

    private static string NormalizeAudioProcessingTargetId(string? targetId) =>
        string.IsNullOrWhiteSpace(targetId) ? "bus:master" : targetId.Trim();

    private static string FormatChannelProcessingTargetId(string participantId) => $"channel:{participantId}";

    private static string FormatBusProcessingTargetId(string busId) => $"bus:{busId}";

    private static bool TryParseChannelProcessingTargetId(string targetId, out string participantId)
    {
        participantId = string.Empty;
        if (!targetId.StartsWith("channel:", StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        participantId = targetId["channel:".Length..];
        return participantId.Length > 0;
    }

    private void RefreshMixerBindings(string participantId, bool selectParticipant = true)
    {
        if (selectParticipant && !string.Equals(SelectedParticipantId, participantId, StringComparison.Ordinal))
        {
            SelectedParticipantId = participantId;
        }

        if (selectParticipant)
        {
            SelectedAudioProcessingTargetId = FormatChannelProcessingTargetId(participantId);
        }

        RefreshAudioParticipantRows();
        RefreshAudioProcessingTargets();
        RefreshAudioReadoutBindings();
        OnPropertyChanged(nameof(SelectedAudioMix));
        OnPropertyChanged(nameof(SelectedGainLabel));
        OnPropertyChanged(nameof(SelectedManualGainLabel));
        OnPropertyChanged(nameof(SelectedMuteButtonLabel));
        OnPropertyChanged(nameof(SelectedOutputLevel));
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        OnPropertyChanged(nameof(VstBridgeStatusLabel));
    }

    private void RefreshMixerValueBindings(string participantId)
    {
        AudioStripsRevision++;
        RefreshAudioParticipantRow(participantId);
        RefreshAudioReadoutBindings();
        OnPropertyChanged(nameof(SelectedAudioMix));
        OnPropertyChanged(nameof(SelectedGainLabel));
        OnPropertyChanged(nameof(SelectedManualGainLabel));
        OnPropertyChanged(nameof(SelectedOutputLevel));
        OnPropertyChanged(nameof(VstBridgeStatusLabel));
    }

    [RelayCommand]
    private async Task ToggleGraphicAsync(string graphicId)
    {
        var graphic = Graphics.FirstOrDefault(g => g.Id == graphicId);
        if (graphic is null)
        {
            return;
        }

        graphic.Enabled = !graphic.Enabled;
        CommandStatus = $"{graphic.Name} {(graphic.Enabled ? "enabled" : "disabled")} on program";
        OnPropertyChanged(nameof(EnabledGraphics));
        RefreshProgramLowerThirdKeyPosition();

        if (_bridge.Running)
        {
            try
            {
                await SyncActiveSceneAsync().ConfigureAwait(false);
            }
            catch (Exception ex)
            {
                RunOnUiThread(() => CommandStatus = ex.Message);  // catch runs off-thread (ConfigureAwait(false))
            }
        }
    }

    public IReadOnlyList<GraphicOverlay> EnabledGraphics =>
        Graphics.Where(graphic => graphic.Enabled).ToList();

    public bool AddGraphicOverlay(string kind)
    {
        var normalizedKind = string.IsNullOrWhiteSpace(kind) ? "lower-third" : kind.Trim().ToLowerInvariant();
        if (normalizedKind == "lower-third" &&
            ResolveProgramLowerThirdSource(ProgramSceneRoutes) is null)
        {
            CommandStatus = "Lower third needs a program source";
            OnPropertyChanged(nameof(StudioLowerThirdCompactStatus));
            OnPropertyChanged(nameof(StudioLowerThirdSourceLabel));
            OnPropertyChanged(nameof(StudioLowerThirdToolTip));
            return false;
        }

        var label = normalizedKind switch
        {
            "bug" => "Corner bug",
            "image" => "Image overlay",
            "caption" => "Caption strip",
            _ => "Lower third"
        };
        var position = normalizedKind switch
        {
            "bug" => "top-right",
            "image" => "center",
            "caption" => "bottom",
            _ => Overlays.LowerThirdPosition
        };

        Graphics.Add(new GraphicOverlay
        {
            Id = $"graphic-{DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()}",
            Name = label,
            Kind = normalizedKind,
            Position = position,
            Accent = BrandKit.AccentColor,
            Enabled = true
        });

        OnPropertyChanged(nameof(EnabledGraphics));
        RefreshProgramLowerThirdKeyPosition();
        CommandStatus = $"{label} added";
        _ = TrySyncMediaCoreAsync();
        return true;
    }

    private bool SetAutomationGraphic(string kind, bool enabled)
    {
        var automationGraphicId = $"automation-{kind}";
        var graphic = Graphics.FirstOrDefault(item => string.Equals(item.Id, automationGraphicId, StringComparison.Ordinal));
        if (graphic is null && enabled)
        {
            Graphics.Add(new GraphicOverlay
            {
                Id = automationGraphicId,
                Name = kind == "caption" ? "Caption strip" : "Lower third",
                Kind = kind,
                Position = kind == "caption" ? "bottom" : Overlays.LowerThirdPosition,
                Accent = BrandKit.AccentColor,
                Enabled = true
            });
            return true;
        }

        if (graphic is not null && graphic.Enabled != enabled)
        {
            graphic.Enabled = enabled;
            return true;
        }

        return false;
    }

    // #1429: the built-in Bars & tone entry is not a capture device the operator connected.
    public bool HasCaptureDevices => CaptureDevices.Any(device => !BuiltInSources.IsBuiltIn(device.Id));

    public bool HasMediaBinAssets => MediaBinGroups.Sum(group => group.Assets.Count) > 0;

    public bool HasSelectedMediaAsset => !string.IsNullOrWhiteSpace(SelectedMediaAssetId);

    public string SelectedMediaAssetSummary =>
        FormatSelectedMediaAssetSummary(
            SelectedMediaAssetName,
            IsSelectedMediaAssetOnProgram,
            IsSelectedMediaAssetCuedInPreview,
            SelectedMediaAssetPlaying);

    public string MediaPlaybackButtonLabel =>
        CanToggleSelectedMediaPlayback
            ? FormatMediaPlaybackActionLabel(IsSelectedMediaAssetOnProgram, SelectedMediaAssetPlaying)
            : "Still image";

    public string MediaCueButtonLabel => IsSelectedMediaAssetCuedInPreview ? "Cued in Preview" : "Cue in Preview";

    public string NativeMediaPlaybackStatus =>
        _bridge.LastSnapshot?.MediaPlayback is { } playback
            ? FormatNativeMediaPlaybackStatus(playback)
            : "Native media playback waiting for media core.";

    public bool CanAddSelectedMediaAssetToPreview =>
        HasSelectedMediaAsset && !IsSelectedMediaAssetCuedInPreview;

    public bool CanToggleSelectedMediaPlayback =>
        SelectedMediaAssetId is { Length: > 0 } assetId &&
        FindMediaAsset(assetId)?.SupportsPlayback == true;

    private bool IsSelectedMediaAssetOnProgram =>
        SelectedMediaAssetId is { Length: > 0 } assetId &&
        MediaRoutePlaybackService.IsMediaAssetRoutedOnProgram(assetId, GetMutableRoutes(ActiveSceneId));

    private bool IsSelectedMediaAssetCuedInPreview
    {
        get
        {
            if (SelectedMediaAssetId is not { Length: > 0 } assetId)
            {
                return false;
            }

            IReadOnlyList<SourceRoute> routes =
                string.Equals(PreviewSceneId, ActiveSceneId, StringComparison.Ordinal) &&
                string.Equals(_livePreviewDraftSceneId, PreviewSceneId, StringComparison.Ordinal) &&
                _livePreviewDraft is not null
                    ? _livePreviewDraft
                    : GetMutableRoutes(PreviewSceneId);
            return MediaRoutePlaybackService.IsMediaAssetRoutedOnProgram(assetId, routes);
        }
    }

    public static string FormatSelectedMediaAssetSummary(
        string? assetName,
        bool isOnProgram,
        bool isCuedInPreview,
        bool playing)
    {
        if (string.IsNullOrWhiteSpace(assetName))
        {
            return "No media asset selected";
        }

        if (isOnProgram)
        {
            return playing
                ? $"Playing {assetName} on Program"
                : $"{assetName} paused on Program";
        }

        return isCuedInPreview
            ? $"{assetName} cued in Preview"
            : $"{assetName} ready to cue";
    }

    public static string FormatMediaPlaybackActionLabel(bool isOnProgram, bool playing) =>
        isOnProgram
            ? playing ? "Pause Program" : "Resume Program"
            : playing ? "Pause audition" : "Audition";

    public bool HasCaptionTranscript => CaptionTranscript.Count > 0;

    // #767: honest about the source. CoreVideo has no speech-to-text; the caption track only
    // carries cues a Caption row or a control client pushed. (P1 Task 12: the show engine's
    // question is a Q&A row now, not a caption.)
    public string CaptionTranscriptEmptyGuidance =>
        "No caption cues yet. Cues come from a Caption row or a control client; CoreVideo does not transcribe speech.";

    [RelayCommand]
    private void RefreshMediaBin()
    {
        MediaBinGroups = ApplyMediaSelection(_mediaBinService.LoadGroups());
        if (SelectedMediaAssetId is not null && FindMediaAsset(SelectedMediaAssetId) is null)
        {
            SelectedMediaAssetId = null;
            SelectedMediaAssetName = null;
            SelectedMediaAssetPath = null;
            SelectedMediaAssetKind = null;
            SelectedMediaAssetPlaying = false;
            MediaPlaybackStatus = "No media asset playing";
        }

        MediaBinGuidance = MediaBinClassifier.BuildEmptyGuidanceMessage();
        OnPropertyChanged(nameof(MediaBinGroups));
        OnPropertyChanged(nameof(GalleryMemberChoices));  // #1071: keep the Tiles picker current with the bin (Media members are a follow-up)
        OnPropertyChanged(nameof(HasMediaBinAssets));
        OnPropertyChanged(nameof(HasSelectedMediaAsset));
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
        OnPropertyChanged(nameof(MediaCueButtonLabel));
        OnPropertyChanged(nameof(CanAddSelectedMediaAssetToPreview));
        OnPropertyChanged(nameof(CanToggleSelectedMediaPlayback));
        OnPropertyChanged(nameof(SuperSourceBackgroundOptions));
        PruneMissingSceneBackgrounds();
        RefreshSceneBackgroundSelection();
        ApplyMediaFitDefaultsToPreview();  // #1383: sizes known now apply the media fit default (Preview only)
        SyncPreviewCanvasLayers(GetPreviewEditableRoutes());
        RefreshMultiviewGridTiles();
        RefreshProductionReadouts();
    }

    [RelayCommand]
    private async Task ImportMediaAssetsAsync()
    {
        var picker = new FileOpenPicker
        {
            SuggestedStartLocation = PickerLocationId.VideosLibrary,
            ViewMode = PickerViewMode.List
        };
        foreach (var extension in _mediaBinService.SupportedExtensions)
        {
            picker.FileTypeFilter.Add(extension);
        }

        var hwnd = App.MainWindowHandle;
        if (hwnd != IntPtr.Zero)
        {
            InitializeWithWindow.Initialize(picker, hwnd);
        }

        var files = await picker.PickMultipleFilesAsync();
        if (files.Count == 0)
        {
            CommandStatus = "Media import canceled";
            return;
        }

        var imported = _mediaBinService.ImportFiles(files.Select(file => file.Path));
        RefreshMediaBin();
        var firstImported = imported.FirstOrDefault();
        if (firstImported is not null)
        {
            SelectMediaAsset(firstImported.Id);
            CommandStatus = imported.Count == 1
                ? $"{firstImported.Name} imported and selected"
                : $"{imported.Count} media assets imported";
            await OfferGpuConversionAsync(imported);  // #1670: Convert / Keep original for clips the GPU cannot decode
            return;
        }

        CommandStatus = "No supported media files imported";
    }

    [RelayCommand]
    private async Task BrowseFfmpegBinFolderAsync()
    {
        var picker = new FolderPicker
        {
            SuggestedStartLocation = PickerLocationId.ComputerFolder
        };
        picker.FileTypeFilter.Add("*");

        var hwnd = App.MainWindowHandle;
        if (hwnd != IntPtr.Zero)
        {
            InitializeWithWindow.Initialize(picker, hwnd);
        }

        var folder = await picker.PickSingleFolderAsync();
        if (folder is null)
        {
            CommandStatus = "FFmpeg folder selection canceled";
            return;
        }

        FfmpegBinDirectory = folder.Path;
        CommandStatus = FfmpegRuntimeStatus;
    }

    private static void ApplyFfmpegRuntimeEnvironment(string? binDirectory)
    {
        var normalized = string.IsNullOrWhiteSpace(binDirectory)
            ? string.Empty
            : Path.GetFullPath(binDirectory.Trim());
        Environment.SetEnvironmentVariable("COREVIDEO_FFMPEG_BIN_DIR", normalized, EnvironmentVariableTarget.Process);
        if (!Directory.Exists(normalized))
        {
            return;
        }

        Environment.SetEnvironmentVariable("COREVIDEO_FFMPEG_BIN_DIR", normalized, EnvironmentVariableTarget.User);
        var path = Environment.GetEnvironmentVariable("PATH") ?? string.Empty;
        var entries = path.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        if (entries.Any(entry => PathsEqual(entry, normalized)))
        {
            return;
        }

        Environment.SetEnvironmentVariable("PATH", string.Join(Path.PathSeparator, entries.Prepend(normalized)));
    }

    private static bool PathsEqual(string left, string right)
    {
        try
        {
            return string.Equals(Path.GetFullPath(left), Path.GetFullPath(right), StringComparison.OrdinalIgnoreCase);
        }
        catch (Exception)
        {
            return string.Equals(left, right, StringComparison.OrdinalIgnoreCase);
        }
    }

    [RelayCommand]
    private void SelectMediaAsset(string assetId)
    {
        var asset = FindMediaAsset(assetId);
        if (asset is null)
        {
            return;
        }

        SelectedMediaAssetId = asset.Id;
        SelectedMediaAssetName = asset.Name;
        SelectedMediaAssetPath = asset.PlaybackPath;
        SelectedMediaAssetKind = asset.Kind;
        // Selecting never pauses or plays anything. A clip already on Program reports its real
        // state (rolling unless the operator paused THAT clip) so the Play/Pause toggle is honest.
        SelectedMediaAssetPlaying = asset.SupportsPlayback &&
            MediaRoutePlaybackService.IsPlayingOnAir(asset.Id, LatestMediaSources);
        MediaPlaybackStatus = $"{asset.Name} is ready to cue";
        MediaBinGroups = ApplyMediaSelection(MediaBinGroups);
        OnPropertyChanged(nameof(MediaBinGroups));
        OnPropertyChanged(nameof(HasSelectedMediaAsset));
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
        OnPropertyChanged(nameof(MediaCueButtonLabel));
        OnPropertyChanged(nameof(CanAddSelectedMediaAssetToPreview));
        OnPropertyChanged(nameof(CanToggleSelectedMediaPlayback));
        RefreshMultiviewGridTiles();
        CommandStatus = $"{asset.Name} ready to cue or audition";
        _ = TrySyncMediaCoreAsync();
    }

    // Lifecycle L4 (source-lifecycle-spec): remove a media asset from the bin.
    // If a scene layer or Show Input references it, we REFUSE with an honest
    // message naming the references (no silent no-ops; the operator unassigns
    // first). Otherwise: stop playback if it is the playing asset, move the
    // file to the recoverable .trash, clear selection, refresh.
    [RelayCommand]
    private void RemoveMediaAsset(string assetId)
    {
        var asset = FindMediaAsset(assetId);
        if (asset is null)
        {
            return;
        }

        var references = FindMediaAssetReferences(asset.Id);
        if (references.Count > 0)
        {
            CommandStatus = $"'{asset.Name}' is in use ({string.Join(", ", references)}). Unassign it there before removing.";
            LaunchLog.Write($"lifecycle: media remove blocked {asset.Id} - referenced by {string.Join("; ", references)}");
            return;
        }

        // Not IsMediaAssetPlaying (real on-air state): a referenced/on-air clip is already
        // refused above, so this only clears an auditioning (off-Program) selection's local
        // playing flag before it disappears.
        if (SelectedMediaAssetPlaying && string.Equals(SelectedMediaAssetId, asset.Id, StringComparison.Ordinal))
        {
            SelectedMediaAssetPlaying = false;
            MediaPlaybackStatus = "No media asset playing";
        }

        // #1670: a conversion of this clip stops first (its FFmpeg lets go of the file), and leaves no copy or failure.
        var removed = MediaAssetRemoval.Remove(asset, _mediaBinService, _gpuConversions, _gpuCopyHeld);
        if (!removed)
        {
            CommandStatus = $"Could not remove '{asset.Name}'.";
            return;
        }

        LaunchLog.Write($"lifecycle: media removed {asset.Id} ({asset.Name})");
        if (string.Equals(SelectedMediaAssetId, asset.Id, StringComparison.Ordinal))
        {
            SelectedMediaAssetId = null;
            SelectedMediaAssetName = string.Empty;
            SelectedMediaAssetPath = string.Empty;
        }
        RefreshMediaBin();
        OnPropertyChanged(nameof(HasSelectedMediaAsset));
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        CommandStatus = $"Removed '{asset.Name}' (recoverable from the media .trash folder).";
    }

    // Scene layers and Show Input slots that reference a media asset, as
    // human-readable labels for the refuse-when-in-use message.
    private IReadOnlyList<string> FindMediaAssetReferences(string assetId)
    {
        var references = new List<string>();
        foreach (var (sceneId, routes) in _sceneRoutes)
        {
            var uses = routes.Any(route =>
                ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out var id) &&
                string.Equals(id, assetId, StringComparison.Ordinal));
            if (uses)
            {
                var sceneName = _scenes.FirstOrDefault(s => string.Equals(s.Id, sceneId, StringComparison.Ordinal))?.Name ?? sceneId;
                references.Add($"scene '{sceneName}'");
            }
        }
        foreach (var slot in ShowInputs)
        {
            if (ShowInputRosterService.TryGetMediaAssetId(slot.ParticipantId, out var id) &&
                string.Equals(id, assetId, StringComparison.Ordinal))
            {
                references.Add($"Input {slot.SlotNumber}");
            }
        }
        return references;
    }

    public void UseSelectedMediaAssetAsBrandLogo()
    {
        if (string.IsNullOrWhiteSpace(SelectedMediaAssetId))
        {
            CommandStatus = "Select a media asset before assigning a brand logo";
            return;
        }

        var asset = FindMediaAsset(SelectedMediaAssetId);
        if (asset is null)
        {
            CommandStatus = "Selected media asset is no longer available";
            return;
        }

        BrandKit = new BrandKit
        {
            Name = BrandKit.Name,
            LogoAssetId = asset.Id,
            LogoAssetName = asset.Name,
            LogoAssetPath = asset.FilePath,
            BrandColor = BrandKit.BrandColor,
            AccentColor = BrandKit.AccentColor,
            BackgroundColor = BrandKit.BackgroundColor,
            FontFamily = BrandKit.FontFamily,
            LowerThirdAppearance = BrandKit.LowerThirdAppearance,
            DefaultOverlayBehavior = BrandKit.DefaultOverlayBehavior
        };
        Overlays.NotifyBrandKitChanged();
        CommandStatus = $"{asset.Name} assigned as brand logo";
        _ = TrySyncMediaCoreAsync();
    }

    // The real on-air state, read from the CORE's media transport rows (#535 slice 3b): a
    // rolling Program clip that is not currently selected still reports playing, so its bin row
    // and its tap are honest. The shell asserts nothing about play state here.
    public bool IsMediaAssetPlaying(string assetId)
    {
        var asset = FindMediaAsset(assetId);
        if (asset is null || !asset.SupportsPlayback)
        {
            return false;
        }

        return MediaRoutePlaybackService.IsPlayingOnAir(assetId, LatestMediaSources);
    }

    // The bin's IsPlaying scalars and the selected asset's flag/status, written IN PLACE from
    // the core's rows on snapshot apply. Deliberately NOT a MediaBinGroups rebuild: replacing a
    // bound collection at snapshot rate is the 0xc000027b churn pattern (CLAUDE.md).
    //
    // The DECISION is MediaBinPlaybackProjection.Resolve — pure, and tested as a whole, because
    // StudioViewModel is not constructible in tests and the rule that matters (the core owns the
    // flag only while the asset is on PROGRAM) is invisible to a per-predicate test.
    private void RefreshMediaBinPlaybackScalars(NativeMediaCoreStateSnapshot snapshot)
    {
        var mediaSources = snapshot.MediaSources;
        var projection = MediaBinPlaybackProjection.Resolve(
            mediaSources,
            _lastLiveMediaSignature,
            _lastSelectedMediaTransportState,
            SelectedMediaAssetId,
            SelectedMediaAssetName,
            SelectedMediaAssetPlaying);

        _lastLiveMediaSignature = projection.LiveSignature;
        _lastSelectedMediaTransportState = projection.SelectedTransportState;

        if (projection.RewriteBinScalars)
        {
            foreach (var group in MediaBinGroups)
            {
                foreach (var asset in group.Assets)
                {
                    // Same OR as ApplyMediaSelection, so the selected row's indicator cannot
                    // flip just because the live signature moved.
                    asset.IsPlaying = MediaBinPlaybackProjection.ResolveBinRowIsPlaying(
                        asset.Id,
                        asset.SupportsPlayback,
                        mediaSources,
                        SelectedMediaAssetId,
                        projection.SelectedPlaying);
                }
            }
        }

        if (!projection.RewriteSelection)
        {
            return;
        }

        SelectedMediaAssetPlaying = projection.SelectedPlaying;
        if (projection.SelectedStatus is { Length: > 0 } status)
        {
            MediaPlaybackStatus = status;
        }

        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
        OnPropertyChanged(nameof(MediaPlaybackStatus));
    }


    // Re-projects the media bin's real on-air playing indicator, and clears the SELECTED
    // asset's local playing state if it is specifically the one that left Program (the ORed
    // audition flag in ApplyMediaSelection otherwise keeps reading "playing" forever, since
    // nothing else ever clears it). The caller (TransportCoordinator.TakeAsync /
    // StudioViewModel.UpdateScene) only invokes this when the Program media SET changed AND
    // PromoteProgramMediaRouteToPlayback did not already refresh — see the fold-in note at
    // those call sites. Operator-event only (Take/Update) — never wired into a frame-rate path
    // (see CLAUDE.md 0xc000027b rule).
    private void RefreshMediaBinPlaybackIndicators(IReadOnlyList<SourceRoute> previousProgramRoutes)
    {
        if (MediaRoutePlaybackService.SelectedAssetLeftProgram(
            SelectedMediaAssetId, previousProgramRoutes, GetResolvedProgramRoutes()))
        {
            SelectedMediaAssetPlaying = false;
            var leftAsset = FindMediaAsset(SelectedMediaAssetId!);
            MediaPlaybackStatus = leftAsset is not null
                ? $"{leftAsset.Name} left Program"
                : "No media asset playing";
            OnPropertyChanged(nameof(SelectedMediaAssetSummary));
            OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
            OnPropertyChanged(nameof(CanToggleSelectedMediaPlayback));
            OnPropertyChanged(nameof(MediaPlaybackStatus));
        }

        MediaBinGroups = ApplyMediaSelection(MediaBinGroups);
        OnPropertyChanged(nameof(MediaBinGroups));
    }

    // Returns true iff it actually promoted something (and therefore already rebuilt
    // MediaBinGroups + moved the selection) — callers use this to skip a redundant
    // RefreshMediaBinPlaybackIndicators call in the same Take.
    private bool PromoteProgramMediaRouteToPlayback(IReadOnlyList<string> wentLiveMediaAssetIds)
    {
        // Empty went-live list -> null -> no selection, Playing or status change.
        // Stills are never promoted (nothing to roll), and promotion changes only the
        // selection: every other asset's play/pause lives in _mediaGoLive, not here.
        var mediaAssetId = MediaRoutePlaybackService.ChooseAssetToPromote(
            wentLiveMediaAssetIds,
            SelectedMediaAssetId,
            id => FindMediaAsset(id)?.SupportsPlayback == true);
        if (string.IsNullOrWhiteSpace(mediaAssetId) ||
            FindMediaAsset(mediaAssetId) is not { } asset)
        {
            return false;
        }

        SelectedMediaAssetId = asset.Id;
        SelectedMediaAssetName = asset.Name;
        SelectedMediaAssetPath = asset.PlaybackPath;
        SelectedMediaAssetKind = asset.Kind;
        SelectedMediaAssetPlaying = true;
        MediaPlaybackStatus = $"Playing {asset.Name} on Program";
        MediaBinGroups = ApplyMediaSelection(MediaBinGroups);

        OnPropertyChanged(nameof(MediaBinGroups));
        OnPropertyChanged(nameof(HasSelectedMediaAsset));
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
        OnPropertyChanged(nameof(MediaCueButtonLabel));
        OnPropertyChanged(nameof(CanAddSelectedMediaAssetToPreview));
        OnPropertyChanged(nameof(CanToggleSelectedMediaPlayback));
        OnPropertyChanged(nameof(IsMediaAssetPlaying));
        OnPropertyChanged(nameof(MediaPlaybackStatus));
        RefreshMultiviewGridTiles();
        return true;
    }

    [RelayCommand]
    private void PlayMediaAsset(string assetId)
    {
        if (string.IsNullOrWhiteSpace(assetId))
        {
            return;
        }

        var asset = FindMediaAsset(assetId);
        if (asset is null)
        {
            return;
        }

        // Re-pressing the asset that is already playing pauses it (audition/off-Program only);
        // otherwise select and play. A Program-routed clip goes through the ledger below instead
        // — it pauses/resumes on its clock and is NEVER restarted from a bin-row tap or the toggle.
        var resumeSameAsset = string.Equals(SelectedMediaAssetId, assetId, StringComparison.Ordinal);
        var isOnProgram = MediaRoutePlaybackService.IsMediaAssetRoutedOnProgram(asset.Id, GetResolvedProgramRoutes());
        var isLooping = MediaRoutePlaybackService.IsLoopingAsset(asset);
        var tap = MediaRoutePlaybackService.ResolveTap(
            isOnProgram, isLooping, MediaRoutePlaybackService.ResolveTransportState(asset.Id, LatestMediaSources));

        SelectedMediaAssetId = asset.Id;
        SelectedMediaAssetName = asset.Name;
        SelectedMediaAssetPath = asset.PlaybackPath;
        SelectedMediaAssetKind = asset.Kind;

        switch (tap)
        {
            case MediaRoutePlaybackService.MediaTapAction.Pause:
                // A ONE-SHOT gesture to the core, never a shell-side flag: the core holds the
                // clip's on-air frame on its own clock and never restarts it.
                SendMediaTransportGesture(asset.Id, "pause");
                SelectedMediaAssetPlaying = false;
                break;
            case MediaRoutePlaybackService.MediaTapAction.Resume:
                // Resumes from the held frame, never from the top — the core owns the playhead.
                SendMediaTransportGesture(asset.Id, "play");
                SelectedMediaAssetPlaying = true;
                break;
            default:
                SelectedMediaAssetPlaying = !(resumeSameAsset && SelectedMediaAssetPlaying);
                break;
        }

        MediaBinGroups = ApplyMediaSelection(MediaBinGroups);

        MediaPlaybackStatus = isOnProgram
            ? SelectedMediaAssetPlaying
                ? $"Playing {asset.Name} on Program"
                : $"{asset.Name} paused on Program"
            : SelectedMediaAssetPlaying
                ? $"Auditioning {asset.Name}"
                : $"{asset.Name} audition paused";
        CommandStatus = MediaPlaybackStatus;

        OnPropertyChanged(nameof(MediaBinGroups));
        OnPropertyChanged(nameof(HasSelectedMediaAsset));
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
        OnPropertyChanged(nameof(MediaCueButtonLabel));
        OnPropertyChanged(nameof(CanAddSelectedMediaAssetToPreview));
        OnPropertyChanged(nameof(CanToggleSelectedMediaPlayback));
        OnPropertyChanged(nameof(IsMediaAssetPlaying));
        RefreshMultiviewGridTiles();

        // Push the selection through the typed boundary the same way scene takes do.
        _ = TrySyncMediaCoreAsync();
    }

    // set-media-transport is a ONE-SHOT operator gesture, so it goes through the bridge's
    // single-command path — NOT TrySyncMediaCoreAsync, which carries persisted desired state and
    // re-asserts it every tick (that would re-pause a clip the core had since resumed).
    // A single send that collides with the 250 ms poll is SKIPPED, not delivered, and CLAUDE.md's
    // rule is that a skipped single send must re-arm itself: the retry is the gesture again.
    //
    // LATEST WINS, per asset — the decision is MediaTransportGestureLedger (constructible and
    // tested; StudioViewModel is not). Each tap CLAIMS its asset's slot with a fresh token, and
    // `ShouldSend` is consulted immediately before EVERY send, attempt 0 included. Gating only
    // the retry SCHEDULING is not enough and was the first cut's bug: tap 1 (pause) is skipped
    // and schedules a 120 ms retry, tap 2 (resume) lands and frees the slot, and tap 1's already
    // scheduled retry then delivers the stale PAUSE on air with nothing downstream to correct it
    // (the production sync deliberately no longer re-asserts play state).
    private readonly MediaTransportGestureLedger _mediaTransportGestures =
        new(MediaTransportGestureRetryAttempts);

    private const int MediaTransportGestureRetryAttempts = 5;
    private const int MediaTransportGestureRetryDelayMs = 120;

    private void SendMediaTransportGesture(string mediaAssetId, string action) =>
        _ = SendMediaTransportGestureAsync(
            mediaAssetId, action, _mediaTransportGestures.Claim(mediaAssetId), attempt: 0);

    // Entered ONLY from the UI thread: the tap itself, or the retry's RunOnUiThread body. The
    // ledger is not thread-safe, and the send gate below has to be asked where it is valid.
    private async Task SendMediaTransportGestureAsync(
        string mediaAssetId,
        string action,
        long token,
        int attempt)
    {
        // The SEND is gated, not just the scheduling: a superseded attempt never reaches the core.
        if (!_mediaTransportGestures.ShouldSend(mediaAssetId, token))
        {
            return;
        }

        var command = MediaCoreCommandBuilder.BuildMediaTransportCommand(mediaAssetId, action);
        var outcome = await SingleSendBackpressure.RunAsync(
            () => _bridge.SyncAsync([command]),
            onSkipped: () => RunOnUiThread(() =>
            {
                switch (_mediaTransportGestures.OnSkipped(mediaAssetId, token, attempt))
                {
                    case MediaTransportGestureStep.Retry:
                        _ = RetryMediaTransportGestureAsync(mediaAssetId, action, token, attempt + 1);
                        break;
                    case MediaTransportGestureStep.GiveUp:
                        ReportMediaTransportGestureGaveUp(mediaAssetId, action, attempt + 1);
                        break;
                    // Superseded: a newer tap for this asset owns the slot. Stop, silently.
                }
            }),
            onFailed: ex => RunOnUiThread(() =>
            {
                LaunchLog.WriteException($"media {action} for {mediaAssetId} failed", ex);
                if (_mediaTransportGestures.Release(mediaAssetId, token))
                {
                    CommandStatus =
                        $"Could not {action} {ResolveMediaAssetLabel(mediaAssetId)}; the media core rejected it. {ex.Message}";
                }
            })).ConfigureAwait(false);

        if (outcome == SingleSendOutcome.Sent)
        {
            RunOnUiThread(() => _mediaTransportGestures.Release(mediaAssetId, token));
        }
    }

    // A dropped gesture is an on-air state the operator believes they changed and did not, so it
    // reaches the operator surface, not only launch.log.
    private void ReportMediaTransportGestureGaveUp(string mediaAssetId, string action, int attempts)
    {
        var label = ResolveMediaAssetLabel(mediaAssetId);
        LaunchLog.Write(
            $"media: {action} for {mediaAssetId} was skipped for backpressure {attempts} times; giving up");
        CommandStatus = $"Could not {action} {label} - the media core stayed busy. Press it again.";
    }

    private string ResolveMediaAssetLabel(string mediaAssetId) =>
        FindMediaAsset(mediaAssetId)?.Name is { Length: > 0 } name ? name : mediaAssetId;

    // The post-delay continuation lands on the thread pool, and the ledger is UI-thread-only —
    // so the retry marshals back BEFORE it asks whether it may still send. That marshal is also
    // what keeps `SendMediaTransportGestureAsync` a UI-thread-entry method.
    private async Task RetryMediaTransportGestureAsync(
        string mediaAssetId,
        string action,
        long token,
        int attempt)
    {
        await Task.Delay(MediaTransportGestureRetryDelayMs).ConfigureAwait(false);
        RunOnUiThread(() => _ = SendMediaTransportGestureAsync(mediaAssetId, action, token, attempt));
    }

    [RelayCommand]
    private void ToggleSelectedMediaPlayback()
    {
        if (string.IsNullOrWhiteSpace(SelectedMediaAssetId))
        {
            CommandStatus = "Select a media asset before playback";
            return;
        }

        PlayMediaAsset(SelectedMediaAssetId);
    }

    private bool _applyingProductionPatch;
    private int _productionSyncRetryVersion;
    private int _productionSyncRetryWorkerRunning;

    private async Task TrySyncMediaCoreAsync()
    {
        if (!_startupBootstrap.AllowMediaCore || _bridge.Supervisor.HostedReadOnly) return;
        // Don't re-sync in response to a sync's OWN snapshot patch. ApplyLiveProductionPatch
        // applies the snapshot to bound state, which (on a structural change) rebuilds the
        // roster/multiview/show-input collections; some of those paths call TrySyncMediaCoreAsync,
        // which fed a self-sustaining production-sync loop (~13/s back-to-back, each running the
        // full media-core tick ~60ms and starving the render → frozen preview). The bridge's 4s
        // timeouts previously masked it; with the JSON-parse fix the syncs now complete and the
        // loop ran at full speed.
        if (_applyingProductionPatch)
        {
            return;
        }

        try { await EnsureMediaCoreRunningAsync("Starting media core...").ConfigureAwait(false); }
        catch (Exception ex) { RunOnUiThread(() => CommandStatus = ex.Message); return; }
        // Replaceable full-state assertions use one latest-request worker.
        QueueProductionSyncRetry("replaceable-state");
    }

    private void QueueProductionSyncRetry(string reason)
    {
        if (_shutdownPrepared) return;
        if (Volatile.Read(ref _productionSyncRetryWorkerRunning) != 0)
            Interlocked.Increment(ref _productionSyncCoalescedRequests);
        var version = Interlocked.Increment(ref _productionSyncRetryVersion);
        LaunchLog.WriteVerbose($"media-core sync deferred reason={reason}; request={version}");
        EnsureProductionSyncRetryWorker();
    }

    private void EnsureProductionSyncRetryWorker()
    {
        if (Interlocked.CompareExchange(ref _productionSyncRetryWorkerRunning, 1, 0) != 0)
        {
            return;
        }

        _ = Task.Run(RunProductionSyncRetryWorkerAsync);
    }

    private async Task RunProductionSyncRetryWorkerAsync()
    {
        var handledVersion = 0;
        try
        {
            while (!_shutdownPrepared && _bridge.Running)
            {
                var requestedVersion = Volatile.Read(ref _productionSyncRetryVersion);
                if (requestedVersion == handledVersion)
                {
                    break;
                }

                var synced = await RetryDeferredProductionSyncAsync(
                        () => !_shutdownPrepared && _bridge.Running,
                        () => Volatile.Read(ref _applyingProductionPatch),
                        async () => { await SyncActiveSceneAsync().ConfigureAwait(false); },
                        _syncShutdownCancellation.Token)
                    .ConfigureAwait(false);
                if (!synced)
                {
                    break;
                }

                handledVersion = requestedVersion;
                LaunchLog.WriteVerbose($"media-core deferred sync completed request={handledVersion}");
            }
        }
        catch (OperationCanceledException) when (_shutdownPrepared) { }
        catch (Exception ex)
        {
            // A non-contention failure should be visible to the operator, but should not
            // spin forever. A later edit creates a new request and gets another attempt.
            handledVersion = Volatile.Read(ref _productionSyncRetryVersion);
            RunOnUiThread(() => CommandStatus = ex.Message);
            LaunchLog.WriteException("media-core deferred sync", ex, handledVersion.ToString());
        }
        finally
        {
            Interlocked.Exchange(ref _productionSyncRetryWorkerRunning, 0);

            // Close the handoff race: if an edit arrived while this worker was completing,
            // its version differs and a new worker is guaranteed to pick it up.
            if (!_shutdownPrepared && _bridge.Running && Volatile.Read(ref _productionSyncRetryVersion) != handledVersion)
            {
                EnsureProductionSyncRetryWorker();
            }
        }
    }

    public static async Task<bool> RetryDeferredProductionSyncAsync(
        Func<bool> keepRunning,
        Func<bool> shouldDefer,
        Func<Task> syncAttempt,
        CancellationToken cancellationToken,
        int retryDelayMs = 50)
    {
        ArgumentNullException.ThrowIfNull(keepRunning);
        ArgumentNullException.ThrowIfNull(shouldDefer);
        ArgumentNullException.ThrowIfNull(syncAttempt);

        var delayMs = Math.Max(1, retryDelayMs);
        while (keepRunning())
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (shouldDefer())
            {
                await Task.Delay(delayMs, cancellationToken).ConfigureAwait(false);
                continue;
            }

            try
            {
                await syncAttempt().ConfigureAwait(false);
                return true;
            }
            catch (Exception ex) when (ex is MediaCoreSyncInFlightException or MediaCoreCommandOverloadedException)
            {
                await Task.Delay(delayMs, cancellationToken).ConfigureAwait(false);
            }
        }

        return false;
    }

    internal async Task StartMediaCoreOnLaunchAsync()
    {
        Exception? failure = null;
        try
        {
            await EnsureMediaCoreRunningAsync("Starting media core...").ConfigureAwait(false);
            if (ObserveExistingHostedShow()) return;
            await SyncActiveSceneAsync().ConfigureAwait(false);
            // Re-apply the saved multiviewer preferences so the core matches the operator's choice.
            await ConfigureMultiviewerAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            failure = ex;
        }

        // T1.5 (#432): a launch sync skipped for backpressure (it collided with the bridge's
        // poll) is NOT "Media core unavailable". The policy reports the running core as ready and
        // hands the state to the retry worker. The multiviewer config it skipped is re-sent by
        // OnBridgeProfileChanged for this core generation.
        var status = MediaCoreLaunchStatusPolicy.Resolve(failure, _bridge.ProfileSummary);
        if (status.QueueSyncRetry)
        {
            LaunchLog.Write("media-core: launch sync skipped for backpressure; retry queued");
            QueueProductionSyncRetry("launch");
        }

        RunOnUiThread(() =>
        {
            EngineStatus = status.EngineStatus;
            if (status.Failed)
            {
                CommandStatus = EngineStatus;
            }
            else
            {
                RefreshSurfaceBindings();
                RefreshOutputStatus();
            }
            RefreshTransportState();
        });
    }

    private async Task EnsureMediaCoreRunningAsync(string startingStatus)
    {
        if (!_startupBootstrap.AllowMediaCore)
            throw new InvalidOperationException("Native startup is disabled for this isolated editor probe.");
        _syncShutdownCancellation.Token.ThrowIfCancellationRequested();
        // Process creation precedes protocol readiness. A second startup edit
        // must await StartAsync's existing child handshake rather than send its
        // production sync through a pipe that has not been validated yet.
        if (_bridge.Running && _bridge.Profile is not null)
        {
            return;
        }

        RunOnUiThread(() => EngineStatus = startingStatus);
        await _bridge.StartAsync(_syncShutdownCancellation.Token).ConfigureAwait(false);
        RunOnUiThread(() =>
        {
            Settings.RefreshSdkReadiness();
            OnPropertyChanged(nameof(CanToggleRecording));
            ToggleRecordingCommand.NotifyCanExecuteChanged();
        });
    }

    [RelayCommand]
    private void RefreshCaptureDevices() => _ = RefreshCaptureDevicesAsync();

    private async Task RefreshAudioCaptureDevicesAsync()
    {
        IReadOnlyList<AudioCaptureDevice> discovered;
        try
        {
            discovered = await _audioCaptureDiscovery.DiscoverDevicesAsync().ConfigureAwait(false);
        }
        catch
        {
            discovered = [];
        }

        RunOnUiThread(() => ApplyDiscoveredAudioCaptureDevices(discovered));
    }

    private void ApplyDiscoveredAudioCaptureDevices(IReadOnlyList<AudioCaptureDevice> discovered)
    {
        _lastDiscoveredAudioCaptureDevices = discovered;
        RebuildAudioCaptureDeviceCatalog();
    }

    private void RebuildAudioCaptureDeviceCatalog()
    {
        var selectedAudioId = SelectedLocalAudioCaptureDeviceId;
        var catalog = _lastDiscoveredAudioCaptureDevices
            .Concat(AudioCaptureDeviceDiscoveryService.CreateEmbeddedCaptureAudioDevices(CaptureDevices))
            .GroupBy(device => device.Id, StringComparer.OrdinalIgnoreCase)
            .Select(group => group.First())
            .OrderBy(device => AudioCaptureDeviceDiscoveryService.SourceKindPriority(device.SourceKind))
            .ThenBy(device => device.IsDefault ? 0 : 1)
            .ThenBy(device => device.DriverName, StringComparer.OrdinalIgnoreCase)
            .ThenBy(device => device.Name, StringComparer.OrdinalIgnoreCase)
            .ToList();

        AudioCaptureDevices.Clear();
        foreach (var device in catalog)
        {
            AudioCaptureDevices.Add(device);
        }

        NormalizeCaptureAudioAssignments();
        if (string.IsNullOrWhiteSpace(selectedAudioId))
        {
            SelectedLocalAudioCaptureDeviceId = ResolveLocalAudioSourceDeviceId(selectedAudioId, AudioCaptureDevices);
        }
        else if (!string.Equals(SelectedLocalAudioCaptureDeviceId, selectedAudioId, StringComparison.Ordinal))
        {
            SelectedLocalAudioCaptureDeviceId = selectedAudioId;
        }
        // A saved id MISSING from the catalog stays selected: the first rebuild
        // runs before WASAPI discovery returns, and resolving-to-default here
        // overwrote the persisted mic choice on every launch (owner: Chat Mic
        // reverted to system loopback after each restart).

        RefreshShowInputEditors();
        OnPropertyChanged(nameof(AudioCaptureDevices));
        OnPropertyChanged(nameof(AudioCaptureSourceOptions));
        BuildAudioRoutingMatrix();
        RefreshAudioParticipantRows();
        RefreshLocalAudioSourceBindings();
        _ = TrySyncMediaCoreAsync();
    }

    private void NormalizeCaptureAudioAssignments()
    {
        var audioById = AudioCaptureDevices.ToDictionary(device => device.Id, StringComparer.Ordinal);
        foreach (var captureDevice in CaptureDevices)
        {
            var audioDevice = ResolveCaptureAudioAssignment(captureDevice, audioById, AudioCaptureDevices);
            if (audioDevice is null)
            {
                captureDevice.AssignedAudioDeviceId = null;
                captureDevice.AssignedAudioDeviceName = null;
            }
            else
            {
                captureDevice.AssignedAudioDeviceName = audioDevice.DisplayLabel;
            }

            captureDevice.NotifyAudioAssignmentChanged();
        }
    }

    public static AudioCaptureDevice? ResolveCaptureAudioAssignment(
        CaptureDevice captureDevice,
        IReadOnlyDictionary<string, AudioCaptureDevice> audioById,
        IEnumerable<AudioCaptureDevice> audioDevices)
    {
        if (!string.IsNullOrWhiteSpace(captureDevice.AssignedAudioDeviceId) &&
            audioById.TryGetValue(captureDevice.AssignedAudioDeviceId, out var assignedAudio))
        {
            return assignedAudio;
        }

        return audioDevices.FirstOrDefault(device =>
            device.IsAvailable &&
            device.IsEmbeddedCaptureAudio &&
            string.Equals(device.LinkedCaptureDeviceId, captureDevice.Id, StringComparison.Ordinal));
    }

    private async Task RefreshAudioRenderDevicesAsync()
    {
        IReadOnlyList<AudioRenderDevice> discovered;
        try
        {
            discovered = await _audioRenderDiscovery.DiscoverDevicesAsync().ConfigureAwait(false);
        }
        catch
        {
            discovered = [];
        }

        RunOnUiThread(() => ApplyDiscoveredAudioRenderDevices(discovered));
    }

    private void ApplyDiscoveredAudioRenderDevices(IReadOnlyList<AudioRenderDevice> discovered)
    {
        AudioRenderDevices.Clear();
        foreach (var device in discovered)
        {
            AudioRenderDevices.Add(device);
        }

        if (string.IsNullOrWhiteSpace(SelectedAudioMonitorDeviceId) ||
            AudioRenderDevices.All(device => !string.Equals(device.Id, SelectedAudioMonitorDeviceId, StringComparison.Ordinal)))
        {
            // First run, or the saved device disappeared: land on the OS default
            // (the "System default output" pseudo-entry), never on whichever
            // device happens to sort first alphabetically (phase B2).
            SelectedAudioMonitorDeviceId =
                AudioRenderDevices.FirstOrDefault(device => device.IsDefault)?.Id ??
                AudioRenderDevices.FirstOrDefault()?.Id ?? string.Empty;
        }

        OnPropertyChanged(nameof(AudioRenderDevices));
        RefreshAudioMonitorBindings();
    }

    public void SetCaptureDeviceAudioSource(string? captureDeviceId, string? audioDeviceId)
    {
        if (string.IsNullOrWhiteSpace(captureDeviceId) ||
            CaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, captureDeviceId, StringComparison.Ordinal)) is not { } captureDevice)
        {
            return;
        }

        var normalizedAudioDeviceId = string.IsNullOrWhiteSpace(audioDeviceId) ? null : audioDeviceId;
        var audioDevice = normalizedAudioDeviceId is null
            ? null
            : AudioCaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, normalizedAudioDeviceId, StringComparison.Ordinal));

        captureDevice.AssignedAudioDeviceId = audioDevice?.Id;
        captureDevice.AssignedAudioDeviceName = audioDevice?.DisplayLabel;
        captureDevice.NotifyAudioAssignmentChanged();

        foreach (var slot in ShowInputs.Where(slot =>
            string.Equals(slot.CaptureDeviceId, captureDevice.Id, StringComparison.Ordinal)))
        {
            slot.AudioDeviceId = captureDevice.AssignedAudioDeviceId;
        }

        RefreshShowInputEditors();
        BuildAudioRoutingMatrix();
        RefreshAudioReadoutBindings();
        _ = TrySyncMediaCoreAsync();
    }

    [RelayCommand]
    private async Task ConnectCaptureDeviceAsync(string deviceId)
    {
        var device = CaptureDevices.FirstOrDefault(d => d.Id == deviceId);
        if (device is null || device.ConnectionState == CaptureConnectionState.Connected)
        {
            return;
        }

        if (await TryConnectRtmpIngestAsync(device).ConfigureAwait(false)) return;

        if (IsVirtualSrtIngestDevice(device))
        {
            device.ConnectionState = CaptureConnectionState.Connected;
            device.SignalPresent = false;
            AssignConnectedCaptureDeviceToShowInput(device);
            RefreshDualCaptureSourceOptions();
            RefreshCaptureFleetSummary();
            RefreshShowInputEditors();
            RefreshPreviewRoutingState();
            RefreshMultiviewGridTiles();
            CommandStatus = $"{device.Vendor.ToUpperInvariant()} source routed. Waiting for video.";
            return;
        }

        // Browser sources (BR-1) are ALWAYS core-owned: the core spawns/supervises
        // the browser host the moment browser-add lands, so there is nothing to
        // connect shell-side — the periodic native-device refresh carries their
        // real state. Reflect the core's ownership and bail.
        if (device.Id.StartsWith("browser:", StringComparison.Ordinal))
        {
            device.ConnectionState = CaptureConnectionState.Connected;
            RefreshCaptureFleetSummary();
            RefreshShowInputEditors();
            return;
        }

        // #1429: Bars & tone is generated by the core and never connects anywhere.
        if (BuiltInSources.IsBuiltIn(device.Id))
        {
            device.ConnectionState = CaptureConnectionState.Connected;
            device.SignalPresent = true;
            RefreshShowInputEditors();
            return;
        }

        // Screen sources connect CORE-SIDE: connect-capture-device starts the
        // WGC session and frames enter the compositor as "capture:screen:<n>".
        if (ShowInputRosterService.UsesNativeCaptureSession(device))
        {
            try
            {
                LaunchLog.Write(string.Format("capture: screen connect requested {0}", device.Id));
                await EnsureMediaCoreRunningAsync("Preparing capture...").ConfigureAwait(false);
                var statuses = await _bridge.ConnectNativeCaptureDeviceAsync(device.Id).ConfigureAwait(false);
                var match = statuses.FirstOrDefault(s => s.Id == device.Id);
                LaunchLog.Write(string.Format("capture: screen connect response {0}: statuses={1} match={2}", device.Id, statuses.Count, match?.ConnectionState ?? "none"));
                RunOnUiThread(() =>
                {
                    device.ConnectionState = ShowInputRosterService.NativeCaptureSessionStarted(device, match?.ConnectionState)
                        ? CaptureConnectionState.Connected
                        : CaptureConnectionState.Detected;
                    device.SignalPresent = match?.SignalPresent ?? false;
                    if (device.ConnectionState == CaptureConnectionState.Connected)
                    {
                        AssignConnectedCaptureDeviceToShowInput(device);
                        RefreshDualCaptureSourceOptions();
                        RefreshCaptureFleetSummary();
                        RefreshShowInputEditors();
                        RefreshPreviewRoutingState();
                        RefreshMultiviewGridTiles();
                        CommandStatus = $"Screen capture live: {device.Name}.";
                    }
                    else
                    {
                        CommandStatus = $"Screen capture failed to start for {device.Name}.";
                    }
                });
            }
            catch (Exception ex)
            {
                LaunchLog.Write($"capture: screen connect failed {device.Id}: {ex.Message}");
            }
            return;
        }

        // Native-first UVC path (opt-in via COREVIDEO_NATIVE_UVC=1): let the
        // core open the camera with its Media Foundation adapter — frames enter
        // the compositor directly, skipping the MediaCapture -> shared-memory
        // hop. Any decline (stub core, unknown device, open failure) falls
        // through to the existing WinUI MediaCapture bridge below.
        if (NativeUvcCapturePolicy.ShouldPreferNativeCapture(
                Environment.GetEnvironmentVariable(NativeUvcCapturePolicy.EnvironmentVariableName),
                device.Vendor))
        {
            if (await TryConnectNativeUvcCaptureAsync(device).ConfigureAwait(false))
            {
                return;
            }

            LaunchLog.Write($"capture: native uvc declined {device.Id}; falling back to WinUI MediaCapture bridge");
        }

        try
        {
            var format = await _captureFrameReader.StartAsync(device).ConfigureAwait(false);
            RunOnUiThread(() =>
            {
                if (!CaptureDeviceSharedMemoryWriter.IsCurrentSession(device.Id, format.SessionToken))
                {
                    return;
                }
                device.ConnectionState = CaptureConnectionState.Connected;
                device.ApplyFormatTelemetry(format.Width, format.Height, format.Fps);
                device.SignalPresent = false;
                AssignConnectedCaptureDeviceToShowInput(device);
                RefreshDualCaptureSourceOptions();
                RefreshCaptureFleetSummary();
                RefreshShowInputEditors();
                RefreshPreviewRoutingState();
                RefreshMultiviewGridTiles();
                CommandStatus = $"{device.Name} brought online as program source";
            });
        }
        catch (OperationCanceledException)
        {
            // A newer lifecycle action already owns the device state.
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"capture: open failed {device.Id}: {ex.GetType().Name}: {ex.Message}");
            RunOnUiThread(() =>
            {
                device.ConnectionState = CaptureConnectionState.Error;
                device.SignalPresent = false;
                RefreshCaptureFleetSummary();
                RefreshShowInputEditors();
                RefreshPreviewRoutingState();
                RefreshMultiviewGridTiles();
                CommandStatus = $"{device.Name} failed to open: {ex.Message}";
            });
        }
    }

    // Attempts the native core (Media Foundation UVC) capture path for a camera.
    // Success = the core's connect-capture-device response reports this device
    // connected (matched by stable id, or by the OS symbolic link when the
    // hashed ids disagree over symbolic-link casing). Never throws.
    private async Task<bool> TryConnectNativeUvcCaptureAsync(CaptureDevice device)
    {
        try
        {
            await EnsureMediaCoreRunningAsync("Preparing capture...").ConfigureAwait(false);
            // outputSourceId = device.Id: the core keys the camera's frames by the
            // SHELL's routing id, not its own MF-enumerated id, so the native frame
            // (`capture:<device.Id>`) matches the multiview/scene routing instead of
            // showing a placeholder tile.
            var devices = await _bridge.ConnectNativeCaptureDeviceAsync(device.Id, outputSourceId: device.Id).ConfigureAwait(false);
            var match = NativeUvcCapturePolicy.FindConnectedDevice(devices, device.Id, device.NativeDeviceId);
            if (match is null && !string.IsNullOrWhiteSpace(device.NativeDeviceId))
            {
                // Stable-id mismatch (WinRT vs MF symbolic-link casing): retry
                // addressing the device by its OS identity, which the core
                // matches case-insensitively — but STILL key frames by device.Id.
                devices = await _bridge.ConnectNativeCaptureDeviceAsync(device.NativeDeviceId, outputSourceId: device.Id).ConfigureAwait(false);
                match = NativeUvcCapturePolicy.FindConnectedDevice(devices, device.Id, device.NativeDeviceId);
            }

            if (match is null)
            {
                return false;
            }

            // The core reports the device "connected" — but connect() flips to
            // "connected" the instant the reader thread STARTS, before any frame
            // arrives. A single-consumer capture card (Elgato HD60 S+) held by
            // another app opens + negotiates fine, then delivers no samples: it
            // would sit forever on a placeholder tile. CONFIRM a real first frame
            // (signalPresent) before committing; if the core's no-first-frame
            // watchdog fires (device → "error") or the window elapses, release
            // native and fall back to the WinUI MediaCapture bridge below.
            if (!await ConfirmNativeFirstFrameAsync(device).ConfigureAwait(false))
            {
                try
                {
                    // Connect may have resolved the OS link because the shell and
                    // core hashes differ. Release that resolved device, not its routing alias.
                    await _bridge.DisconnectNativeCaptureDeviceAsync(match.Id).ConfigureAwait(false);
                }
                catch (Exception disconnectEx)
                {
                    LaunchLog.Write($"capture: native uvc release failed {device.Id}: {disconnectEx.Message}");
                }
                LaunchLog.Write($"capture: native uvc no first frame {device.Id}; releasing and falling back to bridge");
                return false;
            }

            // The core now owns this camera via Media Foundation. Tear down any managed
            // MediaCapture bridge session for the same device so we never run two readers
            // against one device (the bridge reader would otherwise keep restarting — see
            // the OutputFormatNotSupported storm on 2026-07-10). No-op if none is running.
            await _captureBridge.StopAsync(device.Id, BridgeCaptureStopReason.NativeTakeover).ConfigureAwait(false);

            LaunchLog.Write(
                $"capture: native uvc connected {device.Id} ({match.Width}x{match.Height}@{match.FrameRate}, core id {match.Id})");
            RunOnUiThread(() =>
            {
                device.ConnectionState = CaptureConnectionState.Connected;
                device.ApplyFormatTelemetry(match.Width, match.Height, match.FrameRate);
                device.SignalPresent = match.SignalPresent;
                AssignConnectedCaptureDeviceToShowInput(device);
                RefreshDualCaptureSourceOptions();
                RefreshCaptureFleetSummary();
                RefreshShowInputEditors();
                RefreshPreviewRoutingState();
                RefreshMultiviewGridTiles();
                CommandStatus = $"{device.Name} brought online via native core capture";
            });
            return true;
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"capture: native uvc connect failed {device.Id}: {ex.GetType().Name}: {ex.Message}");
            return false;
        }
    }

    // Polls the core's capture-device status until the native reader delivers a
    // real first frame (signalPresent=true → commit) or the reader fails to
    // (device errors / disappears / the window elapses → fall back to the WinUI
    // MediaCapture bridge). Bounded and off the UI thread; never throws.
    private async Task<bool> ConfirmNativeFirstFrameAsync(CaptureDevice device)
    {
        var elapsed = System.Diagnostics.Stopwatch.StartNew();
        try
        {
            while (true)
            {
                IReadOnlyList<NativeCaptureDeviceStatus> devices;
                try
                {
                    devices = await _bridge.ListNativeCaptureDevicesAsync().ConfigureAwait(false);
                }
                catch (Exception ex)
                {
                    LaunchLog.Write($"capture: native uvc first-frame poll failed {device.Id}: {ex.Message}");
                    return false;
                }

                var status = NativeUvcCapturePolicy.FindDevice(devices, device.Id, device.NativeDeviceId);
                switch (NativeUvcCapturePolicy.EvaluateFirstFrame(status, (int)elapsed.ElapsedMilliseconds))
                {
                    case NativeUvcCapturePolicy.FirstFrameOutcome.Confirmed:
                        return true;
                    case NativeUvcCapturePolicy.FirstFrameOutcome.FallBack:
                        if (!string.IsNullOrWhiteSpace(status?.Warning))
                        {
                            LaunchLog.Write($"capture: native uvc device warning {device.Id}: {status!.Warning}");
                        }
                        return false;
                    default:
                        await Task.Delay(250).ConfigureAwait(false);
                        break;
                }
            }
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"capture: native uvc first-frame wait error {device.Id}: {ex.Message}");
            return false;
        }
    }

    [RelayCommand]
    private Task NudgeCaptureAudioEarlierAsync(string deviceId) =>
        SetCaptureAudioSyncOffsetAsync(deviceId, ResolveCaptureAudioSyncOffset(deviceId) - 20);

    [RelayCommand]
    private Task NudgeCaptureAudioLaterAsync(string deviceId) =>
        SetCaptureAudioSyncOffsetAsync(deviceId, ResolveCaptureAudioSyncOffset(deviceId) + 20);

    [RelayCommand]
    private Task ResetCaptureAudioSyncAsync(string deviceId) =>
        SetCaptureAudioSyncOffsetAsync(deviceId, 0);

    private async Task SetCaptureAudioSyncOffsetAsync(string deviceId, int offsetMs)
    {
        var device = CaptureDevices.FirstOrDefault(item => string.Equals(item.Id, deviceId, StringComparison.Ordinal));
        if (device is null)
        {
            return;
        }

        var clamped = Math.Clamp(offsetMs, -500, 500);
        device.AudioSyncOffsetMs = clamped;
        RefreshCaptureFleetSummary();

        try
        {
            await EnsureMediaCoreRunningAsync("Starting media core...").ConfigureAwait(false);
            await _bridge.SetCaptureAudioSyncOffsetAsync(deviceId, clamped).ConfigureAwait(false);
            RunOnUiThread(() => CommandStatus = $"{device.Name} audio sync set to {clamped} ms");
        }
        catch (Exception ex)
        {
            RunOnUiThread(() => CommandStatus = $"{device.Name} audio sync not applied: {ex.Message}");
        }
    }

    private int ResolveCaptureAudioSyncOffset(string deviceId) =>
        CaptureDevices.FirstOrDefault(item => string.Equals(item.Id, deviceId, StringComparison.Ordinal))?.AudioSyncOffsetMs ?? 0;

    [RelayCommand]
    private void ToggleSelectedParticipantMute()
    {
        var mix = SelectedAudioMix;
        if (mix is null)
        {
            return;
        }

        mix.Muted = !mix.Muted;
        RefreshMixerValueBindings(mix.ParticipantId);
        RefreshAudioProcessingTargets();
        OnPropertyChanged(nameof(SelectedMuteButtonLabel));
        OnPropertyChanged(nameof(SelectedInsertChainLabel));
        CommandStatus = mix.Muted
            ? $"{SelectedParticipant?.Name} muted in mix"
            : $"{SelectedParticipant?.Name} unmuted in mix";
        _ = TrySyncMediaCoreAsync();
    }

    private void RefreshCaptureFleetSummary()
    {
        CaptureFleetSummary = ProductionStateHelper.CaptureFleetSummary(
            CaptureDevices.Where(device => !BuiltInSources.IsBuiltIn(device.Id)).ToList());
        UpdateDualCaptureSummary();
    }

    private void OnSrtIngestSettingsChanged()
    {
        OnPropertyChanged(nameof(SrtIngestSummary));
        OnPropertyChanged(nameof(SrtIngestCountSummary));
        OnPropertyChanged(nameof(CanAddSrtIngestSource));
        OnPropertyChanged(nameof(SrtIngestRuntimeSummary));
        RefreshVirtualSrtIngestDevices();
        RefreshShowInputEditors();
        RefreshPreviewRoutingState();
        RefreshMultiviewGridTiles();
    }

    // ---- Browser sources (BR-1, docs/capture-sources-spec.md §4) ------------------
    // Minimal add affordance: URL + size preset. The CORE owns the browser host
    // process; the source arrives via the periodic native-device refresh as a
    // "browser:<n>" capture device (kind chip "Browser" in the unified picker).

    [ObservableProperty]
    private string _newBrowserSourceUrl = string.Empty;

    // The chosen size; the index the pickers bind to is its place in the offered list,
    // which follows the GPU tier (GpuTierPolicy.OfferedBrowserSourceSizes).
    private (int Width, int Height) _newBrowserSourceSize = (1920, 1080);

    public IReadOnlyList<(int Width, int Height)> OfferedBrowserSourceSizes =>
        GpuTierPolicy.OfferedBrowserSourceSizes(AllowAboveGpuTier);

    public IReadOnlyList<string> BrowserSourcePresetOptions =>
        OfferedBrowserSourceSizes.Select(size => $"{size.Width}x{size.Height}").ToList();

    public int NewBrowserSourcePresetIndex
    {
        get
        {
            var offered = OfferedBrowserSourceSizes;
            var index = IndexOfSize(offered, _newBrowserSourceSize);
            return index >= 0 ? index : Math.Max(0, IndexOfSize(offered, (1920, 1080)));
        }
        set
        {
            var offered = OfferedBrowserSourceSizes;
            if (value < 0 || value >= offered.Count || offered[value] == _newBrowserSourceSize) return;
            _newBrowserSourceSize = offered[value];
            OnPropertyChanged();
        }
    }

    /// <summary>Selects an offered browser-source size; false when the size is not offered (unknown, or above the GPU tier).</summary>
    public bool SelectBrowserSourceSize(int width, int height)
    {
        var index = IndexOfSize(OfferedBrowserSourceSizes, (width, height));
        if (index < 0) return false;
        NewBrowserSourcePresetIndex = index;
        return true;
    }

    private static int IndexOfSize(IReadOnlyList<(int Width, int Height)> sizes, (int Width, int Height) size)
    {
        for (var i = 0; i < sizes.Count; i++) if (sizes[i] == size) return i;
        return -1;
    }

    private void RefreshBrowserSourcePresetOptions()
    {
        if (IndexOfSize(OfferedBrowserSourceSizes, _newBrowserSourceSize) < 0) _newBrowserSourceSize = (1920, 1080);
        OnPropertyChanged(nameof(BrowserSourcePresetOptions));
        OnPropertyChanged(nameof(NewBrowserSourcePresetIndex));
    }

    [RelayCommand]
    private async Task AddBrowserSourceAsync()
    {
        var url = NewBrowserSourceUrl?.Trim() ?? string.Empty;
        if (url.Length == 0)
        {
            CommandStatus = "Enter a URL for the browser source (https://…).";
            return;
        }
        if (!url.StartsWith("http://", StringComparison.OrdinalIgnoreCase) &&
            !url.StartsWith("https://", StringComparison.OrdinalIgnoreCase) &&
            !url.StartsWith("file://", StringComparison.OrdinalIgnoreCase) &&
            !url.StartsWith("data:", StringComparison.OrdinalIgnoreCase))
        {
            url = "https://" + url;  // operator typed a bare host — assume https
        }

        var offeredSizes = OfferedBrowserSourceSizes;
        var (width, height) = offeredSizes[Math.Clamp(NewBrowserSourcePresetIndex, 0, offeredSizes.Count - 1)];
        try
        {
            await _bridge.AddBrowserSourceAsync(url, width, height, 30).ConfigureAwait(false);
            RunOnUiThread(() =>
            {
                NewBrowserSourceUrl = string.Empty;
                CommandStatus = $"Browser source added ({width}x{height}) — starting its host…";
            });
            // Pick the new "browser:<n>" device up immediately (it also arrives on
            // the periodic refresh).
            await RefreshCaptureDevicesAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"browser: add failed: {ex.Message}");
            RunOnUiThread(() => CommandStatus = $"Browser source add FAILED: {ex.Message}");
        }
    }

    // Control-surface entry points (browser.remove / browser.reload). LOUD on failure.
    public async Task RemoveBrowserSourceAsync(string browserId)
    {
        try
        {
            await _bridge.RemoveBrowserSourceAsync(browserId).ConfigureAwait(false);
            RunOnUiThread(() =>
            {
                _onAirBrowserOverlayIds.Remove(browserId);
                _previewBrowserOverlayIds.Remove(browserId);
                if (string.Equals(_primaryBrowserOverlayId, browserId, StringComparison.Ordinal))
                {
                    _primaryBrowserOverlayId = null;
                }
                NotifyBrowserOverlayControlStateChanged();
                CommandStatus = $"Browser source {browserId} removed.";
            });
            await RefreshCaptureDevicesAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"browser: remove failed: {ex.Message}");
            RunOnUiThread(() => CommandStatus = $"Browser source remove FAILED: {ex.Message}");
            throw;
        }
    }

    public async Task ReloadBrowserSourceAsync(string browserId)
    {
        try
        {
            await _bridge.ReloadBrowserSourceAsync(browserId).ConfigureAwait(false);
            RunOnUiThread(() => CommandStatus = $"Browser source {browserId} reloading.");
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"browser: reload failed: {ex.Message}");
            RunOnUiThread(() => CommandStatus = $"Browser source reload FAILED: {ex.Message}");
            throw;
        }
    }

    // SRT-ingest add/remove bodies moved to ShowInputsCoordinator (PR3 strangler). These stay the
    // generated [RelayCommand]s (AddSrtIngestSourceCommand / RemoveSrtIngestSourceCommand) so XAML
    // x:Bind + the CanAddSrtIngestSource CanExecute wiring are unchanged.
    [RelayCommand(CanExecute = nameof(CanAddSrtIngestSource))]
    private void AddSrtIngestSource() => _showInputsCoordinator.AddSrtIngestSource();

    [RelayCommand]
    private void RemoveSrtIngestSource(string sourceId) => _showInputsCoordinator.RemoveSrtIngestSource(sourceId);

    private void OnSrtIngestSourcesChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (e.OldItems is not null)
        {
            foreach (var source in e.OldItems.OfType<SrtIngestSource>())
            {
                source.PropertyChanged -= OnSrtIngestSourcePropertyChanged;
            }
        }

        if (e.NewItems is not null)
        {
            foreach (var source in e.NewItems.OfType<SrtIngestSource>())
            {
                source.PropertyChanged += OnSrtIngestSourcePropertyChanged;
            }
        }

        AddSrtIngestSourceCommand.NotifyCanExecuteChanged();
        OnSrtIngestSettingsChanged();
    }

    private void OnSrtIngestSourcePropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (sender is not SrtIngestSource source)
        {
            return;
        }

        OnPropertyChanged(nameof(SrtIngestSummary));
        RefreshVirtualSrtIngestDevice(source);
        RefreshShowInputEditors();
        RefreshPreviewRoutingState();
        RefreshMultiviewGridTiles();
    }

    private void RefreshDualCaptureSourceOptions()
    {
        DualCaptureSourceOptions = ShowInputRosterService.BuildCaptureSourceOptions(CaptureDevices);

        _applyingDualCaptureSelection = true;
        try
        {
            var primary = ResolveCaptureDevice(PrimaryCaptureDeviceId);
            if (primary is null)
            {
                PrimaryCaptureDeviceId =
                    CaptureDevices.FirstOrDefault(device => device.IsConnected)?.Id ??
                    CaptureDevices.FirstOrDefault()?.Id;
            }

            var secondary = ResolveCaptureDevice(SecondaryCaptureDeviceId);
            if (secondary is null || string.Equals(SecondaryCaptureDeviceId, PrimaryCaptureDeviceId, StringComparison.Ordinal))
            {
                SecondaryCaptureDeviceId =
                    CaptureDevices.FirstOrDefault(device =>
                        device.IsConnected &&
                        !string.Equals(device.Id, PrimaryCaptureDeviceId, StringComparison.Ordinal))?.Id ??
                    CaptureDevices.FirstOrDefault(device =>
                        !string.Equals(device.Id, PrimaryCaptureDeviceId, StringComparison.Ordinal))?.Id;
            }
        }
        finally
        {
            _applyingDualCaptureSelection = false;
        }

        ApplyDualCaptureSelection();
    }

    // THE THIRD SOURCE-STUFFER DIED HERE (owner-reported three times on 2026-08-09:
    // "the Sources screen keeps putting the local webcams back into Inputs 1 and 2").
    //
    // This method used to write the primary/secondary dual-capture selection STRAIGHT
    // into ShowInputs[0] and ShowInputs[1] (slots 1-2) via ApplyCaptureDeviceToShowInputSlot
    // (slot.Kind = webcam kind, slot.CaptureDeviceId = device.Id, slot.InShow = true —
    // unconditionally, clobbering whatever the operator had placed there). And
    // RefreshDualCaptureSourceOptions AUTO-PICKS the first two connected capture devices
    // — the operator's local webcams — whenever no selection resolves, so the pair ran
    // as a pure background stuffer on EVERY capture-fleet pass: device-watcher events,
    // opening the Inputs tab (OnActiveTabChanged), every capture connect (incl. the
    // auto-connect storm after a relaunch), SRT virtual-device refresh. NOTHING in the
    // UI binds Primary/Secondary/DualCapture* any more (the SRC-1 unified picker
    // replaced the dual-capture combos), so no operator action was involved at all —
    // and the coalesced roster save then PERSISTED the stomp, which is why relaunches
    // restored webcams over the operator's saved Zoom guests. launch.log fingerprint,
    // live meeting 2026-08-09: 20:05:32 operator sets slots 1-2 to Zoom guests →
    // 20:05:44 both flip back to UvcWebcam; again at 20:11:41; and 800 ms after the
    // 20:01:43 relaunch the freshly RESTORED roster was stomped before the operator
    // touched anything. It survived the two earlier fixes because it is neither the
    // auto-assign refill (ShowInputRosterService) nor EnsureAssignedSlotsForInShow.
    //
    // THE LAW (owner, stated three times that day): sources appear in slots by
    // OPERATOR action or by NEWCOMER auto-assign ONLY. This path now only maintains
    // the dual-capture summary text; it touches no slot. Do not resurrect the write.
    private void ApplyDualCaptureSelection()
    {
        if (_applyingDualCaptureSelection)
        {
            return;
        }

        _applyingDualCaptureSelection = true;
        try
        {
            var primary = ResolveCaptureDevice(PrimaryCaptureDeviceId);
            var secondary = ResolveCaptureDevice(SecondaryCaptureDeviceId);
            if (primary is not null && secondary is not null && primary.Id == secondary.Id)
            {
                secondary = CaptureDevices.FirstOrDefault(device => device.Id != primary.Id);
                SecondaryCaptureDeviceId = secondary?.Id;
            }

            UpdateDualCaptureSummary();
        }
        finally
        {
            _applyingDualCaptureSelection = false;
        }
    }

    private void UpdateDualCaptureSummary()
    {
        var primary = ResolveCaptureDevice(PrimaryCaptureDeviceId);
        var secondary = ResolveCaptureDevice(SecondaryCaptureDeviceId);
        DualCaptureLive = primary?.IsConnected == true && secondary?.IsConnected == true;
        DualCaptureSummary = (primary, secondary) switch
        {
            (null, null) => "Choose primary and secondary capture sources.",
            ({ } first, null) => $"{first.Name} selected as primary - choose a different secondary source.",
            (null, { } second) => $"{second.Name} selected as secondary - choose a primary source.",
            ({ } first, { } second) => $"{first.Name} primary - {second.Name} secondary"
        };
    }

    private CaptureDevice? ResolveCaptureDevice(string? deviceId) =>
        string.IsNullOrWhiteSpace(deviceId)
            ? null
            : CaptureDevices.FirstOrDefault(device => string.Equals(device.Id, deviceId, StringComparison.Ordinal));

    private async Task RefreshCaptureDevicesAsync()
    {
        IReadOnlyList<CaptureDevice> discovered;
        try
        {
            discovered = await _captureDiscovery.DiscoverDevicesAsync().ConfigureAwait(false);
        }
        catch
        {
            discovered = [];
        }

        // Screen sources (capture-sources-spec SC): the CORE enumerates monitors
        // ("screen:<n>" via Windows.Graphics.Capture); the WinUI device class
        // only sees webcams, so merge the core list here.
        var screens = new List<CaptureDevice>();
        try
        {
            await EnsureMediaCoreRunningAsync("Preparing capture devices...").ConfigureAwait(false);
            var nativeDevices = await _bridge.ListNativeCaptureDevicesAsync().ConfigureAwait(false);
            foreach (var native in nativeDevices)
            {
                if (ShowInputRosterService.MapCoreOwnedCaptureDevice(native) is { } mapped)
                    screens.Add(mapped);
            }
        }
        catch
        {
            // Stub core or no native bridge: screens simply absent.
        }

        RunOnUiThread(() =>
        {
            ApplyDiscoveredCaptureDevices(screens.Count == 0 ? discovered : [.. discovered, .. screens]);
            SweepGhostShowInputAssignments();
            EnsureAssignedScreensConnected();
        });
    }

    private void ApplyDiscoveredCaptureDevices(IReadOnlyList<CaptureDevice> discovered)
    {
        var priorById = CaptureDevices.ToDictionary(device => device.Id, device => device);
        foreach (var vanished in BridgeCaptureStopPolicy.VanishedBridgedDeviceIds(
            priorById.Keys, discovered.Select(device => device.Id), CaptureDeviceSharedMemoryWriter.TrackedDeviceIds()))
        {
            _ = _captureBridge.StopAsync(vanished, BridgeCaptureStopReason.DeviceRemoved);
        }
        CaptureDevices.Clear();
        foreach (var device in discovered.Concat(CreateVirtualSrtIngestDevices()).Concat(
            CreateVirtualRtmpIngestDevices().Where(virtualDevice => discovered.All(found => found.Id != virtualDevice.Id)))
            // #1429: Bars & tone is always available: the core generates it, nothing discovers it.
            .Concat(new[] { BuiltInSources.CreateBarsToneDevice() }.Where(builtIn => discovered.All(found => found.Id != builtIn.Id))))
        {
            if (priorById.TryGetValue(device.Id, out var prior))
            {
                if (!device.Vendor.Equals("rtmp", StringComparison.OrdinalIgnoreCase) ||
                    device.ConnectionState != CaptureConnectionState.Error)
                {
                    device.ConnectionState = prior.ConnectionState;
                }
                if (!device.Vendor.Equals("rtmp", StringComparison.OrdinalIgnoreCase))
                {
                    device.SignalPresent = prior.SignalPresent;
                }
                device.SelectedInputId = prior.SelectedInputId;
                device.AudioSyncOffsetMs = prior.AudioSyncOffsetMs;
                device.AssignedAudioDeviceId = prior.AssignedAudioDeviceId;
                device.AssignedAudioDeviceName = prior.AssignedAudioDeviceName;
                if (!device.Vendor.Equals("rtmp", StringComparison.OrdinalIgnoreCase))
                {
                    device.ApplyFormatTelemetry(
                        prior.Width > 0 ? prior.Width : prior.ObservedFrameWidth,
                        prior.Height > 0 ? prior.Height : prior.ObservedFrameHeight,
                        prior.FrameRate > 0 ? prior.FrameRate : prior.ObservedFrameRate);
                }
                device.ApplyObservedFrameTelemetry(prior.ObservedFrameWidth, prior.ObservedFrameHeight, prior.ObservedFrameRate);
            }

            device.IsBrowserOverlayOnAir = _onAirBrowserOverlayIds.Contains(device.Id);
            device.IsBrowserOverlayInPreview = _previewBrowserOverlayIds.Contains(device.Id);
            ProductionStateHelper.PopulateCaptureDeviceDropoutPolicy(device, _sourceDropoutPolicies);

            CaptureDevices.Add(device);
        }

        NormalizeCaptureAudioAssignments();
        RefreshDualCaptureSourceOptions();
        RefreshCaptureFleetSummary();
        RefreshShowInputEditors();
        RefreshPreviewRoutingState();
        RefreshMultiviewGridTiles();
        OnPropertyChanged(nameof(HasCaptureDevices));
        OnPropertyChanged(nameof(BrowserCaptureDevices));
        OnPropertyChanged(nameof(HasBrowserCaptureDevices));
        NotifyBrowserOverlayControlStateChanged();
        RebuildAudioCaptureDeviceCatalog();
        QueueSelectedCaptureDevicesOnline();
    }

    private void RefreshVirtualSrtIngestDevices()
    {
        foreach (var source in SrtIngestSources)
        {
            RefreshVirtualSrtIngestDevice(source);
        }

        var activeIds = SrtIngestSources
            .Select(source => source.DeviceId)
            .ToHashSet(StringComparer.Ordinal);
        foreach (var staleDevice in CaptureDevices
            .Where(device => IsVirtualSrtIngestDevice(device) && !activeIds.Contains(device.Id))
            .ToList())
        {
            RemoveVirtualNetworkIngestDevice(staleDevice.Id);
        }
    }

    private void RefreshVirtualSrtIngestDevice(SrtIngestSource source)
    {
        var prior = CaptureDevices.FirstOrDefault(device => device.Id == source.DeviceId);
        if (prior is null)
        {
            var device = CreateVirtualSrtIngestDevice(source);
            // #535 slice 4a fix round 2: CreateVirtualSrtIngestDevice defaults
            // DropoutPolicy to "hold" and has no access to _sourceDropoutPolicies
            // (it is static, shared with CreateVirtualSrtIngestDevices) — stamp
            // it here so a fresh SRT row reads back its stored policy too.
            ProductionStateHelper.PopulateCaptureDeviceDropoutPolicy(device, _sourceDropoutPolicies);
            CaptureDevices.Add(device);
        }
        else
        {
            var index = CaptureDevices.IndexOf(prior);
            var next = CreateVirtualSrtIngestDevice(source);
            next.ConnectionState = prior.ConnectionState;
            next.SignalPresent = prior.SignalPresent;
            next.SelectedInputId = prior.SelectedInputId;
            next.AudioSyncOffsetMs = prior.AudioSyncOffsetMs;
            next.AssignedAudioDeviceId = prior.AssignedAudioDeviceId;
            next.AssignedAudioDeviceName = prior.AssignedAudioDeviceName;
            next.ObservedFrameWidth = prior.ObservedFrameWidth;
            next.ObservedFrameHeight = prior.ObservedFrameHeight;
            next.ObservedFrameRate = prior.ObservedFrameRate;
            // Defensive carry-forward, then the authoritative resolver below
            // overwrites it from _sourceDropoutPolicies — this is the exact bug
            // fix round 2 found: this replace path used to carry forward every
            // OTHER field but never DropoutPolicy, so a live SRT stream set to
            // "black" reverted to "hold" on screen within seconds of any SRT
            // source property change (OnSrtIngestSourcePropertyChanged).
            next.DropoutPolicy = prior.DropoutPolicy;
            ProductionStateHelper.PopulateCaptureDeviceDropoutPolicy(next, _sourceDropoutPolicies);
            CaptureDevices[index] = next;
        }

        NormalizeCaptureAudioAssignments();
        RefreshDualCaptureSourceOptions();
        RefreshCaptureFleetSummary();
        OnPropertyChanged(nameof(HasCaptureDevices));
    }

    private void RemoveVirtualNetworkIngestDevice(string deviceId)
    {
        var device = CaptureDevices.FirstOrDefault(item => string.Equals(item.Id, deviceId, StringComparison.Ordinal));
        if (device is not null)
        {
            CaptureDevices.Remove(device);
        }

        using (ShowInputWriteScope.Enter("network-ingest-device-removed"))
        {
            foreach (var slot in ShowInputs.Where(slot =>
                slot.Kind is ShowInputKind.SrtIngest or ShowInputKind.RtmpIngest &&
                string.Equals(slot.CaptureDeviceId, deviceId, StringComparison.Ordinal)))
            {
                slot.Kind = ShowInputKind.Unassigned;
                slot.CaptureDeviceId = null;
                slot.InShow = false;
            }
        }

        foreach (var route in _sceneRoutes.Values.SelectMany(routes => routes)
            .Where(route => route.Mode == SourceRouteMode.CaptureDevice &&
                string.Equals(route.CaptureDeviceId, deviceId, StringComparison.Ordinal)))
        {
            route.Mode = SourceRouteMode.None;
            route.CaptureDeviceId = null;
            route.ParticipantId = null;
        }

        RefreshDualCaptureSourceOptions();
        RefreshCaptureFleetSummary();
        RefreshShowInputEditors();
        RefreshPreviewRoutingState();
        RefreshMultiviewGridTiles();
        OnPropertyChanged(nameof(HasCaptureDevices));
    }

    private IReadOnlyList<CaptureDevice> CreateVirtualSrtIngestDevices() =>
        SrtIngestSources.Select(CreateVirtualSrtIngestDevice).ToList();

    private static CaptureDevice CreateVirtualSrtIngestDevice(SrtIngestSource source) =>
        new()
        {
            Id = source.DeviceId,
            NativeDeviceId = source.NativeUri,
            Vendor = "srt",
            Name = $"{source.Name} - {source.Summary}",
            Inputs =
            [
                new CaptureDeviceInput
                {
                    Id = source.Id,
                    Label = source.Name
                }
            ],
            SelectedInputId = source.Id,
            Width = 1920,
            Height = 1080,
            FrameRate = 60,
            ConnectionState = CaptureConnectionState.Detected,
            SignalPresent = false,
            AudioSyncOffsetMs = 0
        };

    private void RefreshProductionReadouts()
    {
        MagicScene.Recommendation = ProductionStateHelper.BuildAutomationRecommendation(
            _bridge.LastSnapshot?.AutoProduction,
            RoomVideoParticipants,
            Scenes,
            AutomationPreferScreenShare,
            (int)Math.Round(AutomationPanelParticipantThreshold));
        FeedHealthRows = ProductionStateHelper.BuildFeedHealthRows(
            RoomParticipantsForInputs,
            _participantProductionRoles,
            _bridge.LastSnapshot?.ZoomSubscriptions,
            _sourceDropoutPolicies);
        FeedHealthSummary = ProductionStateHelper.FeedHealthSummary(RoomParticipantsForInputs);
        MagicSceneStatus = ProductionStateHelper.BuildMagicSceneStatus(RoomVideoParticipants);
        MediaBinSummary = ProductionStateHelper.MediaBinSummary(MediaBinGroups.Sum(group => group.Assets.Count));
        AutoProductionReadout = MagicScene.BuildAutoProductionReadout();
        RefreshAudioMixChannels();
        RefreshCaptureFleetSummary();

        OnPropertyChanged(nameof(HasCaptureDevices));
        OnPropertyChanged(nameof(HasMediaBinAssets));
        OnPropertyChanged(nameof(HasCaptionTranscript));
        OnPropertyChanged(nameof(FeedHealthRows));
        NotifyShowReadinessChanged();
        OnPropertyChanged(nameof(SceneIntelligenceSummary));
        OnPropertyChanged(nameof(RecommendedSceneName));
        OnPropertyChanged(nameof(RecommendedLayout));
        OnPropertyChanged(nameof(RecommendedConfidence));
        OnPropertyChanged(nameof(AutoProductionReason));
        OnPropertyChanged(nameof(AutoSwitchLabel));
        OnPropertyChanged(nameof(AutomationPolicySummary));
        OnPropertyChanged(nameof(AutomationScenePolicySummary));
        OnPropertyChanged(nameof(AutomationOverlayPolicySummary));
        OnPropertyChanged(nameof(AutomationTakeModeLabel));
        RefreshAudioReadoutBindings();
        // ISO-4: "N ISOs armed" + per-stream health, scalar props per snapshot apply.
        RefreshIsoReadouts();
        MagicScene.EvaluateAutomationPolicy();
    }

    private void RefreshAudioReadoutBindings()
    {
        OnPropertyChanged(nameof(AudioMix));
        OnPropertyChanged(nameof(LoudnessTargetLabel));
        OnPropertyChanged(nameof(LoudnessLevelLabel));
        OnPropertyChanged(nameof(TruePeakLabel));
        OnPropertyChanged(nameof(MasterLimiterModeLabel));
        OnPropertyChanged(nameof(MasterLimiterActivityLabel));
        OnPropertyChanged(nameof(MasterLimiterSummary));
        OnPropertyChanged(nameof(MasteringActivityLabel));
        // B2 post-mastering rack meters — scalar notifications per snapshot
        // apply (the WorkspaceCompGrLevel pattern; no bound collections).
        OnPropertyChanged(nameof(MasteringMeterIntegratedLufs));
        OnPropertyChanged(nameof(MasteringMeterTruePeakDbfs));
        OnPropertyChanged(nameof(MasteringMeterIntegratedLabel));
        OnPropertyChanged(nameof(MasteringMeterTruePeakLabel));
        // Per-snapshot path: meters live, diagnostic summaries throttled.
        RefreshAudioMonitorBindings(throttleDiagnostics: true);
    }

    /// <param name="throttleDiagnostics">Set ONLY by the per-snapshot path. The
    /// validation/proof summaries below each walk the whole audio session, capture
    /// sources, senders and recording to BUILD A STRING; recomputing them on every
    /// snapshot cost a measured 9.0 ms median on the UI thread in the owner's
    /// 2026-09-12 session, out of a 19.0 ms apply against a 16.7 ms frame. Every
    /// operator gesture still passes false and gets an immediate answer.</param>
    private void RefreshAudioMonitorBindings(bool throttleDiagnostics = false)
    {
        // LIVE: cheap scalars the operator reads while working. Never throttled.
        OnPropertyChanged(nameof(SelectedAudioMonitorDeviceName));
        OnPropertyChanged(nameof(AudioMonitorVolumeLabel));
        OnPropertyChanged(nameof(AudioMonitorStatus));
        OnPropertyChanged(nameof(AudioMonitorEngineStatus));
        OnPropertyChanged(nameof(ControlRecoverySummary));
        OnPropertyChanged(nameof(LocalAudioSourceStatus));
        RefreshAudioDiagnosticSummaries(throttleDiagnostics);
    }

    private DateTime _lastAudioDiagnosticSummaryUtc = DateTime.MinValue;

    /// <summary>
    /// The DIAGNOSTIC half of the audio readouts: proof, validation checklist and the
    /// capture/bus/monitor summaries. These are human-readable status text, so a 1 s
    /// cadence is indistinguishable to a reader while a snapshot-rate recomputation
    /// (~4-6 per second) is not affordable on the UI thread.
    ///
    /// Same shape and the same interval as <c>SettingsViewModel.RefreshDiagnosticsReadout</c>,
    /// which is called one line below the per-snapshot caller for exactly this reason.
    /// </summary>
    private void RefreshAudioDiagnosticSummaries(bool throttle)
    {
        if (throttle && (DateTime.UtcNow - _lastAudioDiagnosticSummaryUtc) < TimeSpan.FromSeconds(1))
        {
            return;
        }

        _lastAudioDiagnosticSummaryUtc = DateTime.UtcNow;
        OnPropertyChanged(nameof(AudioProofSummary));
        OnPropertyChanged(nameof(AudioValidationSummary));
        OnPropertyChanged(nameof(AudioValidationChecklist));
        OnPropertyChanged(nameof(AudioValidationFirstIssue));
        OnPropertyChanged(nameof(AudioFullChainValidationSummary));
        OnPropertyChanged(nameof(AudioMeterSourceSummary));
        OnPropertyChanged(nameof(CaptureAudioSignalSummary));
        OnPropertyChanged(nameof(AudioBusTapSummary));
        OnPropertyChanged(nameof(CaptureAudioSourceSummary));
        OnPropertyChanged(nameof(StudioMonitorSummary));
    }

    private void MaybeLogAudioTelemetry(NativeMediaCoreStateSnapshot snapshot)
    {
        if (!DiagnosticLog.VerboseEnabled)
        {
            return;
        }

        var audio = snapshot.AudioMixSession;
        var capture = snapshot.CaptureAudioSources;
        var matrix = snapshot.AudioRoutingMatrix;
        var fullChainValidation = AudioValidationChecklistBuilder.SummarizeFullChain(
            audio,
            capture,
            snapshot.OutputSenderSession,
            snapshot.Recording);
        var now = DateTimeOffset.UtcNow;
        // STATE-shaped fields only. The signature previously embedded monotonic
        // counters (mixedFrames, monitorFrames, captureFrames, routed/tap frame
        // counts) and live per-tick dB strings, so it changed on EVERY snapshot
        // and the 5s throttle below never engaged — the line printed ~4x/second
        // for any live session. Counters still appear in the logged LINE; they
        // just no longer defeat the throttle.
        var signature =
            $"{LocalAudioSourceEnabled}|{SelectedLocalAudioCaptureDeviceId}|{SelectedAudioMonitorDeviceId}|{AudioMonitoringEnabled}|" +
            $"{audio.Status}|{audio.MonitorStatus}|" +
            $"{capture.Status}|{capture.SourceCount}|{capture.StreamingCount}|" +
            $"{matrix.Status}|{matrix.RoutedSendCount}|{matrix.BusTaps.Count}|" +
            $"{snapshot.OutputSenderSession.Status}|{snapshot.OutputSenderSession.ActiveSenderCount}|" +
            $"{fullChainValidation}|" +
            $"{FirstOrEmpty(audio.Warnings)}|{FirstOrEmpty(capture.Warnings)}|{FirstOrEmpty(matrix.Warnings)}";

        if (string.Equals(signature, _lastAudioTelemetrySignature, StringComparison.Ordinal) &&
            now - _lastAudioTelemetryLoggedAt < TimeSpan.FromSeconds(5))
        {
            return;
        }

        _lastAudioTelemetrySignature = signature;
        _lastAudioTelemetryLoggedAt = now;

        LaunchLog.Write(
            "audio: telemetry " +
            $"localEnabled={LocalAudioSourceEnabled} " +
            $"localDevice={TelemetryValue(SelectedLocalAudioCaptureDeviceName)} " +
            $"localStatus={TelemetryValue(LocalAudioSourceStatus)} " +
            $"monitorEnabled={AudioMonitoringEnabled} " +
            $"monitorDevice={TelemetryValue(SelectedAudioMonitorDeviceName)} " +
            $"mixStatus={TelemetryValue(audio.Status)} " +
            $"mixedFrames={audio.MixedFrameCount} " +
            $"master={audio.MasterLevel} " +
            $"monitorStatus={TelemetryValue(audio.MonitorStatus ?? "unknown")} " +
            $"monitorFrames={audio.MonitorFramesPlayed} " +
            $"captureStatus={TelemetryValue(capture.Status)} " +
            $"captureSources={capture.StreamingCount}/{capture.SourceCount} " +
            $"captureFrames={capture.CaptureFramesReceived} " +
            $"routedMaster={capture.RoutedMasterFrames} " +
            $"routedMon={capture.RoutedMonitorFrames} " +
            $"fallbackMon={capture.FallbackMonitorFrames} " +
            $"routeStatus={TelemetryValue(matrix.Status)} " +
            $"routedSends={matrix.RoutedSendCount} " +
            $"programTapFrames={matrix.ProgramTapFrames} " +
            $"fullChain={TelemetryValue(fullChainValidation, 192)} " +
            $"senders={TelemetryValue(BuildOutputSenderTelemetry(snapshot.OutputSenderSession), 512)} " +
            $"busTaps={TelemetryValue(BuildAudioBusTapTelemetry(matrix), 256)} " +
            $"sources={TelemetryValue(BuildCaptureAudioSourceTelemetry(capture), 512)} " +
            $"warnings={TelemetryValue(BuildAudioWarningTelemetry(audio, capture, matrix), 384)}");
    }

    private void OnAudioMonitorSettingsChanged()
    {
        if (AudioMonitoringEnabled)
        {
            var resolvedMonitorDeviceId = ResolveAudioMonitorDeviceId(SelectedAudioMonitorDeviceId, AudioRenderDevices);
            if (!string.Equals(resolvedMonitorDeviceId, SelectedAudioMonitorDeviceId, StringComparison.Ordinal))
            {
                SelectedAudioMonitorDeviceId = resolvedMonitorDeviceId;
                return;
            }
        }

        RefreshAudioMonitorBindings();
        if (_suppressAudioMonitorControlSubmission)
        {
            SaveProductionOutputPreferences();
            return;
        }
        _ = QueueAudioMonitorDraftAsync();
        _ = TrySyncMediaCoreAsync();
    }

    public static string ResolveLocalAudioSourceDeviceId(
        string? selectedDeviceId,
        IEnumerable<AudioCaptureDevice> devices)
    {
        var deviceList = devices.ToList();
        if (!string.IsNullOrWhiteSpace(selectedDeviceId) &&
            deviceList.Any(device =>
                string.Equals(device.Id, selectedDeviceId, StringComparison.Ordinal)))
        {
            return selectedDeviceId!;
        }

        return AudioCaptureDeviceDiscoveryService.ResolveDefaultLocalMachineAudioDeviceId(deviceList);
    }

    public static string ResolveAudioMonitorDeviceId(
        string? selectedDeviceId,
        IEnumerable<AudioRenderDevice> devices)
    {
        var deviceList = devices.ToList();
        if (!string.IsNullOrWhiteSpace(selectedDeviceId) &&
            deviceList.Any(device => string.Equals(device.Id, selectedDeviceId, StringComparison.Ordinal)))
        {
            return selectedDeviceId!;
        }

        return deviceList
            .OrderBy(device => device.Name, StringComparer.OrdinalIgnoreCase)
            .Select(device => device.Id)
            .FirstOrDefault() ?? string.Empty;
    }

    private static string BuildAudioWarningTelemetry(
        NativeMediaCoreAudioMixSession audio,
        NativeMediaCoreCaptureAudioSources capture,
        NativeMediaCoreAudioRoutingMatrix matrix)
    {
        var warnings = audio.Warnings
            .Concat(capture.Warnings)
            .Concat(matrix.Warnings)
            .Where(warning => !string.IsNullOrWhiteSpace(warning))
            .Distinct(StringComparer.Ordinal)
            .Take(3)
            .ToArray();
        return warnings.Length == 0 ? "none" : string.Join("|", warnings);
    }

    private static string BuildCaptureAudioSourceTelemetry(NativeMediaCoreCaptureAudioSources capture)
    {
        if (capture.Sources.Count == 0)
        {
            return "none";
        }

        return string.Join(
            ",",
            capture.Sources
                .OrderByDescending(source => source.Paired)
                .ThenByDescending(source => source.CaptureStreaming)
                .ThenBy(source => source.CaptureDeviceId, StringComparer.Ordinal)
                .ThenBy(source => source.SourceId, StringComparer.Ordinal)
                .Take(8)
                .Select(source =>
                    $"{TelemetryValue(source.CaptureDeviceId)}:" +
                    $"{TelemetryValue(source.SourceId ?? "unpaired")}:" +
                    $"{TelemetryValue(source.AudioSourceKind ?? "unknown")}:" +
                    $"paired={source.Paired}:" +
                    $"streaming={source.CaptureStreaming}:" +
                    $"frames={source.CaptureFramesReceived}:" +
                    $"rendered={source.CaptureFramesRendered}:" +
                    $"queued={source.CaptureQueuedFrames}:" +
                    $"underruns={source.CaptureUnderrunCount}:" +
                    $"ageMs={source.CaptureLastFrameAgeMs:0}:" +
                    $"emptyPolls={source.EmptyPacketPolls}:" +
                    $"signal={source.SignalPresent}:" +
                    $"peak={source.PeakDbfs:0.0}dB:" +
                    $"rms={source.RmsDbfs:0.0}dB:" +
                    $"fmt={source.CaptureSampleRate}x{source.CaptureChannels}:" +
                    $"endpoint={TelemetryValue(source.EndpointName ?? source.EndpointId ?? "unknown")}:" +
                    $"lastError={TelemetryValue(source.LastError ?? "none")}:" +
                    $"warning={TelemetryValue(source.Warning ?? "none")}"));
    }

    private static string BuildAudioBusTapTelemetry(NativeMediaCoreAudioRoutingMatrix matrix)
    {
        if (matrix.BusTaps.Count == 0)
        {
            return "none";
        }

        return string.Join(
            ",",
            matrix.BusTaps
                .OrderByDescending(tap => tap.Frames)
                .Take(6)
                .Select(tap =>
                    $"{TelemetryValue(tap.BusId)}:{tap.Frames}f:{tap.PeakDbfs:0.0}dB"));
    }

    private static string BuildOutputSenderTelemetry(NativeMediaCoreOutputSenderSession session)
    {
        if (session.Senders.Count == 0)
        {
            return $"{TelemetryValue(session.Status)}:{session.ActiveSenderCount}:none";
        }

        return string.Join(
            ",",
            session.Senders
                .OrderByDescending(sender => sender.FramesSent)
                .ThenBy(sender => sender.Destination, StringComparer.Ordinal)
                .Take(6)
                .Select(sender =>
                    $"{TelemetryValue(sender.Destination)}:" +
                    $"{TelemetryValue(sender.Status)}:" +
                    $"frames={sender.FramesSent}:" +
                    $"audio={sender.AudioFramesSent}f:" +
                    $"result={TelemetryValue(sender.LastResultCode ?? "none")}:" +
                    $"warning={TelemetryValue(sender.Warning ?? sender.LastError ?? "none", 128)}:" +
                    $"runtime={TelemetryValue(sender.RuntimeDetail ?? "none", 128)}"));
    }

    private static string FirstOrEmpty(IReadOnlyList<string> values) =>
        values.FirstOrDefault(value => !string.IsNullOrWhiteSpace(value)) ?? string.Empty;

    private static string TelemetryValue(string? value, int maxLength = 96)
    {
        if (string.IsNullOrWhiteSpace(value))
        {
            return "none";
        }

        var cleaned = value
            .Replace("\r", " ", StringComparison.Ordinal)
            .Replace("\n", " ", StringComparison.Ordinal)
            .Replace(";", ",", StringComparison.Ordinal);
        if (maxLength <= 3)
        {
            return cleaned.Length <= maxLength ? cleaned : cleaned[..Math.Max(0, maxLength)];
        }

        return cleaned.Length <= maxLength ? cleaned : $"{cleaned[..(maxLength - 3)]}...";
    }

    private static string FormatRecordingFailureStatus(string action, Exception exception) =>
        TransportStatusFormatter.FormatRecordingFailureStatus(action, exception);

    private static string FormatStreamingFailureStatus(string action, Exception exception) =>
        TransportStatusFormatter.FormatStreamingFailureStatus(action, exception);

    private static string FormatOutputStatusBrief(string? status) =>
        TransportStatusFormatter.FormatOutputStatusBrief(status);

    private static bool ShouldShowOutputStatusDetails(string? status) =>
        TransportStatusFormatter.ShouldShowOutputStatusDetails(status);

    private static string NormalizeStreamingFailureDetail(string? message) =>
        TransportStatusFormatter.NormalizeStreamingFailureDetail(message);

    public static string FormatAudioMonitorEngineStatus(NativeMediaCoreAudioMixSession audio)
        => FormatAudioMonitorEngineStatus(audio, capture: null);

    public static string FormatAudioMonitorEngineStatus(
        NativeMediaCoreAudioMixSession audio,
        NativeMediaCoreCaptureAudioSources? capture)
    {
        if (audio.MixedFrameCount <= 0)
        {
            return "No mixed audio frames from the media engine.";
        }

        var monitorState = audio.MonitorEnabled
            ? FormatMonitorStatus(audio)
            : "muted";
        var status = $"{audio.MixedFrameCount} mixed frames - monitor {monitorState}";
        if (capture is null)
        {
            return status;
        }

        if (!audio.MonitorEnabled && capture.RoutedMonitorFrames > 0)
        {
            return $"{status} - MON bus has {capture.RoutedMonitorFrames} frames ready";
        }

        if (audio.MonitorEnabled &&
            audio.MonitorFramesPlayed > 0 &&
            capture.RoutedMonitorFrames <= 0 &&
            (capture.FallbackMonitorFrames > 0 || capture.CaptureFramesReceived > 0 || capture.RoutedMasterFrames > 0))
        {
            return $"{status} - fallback monitor mix {Math.Max(capture.FallbackMonitorFrames, (int)audio.MonitorFramesPlayed)} frames; no routed MON bus";
        }

        if (audio.MonitorEnabled && capture.RoutedMonitorFrames <= 0)
        {
            return $"{status} - {FormatMonitorBusEvidence(capture)}";
        }

        if (audio.MonitorEnabled && audio.MonitorFramesPlayed <= 0 && capture.RoutedMonitorFrames > 0)
        {
            return $"{status} - MON bus {capture.RoutedMonitorFrames} frames, no hardware playback frames";
        }

        if (audio.MonitorEnabled && capture.RoutedMonitorFrames > 0)
        {
            return $"{status} - MON bus {capture.RoutedMonitorFrames} frames";
        }

        return status;
    }

    public static string FormatStudioMonitorSummary(
        NativeMediaCoreAudioMixSession audio,
        NativeMediaCoreCaptureAudioSources capture,
        bool monitorToggleEnabled,
        string selectedDeviceName)
    {
        var monBus = FormatMonitorBusEvidence(capture);
        if (!monitorToggleEnabled || !audio.MonitorEnabled)
        {
            return $"Monitor off - {monBus}";
        }

        var device = string.IsNullOrWhiteSpace(selectedDeviceName)
            ? "No monitor output selected"
            : selectedDeviceName;
        if (audio.MonitorStatus == "missing-device")
        {
            return $"Monitor needs output device - {monBus}";
        }

        if (audio.MonitorFramesPlayed <= 0 && capture.RoutedMonitorFrames > 0)
        {
            return $"Monitor {FormatMonitorStatus(audio)} - {device} - {monBus}, no hardware playback frames";
        }

        if (audio.MonitorFramesPlayed > 0 &&
            capture.RoutedMonitorFrames <= 0 &&
            (capture.FallbackMonitorFrames > 0 || capture.CaptureFramesReceived > 0 || capture.RoutedMasterFrames > 0))
        {
            return $"Monitor {FormatMonitorStatus(audio)} - {device} - fallback monitor mix {Math.Max(capture.FallbackMonitorFrames, (int)audio.MonitorFramesPlayed)} frames; no routed MON bus";
        }

        return $"Monitor {FormatMonitorStatus(audio)} - {device} - {monBus}";
    }

    private static string FormatMonitorBusEvidence(NativeMediaCoreCaptureAudioSources capture)
    {
        if (capture.RoutedMonitorFrames > 0)
        {
            return $"MON bus {capture.RoutedMonitorFrames} frames";
        }

        if (capture.CaptureFramesReceived > 0 || capture.RoutedMasterFrames > 0)
        {
            if (capture.FallbackMonitorFrames > 0)
            {
                return $"fallback monitor mix {capture.FallbackMonitorFrames} frames; no routed MON bus";
            }

            return $"no PCM on MON bus; source PCM {capture.CaptureFramesReceived}, PGM {capture.RoutedMasterFrames}";
        }

        return "no PCM on MON bus";
    }

    public static string FormatMonitorStatus(NativeMediaCoreAudioMixSession audio) =>
        audio.MonitorStatus switch
        {
            "playing" => $"{audio.MonitorFramesPlayed} playback frames",
            "stub-monitor" => "stub only - no hardware output",
            "armed" => "armed, waiting for audio",
            "volume-zero" => "volume at 0%",
            "dropping" => "dropping monitor samples",
            "missing-device" => "needs output device",
            "muted" => "muted",
            "unavailable" => "unavailable",
            _ => audio.MonitorStatus ?? "unknown"
        };

    public static string FormatAudioProofSummary(
        NativeMediaCoreAudioMixSession audio,
        NativeMediaCoreCaptureAudioSources capture,
        NativeMediaCoreOutputSenderSession? outputSenderSession = null,
        NativeMediaCoreRecordingSession? recording = null)
    {
        // State words, not counters: this string sits in the transport bar, and
        // an ever-incrementing frame count reads as debug noise to an operator
        // (spec 4.4 — "replace the AUDIO PROOF counter string"). The raw
        // counters still go to launch.log via MaybeLogAudioTelemetry.
        var sourceState = capture.SourceCount <= 0
            ? "sources none"
            : $"sources {capture.StreamingCount}/{capture.SourceCount}";
        var pcmState = capture.CaptureFramesReceived > 0
            ? "PCM live"
            : "PCM none";
        var mixState = audio.MixedFrameCount > 0
            ? "mix live"
            : "mix none";
        var pgmState = capture.RoutedMasterFrames > 0
            ? "PGM live"
            : "PGM none";
        var monState = capture.RoutedMonitorFrames > 0
            ? "MON live"
            : capture.FallbackMonitorFrames > 0
                ? "MON fallback"
            : "MON none";
        var playbackState = audio.MonitorEnabled
            ? audio.MonitorFramesPlayed > 0
                ? "playback live"
                : $"playback none ({FormatMonitorStatus(audio)})"
            : "monitor off";
        var sourceDetail = capture.Sources.FirstOrDefault(source => source.CaptureStreaming || source.CaptureFramesReceived > 0) ??
            capture.Sources.FirstOrDefault();
        var sourceLabel = sourceDetail is null
            ? string.Empty
            : $" - {FormatAudioProofSourceLabel(sourceDetail)}";
        var outputState = FormatAudioOutputProofState(outputSenderSession);
        var recordingState = FormatRecordingAudioProofState(recording);
        var faultLabel = FormatAudioProofFaultLabel(audio, capture, outputSenderSession, recording);

        return $"{sourceState} | {pcmState} | {mixState} | {pgmState} | {monState} | {playbackState}{outputState}{recordingState}{faultLabel}{sourceLabel}";
    }

    private static string FormatAudioProofFaultLabel(
        NativeMediaCoreAudioMixSession audio,
        NativeMediaCoreCaptureAudioSources capture,
        NativeMediaCoreOutputSenderSession? outputSenderSession = null,
        NativeMediaCoreRecordingSession? recording = null)
    {
        var faults = new List<string>();
        if (capture.SourceCount > 0 && capture.CaptureFramesReceived <= 0)
        {
            faults.Add("check source PCM");
        }

        if (capture.CaptureFramesReceived > 0 && capture.RoutedMasterFrames <= 0)
        {
            faults.Add("route source to PGM");
        }

        if (capture.RoutedMasterFrames > 0 &&
            capture.RoutedMonitorFrames <= 0 &&
            capture.FallbackMonitorFrames <= 0 &&
            (!audio.MonitorEnabled || audio.MonitorFramesPlayed <= 0))
        {
            faults.Add("route source to MON");
        }

        if (audio.MonitorEnabled && capture.RoutedMonitorFrames > 0 && audio.MonitorFramesPlayed <= 0)
        {
            faults.Add("check monitor output");
        }

        if (capture.RoutedMasterFrames > 0 &&
            outputSenderSession is { ActiveSenderCount: > 0 } &&
            outputSenderSession.Senders.Any(sender => string.Equals(sender.Status, "live", StringComparison.OrdinalIgnoreCase)) &&
            outputSenderSession.Senders.Where(sender => string.Equals(sender.Status, "live", StringComparison.OrdinalIgnoreCase)).Sum(sender => sender.AudioFramesSent) <= 0)
        {
            faults.Add("check stream audio");
        }

        if (capture.RoutedMasterFrames > 0 &&
            recording is { Active: true } &&
            recording.Proof is null)
        {
            faults.Add("check recording proof");
        }
        else if (capture.RoutedMasterFrames > 0 &&
                 recording is { Active: true } &&
                 (recording.Proof?.AudioSampleCount ?? 0) <= 0 &&
                 (recording.Proof?.AudioPacketsObserved ?? 0) <= 0)
        {
            faults.Add("check recording audio");
        }

        return faults.Count > 0
            ? $" | {string.Join("; ", faults)}"
            : string.Empty;
    }

    private static string FormatAudioOutputProofState(NativeMediaCoreOutputSenderSession? outputSenderSession)
    {
        if (outputSenderSession is not { ActiveSenderCount: > 0 })
        {
            return string.Empty;
        }

        var liveSenders = outputSenderSession.Senders
            .Where(sender => string.Equals(sender.Status, "live", StringComparison.OrdinalIgnoreCase))
            .ToArray();
        if (liveSenders.Length == 0)
        {
            return " | stream audio waiting";
        }

        var audioFrames = liveSenders.Sum(sender => sender.AudioFramesSent);
        if (audioFrames > 0)
        {
            var sampleRate = liveSenders.Select(sender => sender.AudioSampleRate).FirstOrDefault(value => value > 0);
            return sampleRate > 0
                ? $" | stream audio {audioFrames} frames @ {sampleRate} Hz"
                : $" | stream audio {audioFrames} frames";
        }

        return " | stream audio none";
    }

    private static string FormatRecordingAudioProofState(NativeMediaCoreRecordingSession? recording)
    {
        if (recording is not { Active: true })
        {
            return string.Empty;
        }

        if (recording.Proof is null)
        {
            return " | record proof missing";
        }

        if (recording.Proof is { AudioSampleCount: > 0 } proof)
        {
            return proof.AudioSampleRate > 0
                ? $" | record audio {proof.AudioSampleCount} samples @ {proof.AudioSampleRate} Hz"
                : $" | record audio {proof.AudioSampleCount} samples";
        }

        if (recording.Proof is { AudioPacketsObserved: > 0 } packetProof)
        {
            return $" | record audio {packetProof.AudioPacketsObserved} packets";
        }

        return " | record audio none";
    }

    private static string FormatAudioProofSourceLabel(NativeMediaCoreCaptureAudioSource source)
    {
        var label = !string.IsNullOrWhiteSpace(source.AudioDeviceName)
            ? source.AudioDeviceName
            : !string.IsNullOrWhiteSpace(source.AudioDeviceId)
                ? source.AudioDeviceId
                : source.CaptureDeviceId;
        var kind = string.IsNullOrWhiteSpace(source.AudioSourceKind)
            ? "audio"
            : source.AudioSourceKind;
        var state = source.CaptureStreaming
            ? source.CaptureFramesReceived > 0 ? "live" : "streaming, no frames"
            : source.Paired ? "paired idle" : "not paired";
        return $"{label} ({kind}, {state})";
    }

    public static string BuildAudioMeterSourceSummary(
        NativeMediaCoreAudioMixSession audio,
        NativeMediaCoreCaptureAudioSources? capture = null)
    {
        if (audio.MixedFrameCount <= 0)
        {
            return audio.Participants.Count > 0
                ? $"Meters idle: {audio.Participants.Count} channel(s) configured, no PCM mixed yet."
                : "Meters idle: no PCM channels reported by media core.";
        }

        var activeSources = audio.Participants
            .Where(participant => participant.OutputLevel > 0 || participant.InputLevel > 0 || participant.PeakDbfs > -59)
            .OrderByDescending(participant => participant.OutputLevel)
            .ThenByDescending(participant => participant.InputLevel)
            .Take(4)
            .Select(participant => FormatAudioMeterParticipantLabel(participant, capture))
            .ToList();
        var sourceLabel = activeSources.Count > 0
            ? string.Join(", ", activeSources)
            : audio.Participants.Count == 1
                ? FormatAudioMeterParticipantLabel(audio.Participants[0], capture)
                : $"{audio.Participants.Count} configured PCM channels, all silent";
        return audio.Warnings.Count > 0
            ? $"Meters: {sourceLabel}, warning: {audio.Warnings[0]}"
            : $"Meters: {sourceLabel}; monitor listens to MON bus.";
    }

    private static string FormatAudioMeterParticipantLabel(
        NativeMediaCoreParticipantAudioChannel participant,
        NativeMediaCoreCaptureAudioSources? capture)
    {
        var source = capture?.Sources.FirstOrDefault(item =>
            string.Equals(item.SourceId, participant.ParticipantId, StringComparison.Ordinal) ||
            string.Equals(ResolveCaptureTelemetrySourceId(item), participant.ParticipantId, StringComparison.Ordinal));
        var name = source is null
            ? participant.ParticipantId
            : !string.IsNullOrWhiteSpace(source.AudioDeviceName)
                ? source.AudioDeviceName
                : !string.IsNullOrWhiteSpace(source.EndpointName)
                    ? source.EndpointName
                    : source.CaptureDeviceId;
        var sourceKind = source is null
            ? "mix"
            : FormatAudioSourceKindForMeter(source.AudioSourceKind);
        var peak = double.IsFinite(participant.PeakDbfs) ? participant.PeakDbfs : -60;
        return $"{name} [{sourceKind}] {participant.OutputLevel}% peak {peak:0.0} dBFS";
    }

    private static string FormatAudioSourceKindForMeter(string? sourceKind) =>
        sourceKind?.Trim().ToLowerInvariant() switch
        {
            "wasapi-loopback" or "loopback" or "wasapi-render-loopback" or "system-loopback" => "loopback",
            "wasapi-input" or "wasapi-capture" => "input",
            "embedded-capture-audio" => "embedded",
            "asio-input" => "ASIO",
            "local-machine-audio" => "local",
            null or "" => "source",
            _ => sourceKind.Trim()
        };

    private static string ResolveCaptureTelemetrySourceId(NativeMediaCoreCaptureAudioSource source) =>
        string.Equals(source.CaptureDeviceId, "local-machine-audio", StringComparison.Ordinal)
            ? "local-machine-audio"
            : $"capture:{source.CaptureDeviceId}";

    private static string BuildCaptureAudioSignalSummary(NativeMediaCoreCaptureAudioSources capture)
    {
        var pcmState = capture.CaptureFramesReceived > 0
            ? $"{capture.CaptureFramesReceived} PCM frames received"
            : "no PCM frames received";
        var monitorState = capture.RoutedMonitorFrames > 0
            ? $"MON {capture.RoutedMonitorFrames}"
            : capture.FallbackMonitorFrames > 0
                ? $"MON fallback {capture.FallbackMonitorFrames}"
                : "MON 0";
        var signalCount = capture.Sources.Count(source => source.SignalPresent);
        var loudestPeak = capture.Sources.Count > 0
            ? capture.Sources.Max(source => source.PeakDbfs)
            : -120;
        var signalState = capture.CaptureFramesReceived > 0
            ? signalCount > 0
                ? $"{signalCount} source(s) with signal, peak {loudestPeak:0.0} dBFS"
                : "silent PCM"
            : "signal waiting";
        return $"{capture.StreamingCount}/{capture.SourceCount} source(s) streaming - {pcmState} - {signalState} - master {capture.RoutedMasterFrames}, stream {capture.RoutedStreamFrames}, {monitorState}, monitor {capture.MonitorFramesPlayed}";
    }

    private static string BuildAudioBusTapSummary(NativeMediaCoreAudioRoutingMatrix matrix)
    {
        if (matrix.BusTaps.Count == 0)
        {
            return matrix.RoutedSendCount > 0
                ? $"No measured PCM on routed buses yet; {matrix.RoutedSendCount} send(s) from {matrix.RoutedSourceCount} source(s)."
                : matrix.Summary;
        }

        var taps = matrix.BusTaps
            .OrderByDescending(tap => tap.Frames)
            .Take(4)
            .Select(tap => $"{FormatAudioBusLabel(tap.BusId)} {tap.Frames}f peak {tap.PeakDbfs:0.0} dBFS");
        return $"PCM bus taps: {string.Join(", ", taps)}";
    }

    private static string FormatAudioBusLabel(string busId) =>
        busId switch
        {
            "master" => "MASTER",
            "mon" => "MON",
            "stream" => "STREAM",
            "pgm-l" => "PGM L",
            "pgm-r" => "PGM R",
            _ when busId.StartsWith("aux-", StringComparison.OrdinalIgnoreCase) =>
                $"AUX {busId["aux-".Length..]}",
            _ => busId.ToUpperInvariant()
        };

    private string ResolveLocalAudioSourceStatus()
    {
        if (AudioCaptureDevices.All(device =>
                !string.Equals(device.Id, SelectedLocalAudioCaptureDeviceId, StringComparison.Ordinal)))
        {
            return "Local source enabled - choose an audio input or loopback device";
        }

        var capture = _bridge.LastSnapshot?.CaptureAudioSources;
        return FormatLocalAudioSourceStatus(
            SelectedLocalAudioCaptureDeviceId,
            SelectedLocalAudioCaptureDeviceName,
            capture);
    }

    private string ResolveLocalAudioOperatorStatus()
    {
        if (AudioCaptureDevices.All(device =>
                !string.Equals(device.Id, SelectedLocalAudioCaptureDeviceId, StringComparison.Ordinal)))
        {
            return "Choose an audio input";
        }

        var source = _bridge.LastSnapshot?.CaptureAudioSources?.Sources.FirstOrDefault(source =>
            string.Equals(source.CaptureDeviceId, "local-machine-audio", StringComparison.Ordinal) ||
            string.Equals(source.AudioDeviceId, SelectedLocalAudioCaptureDeviceId, StringComparison.Ordinal) ||
            string.Equals(source.AudioDeviceName, SelectedLocalAudioCaptureDeviceName, StringComparison.Ordinal));
        if (source is null)
        {
            return "Waiting for audio";
        }

        if (source.SignalPresent)
        {
            return "Audio detected";
        }

        if (!source.CaptureStreaming)
        {
            return "Starting audio source";
        }

        return "No audio detected";
    }

    public static string FormatLocalAudioSourceStatus(
        string? selectedDeviceId,
        string selectedDeviceName,
        NativeMediaCoreCaptureAudioSources? capture)
    {
        var source = capture?.Sources.FirstOrDefault(source =>
            string.Equals(source.CaptureDeviceId, "local-machine-audio", StringComparison.Ordinal) ||
            string.Equals(source.AudioDeviceId, selectedDeviceId, StringComparison.Ordinal) ||
            string.Equals(source.AudioDeviceName, selectedDeviceName, StringComparison.Ordinal));
        return source is null
            ? $"Local source waiting for native PCM evidence - {selectedDeviceName}"
            : $"Local source {FormatCaptureAudioSourceStatus(source)}";
    }

    public static string FormatLocalAudioSourceRecommendation(
        string? selectedDeviceId,
        string selectedDeviceName,
        IEnumerable<AudioCaptureDevice> devices,
        NativeMediaCoreCaptureAudioSources? capture)
    {
        var source = capture?.Sources.FirstOrDefault(source =>
            string.Equals(source.CaptureDeviceId, "local-machine-audio", StringComparison.Ordinal) ||
            string.Equals(source.AudioDeviceId, selectedDeviceId, StringComparison.Ordinal) ||
            string.Equals(source.AudioDeviceName, selectedDeviceName, StringComparison.Ordinal));
        var alternate = devices
            .Where(device => device.IsAvailable)
            .Where(device => !string.Equals(device.Id, selectedDeviceId, StringComparison.Ordinal))
            .OrderBy(device => AudioCaptureDeviceDiscoveryService.SourceKindPriority(device.SourceKind))
            .ThenBy(device => device.IsDefault ? 0 : 1)
            .ThenBy(device => device.DriverName, StringComparer.OrdinalIgnoreCase)
            .ThenBy(device => device.Name, StringComparer.OrdinalIgnoreCase)
            .FirstOrDefault();
        var alternateText = alternate is null
            ? string.Empty
            : $" Try {alternate.DisplayLabel}.";

        if (source is null)
        {
            return $"Waiting for audio from {selectedDeviceName}.{alternateText}";
        }

        var sourceLabel = !string.IsNullOrWhiteSpace(source.EndpointName)
            ? source.EndpointName
            : selectedDeviceName;

        if (source.SignalPresent)
        {
            return string.Empty;
        }

        if (source.CaptureStreaming && source.CaptureFramesReceived <= 0 && IsLoopbackAudioSourceKind(source.AudioSourceKind))
        {
            return $"No audio detected. Play audio through {sourceLabel}, or choose another source.{alternateText}";
        }

        if (source.CaptureFramesReceived > 0 && !source.SignalPresent)
        {
            return $"No audio signal detected from {sourceLabel}. Check that the device is active, or choose another source.{alternateText}";
        }

        if (!source.CaptureStreaming)
        {
            return $"{selectedDeviceName} is not active yet. Reselect it, or choose another source.{alternateText}";
        }

        return $"Waiting for audio from {sourceLabel}.{alternateText}";
    }

    public static string FormatCaptureAudioSourceStatus(NativeMediaCoreCaptureAudioSource source)
    {
        var label = !string.IsNullOrWhiteSpace(source.AudioDeviceName)
            ? source.AudioDeviceName
            : !string.IsNullOrWhiteSpace(source.AudioDeviceId)
                ? source.AudioDeviceId
                : source.CaptureDeviceId;
        var loopbackIdle = source.CaptureStreaming &&
            source.CaptureFramesReceived <= 0 &&
            IsLoopbackAudioSourceKind(source.AudioSourceKind);
        var state = loopbackIdle
            ? "loopback idle - play audio through this output or choose an input"
            : source.CaptureStreaming ? "streaming" : source.Paired ? "paired idle" : "not paired";
        var format = source.CaptureSampleRate > 0 && source.CaptureChannels > 0
            ? $" {source.CaptureSampleRate} Hz/{source.CaptureChannels} ch"
            : string.Empty;
        var endpoint = !string.IsNullOrWhiteSpace(source.EndpointName)
            ? $" via {source.EndpointName}"
            : string.Empty;
        var emptyPolls = source.EmptyPacketPolls > 0 && source.CaptureFramesReceived <= 0
            ? $", {source.EmptyPacketPolls} silent polls"
            : string.Empty;
        var level = source.CaptureFramesReceived > 0
            ? $", peak {source.PeakDbfs:0.0} dBFS, rms {source.RmsDbfs:0.0} dBFS" +
              (source.SignalPresent ? string.Empty : ", silent PCM")
            : string.Empty;
        var renderEvidence = source.CaptureFramesRendered > 0 && source.CaptureFramesRendered != source.CaptureFramesReceived
            ? $", rendered {source.CaptureFramesRendered}"
            : string.Empty;
        var queueEvidence = source.CaptureQueuedFrames > 0
            ? $", queued {source.CaptureQueuedFrames}"
            : string.Empty;
        var underrunEvidence = source.CaptureUnderrunCount > 0
            ? $", underruns {source.CaptureUnderrunCount}"
            : string.Empty;
        var timingEvidence = FormatCaptureAudioTimingEvidence(source);
        var lastError = !string.IsNullOrWhiteSpace(source.LastError)
            ? $", {source.LastError}"
            : string.Empty;
        var sourceId = !string.IsNullOrWhiteSpace(source.SourceId)
            ? $" -> {source.SourceId}"
            : string.Empty;
        var kind = !string.IsNullOrWhiteSpace(source.AudioSourceKind)
            ? $" ({source.AudioSourceKind})"
            : string.Empty;
        var warning = FormatCaptureAudioSourceWarningForOperator(source.Warning);
        var warningText = !string.IsNullOrWhiteSpace(warning)
            ? $", issue: {warning}"
            : string.Empty;
        return $"{label}{kind}{sourceId}: {state}, {source.CaptureFramesReceived} frames{renderEvidence}{queueEvidence}{underrunEvidence}{timingEvidence}{emptyPolls}{level}{format}{endpoint}{lastError}{warningText}";
    }

    private static string FormatCaptureAudioTimingEvidence(NativeMediaCoreCaptureAudioSource source)
    {
        var parts = new List<string>();
        if (source.CaptureStartedAtMs > 0)
        {
            parts.Add($"started {source.CaptureStartedAtMs:0}ms");
        }

        if (source.CaptureLastFrameAtMs > 0)
        {
            parts.Add($"last PCM {source.CaptureLastFrameAtMs:0}ms");
        }

        if (source.CaptureLastFrameAgeMs > 0)
        {
            parts.Add($"age {source.CaptureLastFrameAgeMs:0}ms");
        }

        if (source.CaptureStoppedAtMs > 0)
        {
            parts.Add($"stopped {source.CaptureStoppedAtMs:0}ms");
        }

        return parts.Count > 0
            ? $", {string.Join(", ", parts)}"
            : string.Empty;
    }

    public static string FormatCaptureAudioSourceWarningForOperator(string? warning)
    {
        if (string.IsNullOrWhiteSpace(warning))
        {
            return string.Empty;
        }

        if (warning.Contains("endpoint has not produced loopback packets", StringComparison.OrdinalIgnoreCase))
        {
            return "no loopback packets from selected output; play audio through that output or choose another source";
        }

        if (warning.Contains("receiving silent PCM frames", StringComparison.OrdinalIgnoreCase))
        {
            return "silent PCM from selected source; choose the active output/input or play audio through it";
        }

        if (warning.Contains("could not query", StringComparison.OrdinalIgnoreCase) ||
            warning.Contains("could not read", StringComparison.OrdinalIgnoreCase))
        {
            return "WASAPI read failed; reselect the device or restart the audio engine";
        }

        return warning.Length <= 140 ? warning : $"{warning[..137]}...";
    }

    public static string FormatNativeLowerThirdStatus(NativeMediaCoreOverlayState overlay)
    {
        if (overlay.OverlayCount <= 0 || overlay.LowerThirdCount <= 0)
        {
            return "Native: no lower third keyed.";
        }

        var lowerThird = overlay.Overlays.FirstOrDefault(item =>
            item.Kind.Equals("lower-third", StringComparison.OrdinalIgnoreCase)) ??
            overlay.Overlays.FirstOrDefault();
        if (lowerThird is null)
        {
            return overlay.Summary;
        }

        var source = !string.IsNullOrWhiteSpace(lowerThird.SourceName)
            ? lowerThird.SourceName
            : !string.IsNullOrWhiteSpace(lowerThird.SourceId)
                ? lowerThird.SourceId
                : "unknown source";
        var phase = FormatLowerThirdPhaseLabel(lowerThird.KeyPhase);
        var title = !string.IsNullOrWhiteSpace(lowerThird.Title)
            ? $" - {lowerThird.Title}"
            : string.Empty;
        return $"Native: {phase} for {source}{title}; build {lowerThird.BuildInMs} ms / out {lowerThird.BuildOutMs} ms.";
    }

    public static string FormatNativeMediaPlaybackStatus(NativeMediaCoreMediaPlaybackState playback)
    {
        if (string.Equals(playback.Status, "idle", StringComparison.OrdinalIgnoreCase) ||
            string.IsNullOrWhiteSpace(playback.MediaAssetId))
        {
            return "Native: no media asset routed to Program.";
        }

        // #535 slice 3b: the core's status IS the transport state of the selected asset
        // ("cued" | "live" | "paused" | "ended" | "unavailable"). There is no playback key any
        // more, and re-deriving "playing"/"paused" from the boolean would throw away the
        // distinction between a cued clip, an ended one and one the core has no transport for.
        var name = !string.IsNullOrWhiteSpace(playback.MediaAssetName)
            ? playback.MediaAssetName
            : playback.MediaAssetId;
        return $"Native: {name} {playback.Status}.";
    }

    public static string FormatNativeCoreRuntimeStatus(string? executablePath, NativeMediaCoreProfile? profile)
    {
        var path = string.IsNullOrWhiteSpace(executablePath)
            ? "not resolved"
            : Path.GetFullPath(executablePath);
        if (profile is null)
        {
            return $"Native core: {path}; profile waiting for handshake.";
        }

        var localAudio = profile.Capabilities.Any(capability =>
            string.Equals(capability, "local-audio-capture", StringComparison.OrdinalIgnoreCase))
                ? "local audio on"
                : "local audio missing";
        var monitor = profile.Capabilities.Any(capability =>
            string.Equals(capability, "audio-monitor-output", StringComparison.OrdinalIgnoreCase))
                ? "monitor output on"
                : "monitor output missing";

        return $"Native core: {path}; {profile.Name}; {profile.Renderer}; {localAudio}; {monitor}.";
    }

    public static string FormatNativeAudioRuntimeStatus(NativeMediaCoreProfile? profile)
    {
        if (profile is null)
        {
            return "Audio runtime: waiting for native profile handshake.";
        }

        string[] requiredAudioCapabilities = ["audio-mixer", "local-audio-capture", "audio-monitor-output"];
        var missing = requiredAudioCapabilities
            .Where(capability => !profile.HasAvailableCapability(capability))
            .ToList();

        if (missing.Count == 0)
        {
            return "Audio runtime: ready - native mixer, WASAPI capture, and monitor output are enabled.";
        }

        return $"Audio runtime: blocked - native profile missing {string.Join(", ", missing)}.";
    }

    private static bool IsLoopbackAudioSourceKind(string? sourceKind) =>
        sourceKind?.Trim().ToLowerInvariant() is
            "loopback" or
            "wasapi-loopback" or
            "wasapi-render-loopback" or
            "system-loopback";

    private void RefreshLocalAudioSourceBindings()
    {
        OnPropertyChanged(nameof(SelectedLocalAudioCaptureDeviceName));
        OnPropertyChanged(nameof(LocalAudioSourceStatus));
        OnPropertyChanged(nameof(LocalAudioOperatorStatus));
        OnPropertyChanged(nameof(LocalAudioSourceRecommendation));
        OnPropertyChanged(nameof(CaptureAudioSignalSummary));
        OnPropertyChanged(nameof(CaptureAudioSourceSummary));
    }

    private void RefreshAudioMixChannels()
    {
        // Snapshot + null-guard FIRST. A null slipped into _audioMixChannels on
        // 2026-08-09 (7 snapshot-rate refreshes threw NREs the dispatcher
        // hardening absorbed, then a synchronous Audio-tab click hit the same
        // null and killed the app). The suspected planter is a cross-thread
        // mutation racing this GroupBy over the bare List — so copy the list
        // once, drop nulls LOUDLY, and never let this pipeline throw again.
        var channelsSnapshot = _audioMixChannels.ToArray();
        var nullCount = channelsSnapshot.Count(channel => channel is null);
        if (nullCount > 0)
        {
            LaunchLog.Write($"audio-mix: {nullCount} NULL channel(s) in _audioMixChannels " +
                            $"(thread={Environment.CurrentManagedThreadId}, dispatcherAccess={_dispatcher.HasThreadAccess}) — dropped; find the writer");
        }
        var existing = new Dictionary<string, ParticipantAudioMix>(_audioMixChannelSettings, StringComparer.Ordinal);
        foreach (var channel in channelsSnapshot.Where(channel =>
                     channel is not null && !string.IsNullOrWhiteSpace(channel.ParticipantId)))
        {
            existing[channel.ParticipantId] = channel;
        }
        var merged = ProductionStateHelper.BuildAudioMixChannels(
            RoomParticipantsForInputs, existing, _zoomAudioSourceIds).ToList();
        var mergedById = merged
            .Where(channel => !string.IsNullOrWhiteSpace(channel.ParticipantId))
            .GroupBy(channel => channel.ParticipantId, StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.Last(), StringComparer.Ordinal);

        if (_bridge.LastSnapshot?.AudioMixSession is { } nativeAudio)
        {
            foreach (var nativeChannel in nativeAudio.Participants)
            {
                if (string.IsNullOrWhiteSpace(nativeChannel.ParticipantId) ||
                    !MixerChannelSetPolicy.DisplayOnMixer(nativeChannel.ParticipantId, _zoomAudioSourceIds))
                {
                    continue;
                }

                existing.TryGetValue(nativeChannel.ParticipantId, out var prior);
                // #481 finding 2: a miss here is NOT evidence of a Zoom mute - a guest
                // whose roster entry briefly disappears (or never matched) must not
                // keep gating on whatever SourceMuted last happened to be. false, never
                // prior?.SourceMuted.
                var rosterParticipant = RoomParticipantsForInputs.FirstOrDefault(participant =>
                    string.Equals(participant.Id, nativeChannel.ParticipantId, StringComparison.Ordinal));
                var sourceMuted = rosterParticipant?.IsMuted ?? false;
                var channel = MergeNativeAudioChannel(nativeChannel, prior, sourceMuted);

                mergedById[channel.ParticipantId] = channel;
            }
        }

        foreach (var sourceId in BuildExpectedAudioSourceIds())
        {
            if (mergedById.ContainsKey(sourceId))
            {
                continue;
            }

            var prior = existing.GetValueOrDefault(sourceId);
            mergedById[sourceId] = BuildWaitingForPcmAudioMixChannel(sourceId, prior);
        }

        // Atomic publish (see the field comment): a fully built list, one swap.
        _audioMixChannelSettings = RememberMixerChannelSettings(_audioMixChannelSettings, mergedById.Values);
        _audioMixChannels = mergedById.Values.ToList();

        // C7d (owner: workspace controls silently dead): the processing
        // workspace edits the SELECTED channel — with no selection every
        // slider snapped back. Auto-select ONLY when the selection is EMPTY.
        // Crash lesson (0xc000027b, gate-toggle repro): stealing a selection
        // that merely LEFT the map for a tick (transient partial syncs) made
        // selection ping-pong at snapshot rate — rack list rebuild + ~20
        // workspace notifications per flip until the CoreMessagingXP
        // fail-fast. A momentarily-missing selection is HELD, mirroring the
        // core's hold-last rule: control-plane transients must not move UI
        // state either.
        if (mergedById.Count > 0 && string.IsNullOrEmpty(SelectedParticipantId))
        {
            SelectedParticipantId = mergedById.Keys.First();
        }
    }

    /// <summary>C7d: true when the workspace has a live channel to edit.</summary>
    public bool HasSelectedAudioChannel => SelectedAudioMix is not null;

    /// <summary>Workspace cells dim when there is nothing to edit (Grid has no IsEnabled).</summary>
    public double WorkspaceEnabledOpacity => HasSelectedAudioChannel ? 1.0 : 0.45;

    /// <summary>
    /// #481: THE A1's MUTE IS ONLY EVER SET BY THE A1. A channel that has no
    /// `prior` in this session's map — because it is brand new, or because it
    /// only just got PCM — starts UNMUTED, full stop. Never seed it from the
    /// core's `nativeChannel.Muted` (the last mixer command's mute) and never from
    /// any other derived value. A live meeting proved the bug: Courtney and Guy
    /// were unmuted in Zoom and talking, but their channels appeared for the
    /// first time already Zoom-muted, that got copied into `Muted`, `prior`
    /// preserved it forever, and the A1's console showed nobody muted while
    /// three guests were silently gated off every bus.
    ///
    /// A Zoom mute is surfaced as `SourceMuted` on the strip. It must not be
    /// serialized as a mixer mute: roster updates do not issue mixer commands,
    /// so the old Zoom mute stayed latched until an unrelated scene sync (#608).
    /// </summary>
    public static bool ResolveMergedChannelMute(ParticipantAudioMix? prior) => prior?.Muted ?? false;

    /// <summary>
    /// #481 review round 1: the WHOLE native-channel merge, extracted as one pure
    /// static function so a regression that reaches back into `nativeChannel.Muted`
    /// (or any other derived value) for `Muted` fails a test that actually
    /// constructs a `NativeMediaCoreParticipantAudioChannel` and drives it through
    /// two rebuilds - the shape `ResolveMergedChannelMute(prior)` alone could not
    /// express, because it never saw the native channel or the Zoom mute at all.
    /// `sourceMuted` is resolved by the caller (roster lookup - see the comment at
    /// the call site) and passed in, never re-derived here.
    /// </summary>
    public static Dictionary<string, ParticipantAudioMix> RememberMixerChannelSettings(
        IReadOnlyDictionary<string, ParticipantAudioMix> remembered,
        IEnumerable<ParticipantAudioMix> displayed)
    {
        var next = new Dictionary<string, ParticipantAudioMix>(remembered, StringComparer.Ordinal);
        foreach (var channel in displayed)
        {
            if (!string.IsNullOrWhiteSpace(channel.ParticipantId))
            {
                next[channel.ParticipantId] = channel;
            }
        }

        return next;
    }

    public static ParticipantAudioMix MergeNativeAudioChannel(
        NativeMediaCoreParticipantAudioChannel nativeChannel,
        ParticipantAudioMix? prior,
        bool sourceMuted) =>
        new()
        {
            ParticipantId = nativeChannel.ParticipantId,
            OutputLevel = Math.Clamp(nativeChannel.OutputLevel, 0, 100),
            GainDb = nativeChannel.GainDb,
            ManualGainDb = prior?.ManualGainDb ?? nativeChannel.ManualGainDb ?? 0,
            Pan = prior?.Pan ?? nativeChannel.Pan ?? 0,
            Solo = prior?.Solo ?? nativeChannel.Solo,
            // Zoom-garble fix: nativeChannel.NoiseSuppression is the ANALYZER
            // heuristic (telemetry), not an operator setting - echoing it
            // into the row made the core run the NS gate on Zoom sources,
            // flickering per tick (attack-from-silence at every block seam).
            // Suppression is operator-only: preserve the prior choice.
            NoiseSuppression = prior?.NoiseSuppression ?? false,
            SourceMuted = sourceMuted,
            Muted = ResolveMergedChannelMute(prior),
            Status = string.IsNullOrWhiteSpace(nativeChannel.Status) ? "native-pcm" : nativeChannel.Status,
            Lufs = nativeChannel.RmsDbfs,
            TruePeakDb = nativeChannel.PeakDbfs,
            MeasuredRmsDbfs = nativeChannel.RmsDbfs,
            MeasuredPeakDbfs = nativeChannel.PeakDbfs,
            InputLufs = nativeChannel.InputRmsDbfs,
            InputTruePeakDb = nativeChannel.InputPeakDbfs,
            GainReductionDb = nativeChannel.GainReductionDb,
            PluginInserts = prior?.PluginInserts.ToList() ??
                nativeChannel.PluginInserts.Select(insert => insert.Name).ToList(),
            InsertSettings = prior?.InsertSettings ?? new(StringComparer.OrdinalIgnoreCase)
        };

    public static ParticipantAudioMix BuildWaitingForPcmAudioMixChannel(
        string sourceId,
        ParticipantAudioMix? prior) =>
        new()
        {
            ParticipantId = sourceId,
            OutputLevel = 0,
            GainDb = 0,
            ManualGainDb = prior?.ManualGainDb ?? 0,
            Pan = prior?.Pan ?? 0,
            Solo = prior?.Solo ?? false,
            NoiseSuppression = prior?.NoiseSuppression ?? false,
            SourceMuted = prior?.SourceMuted ?? false,
            Muted = ResolveMergedChannelMute(prior),
            Status = "waiting-for-pcm",
            Lufs = -120,
            TruePeakDb = -120,
            InputLufs = -120,
            InputTruePeakDb = -120,
            PluginInserts = prior?.PluginInserts.ToList() ?? [],
            InsertSettings = prior?.InsertSettings ?? new(StringComparer.OrdinalIgnoreCase)
        };

    // #478 R3: Tiles members stay AUDIO sources while their scene stays on its bus.
    private readonly TilesAudioSourceLatch _tilesAudioLatch = new();

    private Dictionary<string, object?> BuildSpinePayload()
    {
        var syncContext = BuildProductionSyncContext();
        var nativeSnapshot = _bridge.LastSnapshot;
        var nativeParticipants = ZoomMediaSpinePayloadBuilder.ProjectNativeRoster(nativeSnapshot, _currentRoomId, _currentRoomName);
        var participants = nativeParticipants.Count > 0 ? nativeParticipants : syncContext.Participants;

        // Carry the multiview layout on this frequent, reliable channel. The production sync
        // (BuildSyncCommands → set-multiview-layout) only fires on user actions (Take, scene
        // change, Engine toggle) and sends an EMPTY layout at startup, so the GPU multiview never
        // gets the live roster from it. The spine sync runs continuously, so the core applies the
        // layout here (deduped by signature core-side). syncContext already built the sources/dims.
        var multiview = MultiviewGpuEnabled
            ? new MediaCoreMultiviewLayout(
                syncContext.MultiviewCanvasWidth,
                syncContext.MultiviewCanvasHeight,
                syncContext.MultiviewColumns,
                syncContext.MultiviewRows,
                syncContext.MultiviewSources)
            : null;

        var input =
            new ZoomMediaSpinePayloadBuilder.BuildInput
            {
                Participants = participants,
                DirectorExcludedParticipantIds = ReservedSpeakerParticipants(),
                Recording = RecordingRequested,
                SelectedBreakoutRoomId = _currentRoomId,
                EngineRunning = ZoomCaptureSubscribed,
                // Explicit opt-in: raw capture (and the Zoom recording-rights
                // request) only starts when the operator turns Engine On.
                StartCapture = ZoomCaptureSubscribed,
                OAuthSignedIn = Settings.ZoomOAuthSignedIn,
                SdkVersion = _bridge.Profile?.Name ?? "zoom-engine",
                SdkRuntimeReady = !Settings.SdkIsBlocked,
                ProgramSceneRoutes = syncContext.SceneRoutes,
                PreviewSceneRoutes = syncContext.PreviewSceneRoutes,
                // #478 plumbing only; the source-set rule is ZoomSourceSetPolicy.
                ProgramTilesLayer = syncContext.TilesLayer,
                PreviewTilesLayer = syncContext.PreviewTilesLayer,
                IsoParticipantIds = syncContext.RecordingTargets.IsoParticipantIds,
                // #478 L5: tri-state — an absent meeting state is UNKNOWN, never "left".
                // One Observe per payload, with the in-room roster (camera on or off).
                StickyAudioParticipantIds = ObserveStickyAudioParticipantIds(
                    nativeSnapshot,
                    syncContext.ActiveSceneId,
                    syncContext.TilesLayer,
                    syncContext.PreviewSceneId,
                    syncContext.PreviewTilesLayer,
                    participants.Select(participant => participant.Id)),
                Multiview = multiview,
                ZoomScreenShareInputInShow = ShowInputRosterService.HasZoomScreenShareInShow(ShowInputs)
            };
        var payload = ZoomMediaSpinePayloadBuilder.Build(input);
        AddSpeakerControlRequest(payload, nativeSnapshot);
        if (_bridge.Supervisor.Hosted && EngineHostSpineIntent.From(input, nativeSnapshot) is { } intent)
            payload[EngineHostSpineIntent.CommandKey] = intent;

        if (payload.TryGetValue("sourceParticipantIds", out var rawIds) && rawIds is IEnumerable<string> sourceIds)
        {
            _zoomAudioSourceIds = sourceIds.ToHashSet(StringComparer.Ordinal);
        }

        RefreshAudioMixChannels();
        return payload;
    }

    private IReadOnlyList<string> ObserveStickyAudioParticipantIds(
        NativeMediaCoreStateSnapshot? nativeSnapshot,
        string? programSceneId,
        MediaCoreTilesLayerWire? programTiles,
        string? previewSceneId,
        MediaCoreTilesLayerWire? previewTiles,
        IEnumerable<string> presentParticipantIds)
    {
        var inMeeting = nativeSnapshot?.MeetingState is { Length: > 0 } meetingState
            ? meetingState.Equals("in_meeting", StringComparison.Ordinal)
            : (bool?)null;
        var sticky = _tilesAudioLatch.Observe(
            inMeeting,
            programSceneId,
            programTiles,
            previewSceneId,
            previewTiles,
            presentParticipantIds as IReadOnlyCollection<string>
                ?? presentParticipantIds.ToHashSet(StringComparer.Ordinal));
        _stickyAudioParticipantIds = sticky;
        return sticky;
    }

    private void ResetMixerMeetingSession()
    {
        _stickyAudioParticipantIds = [];
        _zoomAudioSourceIds = new HashSet<string>(StringComparer.Ordinal);
        _audioMixChannelSettings = new Dictionary<string, ParticipantAudioMix>(StringComparer.Ordinal);
    }

    private async Task<NativeMediaCoreStateSnapshot> SyncActiveSceneAsync(string? reason = null, GraphicsLayoutTakeRequest? guardedTake = null, string? transitionOverride = null)
    {
        // Capture and submit together on the binding thread: deferred workers and
        // post-await callers must never enumerate the live route/roster/audio collections.
        var pending = await CaptureUiOwnedAsync(() =>
        {
            if (guardedTake is null && _transportCoordinator.GuardedTakePending)
                throw new MediaCoreSyncInFlightException();
            var scene = Scenes.FirstOrDefault(s => s.Id == ActiveSceneId)
                ?? throw new InvalidOperationException("Program scene is unavailable. Select a valid scene before taking.");
            var context = BuildProductionSyncContext();
            var version = ++_productionSyncCaptureVersion;
            if (string.Equals(reason, "take", StringComparison.OrdinalIgnoreCase))
            {
                context = context with
                {
                    TakeTransition = new MediaCoreTakeTransitionWire(
                        guardedTake?.OperationId ?? Guid.NewGuid().ToString("N"),
                        version,
                        NormalizeTakeTransitionMode(transitionOverride ?? TakeTransitionMode),
                        DurationMs: TakeTransitionChoice.WireDurationMs(transitionOverride ?? TakeTransitionMode, SmartMoveDurationMs, TransitionDurationMs), GraphicsLayout: guardedTake?.Guard)
                };
            }
            var commands = MediaCoreCommandBuilder.BuildSyncCommands(context);
            if (!string.IsNullOrWhiteSpace(reason))
                LaunchLog.WriteVerbose($"media-core sync batch reason={reason} request={version} recording={context.Recording} streaming={context.Streaming} commands={string.Join(",", commands.Select(command => command.Type))}");
            return (Version: version, SceneId: scene.Id, SceneName: scene.Name, LowerThirdRevision: _lowerThirdFreshness.Revision, Response: TrackMukanaHandsSend(context, _bridge.SyncWithStopIntentAsync(commands, reason is "record-stop" or "stream-stop")));
        }).ConfigureAwait(false);

        var snapshot = await pending.Response.ConfigureAwait(false);
        if (guardedTake is not null && snapshot.Graphics?.LayoutTakeReceipts
            .Any(receipt => receipt.OperationId == guardedTake.OperationId && receipt.Disposition == "committed") != true)
            return snapshot;
        await CaptureUiOwnedAsync(() =>
        {
            // A queued response must not apply an older request's patch to a newer
            // operator scene/intent. Its native snapshot remains available on the bridge.
            ObserveLowerThirdProgramIntent();
            if (pending.SceneId == ActiveSceneId)
                _lowerThirdFreshness.Acknowledge(pending.LowerThirdRevision, snapshot.ProgramFrame?.FrameNumber ?? 0);
            if (pending.Version != _productionSyncCaptureVersion || pending.SceneId != ActiveSceneId) return false;
            NoteParticipantApply($"sync-response:{reason ?? "none"}", snapshot);
            ApplyLiveProductionPatch(LiveProductionSync.MapSnapshotToStudioPatch(snapshot, BuildLiveProductionContext()));
            CommandStatus = $"{pending.SceneName} synced to media core";
            return true;
        }).ConfigureAwait(false);
        return snapshot;
    }

    /// <summary>The compiled Studio probe reads what a production sync would send (P1 Task 10: key:lower-third hidden).</summary>
    internal MediaCoreProductionSyncContext BuildProductionSyncContextForProbe() => BuildProductionSyncContext();

    private MediaCoreProductionSyncContext BuildProductionSyncContext()
    {
        ObserveLowerThirdProgramIntent();
        var resolvedSceneProgramRoutes = GetMutableRoutes(ActiveSceneId)
            .Select(ResolveRouteFromShowInput)
            .ToList();
        var resolvedProgramRoutes = BrowserOverlayProgramService.ApplyKeyState(
                ActiveSceneId,
                resolvedSceneProgramRoutes,
                _onAirBrowserOverlayIds)
            .ToList();
        // T1 core wall (whole-branch review fix): a CoreVideo Tiles (dynamic-gallery)
        // scene contributes an EMPTY route list AT SERIALIZATION TIME, by construction.
        //
        // The core emits route layers and the wall into ONE shared order namespace
        // (tiles-bg at wall.order, tile #i at wall.order + 1 + i), so a surviving
        // gallery route at order 2 sorts BETWEEN tile 1 and tile 3 and composites a
        // full-canvas cell over individual wall tiles — on PROGRAM, and therefore in
        // the virtual camera, every recording and every stream.
        // Suppress only legacy generated tile routes. Authored layers have explicit
        // ownership and coexist with the native wall in reserved order bands.
        var sceneRoutes = resolvedProgramRoutes
                .Where(route => SceneWorkspacePolicy.IsAuthoredRoute(ProgramScene,route))
                .Select(route => BuildSceneRouteWire(route, resolvedProgramRoutes, isProgramScene: true))
                .ToList();

        // PREVIEW scene graph (same wire shape as the program scene), so the core composites
        // the full previewed scene into its own preview shared texture. Resolved the same way
        // as the program routes; the core skips the extra composite for single-source previews.
        var resolvedScenePreviewRoutes = GetPreviewRoutesForSync()
            .Select(ResolveRouteFromShowInput)
            .ToList();
        var resolvedPreviewRoutes = BrowserOverlayProgramService.ApplyKeyState(
                PreviewSceneId,
                resolvedScenePreviewRoutes,
                _previewBrowserOverlayIds)
            .ToList();
        // Same by-construction rule as the program routes above — the preview bus is
        // composited from its own scene graph and interleaves identically.
        var previewSceneRoutes = resolvedPreviewRoutes
                .Where(route => SceneWorkspacePolicy.IsAuthoredRoute(PreviewScene,route))
                .Select(route => BuildSceneRouteWire(route, resolvedPreviewRoutes, isProgramScene: false))
                .ToList();

        if(sceneRoutes.Count==0&&ProgramScene.DynamicGallery is null)
            sceneRoutes.Add(BuildSceneRouteWire(SceneWorkspacePolicy.EmptySceneRoute(ProgramScene.Id),[],true));
        if(previewSceneRoutes.Count==0&&PreviewScene.DynamicGallery is null)
            previewSceneRoutes.Add(BuildSceneRouteWire(SceneWorkspacePolicy.EmptySceneRoute(PreviewScene.Id),[],false));

        var participants = RoomParticipantsForInputs
            .Select(participant => new MediaCoreParticipantWire(
                participant.Id,
                participant.Name,
                // R1: an operator-assigned production role outranks the
                // Zoom-derived one on the wire, so the core director/automation
                // reasons in show roles ("reader speaking"), not Zoom flags.
                _participantProductionRoles.TryGetValue(participant.Id, out var productionRole)
                    ? productionRole
                    : participant.Role.ToString().ToLowerInvariant(),
                participant.BreakoutRoomId,
                participant.BreakoutRoomName,
                participant.IsActiveSpeaker,
                participant.IsMuted,
                participant.IsScreenSharing,
                MapParticipantHealth(participant.Health)))
            .ToList();

        var audioRoutingSends = AudioRoutingMatrix.Rows
            .SelectMany(row => row.Cells)
            .Where(cell => cell.IsRouted)
            .Select(cell => new MediaCoreAudioRoutingSendWire(
                ResolveAudioRoutingMatrixSourceId(cell.SourceId),
                cell.Bus.Id,
                cell.GainDb,
                ResolveAudioProcessingInserts(FormatBusProcessingTargetId(cell.Bus.Id))))
            .ToList();

        var captureAudioSources = CaptureDevices
            .Where(device => !string.Equals(device.Vendor, "srt", StringComparison.OrdinalIgnoreCase))
            .Select(BuildCaptureAudioSourceWire)
            .Where(IsConfiguredCaptureAudioSource)
            .ToList();
        if (LocalAudioSourceEnabled &&
            ResolveSelectedLocalAudioCaptureDevice(
                SelectedLocalAudioCaptureDeviceId,
                AudioCaptureDevices) is { } localAudio)
        {
            captureAudioSources.Add(new MediaCoreCaptureAudioSourceWire(
                "local-machine-audio",
                localAudio.Id,
                localAudio.DisplayLabel,
                0,
                localAudio.SourceKind,
                localAudio.NativeDeviceId,
                localAudio.DriverName,
                localAudio.IsEmbeddedCaptureAudio));
        }

        audioRoutingSends = EnsureDefaultCaptureAudioRoutingSends(
            audioRoutingSends,
            captureAudioSources)
            .ToList();
        audioRoutingSends = EnsureDefaultMediaAudioRoutingSends(
            audioRoutingSends,
            ResolveSceneMediaAudioSourceIds(resolvedProgramRoutes).Count > 0)
            .ToList();
        audioRoutingSends = EnsureDefaultZoomAudioRoutingSends(
            audioRoutingSends,
            RoomParticipantsForInputs.Select(participant => participant.Id).ToList(),
            _zoomAudioMode)
            .ToList();
        audioRoutingSends = EnsureDefaultZoomShareAudioRoutingSends(
                audioRoutingSends, _zoomAudioMode, operatorOwnsRouting: _zoomShareAudioRouting is not null)
            .ToList();
        audioRoutingSends = EnsureDefaultZoomFeedRoutingSends(audioRoutingSends, operatorOwnsRouting: _zoomFeedRouting is not null)
            .ToList();
        audioRoutingSends = BuiltInSources.EnsureDefaultAudioRoutingSends(
            audioRoutingSends,
            BuiltInSources.BarsToneAudioSourceIds(ShowInputs, resolvedProgramRoutes, PreviewSceneRoutes))
            .ToList();
        // Default/fallback sends are synthesized after the matrix rows above.
        // Attach each bus's insert chain here so MASTER VST processing remains
        // live even when a source is using an implicit default route.
        audioRoutingSends = audioRoutingSends
            .Select(send => send with
            {
                BusPluginInserts = ResolveAudioProcessingInserts(FormatBusProcessingTargetId(send.BusId))
            })
            .ToList();

        var isoTargets = BuildIsoSourceTargets();

        // #535 slice 3b: set-media-playback is SELECTION ONLY. No playback key, no playing
        // flag — the core reports the selected asset's transport state back to us instead.
        var selectedPlaybackAssetId = MediaRoutePlaybackService.ResolveProgramAutoplayAssetId(
            SelectedMediaAssetId,
            resolvedProgramRoutes);
        var selectedMediaAsset = selectedPlaybackAssetId is null ? null : FindMediaAsset(selectedPlaybackAssetId);

        var canvasProfile = BuildRequestedOutputProfile("canvas", CanvasResolution, CanvasFps, "h264");
        // The ordered Show Input roster that drives the core-composited GPU multiview. Built from
        // the SAME slots that feed ShowInputRosterService.BuildMultiviewTiles, so the multiview
        // monitor and the Sources roster always agree on which sources are live.
        var multiviewSources = MultiviewGpuEnabled
            ? ShowInputRosterService.BuildMultiviewLayoutSources(
                ShowInputs,
                MultiviewParticipants("production-sync"),
                CaptureDevices,
                VisualMediaAssets,
                EffectiveSourceDisplayNames)
            : [];
        var multiviewGrid = ShowInputRosterService.ResolveGridShape(multiviewSources.Count);

        // An in-show input whose source no longer exists is silently dropped from the
        // multiview list — the operator just gets a placeholder tile and no reason. On
        // the owner rig slot 3 pointed at "screen:3" after the display count changed and
        // sat unresolved for a week. Scalar string + Visibility only (the sanctioned
        // 0xc000027b-safe shape) — never a snapshot-rate bound collection.
        var unresolvedInputs = ShowInputRosterService.DescribeUnresolvedAssignments(
            ShowInputs, RoomParticipantsForInputs, CaptureDevices, VisualMediaAssets);
        ShowInputWarning = unresolvedInputs.Count == 0 ? null : string.Join(" ", unresolvedInputs);

        var tilesLayer = BuildTilesLayerWire(ProgramScene);
        var previewTilesLayer = BuildTilesLayerWire(PreviewScene);
        var inMeeting = _bridge.LastSnapshot?.MeetingState is { Length: > 0 } meetingState
            ? meetingState.Equals("in_meeting", StringComparison.Ordinal)
            : (bool?)null;
        if (inMeeting == false)
        {
            ResetMixerMeetingSession();
        }
        else
        {
            // Do not Observe here: RoomVideoParticipants (this method's `participants`)
            // drops camera-off guests, and Observe would treat that as "left the meeting".
            // Spine is the single Observe site, with the full in-room roster.
            _zoomAudioSourceIds = ZoomSourceSetPolicy.AudioParticipantIds(
                ZoomSourceSetPolicy.Resolve(new ZoomSourceSetPolicy.Input
                {
                    Participants = RoomParticipantsForInputs
                        .Select(participant => new ZoomSourceSetPolicy.ParticipantState(
                            participant.Id,
                            participant.Health != FeedHealth.VideoOff,
                            participant.IsActiveSpeaker))
                        .ToList(),
                    ProgramRoutes = sceneRoutes,
                    ProgramTiles = tilesLayer,
                    PreviewRoutes = previewSceneRoutes,
                    PreviewTiles = previewTilesLayer,
                    StickyAudioParticipantIds = _stickyAudioParticipantIds,
                    WallSources = multiviewSources,
                    IsoParticipantIds = isoTargets.ParticipantIds
                })).ToHashSet(StringComparer.Ordinal);
        }

        RefreshAudioMixChannels();
        var audioChannels = BuildAudioMixChannelWires(captureAudioSources, audioRoutingSends);

        return new MediaCoreProductionSyncContext
        {
            DirectorPolicy = MagicScene.DirectorPolicy,
            ActiveSceneId = ActiveSceneId,
            SceneRoutes = sceneRoutes,
            SceneBackground = BuildSceneBackgroundWire(ActiveSceneId),
            // T1 core wall: the shell sends WHO is eligible for a tile (membership
            // policy only, TilesLayerPayloadBuilder), never a solved rect — the core
            // owns layout. Built from the SAME ProgramScene/PreviewScene + roster the
            // route wires above are resolved from, so the wall and the rest of the
            // scene-sync command agree on which scene/roster generation they carry.
            TilesLayer = tilesLayer,
            PreviewSceneId = PreviewSceneId,
            PreviewSceneRoutes = previewSceneRoutes,
            PreviewSceneBackground = BuildSceneBackgroundWire(PreviewSceneId,true),
            PreviewTilesLayer = previewTilesLayer,
            PreviewColorGrade = new MediaCoreColorGradeWire(
                ColorGrade.Lut,
                ColorGrade.Exposure,
                ColorGrade.Contrast,
                ColorGrade.Saturation,
                ColorGrade.Temperature),
            MultiviewSources = multiviewSources,
            MultiviewCanvasWidth = canvasProfile.Width,
            MultiviewCanvasHeight = canvasProfile.Height,
            MultiviewColumns = multiviewGrid.Columns,
            MultiviewRows = multiviewGrid.Rows,
            Participants = participants,
            Recording = RecordingRequested,
            Streaming = StreamingRequested,
            StreamDestinations = BuildSelectedStreamDestinations(validatedOnly: true),
            NdiOutput = NdiOutputEnabled,
            NdiDestinations = BuildNdiDestinations(validatedOnly: true),
            StreamDestinationSettings = BuildStreamDestinationSettings()
                .Concat(BuildNdiDestinationSettings())
                .ToArray(),
            SrtIngestSources = BuildSrtIngestSourceSettings(),
            RtmpIngestSources = _rtmpIngestCoordinator.BuildWire(),
            CanvasOutputProfile = canvasProfile,
            StreamOutputProfile = BuildStreamOutputProfile(),
            RecordingOutputProfile = BuildRequestedOutputProfile(
                "recording",
                RecordingRenderResolution,
                RecordingRenderFps,
                RecordingVideoCodec,
                NormalizeOutputTargetBitrateMbps(RecordingTargetBitrateMbps),
                NormalizeAudioBitrateKbps(RecordingAudioBitrateKbps)),
            RecordingTargets = BuildRecordingTargets(isoTargets.SourceIds, isoTargets.ParticipantIds),
            Graphics = Graphics
                .Select(graphic => new MediaCoreGraphicWire(
                    graphic.Id,
                    graphic.Name,
                    graphic.Position,
                    graphic.Enabled,
                    graphic.Kind))
                .ToList(),
            // P1 Task 10 (#1166): the legacy key:lower-third was retired in 1.3. Every production sync sends it
            // hidden (MediaCoreCommandBuilder emits enabled=false for a null key), whatever ProgramLowerThirdKey
            // holds, so a key an older session or path left enabled is cleared on the first sync after startup.
            LowerThirdKey = RetiredLegacyLowerThirdKey,
            ColorGrade = new MediaCoreColorGradeWire(
                ColorGrade.Lut,
                ColorGrade.Exposure,
                ColorGrade.Contrast,
                ColorGrade.Saturation,
                ColorGrade.Temperature),
            SourcePolicies = BuildSourcePolicyWires(),
            BarsToneLevelDbfs = BarsToneLevelForSync(
                BuiltInSources.BarsToneAudioSourceIds(ShowInputs, resolvedProgramRoutes, PreviewSceneRoutes)),
            BrandKit = new MediaCoreBrandKitWire(
                BrandKit.Name,
                BrandKit.LogoAssetPath,
                BrandKit.BrandColor,
                BrandKit.AccentColor,
                BrandKit.BackgroundColor,
                BrandKit.FontFamily,
                BrandKit.LowerThirdAppearance),
            AudioLimiterEnabled = MasterLimiterEnabled,
            AudioMasteringEnabled = MasteringEnabled,
            AudioMasteringTargetLufs = MasteringTargetLufs,
            AudioMasteringGlueAmount = MasteringGlueAmount,
            AudioMasteringCeilingDbfs = MasteringCeilingDbfs,
            AudioMasteringMaxRideDb = MasteringMaxRideDb,
            AudioMasteringInputGainDb = MasteringInputGainDb,
            AudioMasteringHighPassHz = MasteringHighPassHz,
            AudioMasteringLowPassHz = MasteringLowPassHz,
            AudioMasteringLowShelfDb = MasteringLowShelfDb,
            AudioMasteringPresenceDb = MasteringPresenceDb,
            AudioMasteringHighShelfDb = MasteringHighShelfDb,
            AudioMasteringStereoWidth = MasteringStereoWidth,
            AudioMasteringGlueRatio = MasteringGlueRatio,
            AudioMasteringGlueAttackMs = MasteringGlueAttackMs,
            AudioMasteringGlueReleaseMs = MasteringGlueReleaseMs,
            AudioMasteringGlueMakeupDb = MasteringGlueMakeupDb,
            AudioMasteringGlueMultiband = MasteringGlueMultiband,
            AudioMasteringGlueBandLowDb = MasteringGlueBandLowDb,
            AudioMasteringGlueBandMidDb = MasteringGlueBandMidDb,
            AudioMasteringGlueBandHighDb = MasteringGlueBandHighDb,
            VirtualCameraEnabled = VirtualCameraEnabled,
            VirtualCameraMirror = VirtualCameraMirror,
            VirtualCameraFramerEnabled = VirtualCameraFramerEnabled,
            VirtualCameraDeviceName = VirtualCameraDeviceName,
            ScanVstPlugins = ConsumeVstScanRequest(),
            AudioMonitor = new MediaCoreAudioMonitorWire(
                AudioMonitoringEnabled,
                SelectedAudioMonitorNativeDeviceId,
                SelectedAudioMonitorDeviceName,
                AudioMonitorVolume),
            AudioMixChannels = audioChannels,
            AudioRoutingSends = audioRoutingSends,
            AudioBusSends = AudioRoutingMatrix.BuildBusSends()
                .Select(send => new MediaCoreAudioBusSendWire(send.FromBusId, send.ToBusId, send.GainDb))
                .ToList(),
            AudioReturns = AudioReturnsForCore()
                .Select(ret => new MediaCoreAudioReturnWire(ret.BusId, ret.Mode, ret.Exclude, ret.LevelDb, ret.Muted))
                .ToList(),
            AudioReturnOutputs = AudioReturnOutputWires(),
            AudioMonitorListenBusId = AudioRoutingMatrix.MonitorListenBusId,
            AudioMonitorPflSourceId = AudioMonitorPflSourceId,
            RemoteMonitorBusId = _remoteMonitor.BusId,
            RemoteMonitorPflSourceId = _remoteMonitor.PflSourceId,
            CaptureAudioSources = captureAudioSources,
            CaptionText = CaptionText,
            CaptionSpeaker = CaptionSpeaker,
            SelectedMediaAssetId = selectedMediaAsset?.Id,
            SelectedMediaAssetName = selectedMediaAsset?.Name,
            SelectedMediaAssetKind = selectedMediaAsset?.Kind,
            SelectedMediaAssetPath = selectedMediaAsset?.PlaybackPath
        };
    }

    private MediaCoreSceneRouteWire BuildSceneRouteWire(
        SourceRoute route,
        IReadOnlyList<SourceRoute> sceneRoutes,
        bool isProgramScene)
    {
        // #535 slice 3b: a route names its ASSET and whether it loops. Its play state is the
        // core's decision, made at command time from the buses the route is on.
        var mediaAsset = TryResolveRouteMediaAsset(route);
        return new MediaCoreSceneRouteWire(
            route.Id,
            SceneRoutingService.ModeToWire(route.Mode),
            SceneRoutingService.AudioRoleToWire(route.AudioRole),
            route.ParticipantId,
            route.CanvasRect?.X,
            route.CanvasRect?.Y,
            route.CanvasRect?.Width,
            route.CanvasRect?.Height,
            route.ZIndex,
            CaptureDeviceId: route.CaptureDeviceId,
            FitMode: route.FitMode,
            BorderStyle: route.BorderStyle,
            BorderColor: route.BorderColor,
            BorderThickness: route.BorderThickness,
            SourceScale: route.SourceScale,
            SourceOffsetX: route.SourceOffsetX,
            SourceOffsetY: route.SourceOffsetY,
            Opacity: route.Visible ? route.Opacity : 0,
            WorkspaceAuthored: route.WorkspaceAuthored,
            ColorGrade: BuildRouteColorGradeWire(route),
            MediaAssetId: mediaAsset?.Id,
            MediaAssetName: mediaAsset?.Name,
            MediaAssetKind: mediaAsset?.Kind,
            MediaAssetPath: mediaAsset?.PlaybackPath,
            MediaAssetLoop: mediaAsset is not null && MediaRoutePlaybackService.IsLoopingAsset(mediaAsset),
            // Remote protocol v0: a remote "Apply on air" framing change eases over its glide (core section 4).
            FramingGlideMs: FramingGlideFor(isProgramScene ? ActiveSceneId : PreviewSceneId, route.Id));
    }

    private MediaCoreCaptureAudioSourceWire BuildCaptureAudioSourceWire(CaptureDevice captureDevice)
    {
        var audioDevice = string.IsNullOrWhiteSpace(captureDevice.AssignedAudioDeviceId)
            ? null
            : AudioCaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, captureDevice.AssignedAudioDeviceId, StringComparison.Ordinal));

        return new MediaCoreCaptureAudioSourceWire(
            captureDevice.Id,
            audioDevice?.Id ?? captureDevice.AssignedAudioDeviceId,
            audioDevice?.DisplayLabel ?? captureDevice.AssignedAudioDeviceName,
            captureDevice.AudioSyncOffsetMs,
            audioDevice?.SourceKind ?? "none",
            audioDevice?.NativeDeviceId,
            audioDevice?.DriverName,
            audioDevice?.IsEmbeddedCaptureAudio ?? false);
    }

    private List<MediaCoreAudioMixChannelWire> BuildAudioMixChannelWires(
        IReadOnlyList<MediaCoreCaptureAudioSourceWire> captureAudioSources,
        IReadOnlyList<MediaCoreAudioRoutingSendWire> audioRoutingSends)
    {
        var audioMixByParticipant = AudioMix.Participants
            .Where(mix => !string.IsNullOrWhiteSpace(mix.ParticipantId))
            .GroupBy(mix => mix.ParticipantId, StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.Last(), StringComparer.Ordinal);
        var participantsById = RoomParticipantsForInputs
            .Where(participant => !string.IsNullOrWhiteSpace(participant.Id))
            .GroupBy(participant => participant.Id, StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.Last(), StringComparer.Ordinal);

        return BuildExpectedAudioSourceIds(captureAudioSources, audioRoutingSends)
            .Select(sourceId => BuildAudioMixChannelWire(sourceId, audioMixByParticipant, participantsById))
            .ToList();
    }

    private IReadOnlyList<string> BuildExpectedAudioSourceIds(
        IReadOnlyList<MediaCoreCaptureAudioSourceWire>? captureAudioSources = null,
        IReadOnlyList<MediaCoreAudioRoutingSendWire>? audioRoutingSends = null)
    {
        var sourceIds = new List<string>();
        sourceIds.AddRange(AlwaysPresentAudioSourceIds());
        sourceIds.AddRange(_zoomAudioSourceIds);
        sourceIds.AddRange(_audioMixChannels.Where(channel => channel is not null).Select(channel => channel.ParticipantId));
        sourceIds.AddRange(ResolveSceneMediaAudioSourceIds(PreviewSceneRoutes));
        sourceIds.AddRange(ResolveSceneMediaAudioSourceIds(ProgramSceneRoutes));
        sourceIds.AddRange(BuiltInSources.BarsToneAudioSourceIds(ShowInputs, ProgramSceneRoutes, PreviewSceneRoutes));

        if (captureAudioSources is not null)
        {
            sourceIds.AddRange(captureAudioSources
                .Where(IsConfiguredCaptureAudioSource)
                .Select(ResolveCaptureAudioChannelId));
        }
        else
        {
            sourceIds.AddRange(CaptureDevices
                .Where(device => !string.Equals(device.Vendor, "srt", StringComparison.OrdinalIgnoreCase))
                .Where(device => !string.IsNullOrWhiteSpace(device.AssignedAudioDeviceId) ||
                    !string.IsNullOrWhiteSpace(device.AssignedAudioDeviceName))
                .Select(device => $"capture:{device.Id}"));

            if (IsLocalAudioSourceConfigured(LocalAudioSourceEnabled, SelectedLocalAudioCaptureDeviceId, AudioCaptureDevices))
            {
                sourceIds.Add("local-machine-audio");
            }
        }

        if (audioRoutingSends is not null)
        {
            sourceIds.AddRange(audioRoutingSends
                .Select(send => send.SourceId)
                .Where(IsConcreteAudioMixSourceId));
        }
        else
        {
            sourceIds.AddRange(AudioRoutingMatrix.Rows
                .Where(row => row.Cells.Any(cell => cell.IsRouted))
                .Select(row => ResolveAudioRoutingMatrixSourceId(row.SourceId))
                .Where(IsConcreteAudioMixSourceId));
        }

        return sourceIds
            .Where(sourceId => !string.IsNullOrWhiteSpace(sourceId))
            .Where(sourceId => MixerChannelSetPolicy.DisplayOnMixer(sourceId, _zoomAudioSourceIds))
            .Distinct(StringComparer.Ordinal)
            .ToList();
    }

    public static IReadOnlyList<string> ResolveSceneMediaAudioSourceIds(IEnumerable<SourceRoute> routes)
    {
        return routes
            .Where(route => route.Mode == SourceRouteMode.Fixed &&
                ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out _))
            .Select(_ => "media")
            .Distinct(StringComparer.Ordinal)
            .ToList();
    }

    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultLocalAudioRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends,
        bool localAudioConfigured,
        bool localRoutingRowExists)
    {
        _ = localRoutingRowExists;
        if (!localAudioConfigured)
        {
            return sends;
        }

        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var completed = sends.ToList();
        foreach (var busId in requiredBusIds)
        {
            if (!completed.Any(send =>
                    string.Equals(send.SourceId, "local-machine-audio", StringComparison.Ordinal) &&
                    string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
            {
                completed.Add(new MediaCoreAudioRoutingSendWire("local-machine-audio", busId, 0));
            }
        }

        return completed;
    }

    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultCaptureAudioRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends,
        IReadOnlyList<MediaCoreCaptureAudioSourceWire> captureAudioSources)
    {
        var completed = sends.ToList();
        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var sourceIds = captureAudioSources
            .Where(IsConfiguredCaptureAudioSource)
            .Select(ResolveCaptureAudioChannelId)
            .Where(sourceId => !string.IsNullOrWhiteSpace(sourceId))
            .Distinct(StringComparer.Ordinal);

        foreach (var sourceId in sourceIds)
        {
            foreach (var busId in requiredBusIds)
            {
                if (!completed.Any(send =>
                        string.Equals(send.SourceId, sourceId, StringComparison.Ordinal) &&
                        string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
                {
                    completed.Add(new MediaCoreAudioRoutingSendWire(sourceId, busId, 0));
                }
            }
        }

        return completed;
    }

    // Zoom participants deliver real ISO PCM (engine SHM ingest), but a channel
    // with NO crosspoint sends contributes to no bus — and the routed buses
    // shadow the fallback mixer monitor bus, so an unrouted participant is
    // silent on master/monitor/program/stream no matter how hot their meter
    // is. Default every in-room participant to unity sends on the same buses
    // capture/local/media sources get; the routing matrix can still override.
    // Z1 (docs/zoom-audio-spec.md): Zoom ISO participant streams default
    // UNROUTED - routing the same voice via BOTH the meeting mix and ISO
    // summed it twice at ~110ms skew (the measured internal echo). The
    // MEETING MIX ("zoom-mix") carries the program defaults instead; ISO rows
    // stay visible in the matrix for deliberate per-speaker routing.
    /// <summary>
    /// Seed the Zoom→program audio routing for the selected mode (owner decision
    /// 2026-08-09, superseding Z1's fixed "zoom-mix → program"):
    ///
    /// <see cref="ZoomAudioMode.ProgramMix"/> — Zoom's own mixed bus (echo-cancelled,
    /// continuous) rides to program; per-guest stems stay unrouted (metering/ISO only).
    /// The original Z1 topology, now one of two modes.
    ///
    /// <see cref="ZoomAudioMode.PerGuestIso"/> — each guest's ISOLATED stem routes to
    /// program through their own strip, so the operator's faders/mutes/EQ genuinely
    /// shape program audio per guest. zoom-mix sends to program buses are REMOVED in
    /// this mode — stems + the mix summed together double every voice. Stems are
    /// server-gated by Zoom (silence between talk bursts), which is correct for a mix.
    /// New guests are covered automatically: this runs on every sync context build.
    /// </summary>
    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultZoomAudioRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends,
        IReadOnlyList<string> zoomParticipantIds,
        ZoomAudioMode zoomAudioMode = ZoomAudioMode.PerGuestIso)
    {
        if (zoomParticipantIds.Count == 0)
        {
            return sends;
        }

        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var completed = sends.ToList();

        if (zoomAudioMode == ZoomAudioMode.PerGuestIso)
        {
            // Doubling guard: the meeting mix must not sum with the stems.
            completed.RemoveAll(send =>
                string.Equals(send.SourceId, "zoom-mix", StringComparison.Ordinal) &&
                requiredBusIds.Any(bus => string.Equals(send.BusId, bus, StringComparison.OrdinalIgnoreCase)));

            foreach (var participantId in zoomParticipantIds)
            {
                if (string.IsNullOrWhiteSpace(participantId))
                {
                    continue;
                }
                foreach (var busId in requiredBusIds)
                {
                    if (!completed.Any(send =>
                            string.Equals(send.SourceId, participantId, StringComparison.Ordinal) &&
                            string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
                    {
                        completed.Add(new MediaCoreAudioRoutingSendWire(participantId, busId, 0));
                    }
                }
            }

            return completed;
        }

        // ProgramMix: complete zoom-mix onto every program bus. No stem removal
        // needed here — this seeder SYNTHESIZES its additions per sync (they are
        // never written back to the matrix), so ISO-mode stem sends simply stop
        // being generated on flip-back. A stem send the OPERATOR routed in the
        // matrix deliberately (e.g. one guest's lav alongside the mix) survives,
        // which the RoutesTheMeetingMixNotIsoParticipants test pins.
        foreach (var busId in requiredBusIds)
        {
            if (!completed.Any(send =>
                    string.Equals(send.SourceId, "zoom-mix", StringComparison.Ordinal) &&
                    string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
            {
                completed.Add(new MediaCoreAudioRoutingSendWire("zoom-mix", busId, 0));
            }
        }

        return completed;
    }

    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultMediaAudioRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends,
        bool mediaAudioConfigured)
    {
        if (!mediaAudioConfigured)
        {
            return sends;
        }

        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var completed = sends.ToList();
        foreach (var busId in requiredBusIds)
        {
            if (!completed.Any(send =>
                    string.Equals(send.SourceId, "media", StringComparison.Ordinal) &&
                    string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
            {
                completed.Add(new MediaCoreAudioRoutingSendWire("media", busId, 0));
            }
        }

        return completed;
    }

    internal static MediaCoreAudioMixChannelWire BuildAudioMixChannelWire(
        string sourceId,
        IReadOnlyDictionary<string, ParticipantAudioMix> audioMixByParticipant,
        IReadOnlyDictionary<string, Participant> participantsById)
    {
        audioMixByParticipant.TryGetValue(sourceId, out var mix);
        participantsById.TryGetValue(sourceId, out var participant);

        var manualGain = NormalizeMixerGain(mix?.ManualGainDb ?? 0);
        // #608: only the operator's mixer mute is durable mixer state. Zoom's
        // source mute belongs to the live roster and the raw audio callback;
        // serializing it here leaves an unmuted guest gated until the next sync.
        return new MediaCoreAudioMixChannelWire(
            sourceId,
            ResolveMixerMute(mix?.Muted),
            mix?.NoiseSuppression ?? false,
            Math.Abs(manualGain) < 0.05 ? null : manualGain,
            NormalizeMixerPan(mix?.Pan ?? 0),
            mix?.Solo ?? false,
            mix?.PluginInserts ?? [],
            mix?.InsertSettings);
    }

    public static bool ResolveMixerMute(bool? mixMuted) =>
        mixMuted == true;

    public static bool IsConfiguredCaptureAudioSource(MediaCoreCaptureAudioSourceWire source) =>
        source.Embedded ||
        !string.IsNullOrWhiteSpace(source.AudioDeviceId) ||
        !string.IsNullOrWhiteSpace(source.NativeAudioDeviceId) ||
        string.Equals(source.CaptureDeviceId, "local-machine-audio", StringComparison.Ordinal);

    public static bool IsLocalAudioSourceConfigured(
        bool localAudioSourceEnabled,
        string? selectedLocalAudioCaptureDeviceId,
        IEnumerable<AudioCaptureDevice> audioCaptureDevices) =>
        localAudioSourceEnabled &&
        !string.IsNullOrWhiteSpace(selectedLocalAudioCaptureDeviceId) &&
        (IsDefaultRenderLoopbackSelection(selectedLocalAudioCaptureDeviceId) ||
            audioCaptureDevices.Any(device =>
                string.Equals(device.Id, selectedLocalAudioCaptureDeviceId, StringComparison.Ordinal)));

    private static AudioCaptureDevice? ResolveSelectedLocalAudioCaptureDevice(
        string? selectedLocalAudioCaptureDeviceId,
        IEnumerable<AudioCaptureDevice> audioCaptureDevices)
    {
        if (string.IsNullOrWhiteSpace(selectedLocalAudioCaptureDeviceId))
        {
            return null;
        }

        var matchedDevice = audioCaptureDevices.FirstOrDefault(device =>
            string.Equals(device.Id, selectedLocalAudioCaptureDeviceId, StringComparison.Ordinal));
        return matchedDevice ?? (IsDefaultRenderLoopbackSelection(selectedLocalAudioCaptureDeviceId)
            ? AudioCaptureDeviceDiscoveryService.CreateDefaultLoopbackFallbackDevice()
            : null);
    }

    private static bool IsDefaultRenderLoopbackSelection(string? selectedLocalAudioCaptureDeviceId) =>
        string.Equals(
            selectedLocalAudioCaptureDeviceId,
            "default-render-loopback",
            StringComparison.OrdinalIgnoreCase);

    private static string ResolveCaptureAudioChannelId(MediaCoreCaptureAudioSourceWire source) =>
        string.Equals(source.CaptureDeviceId, "local-machine-audio", StringComparison.Ordinal)
            ? "local-machine-audio"
            : $"capture:{source.CaptureDeviceId}";

    // FADER LAW (owner rule, 2026-08-09): every PCM-bearing routed source gets a
    // channel strip. "zoom-mix" used to be excluded here — but it is THE audible
    // Zoom path (Z1 routes zoom-mix → program; per-participant stems are
    // unrouted), so the operator's mixer showed nine faders that controlled
    // nothing audible while the actual meeting audio had no fader at all.
    // Muting every strip and still hearing audio on master was this line.
    // "active-speaker" / "screen-share" stay excluded: they are role ALIASES
    // that resolve to other sources, not PCM sources themselves.
    public static bool IsConcreteAudioMixSourceId(string sourceId) =>
        !string.Equals(sourceId, "active-speaker", StringComparison.OrdinalIgnoreCase) &&
        !string.Equals(sourceId, "screen-share", StringComparison.OrdinalIgnoreCase);

    private static string FormatStreamDestinationTelemetry(IReadOnlyList<string> destinations) =>
        destinations.Count == 0 ? "none" : string.Join(",", destinations);

    private IReadOnlyList<string> BuildConfiguredStreamDestinationLabels()
    {
        var destinations = new List<string>(4);
        if (StreamRtmpEnabled)
        {
            destinations.Add(IsRtmpConfigured() ? "RTMP configured" : "RTMP missing");
        }

        if (StreamSrtEnabled)
        {
            destinations.Add(ValidateSrtSettings() is null ? "SRT configured" : "SRT missing");
        }

        if (Hls.Enabled)
        {
            destinations.Add(StudioStreamOutputValidation.ValidateHls(Hls.PlaylistUrl) is null
                ? "HLS configured" : "HLS missing");
        }

        return destinations;
    }

    private string? ValidateStreamDestinations()
    {
        var settingsError = StudioStreamOutputValidation.ValidateSelectedDestinations(
            StreamRtmpEnabled,
            StreamSrtEnabled,
            StreamRtmpProtocol,
            StreamRtmpServerUrl,
            StreamRtmpStreamKey,
            StreamSrtMode,
            StreamSrtHost,
            StreamSrtPort,
            StreamSrtLatencyMs,
            StreamSrtStreamId,
            StreamSrtKeyLength,
            StreamSrtPassphrase,
            FfmpegBinDirectory,
            Hls.Enabled,
            Hls.PlaylistUrl);
        if (settingsError is null && Hls.Enabled &&
            !string.Equals(StreamVideoCodec, "h264", StringComparison.OrdinalIgnoreCase))
        {
            return "HLS output currently requires H.264 video. Choose H.264 in Stream settings.";
        }
        return settingsError ?? ValidateStreamDestinationCapabilities(
            StreamRtmpEnabled,
            StreamSrtEnabled,
            _bridge.Profile,
            Hls.Enabled);
        // NDI (and its graphics key) is deliberately NOT validated here: NDI is its own output
        // with its own validation (ValidateNdiOutput), so it can never stop RTMP/SRT/HLS and a
        // stream failure can never stop NDI.
    }

    private static string? ValidateStreamDestinationCapabilities(bool streamRtmpEnabled, bool streamSrtEnabled, NativeMediaCoreProfile? profile, bool hlsEnabled = false) =>
        TransportStatusFormatter.ValidateStreamDestinationCapabilities(streamRtmpEnabled, streamSrtEnabled, profile, hlsEnabled);

    private static bool HasNativeOutputCapability(NativeMediaCoreProfile profile, string capability) =>
        TransportStatusFormatter.HasNativeOutputCapability(profile, capability);

    private bool IsRtmpConfigured()
        => ValidateRtmpSettings() is null;

    private string? ValidateRtmpSettings() =>
        StudioStreamOutputValidation.ValidateRtmp(
            StreamRtmpProtocol,
            StreamRtmpServerUrl,
            StreamRtmpStreamKey);

    private bool IsNdiConfigured() => !string.IsNullOrWhiteSpace(StreamNdiProgramName);

    private string? ValidateSrtSettings()
        => StudioStreamOutputValidation.ValidateSrt(
            StreamSrtMode,
            StreamSrtHost,
            StreamSrtPort,
            StreamSrtLatencyMs,
            StreamSrtStreamId,
            StreamSrtKeyLength,
            StreamSrtPassphrase);

    private MediaCoreRecordingTargetsWire BuildRecordingTargets(
        IReadOnlyList<string> isoSourceIds,
        IReadOnlyList<string> isoParticipantIds) =>
        new(
            TargetFolder: NormalizeOutputText(RecordingTargetFolder, ResolveDefaultRecordingFolder()),
            FilenamePrefix: NormalizeOutputText(RecordingFilenamePrefix, MediaCoreProductionSyncContext.DefaultRecordingTargets.FilenamePrefix),
            Format: NormalizeRecordingFormat(RecordingFormat),
            Quality: NormalizeRecordingQuality(RecordingQuality),
            IsoParticipantIds: isoParticipantIds,
            IsoSourceIds: isoSourceIds,
            WriteQueueDepth: double.IsFinite(RecordingWriteQueueDepth) ? Math.Clamp((int)RecordingWriteQueueDepth, 4, 30) : 10);

    // BuildIsoSourceTargets + ComputeEligiblePresentIsoSourceIds moved to ShowInputsCoordinator
    // (PR3 strangler); both keep same-named private forwarders in StudioViewModel.ShowInputs.cs so
    // the recording-payload builders + IsoArmedSummary call sites are unchanged.

    private static string NormalizeOutputText(string? value, string fallback) =>
        string.IsNullOrWhiteSpace(value) ? fallback : value.Trim();

    private static string? NormalizeOptionalOutputText(string? value) =>
        string.IsNullOrWhiteSpace(value) ? null : value.Trim();

    private static int? ParsePositiveInt(string? value) =>
        int.TryParse(value, out var parsed) ? parsed : null;

    private static string NormalizeFpsText(string? value) =>
        Math.Clamp(ParsePositiveInt(value) ?? 60, 1, 240).ToString();

    private static MediaCoreOutputProfileWire BuildRequestedOutputProfile(
        string scope,
        string? resolution,
        string? fpsText,
        string? codec,
        double? targetBitrateMbps = null,
        int? audioBitrateKbps = null)
    {
        var normalizedResolution = NormalizeResolutionText(resolution);
        var parts = normalizedResolution.Split('x', StringSplitOptions.RemoveEmptyEntries);
        var width = parts.Length == 2 && int.TryParse(parts[0], out var parsedWidth) ? parsedWidth : 1920;
        var height = parts.Length == 2 && int.TryParse(parts[1], out var parsedHeight) ? parsedHeight : 1080;
        var fps = NormalizeOutputFps(Math.Clamp(ParsePositiveInt(fpsText) ?? 60, 1, 240));
        var tier = height >= 2160 ? "4k" : $"{height}p";
        var profileId = $"{scope}-{tier}{fps}";

        return new MediaCoreOutputProfileWire(
            ProfileId: profileId,
            Resolution: $"{width}x{height}",
            Width: width,
            Height: height,
            Fps: fps,
            TargetBitrateMbps: targetBitrateMbps ?? EstimateTargetBitrateMbps(width, height, fps),
            AudioBitrateKbps: NormalizeAudioBitrateKbps(audioBitrateKbps ?? (scope == "recording" ? 192 : 160)),
            Codec: NormalizeVideoCodec(codec));
    }

    public static double NormalizeOutputTargetBitrateMbps(double value) =>
        Math.Round(double.IsFinite(value) ? Math.Clamp(value, 0.5, 80.0) : 8.2, 1, MidpointRounding.AwayFromZero);

    public static double NormalizeStreamTargetBitrateMbps(double value) =>
        NormalizeOutputTargetBitrateMbps(value);

    public static int NormalizeAudioBitrateKbps(double value) =>
        (int)Math.Round(double.IsFinite(value) ? Math.Clamp(value, 32, 512) : 160, MidpointRounding.AwayFromZero);

    public static double NormalizeAudioMonitorVolume(double value) =>
        Math.Round(double.IsFinite(value) ? Math.Clamp(value, 0.0, 1.0) : DefaultAudioMonitorVolume, 2, MidpointRounding.AwayFromZero);

    public static string FormatStreamBitrateSummary(double value)
    {
        var normalized = NormalizeStreamTargetBitrateMbps(value);
        return $"{normalized:0.0} Mbps ({normalized * 1000:0} kbps)";
    }

    public static string FormatTransportStreamConfigLabel(double targetBitrateMbps) =>
        $"{NormalizeStreamTargetBitrateMbps(targetBitrateMbps):0.#} Mbps";

    public static string FormatTransportRecordingConfigLabel(string? format, double targetBitrateMbps) =>
        $"{NormalizeRecordingFormat(format).ToUpperInvariant()} {NormalizeOutputTargetBitrateMbps(targetBitrateMbps):0.#} Mbps";

    private static string NormalizeVideoCodec(string? codec)
    {
        var normalized = codec?.Trim().ToLowerInvariant().Replace("hevc", "h265");
        return normalized is "h264" or "h265" or "av1" ? normalized : "h264";
    }

    private static string FormatVideoCodec(string? codec) => NormalizeVideoCodec(codec) switch
    {
        "h265" => "H.265",
        "av1" => "AV1",
        _ => "H.264"
    };

    private static string NormalizeStreamEncoderMode(string? value)
    {
        var normalized = value?.Trim().ToLowerInvariant();
        return normalized is "auto" or "nvenc" or "qsv" or "amf" or "cpu" ? normalized : "auto";
    }

    private static string NormalizeStreamRateControl(string? value) =>
        string.Equals(value?.Trim(), "vbr", StringComparison.OrdinalIgnoreCase) ? "vbr" : "cbr";

    private static string NormalizeStreamH264Profile(string? value)
    {
        var normalized = value?.Trim().ToLowerInvariant();
        return normalized is "auto" or "baseline" or "main" or "high" ? normalized : "high";
    }

    private static string FormatStreamEncoderMode(string? value) => NormalizeStreamEncoderMode(value) switch
    {
        "nvenc" => "NVENC",
        "qsv" => "QuickSync",
        "amf" => "AMF",
        "cpu" => "CPU",
        _ => "Auto encoder"
    };

    private static string NormalizeRecordingFormat(string? value)
    {
        var normalized = value?.Trim().ToLowerInvariant();
        return normalized is "mp4" or "mov" or "mkv" ? normalized : MediaCoreProductionSyncContext.DefaultRecordingTargets.Format;
    }

    private static string NormalizeRecordingQuality(string? value)
    {
        var normalized = value?.Trim().ToLowerInvariant();
        return normalized is "high" or "standard" or "archive" ? normalized : MediaCoreProductionSyncContext.DefaultRecordingTargets.Quality;
    }

    private static string FormatRecordingQuality(string? value) => NormalizeRecordingQuality(value) switch
    {
        "standard" => "Standard",
        "archive" => "Archive",
        _ => "High"
    };

    private static string NormalizeResolutionText(string? value)
    {
        if (string.IsNullOrWhiteSpace(value))
        {
            return MediaCoreProductionSyncContext.DefaultCanvasOutputProfile.Resolution;
        }

        var normalized = value.Trim().ToLowerInvariant().Replace('×', 'x');
        var parts = normalized.Split('x', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        return parts.Length == 2 &&
               int.TryParse(parts[0], out var width) &&
               int.TryParse(parts[1], out var height) &&
               width > 0 &&
               height > 0
            ? $"{width}x{height}"
            : MediaCoreProductionSyncContext.DefaultCanvasOutputProfile.Resolution;
    }

    private static double EstimateTargetBitrateMbps(int width, int height, int fps)
    {
        var pixels = width * height;
        var baseBitrate = pixels switch
        {
            >= 3840 * 2160 => 28.0,
            >= 2560 * 1440 => 16.0,
            >= 1920 * 1080 => 8.2,
            _ => 4.5
        };

        var fpsScale = fps >= 50 ? 1.0 : Math.Max(0.5, fps / 60.0);
        return Math.Round(baseBitrate * fpsScale, 1);
    }

    private string BuildSrtEncryptionSummary()
    {
        var keyLength = StudioStreamOutputValidation.ParseSrtKeyLength(StreamSrtKeyLength);
        return keyLength > 0 ? $"AES-{keyLength * 8}" : "no encryption";
    }

    private void MarkStreamingProfileCustom()
    {
        if (_applyingStreamingProfile ||
            string.Equals(StreamPlatformProfileId, StreamingProfileCatalog.CustomProfileId, StringComparison.Ordinal))
        {
            return;
        }

        _applyingStreamingProfile = true;
        try
        {
            StreamPlatformProfileId = StreamingProfileCatalog.CustomProfileId;
        }
        finally
        {
            _applyingStreamingProfile = false;
        }
    }

    private void OnOutputProfileChanged()
    {
        var canvasProfile = BuildRequestedOutputProfile("canvas", CanvasResolution, CanvasFps, "h264");
        ProgramResolutionLabel = TransportFormatting.ShortResolutionLabel(canvasProfile.Resolution, canvasProfile.Fps);
        OnPropertyChanged(nameof(CanvasProfileSummary));
        OnPropertyChanged(nameof(StreamRenderProfileSummary));
        OnPropertyChanged(nameof(StreamBitrateSummary));
        OnPropertyChanged(nameof(CompactStreamOutputLabel));
        OnPropertyChanged(nameof(RecordingBitrateSummary));
        OnPropertyChanged(nameof(CompactRecordingOutputLabel));
        OnPropertyChanged(nameof(RecordingRenderProfileSummary));
        OnPropertyChanged(nameof(StreamConfigurationSummary));
        OnPropertyChanged(nameof(RecordingOptionsSummary));
        RefreshTransportState();
        SaveProductionOutputPreferences();

        if (_bridge.Running)
        {
            _ = SyncOutputProfileChangeAsync();
        }
    }

    private async Task SyncOutputProfileChangeAsync()
    {
        // The stream and NDI are validated apart: a stream failure stops the stream only, an NDI
        // failure turns NDI off only. A valid NDI output is resynced at the new profile.
        var (streamError, ndiOffReason) = StudioStreamOutputValidation.ResolveOutputValidation(
            StreamingRequested, ValidateStreamDestinations, NdiOutputEnabled, ValidateNdiOutput);
        if (string.IsNullOrEmpty(streamError) && ndiOffReason is null)
        {
            await SyncActiveSceneAsync().ConfigureAwait(false);
            return;
        }

        var streamStopping = !string.IsNullOrEmpty(streamError);
        if (streamStopping)
        {
            LaunchLog.Write($"stream: profile change blocked invalid destination ({streamError})");
        }

        var failureStatus = streamStopping
            ? FormatStreamingFailureStatus("settings", new InvalidOperationException(streamError))
            : null;
        RunOnUiThread(() =>
        {
            if (ndiOffReason is not null)
            {
                TurnNdiOutputOff(ndiOffReason);
            }

            if (failureStatus is not null)
            {
                StreamingRequested = false;
                RefreshOutputStatus();
                OutputStatus = $"{failureStatus} Streaming stopping.";
                OutputSessionStatus = OutputStatus;
            }
        });

        try
        {
            await SyncActiveSceneAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            var cleanupStatus = streamStopping
                ? $"Streaming settings cleanup failed: {FormatStreamingFailureStatus("stop", ex)}"
                : $"NDI output update failed: {ex.Message}";
            RunOnUiThread(() =>
            {
                OutputStatus = cleanupStatus;
                OutputSessionStatus = OutputStatus;
            });
        }
    }

    private async void OnStreamOutputOptionChanged()
    {
        if (_applyingStreamDestination) return;
        OnPropertyChanged(nameof(StreamDestinationSummary));
        OnPropertyChanged(nameof(StreamConfigurationSummary));
        OnPropertyChanged(nameof(StreamRtmpSummary));
        OnPropertyChanged(nameof(StreamSrtSummary));
        OnPropertyChanged(nameof(Hls));
        SaveProductionOutputPreferences();

        if (!_bridge.Running)
        {
            return;
        }

        // The stream and NDI are validated apart: a stream failure stops the stream only, an NDI
        // failure turns NDI off only.
        var (streamError, ndiOffReason) = StudioStreamOutputValidation.ResolveOutputValidation(
            StreamingRequested, ValidateStreamDestinations, NdiOutputEnabled, ValidateNdiOutput);
        if (ndiOffReason is not null)
        {
            TurnNdiOutputOff(ndiOffReason);
        }

        if (!StreamingRequested && ndiOffReason is null)
        {
            return;
        }

        if (streamError is { Length: > 0 } validationError)
        {
            var failureStatus = FormatStreamingFailureStatus("settings", new InvalidOperationException(validationError));
            StreamingRequested = false;
            RefreshOutputStatus();
            OutputStatus = $"{failureStatus} Streaming stopping.";
            OutputSessionStatus = OutputStatus;
            try
            {
                await SyncActiveSceneAsync().ConfigureAwait(false);
            }
            catch (Exception ex)
            {
                var cleanupStatus = FormatStreamingFailureStatus("stop", ex);
                RunOnUiThread(() =>
                {
                    OutputStatus = $"Streaming settings cleanup failed: {cleanupStatus}";
                    OutputSessionStatus = OutputStatus;
                });
            }

            return;
        }

        try
        {
            await SyncActiveSceneAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            var failureStatus = FormatStreamingFailureStatus("settings", ex);
            RunOnUiThread(() =>
            {
                OutputStatus = failureStatus;
                OutputSessionStatus = OutputStatus;
            });
        }
    }

    private async void OnRecordingOutputOptionChanged()
    {
        OnPropertyChanged(nameof(RecordingOptionsSummary));
        OnPropertyChanged(nameof(CompactRecordingOutputLabel));
        RefreshTransportState();
        SaveProductionOutputPreferences();

        if (!RecordingRequested || !_bridge.Running)
        {
            return;
        }

        try
        {
            await SyncActiveSceneAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            RunOnUiThread(() =>
            {
                OutputStatus = $"Recording settings sync failed: {ex.Message}";
                OutputSessionStatus = OutputStatus;
            });
        }
    }

    private static string MapParticipantHealth(FeedHealth health) => health switch
    {
        FeedHealth.LowResolution => "low-resolution",
        FeedHealth.Recovering => "recovering",
        FeedHealth.VideoOff => "video-off",
        _ => "live"
    };

    private void RunOnUiThread(Action action)
    {
        // UiDispatch catches + logs callback exceptions. A raw TryEnqueue callback
        // that throws bypasses every managed handler and fail-fasts the process
        // with 0xc000027b — three live-meeting crashes on 2026-08-09 decoded to
        // exactly that (see UiDispatch).
        UiDispatch.Run(_dispatcher, () => { if (!_shutdownPrepared) action(); }, "StudioViewModel");
    }

    private void OnBridgeStatusChanged(string status) =>
        RunOnUiThread(() => EngineStatus = status);

    // A ProfileChanged is a NEW CORE GENERATION — the initial handshake, or a supervisor
    // RESPAWN after the core died. `configure-multiviewer` is a one-shot sent only by
    // StartMediaCoreOnLaunchAsync, so a respawned core kept its `grid` default while this
    // shell still believed `pgmPvwTop`: the PROGRAM and PREVIEW bus cells vanished off the
    // top of the multiviewer and the wall degraded to a bare source grid. That also made
    // tile-click-to-preview and the preview layer editor LOOK broken — both still worked,
    // but there was no PVW cell left to show their result. The source roster survived
    // because set-multiview-layout rides the frequent spine sync; only the layout MODE was
    // lost. Reproduced end-to-end by killing corevideo-native.exe under a live shell
    // (2026-08-08). Re-arm through the EXISTING debounce, which already carries the
    // backpressure retry for the startup burst.
    private void OnBridgeProfileChanged(NativeMediaCoreProfile profile) =>
        RunOnUiThread(() =>
        {
            OnPropertyChanged(nameof(NativeCoreRuntimeStatus));
            OnPropertyChanged(nameof(NativeAudioRuntimeStatus));
            // A handshake profile means the core is back; the respawn path raises no healthy HealthChanged.
            ObserveGraphicsRailCoreReady();
            if (_bridge.Supervisor.HostedReadOnly) return;
            // FTB first: the new core is given back the operator's black before outputs resume (final review I5).
            ObserveProgramBlackoutCore(null);
            ScheduleMultiviewerConfigResend();
            ReannounceCaptureShmToNewCore();
            ArmGraphicsDesignResync();
        });

    // Second half of the same respawn class: register-capture-shm is announced ONLY
    // when CaptureDeviceSharedMemoryWriter creates a buffer (MappingChanged). A core
    // respawn does not touch the shell's mapping, so the registration was never
    // re-sent — the bridge went on writing capture frames at full rate into shared
    // memory the fresh core had no record of, and those cameras sat on the placeholder
    // tile forever. Core-side captures (screen/WGC) recovered on their own because the
    // new core re-enumerates them, which is why only SOME tiles stayed blank.
    private void ReannounceCaptureShmToNewCore() => _captureBridge.ReannounceMappings();

    private void OnCaptureBridgeReaderLost(string deviceId, long token) =>
        _ = _captureBridge.StopAsync(deviceId, BridgeCaptureStopReason.ReaderLost, token);

    private void OnBridgeHealthChanged(MediaCoreHealth health)
    {
        _remoteCoreHealth = health;
        RunOnUiThread(() => ApplyBridgeHealthChanged(health));
    }

    // #732: a core crash mid-show must not cost the rest of the show's recording or stream.
    private readonly OutputResumeAfterCoreRestart _recordingResume = new(requiresZoomRejoin: true);
    private readonly OutputResumeAfterCoreRestart _streamResume = new(requiresZoomRejoin: false);

    private void OnBridgeRecoveryCompleted(MediaCoreRecoveryOutcome outcome) =>
        RunOnUiThread(() =>
        {
            switch (_recordingResume.RecoveryCompleted(outcome))
            {
                case OutputResumeDecision.Resume:
                    _ = ResumeOutputAfterCoreRestartAsync(
                        "recording", "Record",
                        "Recording resumed in a new folder after the media core restarted. The earlier files are kept.",
                        () => RecordingRequested, () => CanSetRecording(true), () => _transportCoordinator.SetRecordingAsync(true));
                    break;
                case OutputResumeDecision.NotResumed:
                    var reason = OutputResumeAfterCoreRestart.DescribeRecordingNotResumed(outcome);
                    LaunchLog.Write($"recording: {reason}");
                    OutputStatus = reason;
                    OutputSessionStatus = reason;
                    break;
            }

            if (_streamResume.RecoveryCompleted(outcome) == OutputResumeDecision.Resume)
            {
                _ = ResumeOutputAfterCoreRestartAsync(
                    "stream", "Stream",
                    "Stream reconnected after the media core restarted.",
                    () => StreamingRequested, () => CanSetStreaming(true), () => _transportCoordinator.SetStreamingAsync(true));
            }
        });

    /// <summary>
    /// Starts the output again through the ordinary operator path (pre-flight, start proof,
    /// rollback, backpressure retry), so a resumed recording is exactly a recording and a
    /// reconnected stream is exactly a stream. A start can be refused until the shell has
    /// applied the recovered core's state, so it is retried briefly.
    /// </summary>
    private async Task ResumeOutputAfterCoreRestartAsync(
        string logName, string button, string resumedStatus,
        Func<bool> requested, Func<bool> canStart, Func<Task> start)
    {
        const int attempts = 20;
        var title = char.ToUpperInvariant(logName[0]) + logName[1..];
        void Report(string status) => RunOnUiThread(() =>
        {
            LaunchLog.Write($"{logName}: {status}");
            OutputStatus = status;
            OutputSessionStatus = status;
        });
        try
        {
            for (var attempt = 1; attempt <= attempts; attempt++)
            {
                if (await CaptureUiOwnedAsync(() => !requested() && canStart()).ConfigureAwait(false))
                {
                    LaunchLog.Write($"{logName}: starting again after the media core restarted");
                    await start().ConfigureAwait(false);
                    Report(await CaptureUiOwnedAsync(requested).ConfigureAwait(false)
                        ? resumedStatus
                        : $"{title} stopped when the media core restarted and could NOT be started again. Press {button}.");
                    return;
                }

                if (await CaptureUiOwnedAsync(requested).ConfigureAwait(false))
                {
                    return;  // the operator started it themselves
                }

                await Task.Delay(500).ConfigureAwait(false);
            }

            Report($"{title} stopped when the media core restarted and could NOT be started again: the app was not ready within 10 s. Press {button}.");
        }
        catch (Exception error)
        {
            LaunchLog.Write($"{logName}: start after media core restart failed: {error.Message}");
        }
    }

    private void ApplyBridgeHealthChanged(MediaCoreHealth health)
    {
        ObserveGraphicsRailHealth(health);
        if (health.Stopped || health.Recovering)
        {
            // A stopped or respawning core sends no more snapshots; its NDI senders are gone.
            ForgetNdiStatusSenders();
        }

        if (health.Stopped)
        {
            _recordingResume.CoreStoppedDeliberately();
            _streamResume.CoreStoppedDeliberately();
            StopMediaCoreSession("Media core stopped");
            RefreshSurfaceBindings();
        }
        else if (health.Recovering)
        {
            // #732: remember what was running BEFORE the interrupt clears the intents.
            var recordingWasOn = RecordingRequested || Recording;
            var streamWasOn = StreamingRequested || Streaming;
            _recordingResume.CoreCrashed(recordingWasOn);
            _streamResume.CoreCrashed(streamWasOn);
            if (recordingWasOn)
            {
                LaunchLog.Write($"recording: interrupted by a media core restart (restart {health.RestartCount}); " +
                                "the files written so far are kept, and recording resumes in a new folder once the core is back " +
                                "(and Zoom, if a meeting was live)");
            }
            if (streamWasOn)
            {
                LaunchLog.Write($"stream: interrupted by a media core restart (restart {health.RestartCount}); it reconnects once the core is back");
            }
            InterruptOutputSessions();
            EngineStatus = $"Media core recovering (restart {health.RestartCount})";
        }

        Settings.RefreshDiagnosticsReadout();
        OnPropertyChanged(nameof(NativeCoreRuntimeStatus));
        OnPropertyChanged(nameof(NativeAudioRuntimeStatus));
    }

    /// <summary>
    /// Supplies the configured stream and recording outputs for the support bundle.
    /// Endpoints and stream keys are redacted by <see cref="SupportBundleBuilder"/>.
    /// </summary>
    private IReadOnlyList<SupportBundleOutputDestination> BuildSupportBundleOutputDestinations()
    {
        var destinations = new List<SupportBundleOutputDestination>();
        var streamProfile = BuildStreamOutputProfile();
        var recordingProfile = BuildRequestedOutputProfile(
            "recording",
            RecordingRenderResolution,
            RecordingRenderFps,
            RecordingVideoCodec,
            NormalizeOutputTargetBitrateMbps(RecordingTargetBitrateMbps),
            NormalizeAudioBitrateKbps(RecordingAudioBitrateKbps));

        if (!string.IsNullOrWhiteSpace(StreamRtmpServerUrl) || !string.IsNullOrWhiteSpace(StreamRtmpStreamKey))
        {
            destinations.Add(new SupportBundleOutputDestination
            {
                Id = "rtmp",
                Name = "RTMP",
                Protocol = StreamRtmpProtocol,
                Enabled = !string.IsNullOrWhiteSpace(StreamRtmpServerUrl),
                Active = Streaming,
                Resolution = streamProfile.Resolution,
                Fps = streamProfile.Fps.ToString(CultureInfo.InvariantCulture),
                Codec = streamProfile.Codec,
                EncoderMode = NormalizeStreamEncoderMode(StreamEncoderMode),
                TargetBitrateMbps = streamProfile.TargetBitrateMbps,
                Endpoint = StreamRtmpServerUrl,
                StreamKey = StreamRtmpStreamKey
            });
        }

        if (StreamSrtEnabled || !string.IsNullOrWhiteSpace(StreamSrtHost))
        {
            destinations.Add(new SupportBundleOutputDestination
            {
                Id = "srt",
                Name = "SRT",
                Protocol = "srt",
                Enabled = StreamSrtEnabled,
                Active = Streaming && StreamSrtEnabled,
                Resolution = streamProfile.Resolution,
                Fps = streamProfile.Fps.ToString(CultureInfo.InvariantCulture),
                Codec = streamProfile.Codec,
                EncoderMode = NormalizeStreamEncoderMode(StreamEncoderMode),
                TargetBitrateMbps = streamProfile.TargetBitrateMbps,
                Endpoint = string.IsNullOrWhiteSpace(StreamSrtHost)
                    ? null
                    : $"srt://{StreamSrtHost}:{StreamSrtPort}",
                StreamKey = StreamSrtPassphrase
            });
        }

        if (NdiOutputEnabled)
        {
            destinations.Add(new SupportBundleOutputDestination
            {
                Id = "ndi",
                Name = "NDI",
                Protocol = "ndi",
                Enabled = NdiOutputEnabled,
                Active = NdiOutputEnabled && _ndiStatusSenders.Any(sender => sender.Destination == "ndi" && sender.Status == "live"),
                Resolution = streamProfile.Resolution,
                Fps = streamProfile.Fps.ToString(CultureInfo.InvariantCulture),
                Codec = streamProfile.Codec,
                EncoderMode = NormalizeStreamEncoderMode(StreamEncoderMode),
                TargetBitrateMbps = streamProfile.TargetBitrateMbps,
                Endpoint = StreamNdiProgramName,
                StreamKey = null
            });
        }

        if (Hls.Enabled || !string.IsNullOrWhiteSpace(Hls.PlaylistUrl))
        {
            destinations.Add(new SupportBundleOutputDestination
            {
                Id = "hls",
                Name = "HLS",
                Protocol = "hls",
                Enabled = Hls.Enabled,
                Active = Streaming && Hls.Enabled,
                Resolution = streamProfile.Resolution,
                Fps = streamProfile.Fps.ToString(CultureInfo.InvariantCulture),
                Codec = streamProfile.Codec,
                EncoderMode = NormalizeStreamEncoderMode(StreamEncoderMode),
                TargetBitrateMbps = streamProfile.TargetBitrateMbps,
                Endpoint = Hls.RedactedEndpoint
            });
        }

        destinations.Add(new SupportBundleOutputDestination
        {
            Id = "recording",
            Name = "Recording",
            Protocol = "file",
            Enabled = true,
            Active = Recording,
            Resolution = recordingProfile.Resolution,
            Fps = recordingProfile.Fps.ToString(CultureInfo.InvariantCulture),
            Codec = recordingProfile.Codec,
            TargetBitrateMbps = recordingProfile.TargetBitrateMbps,
            Format = NormalizeRecordingFormat(RecordingFormat),
            Quality = NormalizeRecordingQuality(RecordingQuality),
            Endpoint = RecordingTargetFolder,
            StreamKey = null
        });

        return destinations;
    }

    private readonly LatestUiDelivery<NativeMediaCoreStateSnapshot> _snapshotDelivery;
    private readonly CpuPreviewDemand _cpuPreviewDemand;
    private void OnSnapshotChanged(NativeMediaCoreStateSnapshot snapshot) => _snapshotDelivery.Offer(snapshot);

    private int _screenDiscoveryAttempts;
    private DateTime _screenDiscoveryLastAttempt = DateTime.MinValue;

    private void ApplySnapshotChanged(NativeMediaCoreStateSnapshot snapshot)
    {
        if (_shutdownPrepared) return;
        RefreshAudioObservationClock();
        _ndiStatusSenders = snapshot.OutputSenderSession.Senders;
        RefreshNdiOutputStatusLabel();
        // P0 present-stutter-fix-spec: time each sub-op; log the breakdown only when a
        // snapshot apply is slow enough to stall the present (>10ms on the UI thread).
        var verboseDiagnostics = DiagnosticLog.VerboseEnabled;
        var _swTotal = verboseDiagnostics ? System.Diagnostics.Stopwatch.StartNew() : null;
        var _swStep = verboseDiagnostics ? System.Diagnostics.Stopwatch.StartNew() : null;
        var _timings = verboseDiagnostics ? new System.Text.StringBuilder() : null;
        void Tm(string name)
        {
            if (!verboseDiagnostics) return;
            _timings!.Append(name).Append('=').Append(_swStep!.Elapsed.TotalMilliseconds.ToString("F1")).Append("ms ");
            _swStep.Restart();
        }
        void LogIfSlow(string exit)
        {
            if (!verboseDiagnostics) return;
            _swTotal!.Stop();
            if (_swTotal.Elapsed.TotalMilliseconds > 10)
            {
                LaunchLog.WriteVerbose($"perf: ApplySnapshot {_swTotal.Elapsed.TotalMilliseconds:F1}ms @{exit} :: {_timings}");
            }
        }

        // The compositor is always on, so surfaces always accept the latest program frame.
        _surfaces.OnMediaCoreSnapshot(snapshot);
        ApplyProgramBlackoutSnapshot(snapshot);
        ObserveProgramBlackoutCore(snapshot);
        ApplyRtmpIngestSnapshot(snapshot);
        ApplyBrowserSourceSnapshot(snapshot);
        ApplyProgramBufferSnapshot(snapshot);
        Tm("surfaces");

        // Screen sources come from the CORE enumeration; the startup device
        // refresh races core spawn (pipe not ready -> silent empty) and the
        // device WATCHER only fires on webcam plug events - so screens vanished
        // on fresh launches (owner-reported). RETRY on the snapshot heartbeat
        // until screens land (bounded; ~3s apart).
        if (_screenDiscoveryAttempts < 10 &&
            !CaptureDevices.Any(d => d.Id.StartsWith("screen:", StringComparison.Ordinal) || d.Id.StartsWith("window:", StringComparison.Ordinal)) &&
            (DateTime.UtcNow - _screenDiscoveryLastAttempt).TotalSeconds > 3)
        {
            _screenDiscoveryAttempts++;
            _screenDiscoveryLastAttempt = DateTime.UtcNow;
            _ = RefreshCaptureDevicesAsync();
        }

        // Always apply meeting/ZoomStatus/roster fields from the snapshot BEFORE any
        // early-return so meeting status keeps updating even when capture is unsubscribed.
        ApplyMeetingFieldsFromSnapshot(snapshot);
        Tm("meetingFields");
        _showInputsCoordinator.ApplyCaptureReadout(Settings.RawMediaActive);
        // A final core fact can arrive after the Zoom-off transition. Keep a
        // departed meeting's numeric participant settings out of the UI.
        if (ZoomOnline)
            GuestAvSync.ApplySnapshot(snapshot.ZoomGuestAvSyncRevision, snapshot.ZoomGuestAvSync);
        var programResolutionLabel = ResolveProgramResolutionLabel(snapshot);
        ProgramResolutionLabel = programResolutionLabel;
        ApplyRunningCanvasSnapshot(snapshot);
        Transport.ApplySnapshot(
            snapshot,
            snapshot.Recording?.Active == true,
            LiveProductionSync.IsStreamingLive(snapshot),
            programResolutionLabel,
            MasterLimiterEnabled);
        ObserveColdTake(snapshot);
        Tm("transport");
        Tm("outputReadouts");
        RefreshAudioParticipantRows();
        Tm("audioRows");
        HydrateAudioRoutingMatrixFromSnapshot(snapshot);
        ApplyAudioReturnOutputSnapshot(snapshot);
        ApplyZoomFeedSnapshot(snapshot);
        ApplyOperatorAlertsSnapshot(snapshot);
        ObservePerformanceSnapshot(snapshot);
        Tm("routingMatrix");
        RefreshVstPluginHostFromSnapshot(snapshot);
        Tm("vstHost");
        // C7b: the GR meter tracks the live per-snapshot value (cheap scalar
        // props — no collection churn).
        OnPropertyChanged(nameof(WorkspaceCompGrLevel));
        OnPropertyChanged(nameof(WorkspaceCompGrLabel));
        RefreshAudioReadoutBindings();
        Tm("audioReadouts");
        OnPropertyChanged(nameof(VirtualCameraStatusLabel));
        OnPropertyChanged(nameof(VirtualCameraFramerStatusLabel));
        OnPropertyChanged(nameof(NativeLowerThirdStatus));
        RefreshProgramLowerThirdKeyPosition();
        ReconcileLowerThirdPhaseSync(snapshot);
        OnPropertyChanged(nameof(NativeMediaPlaybackStatus));
        // Per-row scalar writes, gated on the live-id signature — never a MediaBinGroups rebuild.
        RefreshMediaBinPlaybackScalars(snapshot);
        RefreshMediaBinDecodeScalars(snapshot);  // #1670
        RefreshMediaAudioStripStatus(snapshot.MediaSources);
        MaybeLogAudioTelemetry(snapshot);
        Tm("audioTelemetry");
        Settings.RefreshDiagnosticsReadout(throttle: true);
        Tm("diagnostics");

        if (!ZoomCaptureSubscribed)
        {
            // Output sessions are independent of Zoom capture. Keep observed state and
            // terminal-failure disarming current even when only local inputs are used.
            ApplyOutputLifecyclePatch(LiveProductionSync.MapSnapshotToStudioPatch(snapshot, BuildLiveProductionContext()));
            // P4 final review I1: graphics are observed on every snapshot, Zoom capture or not. With Engine off (local cameras or NDI only)
            // the strip, ON AIR / armed, Companion and OSC tally, the Tile names sync and its retry, tied-row arming and the migrations
            // would otherwise advance only when an operator graphics action ran. (With capture on, the tail below observes them after the
            // roster patch, so Tile names reads this snapshot's people.)
            ObserveGraphicsState(snapshot.Graphics);
            LogIfSlow("notSubscribed");
            return;
        }

        var liveProductionContext = BuildLiveProductionContext();
        var autoStopStatus = LiveProductionSync.ResolveBreakoutRoomAutoStopStatus(
            snapshot,
            liveProductionContext.CurrentBreakoutRoomId);
        if (autoStopStatus is not null)
        {
            LogIfSlow("breakoutStop");
            StopEngineForBreakoutRoomChange(autoStopStatus);
            return;
        }

        var patch = LiveProductionSync.MapSnapshotToStudioPatch(snapshot, liveProductionContext);
        Tm("mapPatch");
        NoteParticipantApply("snapshot-changed:patch", snapshot);
        ApplyLiveProductionPatch(patch);
        Tm("applyPatch");
        ApplyGraphicsAndCaptionStateFromSnapshot(snapshot);
        Tm("graphicsCaptions");
        LogIfSlow("full");
    }

    private LiveProductionSync.LiveProductionSyncContext BuildLiveProductionContext() =>
        new()
        {
            ActiveSceneId = ActiveSceneId,
            ActiveSceneLayout = ProgramScene.Layout,
            CurrentBreakoutRoomId = _currentRoomId,
            RecordingRequested = RecordingRequested,
            StreamingRequested = StreamingRequested,
            Participants = RoomVideoParticipants
                .Select(participant => new LiveProductionSync.LiveProductionParticipantContext
                {
                    Id = participant.Id,
                    Name = participant.Name,
                    Title = participant.Title,
                    RoleLabel = participant.RoleLabel,
                    BreakoutRoomName = participant.BreakoutRoomName,
                    IsActiveSpeaker = participant.IsActiveSpeaker,
                    IsScreenSharing = participant.IsScreenSharing,
                    IsMe = participant.IsMe
                })
                .ToList()
        };

    // Unsubscribes the raw Zoom capture spine while leaving the media core / compositor
    // running. The program/preview surfaces fall back to a "capture paused / slate" state
    // (driven by the always-on compositor) rather than "waiting for compositor output".
    // ALSO tells the engine to stop raw media: dropping the spine sync only stops OUR
    // payloads — without zoom-stop-capture the engine kept StartRawRecording live, so
    // Zoom's participant-facing recording indicator stayed up and frames kept flowing
    // after the Capture button went red (rig-observed).
    private void UnsubscribeZoomCapture(string status)
    {
        _bridge.ConfigureZoomSpineSync(null);
        _tilesAudioLatch.Clear();  // #478 N5: Engine off ends the latch's meeting session
        _stickyAudioParticipantIds = [];
        _zoomAudioSourceIds = new HashSet<string>(StringComparer.Ordinal);
        _surfaces.SetZoomCaptureSubscribed(false);
        ZoomCaptureSubscribed = false;
        EngineStatus = status;
        CommandStatus = status;
        if (_bridge.Running && Settings.IsInMeeting)
        {
            EngineStatus = "Stopping engine…";
            _ = StopEngineRawMediaAsync(status);
        }
        if (Settings.IsInMeeting && _bridge.LastSnapshot is { } snapshot)
        {
            ApplyMeetingFieldsFromSnapshot(snapshot);
        }
        else
        {
            ClearLiveProductionState();
        }

        Settings.RefreshSdkReadiness();
        RefreshSurfaceBindings();
        RefreshTransportState();
        ToggleEngineCommand.NotifyCanExecuteChanged();
        ToggleRecordingCommand.NotifyCanExecuteChanged();
    }

    // Capture-off engine stop, off the UI thread (the zoom-stop-capture round-trip is
    // pipe I/O — never block a [RelayCommand]). The core enqueues stop_media for the
    // engine's sender thread and answers immediately; the engine's command loop then
    // runs stop_raw_media (StopRawRecording — clears the participant-facing recording
    // indicator — + unsubscribe_all). We poll the engine-reported rawMediaActive for a
    // few seconds so the status line reflects TRUTH, not hope. All bound-property
    // updates marshal back through the dispatcher (0xc000027b rules).
    private async Task StopEngineRawMediaAsync(string fallbackStatus)
    {
        try
        {
            var snapshot = await _bridge.StopZoomCaptureAsync().ConfigureAwait(false);
            var stopped = snapshot.RawMediaActive != true;
            for (var attempt = 0; !stopped && attempt < 12; attempt++)
            {
                await Task.Delay(250).ConfigureAwait(false);
                if (!_bridge.Running)
                {
                    return; // core went away (leave/shutdown) — nothing left to confirm
                }

                var poll = await _bridge.GetZoomSnapshotAsync().ConfigureAwait(false);
                stopped = poll.RawMediaActive != true;
            }

            var message = stopped
                ? "Capture stopped — Zoom recording indicator cleared"
                : "Capture stop sent — Zoom has not confirmed raw media stopped";
            UiDispatch.Run(_dispatcher, () =>
            {
                if (ZoomCaptureSubscribed || !Settings.IsInMeeting)
                {
                    return; // re-enabled or left the meeting while we confirmed
                }

                EngineStatus = message;
                CommandStatus = message;
            }, "zoom-stop-capture.confirm");
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"zoom-stop-capture: failed {ex.GetType().Name}: {ex.Message}");
            UiDispatch.Run(_dispatcher, () =>
            {
                if (ZoomCaptureSubscribed || !_bridge.Running)
                {
                    // Re-enabled meanwhile, or the whole core is going down
                    // (leave/app exit) — the failure is expected teardown noise.
                    return;
                }

                EngineStatus = $"{fallbackStatus} — engine stop failed: {ex.Message}";
            }, "zoom-stop-capture.failure");
        }
    }

    private void StopMediaCoreSession(string status)
    {
        UnsubscribeZoomCapture(status);
        Recording = false;
        Streaming = false;
        RecordingRequested = false;
        StreamingRequested = false;
        _bridge.Stop();
        EngineStatus = status;
        Settings.RefreshSdkReadiness();
        RefreshTransportState();
    }

    private void StopEngineForBreakoutRoomChange(string status) => UnsubscribeZoomCapture(status);

    private void ApplyLiveProductionPatch(LiveProductionSync.StudioLiveProductionPatch patch)
    {
        if (_shutdownPrepared) return;
        // This sets x:Bound VM properties (OutputStatus, Recording, ZoomStatus, ...).
        // Callers reach here from SyncActiveSceneAsync's `await ....ConfigureAwait(false)`
        // continuation, i.e. a thread-pool thread — setting a bound property off the UI
        // thread fail-fasts WinUI (RPC_E_WRONG_THREAD -> 0xc000027b). Marshal to the UI
        // thread; this was the recurring ~30-60s crash.
        if (!_dispatcher.HasThreadAccess)
        {
            UiDispatch.Run(_dispatcher, () => ApplyLiveProductionPatch(patch), "ApplyLiveProductionPatch");
            return;
        }

        // Suppress production-sync re-triggers while applying this sync's own response (see
        // TrySyncMediaCoreAsync) so the roster/multiview rebuilds below can't start a sync loop.
        _applyingProductionPatch = true;
        try
        {
        ObserveShareHold();
        ApplyCaptionAndLowerThirdPatch(patch);

        ApplyOutputLifecyclePatch(patch);

        if (patch.ZoomStatus is { Length: > 0 } zoomStatus)
        {
            ZoomStatus = zoomStatus;
        }

        if (patch.BreakoutRoomChangeHint is { Length: > 0 } breakoutHint)
        {
            CommandStatus = breakoutHint;
        }

        if (patch.MeetingStateLabel is { Length: > 0 } meetingStateLabel)
        {
            Settings.ApplyMeetingStateLabel(
                meetingStateLabel,
                patch.Participants?.Count ?? LiveParticipantCountFromPatch(patch));
        }

        if (patch.Participants is { Count: > 0 } participants)
        {
            ApplyLiveParticipants(participants);
        }
        else if (patch.Participants is { Count: 0 } && !Settings.IsInMeeting)
        {
            ClearLiveProductionParticipants();
        }
        }
        finally
        {
            _applyingProductionPatch = false;
        }
    }

    private static int LiveParticipantCountFromPatch(LiveProductionSync.StudioLiveProductionPatch patch) =>
        patch.Participants?.Count ?? 0;

    private string _liveStructureSignature = "";

    // #725: a participant leaving the shell's roster logs once, naming the apply path that
    // delivered the shorter list and the roster epoch it read next to the bridge's. That pair is
    // what found the cause: a sync response on the respawned core's epoch alternating with a
    // bridge snapshot still on the dead core's. A real leave shows the same epoch on both.
    private string _participantApplyOrigin = "unknown";
    private NativeMediaCoreStateSnapshot? _participantApplySnapshot;

    private void NoteParticipantApply(string origin, NativeMediaCoreStateSnapshot? snapshot)
    {
        _participantApplyOrigin = origin;
        _participantApplySnapshot = snapshot;
    }

    private void LogRosterDrops(IReadOnlyList<Participant> mapped, IReadOnlyList<Participant> roomParticipants)
    {
        var previous = RoomParticipantsForInputs;
        if (previous.Count == 0)
        {
            return;
        }

        var present = roomParticipants.Select(participant => participant.Id).ToHashSet(StringComparer.Ordinal);
        var snapshot = _participantApplySnapshot;
        var bridge = _bridge.LastSnapshot;
        foreach (var gone in previous.Where(participant => !present.Contains(participant.Id)))
        {
            var inMapped = mapped.FirstOrDefault(participant => participant.Id == gone.Id);
            LaunchLog.Write(
                $"roster-drop: pid={gone.Id} origin={_participantApplyOrigin} prevN={previous.Count} newN={roomParticipants.Count} " +
                $"mappedN={mapped.Count} mappedRoom={(inMapped is null ? "absent" : $"'{inMapped.BreakoutRoomId}'")} currentRoom='{_currentRoomId}' " +
                $"snap(epoch={snapshot?.RosterEpoch ?? "null"} rev={snapshot?.RosterRevision ?? -1} n={snapshot?.Participants.Count ?? -1} state={snapshot?.MeetingState ?? "null"}) " +
                $"bridge(epoch={bridge?.RosterEpoch ?? "null"} rev={bridge?.RosterRevision ?? -1} n={bridge?.Participants.Count ?? -1} same={ReferenceEquals(bridge, snapshot)})");
        }
    }

    private void ApplyLiveParticipants(IReadOnlyList<LiveProductionSync.LiveProductionParticipantContext> participants)
    {
        var mapped = ParticipantMapper.ToParticipants(participants);

        // Telemetry must advance even when the structural gate below skips the
        // expensive bound-list rebuild. Audio mixing and its Zoom mute indicator
        // read these room snapshots, including guests whose cameras are off.
        var roomParticipants = ParticipantMapper.ParticipantsInRoom(mapped, _currentRoomId);
        LogRosterDrops(mapped, roomParticipants);
        var muteChanged = ParticipantMapper.HasMuteChanges(RoomParticipantsForInputs, roomParticipants);
        RoomParticipantsForInputs = roomParticipants;
        RoomVideoParticipants = ParticipantMapper.VideoParticipantsInRoom(mapped, _currentRoomId);
        // #1425: a Zoom rename is not structural (the gate below ignores names), so the name book observes every apply.
        ObserveMukanaNameInputs();
        if (muteChanged)
        {
            RefreshAudioParticipantRows();
        }

        // An already queued structural rebuild must not restore an older mute
        // state after a newer, non-structural snapshot arrives.
        if (_pendingStructuralParticipants is not null)
        {
            _pendingStructuralParticipants = mapped;
        }

        // Only touch the structural UI (the room participant lists, multiview tiles,
        // Sources pickers) when the participant/device SET actually changes. The core
        // pushes a snapshot ~4x/second; reassigning RoomVideoParticipants to a NEW list
        // and firing its bindings EVERY snapshot re-realizes the bound item templates on
        // the UI thread (~5ms measured) and stalls the present -> operator-visible stutter
        // (present-stutter-fix-spec P1). Live video/audio/tally update via their own
        // binding paths, including the telemetry refresh above. The signature captures video/screen-share + the
        // device set, so a genuine change (join/leave/health/screen-share) still refreshes.
        // Signature must flip ONLY on genuinely structural changes: which participants
        // are present, whether each is video-OFF (VideoOff is filtered out of the video
        // list -> structural) or screen-sharing, and the device set. NOT on active-speaker
        // reordering (order-independent -> sort) and NOT on transient health flicker
        // (LowResolution/Recovering come and go every snapshot but do not add/remove a
        // tile). Including the raw enum + list order was rebuilding the whole roster/tile
        // UI ~4x/second under load = the operator stutter (present-stutter-fix-spec P1).
        var structureSignature =
            string.Join("|", mapped
                .Select(p => $"{p.Id}:{(p.Health == FeedHealth.VideoOff ? "off" : "on")}:{p.IsScreenSharing}")
                .OrderBy(static x => x, StringComparer.Ordinal)) +
            "#" + string.Join(",", CaptureDevices.Select(d => d.Id).OrderBy(static x => x, StringComparer.Ordinal));
        if (structureSignature == _liveStructureSignature)
        {
            return;  // set unchanged -> skip the churn (the common case, 4x/second)
        }
        _liveStructureSignature = structureSignature;

        // COALESCE. The rebuild below is ten synchronous operations on the UI thread,
        // two of which REPLACE a bound collection. Measured on the owner's 2026-09-12
        // session it cost up to 202 ms -- twelve consecutive dropped frames -- and it
        // ran 93 times in twelve minutes. It is triggered by the signature above, which
        // includes every participant's video-on/off state, so ONE burst of subscription
        // churn (a guest cued, a slot written, a resubscribe) can flip it several times
        // in a few hundred milliseconds and pay the full cost for each flip.
        //
        // Leading-edge + single trailing timer, the SAME shape as the surface-binding
        // throttle above (which exists for the same reason and is proven): the first
        // change still applies immediately, so a join/leave is not made laggy, and a
        // flurry collapses to one extra rebuild carrying the latest state.
        _pendingStructuralParticipants = mapped;
        var nowMs = Environment.TickCount64;
        var sinceRebuild = nowMs - _lastStructuralRebuildMs;
        if (sinceRebuild >= StructuralRebuildMinIntervalMs)
        {
            RunStructuralParticipantRebuild();
            return;
        }

        if (_structuralRebuildScheduled)
        {
            return;  // a trailing rebuild is already armed; it will carry the latest set
        }

        _structuralRebuildScheduled = true;
        if (_structuralRebuildTimer is null)
        {
            _structuralRebuildTimer = _dispatcher.CreateTimer();
            _structuralRebuildTimer.IsRepeating = false;
            // Guarded: a throwing DispatcherQueueTimer callback fail-fasts the process
            // with no managed log (UiDispatch.cs, the 2026-08-09 crash class).
            _structuralRebuildTimer.Tick += (_, _) => UiDispatch.Run(
                _dispatcher,
                () =>
                {
                    _structuralRebuildScheduled = false;
                    RunStructuralParticipantRebuild();
                },
                "StructuralParticipantRebuild");
        }

        _structuralRebuildTimer.Interval =
            TimeSpan.FromMilliseconds(StructuralRebuildMinIntervalMs - sinceRebuild);
        _structuralRebuildTimer.Start();
    }

    private IReadOnlyList<Participant>? _pendingStructuralParticipants;
    private long _lastStructuralRebuildMs;
    private bool _structuralRebuildScheduled;
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _structuralRebuildTimer;
    // 150 ms: below an operator's perception of a roster change, and wide enough to
    // swallow a resubscribe burst. Deliberately NOT longer - this path owns what the
    // Sources pickers and the multiview wall show.
    private const long StructuralRebuildMinIntervalMs = 150;

    /// <summary>
    /// The structural half of <see cref="ApplyLiveParticipants"/>, always run against the
    /// LATEST mapped set rather than the one that happened to trip the signature.
    /// </summary>
    private void RunStructuralParticipantRebuild()
    {
        var mapped = _pendingStructuralParticipants;
        if (mapped is null)
        {
            return;
        }

        _pendingStructuralParticipants = null;
        _lastStructuralRebuildMs = Environment.TickCount64;

        // THE NEXT SPIKE MUST NAME ITS OWN SUB-STEP. This rebuild was measured at up to
        // 202 ms on the owner's machine and only ~43 ms here, and the obvious suspect was
        // WRONG: 207 engine participant payloads across that window carry ZERO video-on/off,
        // screen-share or roster-id transitions, so the signature was not flipping for the
        // reason the code comment assumes. Rather than guess which of these ten operations
        // is expensive, each one reports itself the moment the rebuild is slow -- the same
        // "make it name itself" move as the FFmpeg stderr tail and the media-decoder branch
        // logging. Cost when fast: one Stopwatch and ten Elapsed reads, and NO log line.
        var _sr = System.Diagnostics.Stopwatch.StartNew();
        var _srTotal = System.Diagnostics.Stopwatch.StartNew();
        var _srb = new System.Text.StringBuilder();
        void SrT(string n)
        {
            _srb.Append(n).Append('=').Append(_sr.Elapsed.TotalMilliseconds.ToString("F1")).Append("ms ");
            _sr.Restart();
        }

        RoomVideoParticipants = ParticipantMapper.VideoParticipantsInRoom(mapped, _currentRoomId);
        RoomParticipantsForInputs = ParticipantMapper.ParticipantsInRoom(mapped, _currentRoomId);
        CurrentRoomLabel = _currentRoomName;
        OnPropertyChanged(nameof(RoomVideoParticipants));
        SrT("roomLists");
        NotifyDynamicGalleryPropertiesChanged();
        OnPropertyChanged(nameof(CurrentRoomHeader));
        SrT("gallery");
        RefreshAudioParticipantRows();
        SrT("audioRows");
        MultiviewTiles = _surfaces.BuildMultiviewTiles(RoomVideoParticipants);
        SrT("multiviewTiles");
        RefreshParticipantListItems();
        SrT("participantList");
        RefreshShowInputEditors();
        SrT("showInputEditors");
        RefreshMultiviewGridTiles();
        SrT("multiviewGrid");
        OnPropertyChanged(nameof(CamerasOnCount));
        OnPropertyChanged(nameof(ScreenShareLabel));
        RefreshShareCue();
        SchedulePreviewRoutingRefresh();
        SrT("previewRouting");
        RefreshProductionReadouts();
        SrT("productionReadouts");

        // 16.7 ms is one frame. A rebuild past that dropped one, so it is worth a line;
        // anything under it is normal and stays silent (this is NOT gated on verbose
        // diagnostics - the owner's stutter was investigated from a log that only had
        // these numbers because verbose happened to be on).
        if (_srTotal.Elapsed.TotalMilliseconds > 16.7)
        {
            LaunchLog.Write(
                $"perf: structural participant rebuild {_srTotal.Elapsed.TotalMilliseconds:F1}ms " +
                $"participants={mapped.Count} :: {_srb}");
        }
    }

    private void ApplyMeetingFieldsFromSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var verboseDiagnostics = DiagnosticLog.VerboseEnabled;
        var patch = LiveProductionSync.MapSnapshotToStudioPatch(snapshot, BuildLiveProductionContext());
        var meetingState = patch.MeetingStateLabel;
        if (string.IsNullOrWhiteSpace(meetingState))
        {
            return;
        }

        if (meetingState.Equals("in_meeting", StringComparison.OrdinalIgnoreCase))
        {
            var _mf = verboseDiagnostics ? System.Diagnostics.Stopwatch.StartNew() : null;
            var _mfTotal = verboseDiagnostics ? System.Diagnostics.Stopwatch.StartNew() : null;
            var _mfb = verboseDiagnostics ? new System.Text.StringBuilder() : null;
            void MfT(string n)
            {
                if (!verboseDiagnostics) return;
                _mfb!.Append(n).Append('=').Append(_mf!.Elapsed.TotalMilliseconds.ToString("F1")).Append("ms ");
                _mf.Restart();
            }
            ZoomStatus = "Zoom Live";
            // WAITING STATES MUST BE LOUD. Zoom hands over raw video only after
            // the host grants recording permission; until then every tile is
            // black with no error anywhere — indistinguishable from broken
            // ("No video from zoom", live meeting 2026-08-09: 37 dark seconds).
            // Tell the operator exactly what is being waited on, and clear it
            // the moment raw media goes live. Scalar prop, changes at state
            // transitions only — no snapshot-rate churn (0xc000027b rules).
            var rawMediaActive = snapshot.RawMediaActive;
            if (ZoomCaptureSubscribed && rawMediaActive != true)
            {
                if (!_awaitingRecordingPrivilege)
                {
                    _awaitingRecordingPrivilege = true;
                    EngineStatus = "Engine waiting for Zoom media access — ask the host to approve the request.";
                }
            }
            else if (_awaitingRecordingPrivilege && rawMediaActive == true)
            {
                _awaitingRecordingPrivilege = false;
                EngineStatus = "Engine on — Zoom media live.";
            }
            CurrentRoomLabel = _currentRoomName;
            ApplyCaptionAndLowerThirdPatch(patch);
            MfT("captionLT");
            ApplyCaptionTranscriptFromSnapshot(snapshot);
            MfT("transcript");
            var participants = LiveProductionSync.MapSnapshotParticipants(snapshot);
            MfT("mapParticipants");
            Settings.ApplyMeetingStateLabel(meetingState, participants?.Count ?? snapshot.Participants.Count, snapshot.RawMediaActive);
            if (participants is { } && (participants.Count > 0 || snapshot.RosterRevision > 0))
            {
                NoteParticipantApply("meeting-fields", snapshot);
                ApplyLiveParticipants(participants);
                MfT("applyParticipants");
                SyncShowInputsFromMeeting(participants);
                MfT("syncShowInputs");
            }
            if (verboseDiagnostics && _mfTotal!.Elapsed.TotalMilliseconds > 5)
            {
                LaunchLog.WriteVerbose($"perf: meetingFields {_mfTotal.Elapsed.TotalMilliseconds:F1}ms :: {_mfb}");
            }
            return;
        }

        if (meetingState is "idle" or "leaving" or ZoomMeetingAdmission.WaitingRoom)
        {
            ZoomStatus = meetingState == ZoomMeetingAdmission.WaitingRoom ? "Zoom waiting room" : "Zoom Offline";
            Settings.ApplyMeetingStateLabel(meetingState, 0);
            ClearLiveProductionParticipants();
        }
    }

    private void ClearLiveProductionParticipants()
    {
        RoomVideoParticipants = [];
        RoomParticipantsForInputs = [];
        ObserveMukanaNameInputs();
        ResetMixerMeetingSession();
        CurrentRoomLabel = "No meeting";
        MultiviewTiles = [];
        OnPropertyChanged(nameof(RoomVideoParticipants));
        OnPropertyChanged(nameof(CurrentRoomHeader));
        RefreshParticipantListItems();
        RefreshAudioParticipantRows();
        RefreshShowInputEditors();
        RefreshMultiviewGridTiles();
        OnPropertyChanged(nameof(CamerasOnCount));
        OnPropertyChanged(nameof(ScreenShareLabel));
        RefreshShareCue();
        SchedulePreviewRoutingRefresh();
        RefreshProductionReadouts();
    }

    private void ClearLiveProductionState()
    {
        ClearLiveProductionParticipants();
        // CaptionText/CaptionSpeaker are NOT cleared here: an empty CaptionText makes the sync send an explicit caption clear,
        // and only an operator Hide / Clear all may take a Caption row off Program (not leaving the meeting or Engine off).
        LowerThirdName = string.Empty;
        LowerThirdTitle = string.Empty;
        LowerThirdOrg = string.Empty;
        _lowerThirdKeyTransitionCts?.Cancel();
        _lowerThirdTargetSourceId = string.Empty;
        LowerThirdPhaseSyncPending = false;
        ProgramLowerThirdKey = LowerThirdKeyState.Hidden(Overlays.LowerThirdPosition);
        _captionTranscriptPatches.Clear();
        CaptionTranscript = [];
        OnPropertyChanged(nameof(CaptionTranscript));
        OnPropertyChanged(nameof(HasCaptionTranscript));
        OutputStatus = "Outputs idle";
        OutputSessionStatus = "Outputs idle";
        ZoomStatus = "Zoom Offline";
        RefreshTransportState();
    }

    private void InitializeGraphicsCatalog()
    {
        Graphics.Clear();
        foreach (var graphic in ProductionCatalog.DefaultGraphics)
        {
            Graphics.Add(new GraphicOverlay
            {
                Id = graphic.Id,
                Name = graphic.Name,
                Kind = graphic.Kind,
                Position = graphic.Position,
                Accent = graphic.Accent,
                Enabled = graphic.Enabled
            });
        }
    }

    private void ApplyCaptionAndLowerThirdPatch(LiveProductionSync.StudioLiveProductionPatch patch)
    {
        // P1 final review C1: the core's caption cue is NOT copied back into CaptionText. The shell is the caption's only
        // writer, so the read-back could only resurrect text a Caption row Hide cleared (and the next sync re-pushed it).

        if (patch.LowerThirdName is { Length: > 0 } lowerThirdName)
        {
            LowerThirdName = lowerThirdName;
        }

        if (patch.LowerThirdTitle is { Length: > 0 } lowerThirdTitle)
        {
            LowerThirdTitle = lowerThirdTitle;
        }

        if (patch.LowerThirdOrg is { Length: > 0 } lowerThirdOrg)
        {
            LowerThirdOrg = lowerThirdOrg;
        }
    }

    private void ApplyGraphicsAndCaptionStateFromSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        ObserveGraphicsState(snapshot.Graphics);
        // A graphic's Enabled flag is the OPERATOR's desired state. It is never written
        // from a snapshot (#757): the old write-back read the active overlays from a
        // render-plan layer list a real core does not publish, so any overlay on air
        // switched every graphic off again within a snapshot or two.
        ApplyProductionReadoutsFromSnapshot(snapshot);
        ApplyCaptionTranscriptFromSnapshot(snapshot);
    }

    private void ApplyProductionReadoutsFromSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var colorGradePatch = ProductionReadoutSync.ResolveColorGradePatch(snapshot, ZoomCaptureSubscribed);
        if (colorGradePatch is not null)
        {
            ColorGrade = new ColorGrade
            {
                Lut = colorGradePatch.Lut,
                Exposure = colorGradePatch.Exposure,
                Contrast = colorGradePatch.Contrast,
                Saturation = colorGradePatch.Saturation,
                Temperature = colorGradePatch.Temperature
            };
        }

        var brandKitPatch = ProductionReadoutSync.ResolveBrandKitPatch(snapshot, ZoomCaptureSubscribed);
        if (brandKitPatch is not null)
        {
            BrandKit = new BrandKit
            {
                Name = brandKitPatch.Name,
                LogoAssetId = BrandKit.LogoAssetId,
                LogoAssetName = BrandKit.LogoAssetName,
                LogoAssetPath = BrandKit.LogoAssetPath,
                BrandColor = brandKitPatch.BrandColor,
                AccentColor = brandKitPatch.AccentColor,
                BackgroundColor = brandKitPatch.BackgroundColor,
                FontFamily = brandKitPatch.FontFamily,
                LowerThirdAppearance = BrandKit.LowerThirdAppearance,
                DefaultOverlayBehavior = BrandKit.DefaultOverlayBehavior
            };
            Overlays.NotifyBrandKitChanged();
        }
    }

    private void ApplyCaptionTranscriptFromSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var speakerRoles = RoomVideoParticipants.ToDictionary(
            participant => participant.Name,
            participant => participant.RoleLabel,
            StringComparer.Ordinal);
        var nextTranscript = GraphicsOverlaySync.AppendCaptionTranscriptFromSnapshot(
            snapshot,
            _captionTranscriptPatches,
            speakerRoles);
        if (nextTranscript.Count == _captionTranscriptPatches.Count)
        {
            return;
        }

        _captionTranscriptPatches.Clear();
        _captionTranscriptPatches.AddRange(nextTranscript);
        CaptionTranscript = _captionTranscriptPatches
            .Select(entry => new CaptionTranscriptEntry
            {
                Id = entry.Id,
                SpeakerName = entry.SpeakerName,
                Role = entry.Role,
                Text = entry.Text
            })
            .ToList();
        OnPropertyChanged(nameof(CaptionTranscript));
        OnPropertyChanged(nameof(HasCaptionTranscript));
    }

    // SyncShowInputsFromMeeting + ReapplyShowInputAutoAssign (roster→slot auto-assign) moved to
    // ShowInputsCoordinator (PR3 strangler); same-named private forwarders in
    // StudioViewModel.ShowInputs.cs keep the meeting-sync + auto-assign-toggle call sites unchanged.

    private void RefreshParticipantListItems()
    {
        ParticipantListItems = RoomVideoParticipants
            .Select(participant => StudioHighlightBrushes.ForParticipant(
                participant,
                SelectedParticipantId,
                SelectParticipantCommand))
            .ToList();
        OnPropertyChanged(nameof(ParticipantListItems));
    }

    private void RefreshAudioParticipantRows()
    {
        RefreshAudioMixChannels();
        var participantsById = RoomParticipantsForInputs
            .Where(participant => !string.IsNullOrWhiteSpace(participant.Id))
            .GroupBy(participant => participant.Id, StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.Last(), StringComparer.Ordinal);
        var rows = _audioMixChannels
            .Where(channel => channel is not null)  // same null-planter guard as RefreshAudioMixChannels
            .OrderBy(channel => ResolveAudioRowSortKey(channel.ParticipantId, participantsById))
            .Select(mix =>
            {
                participantsById.TryGetValue(mix.ParticipantId, out var participant);
                participant ??= new Participant
                {
                    Id = mix.ParticipantId,
                    Name = ResolveAudioSourceDisplayName(mix.ParticipantId),
                    Role = ParticipantRole.Guest,
                    BreakoutRoomName = "Native PCM",
                    Health = mix.OutputLevel > 0 ? FeedHealth.Live : FeedHealth.Recovering,
                    IsMuted = mix.Muted || mix.SourceMuted
                };

                return new AudioParticipantRow
                {
                    Id = participant.Id,
                    Name = participant.Name,
                    Subtitle = $"{participant.RoleLabel} · {participant.BreakoutRoomName} · {participant.HealthLabel}",
                    OutputLevel = Math.Clamp(mix.OutputLevel, 0, 100),
                    MeterLevel = AudioMeterScale.ResolveChannelMeterLevel(
                        mix.TruePeakDb, mix.InputTruePeakDb, mix.Muted || mix.SourceMuted),
                    MeterShowsInputWhileMuted = mix.Muted || mix.SourceMuted,
                    ManualGainDb = NormalizeMixerGain(mix.ManualGainDb),
                    Pan = NormalizeMixerPan(mix.Pan),
                    Lufs = NormalizeMeterDb(mix.Lufs),
                    TruePeakDb = NormalizeMeterDb(mix.TruePeakDb),
                    Muted = mix.Muted,
                    SourceMuted = mix.SourceMuted,
                    EffectiveMuted = mix.Muted || mix.SourceMuted,
                    IsSolo = mix.Solo,
                    GainLabel = $"{(NormalizeMixerGain(mix.ManualGainDb) > 0 ? "+" : "")}{NormalizeMixerGain(mix.ManualGainDb):0.0} dB",
                    PanLabel = Math.Abs(NormalizeMixerPan(mix.Pan)) < 0.01
                        ? "C"
                        : NormalizeMixerPan(mix.Pan) < 0
                            ? $"L {Math.Abs(NormalizeMixerPan(mix.Pan)):0.00}"
                            : $"R {NormalizeMixerPan(mix.Pan):0.00}",
                    LufsLabel = FormatMixerLufsLabel(mix.Lufs),
                    TruePeakLabel = $"{NormalizeMeterDb(mix.TruePeakDb):0.0} dBTP",
                    BusLabel = ResolvePrimaryAudioBusLabel(mix.ParticipantId),
                    InsertLabel = mix.PluginInserts.Count == 0
                        ? "No inserts"
                        : string.Join(" + ", mix.PluginInserts),
                    MuteButtonLabel = mix.Muted ? "Unmute" : "Mute",
                    MuteStateLabel = mix.Muted ? "Muted in mix" : mix.SourceMuted ? "Source muted" : "Live",
                    IsSelected = mix.ParticipantId == SelectedParticipantId
                };
            })
            .ToList();
        if (AudioParticipantRows.Count == rows.Count &&
            AudioParticipantRows.Select(row => row.Id).SequenceEqual(rows.Select(row => row.Id), StringComparer.Ordinal))
        {
            for (var index = 0; index < rows.Count; index++)
            {
                UpdateAudioParticipantRow(AudioParticipantRows[index], rows[index]);
            }
        }
        else
        {
            AudioParticipantRows.Clear();
            foreach (var row in rows)
            {
                AudioParticipantRows.Add(row);
            }
        }

        OnPropertyChanged(nameof(AudioMixerEmptyStateVisibility));
        OnPropertyChanged(nameof(AudioMixerRowsVisibility));
        RefreshAudioProcessingTargets();
    }

    private void RefreshAudioParticipantRow(string participantId)
    {
        var mix = _audioMixChannels.FirstOrDefault(channel =>
            string.Equals(channel.ParticipantId, participantId, StringComparison.Ordinal));
        var target = AudioParticipantRows.FirstOrDefault(row =>
            string.Equals(row.Id, participantId, StringComparison.Ordinal));
        if (mix is null || target is null)
        {
            return;
        }

        var participant = RoomVideoParticipants.FirstOrDefault(item =>
            string.Equals(item.Id, mix.ParticipantId, StringComparison.Ordinal)) ?? new Participant
            {
                Id = mix.ParticipantId,
                Name = ResolveAudioSourceDisplayName(mix.ParticipantId),
                Role = ParticipantRole.Guest,
                BreakoutRoomName = "Native PCM",
                Health = mix.OutputLevel > 0 ? FeedHealth.Live : FeedHealth.Recovering,
                IsMuted = mix.Muted || mix.SourceMuted
            };
        var gain = NormalizeMixerGain(mix.ManualGainDb);
        var pan = NormalizeMixerPan(mix.Pan);
        var lufs = NormalizeMeterDb(mix.Lufs);
        var truePeak = NormalizeMeterDb(mix.TruePeakDb);

        UpdateAudioParticipantRow(target, new AudioParticipantRow
        {
            Id = participant.Id,
            Name = participant.Name,
            Subtitle = $"{participant.RoleLabel} · {participant.BreakoutRoomName} · {participant.HealthLabel}",
            OutputLevel = Math.Clamp(mix.OutputLevel, 0, 100),
            MeterLevel = AudioMeterScale.ResolveChannelMeterLevel(
                truePeak, NormalizeMeterDb(mix.InputTruePeakDb), mix.Muted || mix.SourceMuted),
            MeterShowsInputWhileMuted = mix.Muted || mix.SourceMuted,
            ManualGainDb = gain,
            Pan = pan,
            Lufs = lufs,
            TruePeakDb = truePeak,
            Muted = mix.Muted,
            SourceMuted = mix.SourceMuted,
            EffectiveMuted = mix.Muted || mix.SourceMuted,
            IsSolo = mix.Solo,
            GainLabel = $"{(gain > 0 ? "+" : "")}{gain:0.0} dB",
            PanLabel = Math.Abs(pan) < 0.01
                ? "C"
                : pan < 0
                    ? $"L {Math.Abs(pan):0.00}"
                    : $"R {pan:0.00}",
            LufsLabel = FormatMixerLufsLabel(lufs),
            TruePeakLabel = $"{truePeak:0.0} dBTP",
            BusLabel = ResolvePrimaryAudioBusLabel(mix.ParticipantId),
            InsertLabel = mix.PluginInserts.Count == 0
                ? "No inserts"
                : string.Join(" + ", mix.PluginInserts),
            MuteButtonLabel = mix.Muted ? "Unmute" : "Mute",
            MuteStateLabel = mix.Muted ? "Muted in mix" : mix.SourceMuted ? "Source muted" : "Live",
            IsSelected = mix.ParticipantId == SelectedParticipantId
        });
    }

    private void RefreshAudioParticipantSelectionRows()
    {
        foreach (var row in AudioParticipantRows)
        {
            row.IsSelected = string.Equals(row.Id, SelectedParticipantId, StringComparison.Ordinal);
        }
    }

    private static void UpdateAudioParticipantRow(AudioParticipantRow target, AudioParticipantRow source)
    {
        target.Name = source.Name;
        target.Subtitle = source.Subtitle;
        target.OutputLevel = source.OutputLevel;
        target.MeterLevel = source.MeterLevel;
        target.ManualGainDb = source.ManualGainDb;
        target.Pan = source.Pan;
        target.Lufs = source.Lufs;
        target.TruePeakDb = source.TruePeakDb;
        target.Muted = source.Muted;
        target.SourceMuted = source.SourceMuted;
        target.EffectiveMuted = source.EffectiveMuted;
        target.MeterShowsInputWhileMuted = source.MeterShowsInputWhileMuted;
        target.IsSolo = source.IsSolo;
        target.GainLabel = source.GainLabel;
        target.PanLabel = source.PanLabel;
        target.LufsLabel = source.LufsLabel;
        target.TruePeakLabel = source.TruePeakLabel;
        target.BusLabel = source.BusLabel;
        target.InsertLabel = source.InsertLabel;
        target.MuteButtonLabel = source.MuteButtonLabel;
        target.MuteStateLabel = source.MuteStateLabel;
        target.IsSelected = source.IsSelected;
    }

    public static string FormatMixerLufsLabel(double value) =>
        $"{NormalizeMeterDb(value):0.0} LUFS";

    private void RefreshAudioProcessingTargets()
    {
        var targets = new List<AudioProcessingTargetOption>();

        foreach (var participant in RoomVideoParticipants)
        {
            var targetId = FormatChannelProcessingTargetId(participant.Id);
            var mix = _audioMixChannels.FirstOrDefault(channel =>
                string.Equals(channel.ParticipantId, participant.Id, StringComparison.Ordinal));
            var inserts = mix?.PluginInserts ?? [];
            targets.Add(new AudioProcessingTargetOption
            {
                Id = targetId,
                Label = participant.Name,
                Kind = "Channel",
                Detail = $"{participant.RoleLabel} channel - {ResolvePrimaryAudioBusLabel(participant.Id)}",
                InsertLabel = FormatInsertLabel(inserts)
            });
        }

        foreach (var mix in _audioMixChannels.Where(channel =>
                     RoomVideoParticipants.All(participant =>
                         !string.Equals(participant.Id, channel.ParticipantId, StringComparison.Ordinal))))
        {
            var targetId = FormatChannelProcessingTargetId(mix.ParticipantId);
            targets.Add(new AudioProcessingTargetOption
            {
                Id = targetId,
                Label = ResolveAudioSourceDisplayName(mix.ParticipantId),
                Kind = "Channel",
                Detail = $"Native PCM channel - {ResolvePrimaryAudioBusLabel(mix.ParticipantId)}",
                InsertLabel = FormatInsertLabel(mix.PluginInserts)
            });
        }

        // The master path is a first-class processing target even before the
        // routing matrix has hydrated its bus headers. Setup should never open
        // on an empty target while presenting master-bus controls.
        var masterTargetId = FormatBusProcessingTargetId("master");
        targets.Add(new AudioProcessingTargetOption
        {
            Id = masterTargetId,
            Label = ResolveAudioProcessingTargetName(masterTargetId),
            Kind = ResolveBusProcessingKind("master"),
            Detail = ResolveBusProcessingDetail("master"),
            InsertLabel = FormatInsertLabel(ResolveAudioProcessingInserts(masterTargetId))
        });

        foreach (var bus in AudioRoutingMatrix.BusHeaders.Where(bus =>
                     !string.Equals(bus.Id, "master", StringComparison.OrdinalIgnoreCase)))
        {
            var targetId = FormatBusProcessingTargetId(bus.Id);
            targets.Add(new AudioProcessingTargetOption
            {
                Id = targetId,
                Label = bus.Label,
                Kind = ResolveBusProcessingKind(bus.Id),
                Detail = ResolveBusProcessingDetail(bus.Id),
                InsertLabel = FormatInsertLabel(ResolveAudioProcessingInserts(targetId))
            });
        }

        var targetsSignature = string.Join(
            "\u001f",
            targets.Select(target => string.Join(
                "\u001e",
                target.Id,
                target.Label,
                target.Kind,
                target.Detail,
                target.InsertLabel)));
        var targetsChanged = !string.Equals(
            targetsSignature,
            _audioProcessingTargetsSignature,
            StringComparison.Ordinal);
        if (targetsChanged)
        {
            // Meter/audio snapshots arrive while the operator may be using this
            // ComboBox. Keep the existing ItemsSource instance unless the target
            // structure or insert labels actually changed; replacing it for every
            // PCM update can reopen the popup or steal focus while someone speaks.
            AudioProcessingTargetOptions = targets;
            _audioProcessingTargetsSignature = targetsSignature;
            OnPropertyChanged(nameof(AudioProcessingTargetOptions));
        }

        if (AudioProcessingTargetOptions.Count > 0 &&
            AudioProcessingTargetOptions.All(target =>
                !string.Equals(target.Id, SelectedAudioProcessingTargetId, StringComparison.Ordinal)))
        {
            SelectedAudioProcessingTargetId = AudioProcessingTargetOptions.First().Id;
        }

        if (targetsChanged)
        {
            OnPropertyChanged(nameof(SelectedAudioProcessingTarget));
            OnPropertyChanged(nameof(SelectedAudioProcessingTargetLabel));
            OnPropertyChanged(nameof(SelectedAudioProcessingTargetKindLabel));
            OnPropertyChanged(nameof(SelectedAudioProcessingTargetDetail));
            OnPropertyChanged(nameof(SelectedAudioProcessingInsertLabel));
        }
        OnPropertyChanged(nameof(ProcessingBridgeStatusLabel));
        RefreshSelectedAudioProcessingSlots();
    }

    private static string FormatInsertLabel(IReadOnlyList<string> inserts) =>
        inserts.Count == 0 ? "No inserts" : string.Join(" + ", inserts);

    private static string ResolveBusProcessingKind(string busId)
    {
        if (busId.Equals("master", StringComparison.OrdinalIgnoreCase))
        {
            return "Master bus";
        }

        if (busId.StartsWith("aux-", StringComparison.OrdinalIgnoreCase))
        {
            return "Aux bus";
        }

        if (busId.StartsWith("iso-", StringComparison.OrdinalIgnoreCase))
        {
            return "ISO bus";
        }

        if (busId.StartsWith("bus-", StringComparison.OrdinalIgnoreCase))
        {
            return "Custom bus";
        }

        return "Bus";
    }

    private static string ResolveBusProcessingDetail(string busId) => busId switch
    {
        "master" => "Final program mix processing before output.",
        "stream" => "Streaming output bus processing.",
        "mon" => "Control-room monitor bus processing.",
        "pgm-l" => "Left program bus processing.",
        "pgm-r" => "Right program bus processing.",
        _ when busId.StartsWith("aux-", StringComparison.OrdinalIgnoreCase) => "Aux send processing.",
        _ when busId.StartsWith("iso-", StringComparison.OrdinalIgnoreCase) => "Isolated recording bus processing.",
        _ => "Custom bus processing."
    };

    private string ResolvePrimaryAudioBusLabel(string participantId)
    {
        var routedBus = AudioRoutingMatrix.Rows
            .Where(row => string.Equals(ResolveAudioRoutingMatrixSourceId(row.SourceId), participantId, StringComparison.Ordinal))
            .SelectMany(row => row.Cells)
            .Where(cell => cell.IsRouted)
            .Select(cell => cell.Bus.Label)
            .FirstOrDefault();

        return routedBus ?? "MASTER";
    }

    private string ResolveAudioRoutingMatrixSourceId(string sourceId)
    {
        if (!TryParseInputSourceId(sourceId, out var slotNumber) ||
            ShowInputs.FirstOrDefault(slot => slot.SlotNumber == slotNumber) is not { } input)
        {
            return sourceId;
        }

        return ResolveShowInputAudioRoutingId(input, sourceId);
    }

    /// <summary>The mixer/routing id a Show Input's audio rides on, else <paramref name="sourceId"/>.</summary>
    public static string ResolveShowInputAudioRoutingId(ShowInputSlot input, string sourceId)
    {
        if (input.Kind == ShowInputKind.ZoomScreenShare)
        {
            return MixerChannelSetPolicy.ZoomShareAudioSourceId; // #1460: the fixed share strip
        }

        if (input.Kind == ShowInputKind.ZoomFeed)
        {
            return MixerChannelSetPolicy.ZoomFeedSourceId; // #1538 phase 2: the fixed Zoom feed strip
        }

        if (input.Kind == ShowInputKind.ZoomParticipant && input.ParticipantId is { Length: > 0 } participantId)
        {
            return participantId;
        }

        if (input.CaptureDeviceId is not { Length: > 0 } captureDeviceId)
        {
            return sourceId;
        }

        return input.Kind is ShowInputKind.Blackmagic or ShowInputKind.Aja or ShowInputKind.UvcWebcam or ShowInputKind.Screen or ShowInputKind.SrtIngest or ShowInputKind.Ndi or ShowInputKind.RtmpIngest or ShowInputKind.BarsTone
            ? $"capture:{captureDeviceId}"
            : captureDeviceId;
    }

    public static string ResolveLocalAudioRoutingSourceLabel(string? selectedLocalAudioCaptureDeviceName)
    {
        var deviceName = string.IsNullOrWhiteSpace(selectedLocalAudioCaptureDeviceName)
            ? "No local audio input selected"
            : selectedLocalAudioCaptureDeviceName.Trim();
        return $"Local machine audio - {deviceName}";
    }

    private string ResolveAudioSourceDisplayName(string sourceId)
    {
        if (string.Equals(sourceId, "local-machine-audio", StringComparison.OrdinalIgnoreCase))
        {
            return ResolveLocalAudioRoutingSourceLabel(SelectedLocalAudioCaptureDeviceName);
        }

        if (sourceId.StartsWith("capture:", StringComparison.OrdinalIgnoreCase))
        {
            var captureId = sourceId["capture:".Length..];
            return CaptureDevices.FirstOrDefault(device => device.Id == captureId)?.Name ?? $"Capture {captureId}";
        }

        return sourceId switch
        {
            "zoom-mix" => "Zoom program mix",
            MixerChannelSetPolicy.ZoomShareAudioSourceId => ZoomShareAudioLabel,
            MixerChannelSetPolicy.ZoomFeedSourceId => ZoomFeedLabel,
            "media" => "Media playback",
            _ => sourceId
        };
    }

    private int ResolveAudioRowSortKey(
        string participantId,
        IReadOnlyDictionary<string, Participant> participantsById)
    {
        var index = 0;
        foreach (var participant in RoomVideoParticipants)
        {
            if (string.Equals(participant.Id, participantId, StringComparison.Ordinal))
            {
                return index;
            }

            index++;
        }

        return 10_000 + Math.Abs(StringComparer.OrdinalIgnoreCase.GetHashCode(participantId) % 1_000);
    }

    private int _surfaceRefreshPending;
    private long _lastRsbTickMs;
    private bool _rsbThrottleScheduled;
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _rsbThrottleTimer;
    private const long RsbMinIntervalMs = 80;  // cap surface-binding refresh to ~12.5/s

    private void OnSurfacesChanged()
    {
        // Surfaces change up to ~100x/s (per-source pixel frames). The old 1-pending
        // coalesce did NOT cap the RATE — it re-ran RefreshSurfaceBindings as fast as the
        // UI thread drained (~98/s), and each run REBUILDS MultiviewTiles (wholesale
        // collection replace). That frame-rate rebuild + dispatcher flood is the
        // multi-participant fail-fast (CoreMessagingXP 0xc000027b — confirmed reproduced).
        // GPU surfaces self-refresh at 60fps via their own present loop, so bindings only
        // need to catch STRUCTURAL changes within ~80ms. Throttle to ~12.5/s.
        if (System.Threading.Interlocked.Exchange(ref _surfaceRefreshPending, 1) == 1)
        {
            return;
        }

        RunOnUiThread(ApplyThrottledSurfaceRefresh);
    }

    private void ApplyThrottledSurfaceRefresh()
    {
        System.Threading.Interlocked.Exchange(ref _surfaceRefreshPending, 0);
        var now = Environment.TickCount64;
        var since = now - _lastRsbTickMs;
        if (since >= RsbMinIntervalMs)
        {
            _lastRsbTickMs = now;
            RefreshSurfaceBindings();
            return;
        }
        // Too soon — schedule a single trailing refresh so the latest state still lands.
        if (_rsbThrottleScheduled)
        {
            return;
        }
        _rsbThrottleScheduled = true;
        if (_rsbThrottleTimer is null)
        {
            _rsbThrottleTimer = _dispatcher.CreateTimer();
            _rsbThrottleTimer.IsRepeating = false;
            _rsbThrottleTimer.Tick += (_, _) =>
            {
                _rsbThrottleScheduled = false;
                _lastRsbTickMs = Environment.TickCount64;
                RefreshSurfaceBindings();
            };
        }
        _rsbThrottleTimer.Interval = TimeSpan.FromMilliseconds(RsbMinIntervalMs - since);
        _rsbThrottleTimer.Start();
    }

    private long _rsbCount;
    private long _rsbTotalMs;
    private long _rsbWindowStartMs;
    private void RefreshSurfaceBindings()
    {
        // MUST run on the UI thread: it assigns ProgramSurface/PreviewSurface/MultiviewTiles
        // (all x:Bound to VideoSurfaceHosts). Off-thread = native fail-fast (CoreMessagingXP
        // 0xc000027b). Marshal defensively; runs inline when already on the UI thread.
        if (!_dispatcher.HasThreadAccess)
        {
            UiDispatch.Run(_dispatcher, RefreshSurfaceBindings, "RefreshSurfaceBindings");
            return;
        }

        var verboseDiagnostics = DiagnosticLog.VerboseEnabled;
        var sw = verboseDiagnostics ? System.Diagnostics.Stopwatch.StartNew() : null;
        ProgramSurface = _surfaces.ProgramSurface;
        // The MULTIVIEW monitor is now ONE core-composited GPU shared texture (single swap chain),
        // mirrored from the coordinator on structural change only — NOT a per-frame rebuild of N
        // bound tiles (the retired CPU/per-tile-swap-chain churn vector). MultiviewTiles is still
        // built here because the PREVIEW bus resolves its primary source's live surface from it
        // (program/preview stay), but it no longer drives the multiview host.
        MultiviewTiles = _surfaces.BuildMultiviewTiles(RoomVideoParticipants);
        MultiviewSurface = _surfaces.MultiviewSurface;
        MultiviewTileRects = _surfaces.MultiviewTileRects;
        // Set the preview bus AFTER MultiviewTiles is rebuilt so the previewed source
        // resolves against the freshly-built live surfaces. RefreshSurfaceBindings is the
        // single UI-thread path that mutates VideoSurfaceHost-bound properties (Program,
        // Preview, Multiview), so this is safe (no off-thread VideoSurfaceHost writes).
        // Prefer the core-composited PREVIEW bus (a real multi-layer preview) when present;
        // fall back to the single-source resolution only when no preview composite is set.
        PreviewSurface = _surfaces.HasPreviewComposite
            ? _surfaces.PreviewCompositeSurface
            : ResolvePreviewPrimarySurface();
        SchedulePreviewRoutingRefresh();
        if (!verboseDiagnostics) return;
        sw!.Stop();
        // DIAGNOSTIC: how much UI-thread time the per-frame binding rebuild consumes.
        // UIbusy% near 100 means the rebuild saturates the UI thread -> frames lag.
        _rsbTotalMs += sw.ElapsedMilliseconds;
        _rsbCount++;
        var now = Environment.TickCount64;
        if (_rsbWindowStartMs == 0) { _rsbWindowStartMs = now; }
        if (_rsbCount >= 60)
        {
            var span = now - _rsbWindowStartMs;
            LaunchLog.WriteVerbose($"perf: RefreshSurfaceBindings {_rsbCount} calls/{span}ms => {(double)_rsbTotalMs / _rsbCount:F1}ms/call, {(span > 0 ? _rsbCount * 1000.0 / span : 0):F0}/s, UIbusy={(span > 0 ? 100.0 * _rsbTotalMs / span : 0):F0}%");
            _rsbCount = 0;
            _rsbTotalMs = 0;
            _rsbWindowStartMs = now;
        }
    }

    /// <summary>
    /// Resolves the surface the PREVIEW monitor presents: the queued scene's PRIMARY
    /// source, ATEM preview-bus style. PreviewSceneTiles[0] identifies that source (already
    /// resolved from the queued scene's routes); we pull its LIVE surface from the
    /// freshly-built MultiviewTiles so the preview updates every frame instead of from the
    /// scene-publish snapshot. Falls back to the snapshot tile, then to the coordinator's
    /// preview surface (selected-participant / capture-paused slate). Must run on the UI
    /// thread (it feeds a VideoSurfaceHost-bound property) — it is only called from
    /// RefreshSurfaceBindings, which is always marshalled to the UI thread.
    /// </summary>
    private string _lastPreviewResolveSig = string.Empty;
    private VideoSurfaceState ResolvePreviewPrimarySurface()
    {
        var primary = PreviewSceneTiles is { Count: > 0 } tiles ? tiles[0] : null;
        if (primary is not null)
        {
            string branch;
            VideoSurfaceState? liveSurface =
                MultiviewTiles.FirstOrDefault(t => t.Participant.Id == primary.Participant.Id)?.Surface;
            branch = liveSurface is not null ? "multiview-tile" : "none";

            // Capture-device primaries are not part of the participant multiview roster;
            // pull their live surface from the coordinator's capture surface map.
            if (liveSurface is null &&
                primary.Participant.Id.StartsWith("capture:", StringComparison.Ordinal))
            {
                var deviceId = primary.Participant.Id["capture:".Length..];
                if (_surfaces.CaptureDeviceSurfaces.TryGetValue(deviceId, out var captureSurface))
                {
                    liveSurface = captureSurface;
                    branch = "capture-map";
                }
            }

            if (liveSurface is null && primary.Surface is not null)
            {
                liveSurface = primary.Surface;
                branch = "primary.Surface";
            }
            if (liveSurface is not null)
            {
                var resolved = liveSurface with
                {
                    SurfaceKey = "preview",
                    Kind = VideoSurfaceKind.Preview,
                    Title = "Preview"
                };
                // DIAGNOSTIC (preview-freeze): log only when branch / handle / primary id changes.
                var h = resolved.PendingSharedHandle;
                var hv = h is { IsValid: true } hh ? hh.NtHandle : 0UL;
                var sig = $"{branch}|{primary.Participant.Id}|0x{hv:X}";
                if (sig != _lastPreviewResolveSig)
                {
                    _lastPreviewResolveSig = sig;
                    LaunchLog.WriteVerbose($"preview-resolve: branch={branch} primary={primary.Participant.Id} handle=0x{hv:X} valid={(hv != 0)}");
                }
                return resolved;
            }
        }

        var fallback = _surfaces.PreviewSurface;
        var fh = fallback.PendingSharedHandle;
        var fhv = fh is { IsValid: true } fhh ? fhh.NtHandle : 0UL;
        var fsig = $"fallback|{primary?.Participant.Id ?? "<none>"}|0x{fhv:X}";
        if (fsig != _lastPreviewResolveSig)
        {
            _lastPreviewResolveSig = fsig;
            LaunchLog.WriteVerbose($"preview-resolve: branch=fallback(_surfaces.PreviewSurface) primary={primary?.Participant.Id ?? "<none>"} handle=0x{fhv:X} valid={(fhv != 0)}");
        }
        return fallback;
    }

    private void ScheduleMultiviewGridRefresh()
    {
        if (_multiviewGridRefreshScheduled)
        {
            return;
        }

        _multiviewGridRefreshScheduled = true;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            _multiviewGridRefreshScheduled = false;
            RefreshMultiviewGridTiles();
        }, "multiview-grid.coalesced");
    }

    private static IProductionOutputPreferencesStore CreateProductionOutputPreferencesStore()
    {
        // A verification run points this at its own folder (VerificationIsolation): the owner's preferences are never touched.
        if (Environment.GetEnvironmentVariable(VerificationIsolation.OutputPreferencesFolderVariable) is { Length: > 0 } isolatedFolder)
        {
            Directory.CreateDirectory(isolatedFolder);
            return CreateFileStore(isolatedFolder);
        }
        // An isolated run (COREVIDEO_APP_DATA_DIR) keeps them in its own folder, never the packaged app's.
        if (CoreVideoAppData.Overridden)
        {
            try { return CreateFileStore(CoreVideoAppData.Root); } catch (Exception) { return new InMemoryProductionOutputPreferencesStore(); }
        }
        try
        {
            var folder = Windows.Storage.ApplicationData.Current.LocalFolder.Path;
            return CreateFileStore(folder);
        }
        catch (Exception)
        {
            try
            {
                return CreateFileStore(CoreVideoAppData.Root);
            }
            catch (Exception)
            {
                return new InMemoryProductionOutputPreferencesStore();
            }
        }

        // S4 secrets-at-rest: RTMP stream key + SRT passphrase are DPAPI-encrypted
        // field-level; plaintext legacy files load and re-save encrypted.
        static FileProductionOutputPreferencesStore CreateFileStore(string folder) =>
            new(folder,
                protectSecret: DpapiSecretProtector.Protect,
                unprotectSecret: DpapiSecretProtector.Unprotect);
    }

    private void LoadProductionOutputPreferences()
    {
        try
        {
            var loaded = _startupBootstrap.Loaded;
            ProductionPreferencesWarning = ProductionPreferencesNotice.For(loaded.Status);
            if (_startupBootstrap.LoadError is { } loadError) LaunchLog.WriteException("prefs: startup load failed", loadError);
            _startupBootstrap.Restore(ApplyProductionOutputPreferences);
            if (loaded.Preferences is null) ApplyGpuTierDefaults(null);
        }
        catch (Exception ex)
        {
            ProductionPreferencesWarning = ProductionPreferencesNotice.RestoreFailure;
            LaunchLog.Write($"prefs: startup restore failed ({ex.GetType().Name})");
        }
        finally
        {
            _outputPreferencesLoaded = true;
        }
    }

    // The operator-facing display name for a canonical source id: the typed override, else the
    // on-air default (#1425: Mukana registration, else the cleaned Zoom name, else the derived name).
    public string ResolveSourceDisplayName(string? sourceId, string derivedName) =>
        ShowInputRosterService.ResolveDisplayName(_sourceDisplayNames, sourceId, DefaultSourceDisplayName(sourceId, derivedName));

    // Set (or, when blank, clear/reset) the operator override for a source, then persist
    // and propagate it to the auto lower-thirds and multiview labels.
    public void SetSourceDisplayName(string? sourceId, string? name)
    {
        if (string.IsNullOrWhiteSpace(sourceId))
        {
            return;
        }

        var trimmed = name?.Trim();
        // #1425: a name equal to the on-air default (Mukana, cleaned Zoom or raw) is not typed text; store no override.
        if (OnAirNames.IsDefaultText(trimmed, DefaultSourceDisplayName(sourceId, RawSourceNameFor(sourceId)))) trimmed = null;
        bool changed;
        if (string.IsNullOrWhiteSpace(trimmed))
        {
            changed = _sourceDisplayNames.Remove(sourceId);  // reset to the derived name
        }
        else if (!_sourceDisplayNames.TryGetValue(sourceId, out var existing) ||
                 !string.Equals(existing, trimmed, StringComparison.Ordinal))
        {
            _sourceDisplayNames[sourceId] = trimmed;
            changed = true;
        }
        else
        {
            changed = false;
        }

        if (!changed)
        {
            return;
        }

        SaveProductionOutputPreferences();
        // Resend the multiview layout (its labels are override-aware) and recompute the
        // program lower-third so a rename shows immediately.
        ScheduleShowInputRefresh();
        RefreshProgramLowerThirdKeyPosition();
    }

    private void SaveProductionOutputPreferences()
    {
        if (!_outputPreferencesLoaded)
        {
            return;
        }

        try
        {
            _outputPreferencesStore.Save(CaptureProductionOutputPreferences());
        }
        catch (Exception)
        {
            // Saving preferences must never interrupt a live production operation.
        }
    }

    private ProductionOutputPreferences CaptureProductionOutputPreferences() =>
        new()
        {
            Version = ProductionOutputPreferences.CurrentVersion,
            FfmpegBinDirectory = FfmpegBinDirectory,
            StreamRtmpEnabled = StreamRtmpEnabled,
            NdiOutputEnabled = NdiOutputEnabled,
            StreamSrtEnabled = StreamSrtEnabled,
            StreamHlsEnabled = Hls.Enabled,
            StreamHlsPlaylistUrl = Hls.PlaylistUrl,
            StreamRtmpProtocol = StreamRtmpProtocol,
            StreamRtmpServerUrl = StreamRtmpServerUrl,
            StreamRtmpStreamKey = StreamRtmpStreamKey,
            StreamNdiProgramName = StreamNdiProgramName,
            StreamNdiGroupName = StreamNdiGroupName,
            StreamNdiGraphicsKeyEnabled = StreamNdiGraphicsKeyEnabled,
            StreamNdiGraphicsName = StreamNdiGraphicsName,
            StreamSrtMode = StreamSrtMode,
            StreamSrtHost = StreamSrtHost,
            StreamSrtPort = StreamSrtPort,
            StreamSrtLatencyMs = StreamSrtLatencyMs,
            StreamSrtStreamId = StreamSrtStreamId,
            StreamSrtKeyLength = StreamSrtKeyLength,
            StreamSrtPassphrase = StreamSrtPassphrase,
            CanvasResolution = CanvasResolution,
            GpuTierLimitsOverride = AllowAboveGpuTier,
            CanvasFps = CanvasFps,
            ProgramBufferFrames = ProgramBufferFrames,
            LocalAudioSourceEnabled = LocalAudioSourceEnabled,
            SelectedLocalAudioCaptureDeviceId = SelectedLocalAudioCaptureDeviceId,
            AudioMonitoringEnabled = AudioMonitoringEnabled,
            SelectedAudioMonitorDeviceId = SelectedAudioMonitorDeviceId,
            AudioMonitorVolume = NormalizeAudioMonitorVolume(AudioMonitorVolume),
            StreamRenderResolution = StreamRenderResolution,
            StreamRenderFps = StreamRenderFps,
            StreamVideoCodec = StreamVideoCodec,
            StreamTargetBitrateMbps = NormalizeStreamTargetBitrateMbps(StreamTargetBitrateMbps),
            StreamAudioBitrateKbps = NormalizeAudioBitrateKbps(StreamAudioBitrateKbps),
            StreamEncoderMode = StreamEncoderMode,
            StreamPlatformProfileId = StreamPlatformProfileId,
            StreamKeyframeIntervalSeconds = Math.Clamp(StreamKeyframeIntervalSeconds, 0.5, 10),
            StreamRateControl = NormalizeStreamRateControl(StreamRateControl),
            StreamH264Profile = NormalizeStreamH264Profile(StreamH264Profile),
            StreamBFrames = (int)Math.Clamp(Math.Round(StreamBFrames), 0, 4),
            StreamAllowEnhancedRtmp = StreamAllowEnhancedRtmp,
            RecordingRenderResolution = RecordingRenderResolution,
            RecordingRenderFps = RecordingRenderFps,
            RecordingVideoCodec = RecordingVideoCodec,
            RecordingTargetBitrateMbps = NormalizeOutputTargetBitrateMbps(RecordingTargetBitrateMbps),
            RecordingAudioBitrateKbps = NormalizeAudioBitrateKbps(RecordingAudioBitrateKbps),
            RecordingTargetFolder = RecordingTargetFolder,
            RecordingWriteQueueDepth = double.IsFinite(RecordingWriteQueueDepth) ? Math.Clamp((int)RecordingWriteQueueDepth, 4, 30) : 10,
            RecordingFilenamePrefix = RecordingFilenamePrefix,
            RecordingFormat = RecordingFormat,
            RecordingQuality = RecordingQuality,
            LowerThirdPosition = Overlays.LowerThirdPosition,
            LowerThirdBuildInMs = NormalizeLowerThirdTimingMs(LowerThirdBuildInMs),
            LowerThirdBuildOutMs = NormalizeLowerThirdTimingMs(LowerThirdBuildOutMs),
            LowerThirdAppearance = BrandKit.LowerThirdAppearance,
            LowerThirdPresets = Overlays.LowerThirdPresets.ToDictionary(p => p.Key,p => p.Value),
            BrandDefaultOverlayBehavior = BrandKit.DefaultOverlayBehavior,
            VirtualCameraEnabled = VirtualCameraEnabled,
            VirtualCameraMirror = VirtualCameraMirror,
            VirtualCameraFramerEnabled = VirtualCameraFramerEnabled,
            VirtualCameraName = string.IsNullOrWhiteSpace(VirtualCameraDeviceName)
                ? null
                : VirtualCameraDeviceName,
            MultiviewLayoutMode = NormalizeMultiviewLayoutMode(MultiviewLayoutMode),
            MultiviewTileCount = ClampMultiviewTileCount(MultiviewTileCount),
            MultiviewShowLabels = MultiviewShowLabels,
            MultiviewShowTally = MultiviewShowTally,
            MultiviewShowMeters = MultiviewShowMeters,
            MultiviewShowClock = MultiviewShowClock,
            GraphicsMode = GraphicsMode,
            ShowGraphicsRail = ShowGraphicsPanel,
            GraphicsRailWidth = GraphicsRailWidth,
            GraphicsRailStepKeyEnabled = GraphicsRailStepKeyEnabled,
            LegacyOverlaysMigrated = _legacyOverlaysMigrated,
            CommsPrivate = CommsPrivateForSave(),
            SceneBackgroundAssetIds = CaptureWorkspaceSavedBackgrounds(),
            SourceDisplayNames = _sourceDisplayNames.ToDictionary(
                pair => pair.Key,
                pair => pair.Value,
                StringComparer.Ordinal),
            SourceSecondaryLines = new Dictionary<string, string>(_sourceSecondaryLines, StringComparer.Ordinal),
            MukanaNamesEnabled = _mukanaNamesEnabled,
            TallyEnabled = _tallyEnabled,
            TallyShowName = _tallyShowName,
            TallyKey = _tallyKey.Length > 0 ? _tallyKey : null,
            // Settings > Remote: the show secret is NOT saved here (its own DPAPI file only).
            RemoteEnabled = _remoteEnabled,
            RemoteGatewayUrl = _remoteGatewayUrl,
            RemoteShowId = _remoteShowId.Length > 0 ? _remoteShowId : null,
            AudioReturns = AudioReturnPreferences.ToPreferences(AudioRoutingMatrix.BuildReturns()),
            AudioReturnOutputs = AudioReturnOutputPreferences(),
            ZoomFeed = ZoomFeedPreferences.From(ZoomFeed),
            ZoomFeedRouting = _zoomFeedRouting?.ToList(),
            SourceDropoutPolicies = _sourceDropoutPolicies.ToDictionary(
                pair => pair.Key,
                pair => pair.Value,
                StringComparer.Ordinal),
            VstInsertStates = _vstInsertStates.ToDictionary(
                pair => pair.Key,
                pair => pair.Value,
                StringComparer.OrdinalIgnoreCase),
            // v8 (ISO-4): the "Program + ISOs" master switch + the operator's ISO source
            // selection persist across launches.
            IsoRecordingEnabled = IsoRecordingEnabled,
            IsoRecordingSourceIds = _showInputsCoordinator.IsoSelectedSourceIds
                .OrderBy(id => id, StringComparer.Ordinal)
                .ToList(),
            // v9: the Zoom→program audio topology persists across launches.
            ZoomAudioMode = ZoomAudioModePreference.Format(_zoomAudioMode),
            ZoomCameraMaxResolution = ZoomCameraMaxResolution,
            ZoomCameraMaxFps = ZoomCameraMaxFps,
            BarsToneLevelDbfs = BarsToneLevelDbfs,
            ZoomShareAudioRouting = _zoomShareAudioRouting?.ToList(),
            SourceGrades = CapturePersistedSourceGrades(),
            ScopeRegions = CaptureScopePreferences(),
            CustomScenes = _scenes
                .Where(scene => scene.Id.StartsWith("custom-", StringComparison.Ordinal))
                .Select(scene => ScenePersistenceService.ToPersisted(
                    scene,
                    _sceneRoutes.TryGetValue(scene.Id, out var routes) ? routes : []))
                .Select(saved=>_workspaceSavedScenes.TryGetValue(saved.Id,out var draft)?draft:saved)
                .ToList(),
            // v15 (#1070): catalog scenes the operator removed stay removed across launches.
            RemovedCatalogSceneIds = SceneCatalogPolicy.RemovedCatalogSceneIds(_scenes),
            SceneNames = CaptureSceneNames(),
            // v21 (#1610): the operator's rail order and the scene-bound Remote TD hotkeys.
            SceneOrder = CaptureSceneOrder(),
            SceneHotkeys = CaptureSceneHotkeys(),
            // B2 (v6): the whole master rack — live settings, both A/B slots,
            // the active slot, and the operator's saved presets. The ACTIVE
            // slot's stored copy is refreshed from the live controls first so
            // a tweak made after the last A/B switch is not lost.
            MasteringCurrent = MasteringPresetLibrary.ToPersisted(CaptureMasteringSettings()),
            MasteringCompareA = MasteringPresetLibrary.ToPersisted(
                IsMasteringCompareA ? CaptureMasteringSettings() : _masteringCompareA),
            MasteringCompareB = MasteringPresetLibrary.ToPersisted(
                IsMasteringCompareB ? CaptureMasteringSettings() : _masteringCompareB),
            MasteringCompareSlot = _masteringCompareSlot,
            MasteringUserPresets = MasteringUserPresets
                .Select(MasteringPresetLibrary.ToPersistedPreset)
                .ToList()
        };

    // ---- #439 GPU-tier defaults -------------------------------------------------
    // Test seam: the probe is a DXGI call, so tests substitute a band string.
    // The policy (and so the probe result) is cached: adapters are enumerated once.
    internal static Func<string?> GpuTierBandProvider { get; set; } = GpuTierProbe.TryProbe;

    private GpuTierPolicy? _gpuTierPolicy;
    public GpuTierPolicy GpuTierPolicy => _gpuTierPolicy ??= GpuTierPolicy.ForBand(SafeGpuBand());

    private static string? SafeGpuBand()
    {
        try { return GpuTierBandProvider(); } catch { return null; }
    }

    [ObservableProperty]
    private bool _allowAboveGpuTier;

    private bool _applyingGpuTierDefaults;
    private string _lastGoodCanvasResolution = MediaCoreProductionSyncContext.DefaultCanvasOutputProfile.Resolution;
    private IReadOnlyList<RouteSelectOption>? _canvasResolutionOptions;

    public string GpuTierNotice => GpuTierPolicy.Notice ?? string.Empty;
    public bool HasGpuTierNotice => GpuTierPolicy.Notice is not null;
    public string GpuTierStatusLine => GpuTierPolicy.StatusLine(AllowAboveGpuTier);

    // Never below the current value: a NumberBox coerces Value to Maximum, and the
    // TwoWay binding would otherwise rewrite (and persist) a saved tile count.
    public int MultiviewTileMaximum => GpuTierPolicy.TileMaximum(AllowAboveGpuTier, MultiviewTileCount);

    // Cached: ItemsSource churn on a TwoWay SelectedValue combo can write null back.
    public IReadOnlyList<RouteSelectOption> CanvasResolutionOptions =>
        _canvasResolutionOptions ??= BuildCanvasResolutionOptions();

    private IReadOnlyList<RouteSelectOption> BuildCanvasResolutionOptions()
    {
        var offered = GpuTierPolicy.OfferedCanvases(
            OutputResolutionOptions.Select(o => o.Value), CanvasResolution, AllowAboveGpuTier);
        return OutputResolutionOptions.Where(o => offered.Contains(o.Value)).ToList();
    }

    private void RefreshCanvasResolutionOptions()
    {
        var next = BuildCanvasResolutionOptions();
        var current = _canvasResolutionOptions;
        if (current is not null && current.Select(o => o.Value).SequenceEqual(next.Select(o => o.Value)))
        {
            return; // unchanged contents: do not touch ItemsSource
        }

        var keep = CanvasResolution;
        _canvasResolutionOptions = next;
        OnPropertyChanged(nameof(CanvasResolutionOptions));
        if (!string.Equals(CanvasResolution, keep, StringComparison.Ordinal)) CanvasResolution = keep;
    }

    partial void OnAllowAboveGpuTierChanged(bool value)
    {
        LaunchLog.Write(GpuTierPolicy.FormatSwitchLog(value));
        OnPropertyChanged(nameof(MultiviewTileMaximum));
        OnPropertyChanged(nameof(GpuTierStatusLine));
        RefreshCanvasResolutionOptions();
        RefreshBrowserSourcePresetOptions();
        SaveProductionOutputPreferences();
    }

    /// <summary>
    /// Applies the tier policy to a loaded (or, when null, fresh) profile.
    /// Saved canvas and tile values are kept verbatim; only a never-saved
    /// canvas / absent profile receives tier defaults. See GpuTierPolicy.Resolve.
    /// </summary>
    private void ApplyGpuTierDefaults(ProductionOutputPreferences? preferences)
    {
        var policy = GpuTierPolicy;
        var r = policy.Resolve(preferences);
        _allowAboveGpuTier = r.SwitchOn;
        OnPropertyChanged(nameof(AllowAboveGpuTier));
        RefreshBrowserSourcePresetOptions();

        _applyingGpuTierDefaults = true;
        try { CanvasResolution = r.Canvas; }
        finally { _applyingGpuTierDefaults = false; }
        MultiviewTileCount = ClampMultiviewTileCount(r.TileCount);

        LaunchLog.Write(policy.FormatStartupLog(r));
        if (!r.CanvasFromDefault &&
            policy.FormatCanvasUpgradeLog(preferences?.CanvasResolution, preferences?.StreamRenderResolution, r.CanvasAboveCeiling) is { } upgrade)
            LaunchLog.Write(upgrade);
        RefreshCanvasResolutionOptions();
        OnPropertyChanged(nameof(MultiviewTileMaximum));
        OnPropertyChanged(nameof(GpuTierNotice));
        OnPropertyChanged(nameof(HasGpuTierNotice));
        OnPropertyChanged(nameof(GpuTierStatusLine));
    }

    private void ApplyProductionOutputPreferences(ProductionOutputPreferences preferences)
    {
        Overlays.RestoreAppearance(preferences.LowerThirdAppearance,preferences.LowerThirdPresets);
        RestorePersistedSourceGrades(preferences.SourceGrades);
        RestoreScopePreferences(preferences.ScopeRegions);
        FfmpegBinDirectory = preferences.FfmpegBinDirectory ?? FfmpegBinDirectory;
        StreamRtmpEnabled = preferences.StreamRtmpEnabled;
        _ndiOutputEnabled = preferences.NdiOutputEnabled;
        OnPropertyChanged(nameof(NdiOutputEnabled));
        RefreshNdiOutputStatusLabel();
        StreamSrtEnabled = preferences.StreamSrtEnabled;
        Hls.Enabled = preferences.StreamHlsEnabled;
        Hls.PlaylistUrl = preferences.StreamHlsPlaylistUrl ?? string.Empty;
        StreamRtmpProtocol = preferences.StreamRtmpProtocol ?? StreamRtmpProtocol;
        StreamRtmpServerUrl = preferences.StreamRtmpServerUrl ?? StreamRtmpServerUrl;
        StreamRtmpStreamKey = preferences.StreamRtmpStreamKey ?? StreamRtmpStreamKey;
        StreamNdiProgramName = preferences.StreamNdiProgramName ?? StreamNdiProgramName;
        StreamNdiGroupName = preferences.StreamNdiGroupName ?? StreamNdiGroupName;
        StreamNdiGraphicsKeyEnabled = preferences.StreamNdiGraphicsKeyEnabled;
        StreamNdiGraphicsName = preferences.StreamNdiGraphicsName ?? string.Empty;
        StreamSrtMode = preferences.StreamSrtMode ?? StreamSrtMode;
        StreamSrtHost = preferences.StreamSrtHost ?? StreamSrtHost;
        StreamSrtPort = preferences.StreamSrtPort ?? StreamSrtPort;
        StreamSrtLatencyMs = preferences.StreamSrtLatencyMs ?? StreamSrtLatencyMs;
        StreamSrtStreamId = preferences.StreamSrtStreamId ?? StreamSrtStreamId;
        StreamSrtKeyLength = preferences.StreamSrtKeyLength ?? StreamSrtKeyLength;
        StreamSrtPassphrase = preferences.StreamSrtPassphrase ?? StreamSrtPassphrase;
        ApplyGpuTierDefaults(preferences);
        CanvasFps = NormalizeOutputFps(preferences.CanvasFps) ?? CanvasFps;
        ProgramBufferFrames = preferences.ProgramBufferFrames;
        _localAudioSourceEnabled = preferences.LocalAudioSourceEnabled;
        _selectedLocalAudioCaptureDeviceId = preferences.SelectedLocalAudioCaptureDeviceId ?? SelectedLocalAudioCaptureDeviceId;
        _audioMonitoringEnabled = preferences.AudioMonitoringEnabled;
        _selectedAudioMonitorDeviceId = preferences.SelectedAudioMonitorDeviceId ?? SelectedAudioMonitorDeviceId;
        _audioMonitorVolume = NormalizeAudioMonitorVolume(preferences.AudioMonitorVolume);
        StreamRenderResolution = preferences.StreamRenderResolution ?? StreamRenderResolution;
        StreamRenderFps = NormalizeOutputFps(preferences.StreamRenderFps) ?? StreamRenderFps;
        StreamVideoCodec = preferences.StreamVideoCodec ?? StreamVideoCodec;
        StreamTargetBitrateMbps = preferences.StreamTargetBitrateMbps > 0
            ? NormalizeStreamTargetBitrateMbps(preferences.StreamTargetBitrateMbps)
            : StreamTargetBitrateMbps;
        StreamAudioBitrateKbps = preferences.StreamAudioBitrateKbps > 0
            ? NormalizeAudioBitrateKbps(preferences.StreamAudioBitrateKbps)
            : StreamAudioBitrateKbps;
        StreamEncoderMode = preferences.StreamEncoderMode ?? StreamEncoderMode;
        StreamKeyframeIntervalSeconds = preferences.StreamKeyframeIntervalSeconds > 0
            ? Math.Clamp(preferences.StreamKeyframeIntervalSeconds, 0.5, 10)
            : StreamKeyframeIntervalSeconds;
        StreamRateControl = NormalizeStreamRateControl(preferences.StreamRateControl);
        StreamH264Profile = NormalizeStreamH264Profile(preferences.StreamH264Profile);
        StreamBFrames = Math.Clamp(preferences.StreamBFrames, 0, 4);
        StreamAllowEnhancedRtmp = preferences.StreamAllowEnhancedRtmp;
        StreamPlatformProfileId = StreamingProfileCatalog.Find(preferences.StreamPlatformProfileId).Id;
        RecordingRenderResolution = preferences.RecordingRenderResolution ?? RecordingRenderResolution;
        RecordingRenderFps = NormalizeOutputFps(preferences.RecordingRenderFps) ?? RecordingRenderFps;
        RecordingVideoCodec = preferences.RecordingVideoCodec ?? RecordingVideoCodec;
        RecordingTargetBitrateMbps = preferences.RecordingTargetBitrateMbps > 0
            ? NormalizeOutputTargetBitrateMbps(preferences.RecordingTargetBitrateMbps)
            : RecordingTargetBitrateMbps;
        RecordingAudioBitrateKbps = preferences.RecordingAudioBitrateKbps > 0
            ? NormalizeAudioBitrateKbps(preferences.RecordingAudioBitrateKbps)
            : RecordingAudioBitrateKbps;
        // #469 / T2.8. A persisted RELATIVE folder bypasses the absolute default
        // below and is resolved by the CORE against its own working directory —
        // the install folder for an installed build, where an upgrade or an
        // uninstall can strand a show. Migrate it here, at restore, so the fix
        // is permanent on the next save; an absolute path the operator chose is
        // returned untouched.
        RecordingWriteQueueDepth = Math.Clamp(preferences.RecordingWriteQueueDepth, 4, 30);
        RecordingTargetFolder = RecordingFolderPolicy.Resolve(
            preferences.RecordingTargetFolder ?? RecordingTargetFolder, UserVideosFolder());
        RecordingFilenamePrefix = preferences.RecordingFilenamePrefix ?? RecordingFilenamePrefix;
        RecordingFormat = preferences.RecordingFormat ?? RecordingFormat;
        RecordingQuality = preferences.RecordingQuality ?? RecordingQuality;
        LowerThirdBuildInMs = preferences.LowerThirdBuildInMs > 0
            ? NormalizeLowerThirdTimingMs(preferences.LowerThirdBuildInMs)
            : LowerThirdBuildInMs;
        LowerThirdBuildOutMs = preferences.LowerThirdBuildOutMs > 0
            ? NormalizeLowerThirdTimingMs(preferences.LowerThirdBuildOutMs)
            : LowerThirdBuildOutMs;

        if (!string.IsNullOrWhiteSpace(preferences.LowerThirdPosition))
        {
            Overlays.LowerThirdPosition = preferences.LowerThirdPosition;
        }

        if (!string.IsNullOrWhiteSpace(preferences.BrandDefaultOverlayBehavior))
        {
            BrandKit = new BrandKit
            {
                Name = BrandKit.Name,
                LogoAssetId = BrandKit.LogoAssetId,
                LogoAssetName = BrandKit.LogoAssetName,
                LogoAssetPath = BrandKit.LogoAssetPath,
                BrandColor = BrandKit.BrandColor,
                AccentColor = BrandKit.AccentColor,
                BackgroundColor = BrandKit.BackgroundColor,
                FontFamily = BrandKit.FontFamily,
                LowerThirdAppearance = BrandKit.LowerThirdAppearance,
                DefaultOverlayBehavior = preferences.BrandDefaultOverlayBehavior
            };
            Overlays.NotifyBrandKitChanged();
        }

        // O1: restore vcam intent via the BACKING fields, not the properties —
        // the property setters fire SaveProductionOutputPreferences (a no-op
        // mid-load, but pointless) and TrySyncMediaCoreAsync (the core is not
        // up yet during construction). The initial full sync in
        // StartMediaCoreOnLaunchAsync carries these values to the core over the
        // exact wire the UI toggle rides (VirtualCameraEnabled/Mirror/DeviceName
        // on the production sync command), so a persisted enabled=true
        // re-enables the camera once the core is ready — one declarative sync,
        // no second registration path, idempotent by construction.
        _virtualCameraEnabled = preferences.VirtualCameraEnabled;
        _virtualCameraMirror = preferences.VirtualCameraMirror;
        _virtualCameraFramerEnabled = preferences.VirtualCameraFramerEnabled;
        _virtualCameraDeviceName = preferences.VirtualCameraName ?? string.Empty;
        OnPropertyChanged(nameof(VirtualCameraEnabled));
        OnPropertyChanged(nameof(VirtualCameraMirror));
        OnPropertyChanged(nameof(VirtualCameraFramerEnabled));
        OnPropertyChanged(nameof(VirtualCameraDeviceName));
        OnPropertyChanged(nameof(VirtualCameraStatusLabel));
        OnPropertyChanged(nameof(VirtualCameraFramerStatusLabel));

        // v8 (ISO-4): restore the ISO selection + "Program + ISOs" switch via the BACKING
        // field (same reason as vcam above — the setter would sync a core that isn't up).
        // The persisted selection rides the next full sync; the editors re-project it on
        // their first RefreshShowInputEditors.
        _isoRecordingEnabled = preferences.IsoRecordingEnabled;
        _showInputsCoordinator.IsoSelectedSourceIds.Clear();
        foreach (var id in preferences.IsoRecordingSourceIds)
        {
            if (!string.IsNullOrWhiteSpace(id))
            {
                _showInputsCoordinator.IsoSelectedSourceIds.Add(id);
            }
        }
        OnPropertyChanged(nameof(IsoRecordingEnabled));
        RefreshIsoReadouts();

        // v9: restore the Zoom→program audio topology via the BACKING field (same
        // reason as vcam/ISO above — the setter calls TrySyncMediaCoreAsync and the
        // core isn't up yet). No respawn re-arm is needed: the seeder
        // (EnsureDefaultZoomAudioRoutingSends) synthesizes its sends on EVERY
        // sync-context build, so the mode is continuously re-asserted rather than
        // sent once — a respawned core picks it up on the next sync.
        _zoomAudioMode = ZoomAudioModePreference.Parse(preferences.ZoomAudioMode);
        LoadZoomCameraPreferences(preferences);
        LoadBarsTonePreferences(preferences);
        LoadZoomShareAudioRoutingPreferences(preferences);
        LoadZoomFeedRoutingPreferences(preferences);
        OnPropertyChanged(nameof(ZoomAudioMode));
        OnPropertyChanged(nameof(IsPerGuestIsoAudio));
        if (_zoomAudioMode == ZoomAudioMode.PerGuestIso)
        {
            // Loud, not silent: tell the operator which topology they came up in
            // rather than making them notice a switch position. ProgramMix says
            // nothing — it's the default, and a line every launch is noise.
            CommandStatus = "Per-guest ISO audio: each guest routes to program through their own fader (Zoom's combined mix is off program).";
        }

        RestoreMasteringFromPreferences(preferences);

        MultiviewLayoutMode = NormalizeMultiviewLayoutMode(preferences.MultiviewLayoutMode);
        // Tile count is applied by ApplyGpuTierDefaults (saved value wins; tier default only for a never-saved profile).
        MultiviewShowLabels = preferences.MultiviewShowLabels;
        MultiviewShowTally = preferences.MultiviewShowTally;
        MultiviewShowMeters = preferences.MultiviewShowMeters;
        MultiviewShowClock = preferences.MultiviewShowClock;
        RestoreGraphicsMode(preferences.GraphicsMode);
        RestoreGraphicsRail(preferences.ShowGraphicsRail, preferences.GraphicsRailWidth, preferences.GraphicsRailStepKeyEnabled);
        RestoreLegacyOverlaysMigrated(preferences.LegacyOverlaysMigrated);
        RestoreCommsPrivate(preferences.CommsPrivate);

        _sceneBackgroundAssetIds.Clear();
        foreach (var pair in preferences.SceneBackgroundAssetIds)
        {
            if (!string.IsNullOrWhiteSpace(pair.Key) && !string.IsNullOrWhiteSpace(pair.Value))
            {
                _sceneBackgroundAssetIds[pair.Key] = pair.Value;
            }
        }

        RestoreSourceSecondaryLines(preferences.SourceSecondaryLines);
        RestoreMukanaNamesEnabled(preferences.MukanaNamesEnabled);
        RestorePanelistTally(preferences.TallyEnabled, preferences.TallyShowName, preferences.TallyKey);
        RestoreRemoteGateway(preferences.RemoteEnabled, preferences.RemoteGatewayUrl, preferences.RemoteShowId);
        AudioRoutingMatrix.RestoreReturns(AudioReturnPreferences.FromPreferences(preferences.AudioReturns));
        RestoreAudioReturnOutputs(preferences.AudioReturnOutputs);
        RestoreZoomFeed(preferences.ZoomFeed);
        _sourceDisplayNames.Clear();
        foreach (var pair in preferences.SourceDisplayNames)
        {
            if (!string.IsNullOrWhiteSpace(pair.Key) && !string.IsNullOrWhiteSpace(pair.Value))
            {
                _sourceDisplayNames[pair.Key] = pair.Value.Trim();
            }
        }

        // Validate persisted canonical source keys with the same rule as the control API.
        _sourceDropoutPolicies.Clear();
        foreach (var pair in preferences.SourceDropoutPolicies)
        {
            if (!string.IsNullOrWhiteSpace(pair.Key) &&
                ProductionStateHelper.SupportsDropoutPolicy(pair.Key) &&
                pair.Value is "hold" or "black")
            {
                _sourceDropoutPolicies[pair.Key] = pair.Value;
            }
        }

        // A2: saved VST3 component states. Pushed to the core once the bridge
        // runs (TrackVstStatePersistence); the core re-injects after every
        // host respawn.
        _vstInsertStates.Clear();
        foreach (var pair in preferences.VstInsertStates)
        {
            if (!string.IsNullOrWhiteSpace(pair.Key) && !string.IsNullOrWhiteSpace(pair.Value))
            {
                _vstInsertStates[pair.Key] = pair.Value;
            }
        }

        // Custom scenes survive restarts (scenes redesign S2). Restore only
        // custom-* ids that aren't already present, so built-ins and any scene
        // created earlier in this session win over the persisted copy.
        var restoredScenes = 0;
        foreach (var persisted in preferences.CustomScenes)
        {
            if (string.IsNullOrWhiteSpace(persisted.Id) ||
                !persisted.Id.StartsWith("custom-", StringComparison.Ordinal) ||
                _scenes.Any(scene => string.Equals(scene.Id, persisted.Id, StringComparison.Ordinal)))
            {
                continue;
            }

            _scenes.Add(ScenePersistenceService.SceneFromPersisted(persisted));
            _sceneRoutes[persisted.Id] = persisted.Routes
                .Select(ScenePersistenceService.FromPersisted)
                .ToList();
            restoredScenes++;
        }

        if (restoredScenes > 0)
        {
            RefreshSceneItems();
        }

        // #1070: after the custom scenes are back (so the last-scene guard counts them),
        // drop the catalog scenes removed in an earlier session.
        ApplyPersistedCatalogSceneRemovals(preferences.RemovedCatalogSceneIds);
        RestoreSceneNames(preferences.SceneNames);
        // #1610: the rail order and hotkeys last, once every scene that will be on the rail is back.
        RestoreSceneOrder(preferences.SceneOrder, preferences.SceneHotkeys);

        RefreshAudioMonitorBindings();
        RefreshSceneBackgroundSelection();
    }

    /// <summary>
    /// B2 (prefs v6): restore the master rack through the BACKING fields, the
    /// O1 vcam pattern — the property setters would fire
    /// SaveProductionOutputPreferences (a no-op mid-load) and
    /// TrySyncMediaCoreAsync (the core is not up yet during construction).
    /// The initial full sync in StartMediaCoreOnLaunchAsync carries these
    /// values to the core on the same mastering{} wire every rack tweak rides,
    /// so a persisted rack re-applies once the core is ready — one declarative
    /// sync, idempotent by construction. Null blocks (pre-v6 files) keep the
    /// in-app defaults untouched.
    /// </summary>
    private void RestoreMasteringFromPreferences(ProductionOutputPreferences preferences)
    {
        ReplaceMasteringUserPresets(
            MasteringPresetLibrary.FromPersistedPresets(preferences.MasteringUserPresets));

        if (preferences.MasteringCurrent is not { } persistedCurrent)
        {
            return;
        }

        var current = MasteringPresetLibrary.FromPersisted(persistedCurrent);
        _masteringCompareSlot =
            string.Equals(preferences.MasteringCompareSlot, "B", StringComparison.OrdinalIgnoreCase) ? "B" : "A";
        _masteringCompareA = preferences.MasteringCompareA is { } persistedA
            ? MasteringPresetLibrary.FromPersisted(persistedA)
            : current;
        _masteringCompareB = preferences.MasteringCompareB is { } persistedB
            ? MasteringPresetLibrary.FromPersisted(persistedB)
            : current;

        _masteringEnabled = current.Enabled;
        _masteringTargetIndex = current.TargetIndex;
        _masteringGlueAmount = current.GlueAmount;
        _masteringCeilingDbfs = current.CeilingDbfs;
        _masteringMaxRideDb = current.MaxRideDb;
        _masteringInputGainDb = current.InputGainDb;
        _masteringHighPassHz = current.HighPassHz;
        _masteringLowPassHz = current.LowPassHz;
        _masteringLowShelfDb = current.LowShelfDb;
        _masteringPresenceDb = current.PresenceDb;
        _masteringHighShelfDb = current.HighShelfDb;
        _masteringStereoWidth = current.StereoWidth;
        _masterLimiterEnabled = current.LimiterEnabled;
        _masteringGlueRatio = current.GlueRatio;
        _masteringGlueAttackMs = current.GlueAttackMs;
        _masteringGlueReleaseMs = current.GlueReleaseMs;
        _masteringGlueMakeupDb = current.GlueMakeupDb;
        _masteringGlueMultiband = current.GlueMultiband;
        _masteringGlueBandLowDb = current.GlueBandLowDb;
        _masteringGlueBandMidDb = current.GlueBandMidDb;
        _masteringGlueBandHighDb = current.GlueBandHighDb;

        OnPropertyChanged(nameof(MasteringEnabled));
        OnPropertyChanged(nameof(MasteringTargetIndex));
        OnPropertyChanged(nameof(MasteringGlueAmount));
        OnPropertyChanged(nameof(MasteringCeilingDbfs));
        OnPropertyChanged(nameof(MasteringMaxRideDb));
        OnPropertyChanged(nameof(MasteringInputGainDb));
        OnPropertyChanged(nameof(MasteringHighPassHz));
        OnPropertyChanged(nameof(MasteringLowPassHz));
        OnPropertyChanged(nameof(MasteringLowShelfDb));
        OnPropertyChanged(nameof(MasteringPresenceDb));
        OnPropertyChanged(nameof(MasteringHighShelfDb));
        OnPropertyChanged(nameof(MasteringStereoWidth));
        OnPropertyChanged(nameof(MasterLimiterEnabled));
        OnPropertyChanged(nameof(MasteringGlueRatio));
        OnPropertyChanged(nameof(MasteringGlueAttackMs));
        OnPropertyChanged(nameof(MasteringGlueReleaseMs));
        OnPropertyChanged(nameof(MasteringGlueMakeupDb));
        OnPropertyChanged(nameof(MasteringGlueMultiband));
        OnPropertyChanged(nameof(MasteringGlueBandLowDb));
        OnPropertyChanged(nameof(MasteringGlueBandMidDb));
        OnPropertyChanged(nameof(MasteringGlueBandHighDb));
        OnPropertyChanged(nameof(MasteringCompareSlot));
        OnPropertyChanged(nameof(IsMasteringCompareA));
        OnPropertyChanged(nameof(IsMasteringCompareB));
        OnPropertyChanged(nameof(MasteringTargetLufs));
        RefreshMasteringStageBindings();
    }

    // Persistence for Input 1-16 slot assignments (alpha #2). The store is abstracted so the
    // round-trip is unit-testable without a running WinUI/ApplicationData host.
    private static IShowInputRosterStore CreateShowInputRosterStore()
    {
        // A verification run or the outputs drill points this at its own folder: the owner's roster is never touched.
        if (VerificationIsolation.IsolatedFolder(VerificationIsolation.ShowInputRosterFolderVariable) is { } isolatedFolder)
        {
            Directory.CreateDirectory(isolatedFolder);
            return new FileShowInputRosterStore(isolatedFolder);
        }
        // An isolated run (COREVIDEO_APP_DATA_DIR) keeps it in its own folder, never the packaged app's.
        if (CoreVideoAppData.Overridden)
        {
            try
            {
                Directory.CreateDirectory(CoreVideoAppData.Root);
                return new FileShowInputRosterStore(CoreVideoAppData.Root);
            }
            catch (Exception)
            {
                return new InMemoryShowInputRosterStore();
            }
        }
        try
        {
            var folder = Windows.Storage.ApplicationData.Current.LocalFolder.Path;
            return new FileShowInputRosterStore(folder);
        }
        catch (Exception)
        {
            // No packaged ApplicationData (e.g. unpackaged/test host) — fall back to a
            // local-folder JSON file when possible, otherwise in-memory.
            try
            {
                return new FileShowInputRosterStore(CoreVideoAppData.Root);
            }
            catch (Exception)
            {
                return new InMemoryShowInputRosterStore();
            }
        }
    }

    // LoadShowInputRoster / SaveShowInputRoster / InitializeShowInputEditors / RefreshShowInputEditors
    // (the signature-gated roster→editor projection) + the _showInputEditorsSignature gate moved to
    // ShowInputsCoordinator (PR3 strangler). Same-named private forwarders in
    // StudioViewModel.ShowInputs.cs keep the ~20 snapshot-apply call sites unchanged; the 0xc000027b
    // signature-gating + in-place diff-update + ISO re-projection are preserved exactly.

    private void OnShowInputChanged() => ScheduleShowInputRefresh();

    private void ScheduleShowInputRefresh()
    {
        if (_showInputRefreshScheduled)
        {
            return;
        }

        _showInputRefreshScheduled = true;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            _showInputRefreshScheduled = false;
            ApplyShowInputRefresh();
        }, "show-inputs.coalesced");
    }

    private void ApplyShowInputRefresh()
    {
        EnsureAssignedSlotsForInShow();

        var active = ShowInputs.Where(slot => slot.InShow).ToList();
        if (active.Count > ShowInputRosterService.MaxMultiviewBoxes)
        {
            using var _ = ShowInputWriteScope.Enter("refresh-truncate");
            foreach (var slot in active.Skip(ShowInputRosterService.MaxMultiviewBoxes))
            {
                slot.InShow = false;
            }
        }

        RefreshShowInputEditors();
        ObserveMukanaNameInputs(); // #1425: a local input assigned or removed can gain or lose a linked Mukana name
        RefreshMultiviewGridTiles();
        RefreshRoutingMatricesIfVisible();
        SchedulePreviewRoutingRefresh();
        QueueSelectedCaptureDevicesOnline();
        SaveShowInputRoster();
        // #1071: a slot binding is a Tiles member candidate (local sources), so the
        // member picker and its summary follow every roster edit, not only gallery edits.
        OnPropertyChanged(nameof(GalleryMemberChoices));
        OnPropertyChanged(nameof(GalleryMembershipSummary));
        var inShowCount = ShowInputs.Count(slot => slot.InShow);
        CommandStatus = $"Show input roster updated — {inShowCount} of {ShowInputRosterService.MaxShowInputs} sources on the multiviewer";
    }

    private void QueueSelectedCaptureDevicesOnline()
    {
        foreach (var deviceId in ShowInputs
                     .Where(slot => slot.InShow &&
                         (slot.Kind is ShowInputKind.Blackmagic or ShowInputKind.Aja or ShowInputKind.UvcWebcam or ShowInputKind.Screen or ShowInputKind.SrtIngest or ShowInputKind.Ndi or ShowInputKind.RtmpIngest) &&
                         !string.IsNullOrWhiteSpace(slot.CaptureDeviceId))
                     .Select(slot => slot.CaptureDeviceId!)
                     .Distinct(StringComparer.Ordinal))
        {
            var device = ResolveCaptureDevice(deviceId);
            if (device is null ||
                device.ConnectionState is CaptureConnectionState.Connected or CaptureConnectionState.Error ||
                !_captureAutoConnectInFlight.Add(deviceId))
            {
                continue;
            }

            _ = ConnectSelectedCaptureDeviceAsync(deviceId);
        }
    }

    private async Task ConnectSelectedCaptureDeviceAsync(string deviceId)
    {
        var enteredGate = false;
        try
        {
            await _captureConnectGate.WaitAsync().ConfigureAwait(false);
            enteredGate = true;
            await ConnectCaptureDeviceAsync(deviceId).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"capture: auto-connect failed {deviceId}: {ex.GetType().Name}: {ex.Message}");
        }
        finally
        {
            if (enteredGate)
            {
                _captureConnectGate.Release();
            }

            RunOnUiThread(() => _captureAutoConnectInFlight.Remove(deviceId));
        }
    }

    private MediaAsset? FindMediaAsset(string assetId) =>
        MediaBinGroups
            .SelectMany(group => group.Assets)
            .FirstOrDefault(candidate => string.Equals(candidate.Id, assetId, StringComparison.Ordinal));

    private MediaAsset? TryResolveRouteMediaAsset(SourceRoute route) =>
        route.Mode == SourceRouteMode.Fixed &&
        ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out var mediaAssetId)
            ? FindMediaAsset(mediaAssetId)
            : null;

    private IReadOnlyList<SourceRoute> GetResolvedProgramRoutes() =>
        GetMutableRoutes(ActiveSceneId)
            .Select(ResolveRouteFromShowInput)
            .ToList();

    public static string BuildProgramMediaRouteSignature(IReadOnlyList<SourceRoute> routes)
    {
        var mediaAssetIds = routes
            .Select(route =>
            {
                var resolved = route.Mode == SourceRouteMode.Fixed &&
                    ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out var mediaAssetId)
                        ? mediaAssetId
                        : null;
                return string.IsNullOrWhiteSpace(resolved) ? null : resolved;
            })
            .OfType<string>()
            .GroupBy(value => value, StringComparer.Ordinal)
            .Select(group => $"{group.Key}:{group.Count()}")
            .OrderBy(value => value, StringComparer.Ordinal)
            .ToList();

        return string.Join("|", mediaAssetIds);
    }

    public static bool HasPendingProgramMediaCue(
        IReadOnlyList<SourceRoute> programRoutes,
        IReadOnlyList<SourceRoute> previewRoutes) =>
        !string.Equals(
            BuildProgramMediaRouteSignature(programRoutes),
            BuildProgramMediaRouteSignature(previewRoutes),
            StringComparison.Ordinal);

    private static bool IsVisualMediaAsset(MediaAsset asset)
    {
        var kind = asset.Kind.ToLowerInvariant();
        if (kind.Contains("audio", StringComparison.Ordinal))
        {
            return false;
        }

        var extension = Path.GetExtension(asset.FilePath);
        return extension.Equals(".mp4", StringComparison.OrdinalIgnoreCase) ||
            extension.Equals(".mov", StringComparison.OrdinalIgnoreCase) ||
            extension.Equals(".webm", StringComparison.OrdinalIgnoreCase) ||
            extension.Equals(".png", StringComparison.OrdinalIgnoreCase) ||
            extension.Equals(".jpg", StringComparison.OrdinalIgnoreCase) ||
            extension.Equals(".jpeg", StringComparison.OrdinalIgnoreCase) ||
            extension.Equals(".gif", StringComparison.OrdinalIgnoreCase);
    }

    // sceneId is NULLABLE in practice even though the callers' properties are not:
    // the Sources-page scene ComboBox two-way-binds SelectedValue to PreviewSceneId,
    // and WinUI reports SelectedValue == null for an instant while ItemsSource is
    // being replaced (RefreshSceneItems). That null is written straight back into
    // PreviewSceneId, whose setter refreshes the canvas editor, which lands here —
    // and Dictionary.TryGetValue(null) THROWS ArgumentNullException like an indexer,
    // it does not return false. Crash repro: click "Tiles" on the Scenes tab.
    // Same family as the SourcesInputsPage role-ComboBox crash (see CLAUDE.md).
    // This guard stops the crash; the real fix is to stop the two-way binding
    // writing null into PreviewSceneId at all.
    private MediaAsset? ResolveSceneBackgroundAsset(string? sceneId)
    {
        if (string.IsNullOrEmpty(sceneId))
        {
            return null;
        }

        if (!_sceneBackgroundAssetIds.TryGetValue(sceneId, out var assetId))
        {
            return null;
        }

        var asset = FindMediaAsset(assetId);
        return asset is not null && IsVisualMediaAsset(asset) ? asset : null;
    }

    private void PruneMissingSceneBackgrounds()
    {
        SceneBackgroundSelectionService.PruneMissingBackgrounds(
            _sceneBackgroundAssetIds,
            FindMediaAsset,
            IsVisualMediaAsset);
    }

    private void RefreshSceneBackgroundSelection()
    {
        _refreshingSceneBackgroundSelection = true;
        try
        {
            PreviewSceneBackgroundAssetId = _workspacePreviewScene?.Id==PreviewSceneId ? WorkspaceBackgroundId : SceneBackgroundSelectionService.ResolveSelectedAssetId(
                PreviewScene.Id,
                _sceneBackgroundAssetIds,
                FindMediaAsset,
                IsVisualMediaAsset);
        }
        finally
        {
            _refreshingSceneBackgroundSelection = false;
        }

        NotifySceneBackgroundChanged();
    }

    private void NotifySceneBackgroundChanged()
    {
        OnPropertyChanged(nameof(PreviewSceneBackgroundAssetId));
        OnPropertyChanged(nameof(PreviewSceneBackgroundAsset));
        OnPropertyChanged(nameof(ProgramSceneBackgroundAsset));
        OnPropertyChanged(nameof(SuperSourceBackgroundSummary));
    }

    private MediaCoreSceneBackgroundWire? BuildSceneBackgroundWire(string sceneId,bool preview=false)
    {
        var asset = preview ? PreviewSceneBackgroundAsset : ResolveSceneBackgroundAsset(sceneId);
        return asset is null
            ? null
            : new MediaCoreSceneBackgroundWire(
                asset.Id,
                asset.Name,
                asset.Kind,
                asset.PlaybackPath,
                Playing: true);
    }

    private IReadOnlyList<MediaBinGroup> ApplyMediaSelection(IReadOnlyList<MediaBinGroup> groups) =>
        groups.Select(group => new MediaBinGroup
        {
            Kind = group.Kind,
            Label = group.Label,
            Assets = group.Assets.Select(asset => WithGpuCopyState(new MediaAsset
            {
                Id = asset.Id,
                Name = asset.Name,
                Kind = asset.Kind,
                DurationMs = asset.DurationMs,
                NaturalWidth = asset.NaturalWidth,
                NaturalHeight = asset.NaturalHeight,
                RelativePath = asset.RelativePath,
                FilePath = asset.FilePath,
                FileType = asset.FileType,
                // #1670: a GPU copy ready while its clip is on Program is held (the original keeps playing) until it leaves.
                PlaybackPath = _gpuCopyHeld.Contains(asset.Id) ? null : asset.PlaybackPath,
                GpuCopyHeld = _gpuCopyHeld.Contains(asset.Id) && (asset.UsesGpuCopy || asset.GpuCopyHeld),
                GpuDecode = asset.GpuDecode,
                VideoTrack = asset.VideoTrack,
                IsSelected = string.Equals(asset.Id, SelectedMediaAssetId, StringComparison.Ordinal),
                // Real on-air state, read from the CORE's rows (#535 slice 3b): a rolling Program
                // clip that is not the current selection still shows as playing, and tapping its
                // row pauses it. Off-Program audition playback is shell-local, so it still reads
                // from the selection flag. The SAME expression the snapshot-rate scalar refresh
                // uses, so an operator rebuild and a poll can never disagree about a row.
                IsPlaying = MediaBinPlaybackProjection.ResolveBinRowIsPlaying(
                    asset.Id,
                    asset.SupportsPlayback,
                    LatestMediaSources,
                    SelectedMediaAssetId,
                    SelectedMediaAssetPlaying)
            }, asset)).ToList()
        }).ToList();

    private void RefreshRoutingMatricesIfVisible()
    {
        if (ActiveTab != StudioTab.Routing)
        {
            return;
        }

        BuildAudioRoutingMatrix();
        BuildVideoRoutingMatrix();
    }

    private void EnsureAssignedSlotsForInShow()
    {
        // NEVER INVENT A SOURCE (owner-reported, 2026-08-09: "sources 1 and 2
        // keep flipping back to the local cameras"). This used to stuff the
        // first participant — or the first connected capture device, i.e. the
        // operator's webcams — into ANY in-show slot without an assignment, and
        // it runs at the top of every roster refresh: unassigning a slot put a
        // webcam straight back within a second. It was the second, more
        // aggressive sibling of the auto-assign refill fixed earlier today.
        // An in-show slot with nothing assigned has nothing to show — it leaves
        // the show. Sources appear in slots by OPERATOR action (the picker) or
        // by roster auto-assign of NEWCOMERS, never by this fallback.
        using var _ = ShowInputWriteScope.Enter("refresh-leave-show");
        foreach (var slot in ShowInputs.Where(slot => slot.InShow && !slot.IsAssigned))
        {
            slot.InShow = false;
        }
    }

    // Screens connect CORE-side and ONLY on operator intent; but intent is
    // expressed by ASSIGNMENT (any picker path), not by a connect button - an
    // assigned screen that is not streaming is always wrong (owner-reported:
    // screen in the multiviewer, no frames). Idempotent; in-flight guarded.
    private readonly HashSet<string> _screenConnectsInFlight = [];

    private void EnsureAssignedScreensConnected()
    {
        foreach (var device in CaptureDevices)
        {
            if (!ShowInputRosterService.UsesNativeCaptureSession(device) ||
                device.ConnectionState == CaptureConnectionState.Connected ||
                _screenConnectsInFlight.Contains(device.Id))
            {
                continue;
            }
            var assigned = ShowInputs.Any(slot =>
                string.Equals(slot.CaptureDeviceId, device.Id, StringComparison.Ordinal));
            if (!assigned)
            {
                continue;
            }
            _screenConnectsInFlight.Add(device.Id);
            LaunchLog.Write($"capture: auto-connecting assigned screen {device.Id}");
            _ = ConnectAssignedScreenAsync(device.Id);
        }
    }

    private async Task ConnectAssignedScreenAsync(string deviceId)
    {
        try
        {
            await ConnectCaptureDeviceAsync(deviceId).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"capture: screen auto-connect failed {deviceId}: {ex.Message}");
        }
        finally
        {
            RunOnUiThread(() => _screenConnectsInFlight.Remove(deviceId));
        }
    }

    // Lifecycle L2: take a device offline - stop its core session (WGC/SRT),
    // unassign every slot that references it, refresh. Webcams using the WinUI
    // MediaCapture bridge keep their existing capture-toggle path; this covers
    // the core-session kinds (screens today).
    // Lifecycle L2 take-offline body moved to ShowInputsCoordinator (PR3 strangler). This stays the
    // generated [RelayCommand] (TakeCaptureDeviceOfflineCommand) so XAML x:Bind is unchanged.
    [RelayCommand]
    private Task TakeCaptureDeviceOfflineAsync(string deviceId) =>
        _showInputsCoordinator.TakeCaptureDeviceOfflineAsync(deviceId);

    // Lifecycle L1: operator-facing unassign (button on each Show Input row). Body moved to
    // ShowInputsCoordinator (PR3 strangler); this stays the generated [RelayCommand].
    [RelayCommand]
    private void UnassignShowInput(ShowInputSlotViewModel editor) =>
        _showInputsCoordinator.UnassignShowInput(editor);

    // Lifecycle L1: startup/refresh ghost sweep - parked slots whose source is
    // gone or which duplicate a lower slot get cleared automatically, LOGGED.
    private void SweepGhostShowInputAssignments()
    {
        using var _ = ShowInputWriteScope.Enter("ghost-sweep");
        var swept = 0;
        foreach (var slot in ShowInputs)
        {
            if (slot.InShow || !slot.IsAssigned)
            {
                continue;
            }
            if (IsShowInputSourceStale(slot) || IsDuplicateShowInputAssignment(slot))
            {
                LaunchLog.Write(string.Format("lifecycle: sweep ghost slot {0} (kind={1} cap={2} pid={3})",
                    slot.SlotNumber, slot.Kind, slot.CaptureDeviceId ?? "-", slot.ParticipantId ?? "-"));
                slot.Kind = ShowInputKind.Unassigned;
                swept++;
            }
        }

        // Lifecycle L7 (source-lifecycle-spec): persist the cleaned roster so
        // ghosts never survive two sessions. Without this, the sweep cleared
        // slots at runtime but the stale records stayed in the JSON file and
        // came back on every launch (the exact accumulation that produced the
        // 8-ghost roster the owner hit).
        if (swept > 0)
        {
            LaunchLog.Write(string.Format("lifecycle: persistence GC rewrote roster after {0} ghost(s)", swept));
            SaveShowInputRoster();
        }
    }

    // A slot is STALE when its assigned source no longer exists anywhere we
    // can see - the device left the roster or the participant left the call.
    private bool IsShowInputSourceStale(ShowInputSlot slot)
    {
        if (!slot.IsAssigned)
        {
            return false;  // empty, not stale (handled by the free-slot search)
        }
        if (!string.IsNullOrWhiteSpace(slot.CaptureDeviceId))
        {
            return CaptureDevices.All(d => !string.Equals(d.Id, slot.CaptureDeviceId, StringComparison.Ordinal));
        }
        if (!string.IsNullOrWhiteSpace(slot.ParticipantId))
        {
            return RoomVideoParticipants.All(p => !string.Equals(p.Id, slot.ParticipantId, StringComparison.Ordinal));
        }
        return false;
    }

    private bool IsDuplicateShowInputAssignment(ShowInputSlot slot)
    {
        if (!slot.IsAssigned)
        {
            return false;
        }
        return ShowInputs.Any(other =>
            other.SlotNumber < slot.SlotNumber &&
            other.IsAssigned &&
            string.Equals(other.CaptureDeviceId, slot.CaptureDeviceId, StringComparison.Ordinal) &&
            string.Equals(other.ParticipantId, slot.ParticipantId, StringComparison.Ordinal));
    }

    private void AssignConnectedCaptureDeviceToShowInput(CaptureDevice device)
    {
        using var _ = ShowInputWriteScope.Enter("device-connect");
        var targetKind = ResolveShowInputKind(device);
        LaunchLog.Write(string.Format("assign: {0} kind={1} slots={2} freeInShow={3} freeParked={4}", device.Id, targetKind,
            ShowInputs.Count,
            ShowInputs.Count(s => s.InShow && !s.IsAssigned),
            ShowInputs.Count(s => !s.InShow && !s.IsAssigned)));
        var existing = ShowInputs.FirstOrDefault(slot =>
            slot.Kind == targetKind &&
            string.Equals(slot.CaptureDeviceId, device.Id, StringComparison.Ordinal));
        if (existing is not null)
        {
            existing.InShow = true;
            return;
        }

        var slot = ShowInputs.FirstOrDefault(slot => slot.InShow && !slot.IsAssigned) ??
            ShowInputs.FirstOrDefault(slot => !slot.InShow && !slot.IsAssigned) ??
            // Lifecycle reclaim: slots hold assignments forever (nothing cleans
            // up when a device/participant disappears), so a full roster of
            // GHOSTS silently blocked every new source (owner-reported: ten
            // stale slots, freeParked=0). Reuse a slot whose source no longer
            // exists - parked ones first, then in-show ghosts.
            ShowInputs.FirstOrDefault(slot => !slot.InShow && IsShowInputSourceStale(slot)) ??
            // Duplicate ghosts: persistence-era damage left MANY parked slots
            // pointing at one device (rig-measured: 8 of 10 on the same cam).
            // A parked duplicate of a lower slot is always reclaimable.
            ShowInputs.FirstOrDefault(slot => !slot.InShow && IsDuplicateShowInputAssignment(slot)) ??
            ShowInputs.FirstOrDefault(slot => IsShowInputSourceStale(slot));
        if (slot is null)
        {
            LaunchLog.Write(string.Format("assign: {0} REJECTED - all {1} slots hold live sources", device.Id, ShowInputs.Count));
            foreach (var s in ShowInputs)
            {
                LaunchLog.Write(string.Format("assign: slot{0} kind={1} cap={2} pid={3} inShow={4}", s.SlotNumber, s.Kind, s.CaptureDeviceId ?? "-", s.ParticipantId ?? "-", s.InShow));
            }
            CommandStatus = "All Show Inputs are assigned to live sources. Unassign one on the Inputs tab first.";
            return;
        }
        LaunchLog.Write(string.Format("assign: {0} -> slot {1}", device.Id, slot.SlotNumber));

        slot.Kind = targetKind;
        slot.CaptureDeviceId = device.Id;
        slot.InShow = true;
    }

    private static ShowInputKind ResolveShowInputKind(CaptureDevice device) =>
        ShowInputRosterService.InferCaptureDeviceKind(device);

    private static bool IsVirtualSrtIngestDevice(CaptureDevice device) =>
        string.Equals(device.Vendor, "srt", StringComparison.OrdinalIgnoreCase);

    private void RefreshMultiviewGridTiles()
    {
        // MUST run on the UI thread: it assigns MultiviewGridTiles (x:Bound to the grid's
        // ItemsRepeater) + OnPropertyChanged, and reads UI-owned collections (ShowInputs,
        // RoomParticipantsForInputs, MultiviewTiles). It is called from ~20 sites including the
        // roster/active-speaker churn path (~1.3x/s under a live meeting); if even one
        // fires off the UI thread the bound-prop set is a native fail-fast
        // (CoreMessagingXP +0x93b66 / 0xc000027b, no managed stack — reproduced under
        // sustained multi-participant churn). Marshal here so every caller is safe; runs
        // inline when already on the UI thread.
        if (!_dispatcher.HasThreadAccess)
        {
            UiDispatch.Run(_dispatcher, RefreshMultiviewGridTiles, "RefreshMultiviewGridTiles");
            return;
        }

        // Resolve Zoom slots against the FULL in-room roster (RoomParticipantsForInputs), not
        // the video-only subset (RoomVideoParticipants). The Sources picker assigns from the
        // full roster, so a slot can be bound to a participant whose camera is momentarily off.
        // Resolving here against the video-only list silently dropped that slot from the
        // multiview, and because the grid packs sequentially every later slot then shifted -
        // surfacing as the reported "wrong / stale / missing source". Passing the full roster
        // lets ToSurfaceTile emit a waiting/video-off placeholder in the slot's own position,
        // so the operator's routing is honored deterministically and matches the Sources screen.
        // Live video frames still flow from MultiviewTiles, which is built from the video-only
        // participants, so a camera-on participant still gets their live surface.
        var tiles = ShowInputRosterService.BuildMultiviewTiles(
            ShowInputs,
            RoomParticipantsForInputs,
            CaptureDevices,
            MultiviewTiles,
            _surfaces.CaptureDeviceSurfaces,
            VisualMediaAssets).ToList();

        if (SelectedMediaAssetId is not null && FindMediaAsset(SelectedMediaAssetId) is { } asset)
        {
            tiles.Add(new ParticipantSurfaceTile
            {
                Participant = new Participant
                {
                    Id = $"media:{asset.Id}",
                    Name = asset.Name,
                    Title = asset.Kind,
                    Role = ParticipantRole.Guest,
                    Health = SelectedMediaAssetPlaying ? FeedHealth.Live : FeedHealth.VideoOff
                },
                Surface = VideoSurfaceState.MediaAssetPreview(
                    $"media:{asset.Id}",
                    asset.Name,
                    asset.PlaybackPath,
                    asset.Kind,
                    SelectedMediaAssetPlaying,
                    naturalSourceWidth: asset.NaturalWidth,
                    naturalSourceHeight: asset.NaturalHeight),
                SourceIndex = tiles.Count + 1
            });
        }

        MultiviewGridTiles = tiles;
        OnPropertyChanged(nameof(MultiviewHeader));

        // The Show Input roster also drives the core-composited GPU multiview. These are the
        // structural-change points, so (re)send set-multiview-layout here (deduped). The old
        // per-tile CPU multiview is retired — MultiviewGridTiles now only feeds the header count.
        SyncMultiviewLayoutIfChanged();
    }

    private void RefreshOutputStatus()
    {
        // Recording/streaming run against the always-on core, so reflect the live snapshot
        // whenever the core is running — capture does not have to be subscribed.
        if (_bridge.Running && _bridge.LastSnapshot is { } snapshot)
        {
            OutputStatus = MediaCoreBridgeService.SummarizeOutputs(snapshot);
            OutputSessionStatus = LiveProductionSync.SummarizeOutputSession(snapshot);
            NotifyShowReadinessChanged();
            return;
        }

        if (!Recording && !Streaming)
        {
            OutputStatus = "Outputs idle";
            OutputSessionStatus = "Outputs idle";
            NotifyShowReadinessChanged();
            return;
        }

        var localStatus = LiveProductionSync.SummarizeLocalOutputs(Recording, Streaming);
        OutputStatus = localStatus;
        OutputSessionStatus = localStatus;
        NotifyShowReadinessChanged();
    }

    private void RefreshTransportState()
    {
        MagicScene.RefreshTransportAutomationState();
        Transport.ApplyMeetingState(Settings.IsInMeeting);

        if (_bridge.Running && _bridge.LastSnapshot is { } snapshot)
        {
            Transport.ApplySnapshot(
                snapshot,
                snapshot.Recording?.Active == true,
                LiveProductionSync.IsStreamingLive(snapshot),
                ResolveProgramResolutionLabel(snapshot),
                MasterLimiterEnabled);
            NotifyShowReadinessChanged();
            return;
        }

        Transport.ApplyIdleState(Recording, Streaming, ProgramResolutionLabel);
        ResetColdTake();
        NotifyShowReadinessChanged();
    }

    private void NotifyShowReadinessChanged()
    {
        OnPropertyChanged(nameof(SetupProgressSummary));
        OnPropertyChanged(nameof(ShowReadinessSummary));
        OnPropertyChanged(nameof(ShowStatusSummary));
    }

    private static string ResolveProgramResolutionLabel(NativeMediaCoreStateSnapshot snapshot) =>
        TransportStatusFormatter.ResolveProgramResolutionLabel(snapshot);

    public string SceneRailSummary =>
        $"{Scenes.Count} scenes · PGM {ProgramScene.Name} · PVW {PreviewScene.Name}";

    public string SceneRailDisplaySummary =>
        $"{VisibleScenes.Count} scenes - PGM {ProgramSceneSummary} - PVW {PreviewSceneSummary}";

    private IReadOnlyList<Scene> VisibleScenes =>
        Scenes
            .Where(scene => !IsInternalMultiviewSoloScene(scene.Id))
            .ToList();

    private void RefreshSceneItems()
    {
        RefreshSceneHotkeys();
        SceneItems = VisibleScenes
            .Select((scene, index) => (scene, index, tally: SceneRailTally.Of(scene.Id, ColdTake, ActiveSceneId, PreviewSceneId)))
            .Select(row => new SceneDisplayItem
            {
                Scene = row.scene,
                Id = row.scene.Id,
                ThumbnailRects = SceneWorkspacePolicy.ThumbnailRects(row.scene, GetMutableRoutes(row.scene.Id)),
                SlotNumber = row.index + 1,
                // Lossless cold cut Task 7: the red tally follows the scene the core reports on air
                // (the outgoing one while a cold Take holds), else ActiveSceneId on an older core.
                IsOnProgram = row.tally.IsOnProgram,
                IsOnPreview = row.tally.IsOnPreview,
                CanRemove = CanRemoveScene(row.scene.Id),
                SelectCommand = SelectSceneCommand,
                RemoveCommand = RemoveSceneCommand,
                DuplicateCommand = DuplicateSceneCommand
            })
            .ToList();
        OnPropertyChanged(nameof(SceneItems));
        OnPropertyChanged(nameof(SceneRailDisplaySummary));
        RefreshShareCue();
    }

    private static bool IsInternalMultiviewSoloScene(string sceneId) =>
        string.Equals(sceneId, MultiviewSoloSceneAId, StringComparison.Ordinal) ||
        string.Equals(sceneId, MultiviewSoloSceneBId, StringComparison.Ordinal);

    // #1070: catalog scenes are removable like custom ones. The on-air scene and the
    // last visible scene are the only protected ones (SceneCatalogPolicy).
    private bool CanRemoveScene(string sceneId) => SceneRemovalRefusal(sceneId) is null;

    internal string? SceneRemovalRefusalFor(string sceneId) => SceneRemovalRefusal(sceneId);

    private string? SceneRemovalRefusal(string sceneId) =>
        SceneCatalogPolicy.RemovalRefusal(
            sceneId,
            ActiveSceneId,
            VisibleScenes.Count,
            IsInternalMultiviewSoloScene(sceneId));

    private string ResolveOnAirSceneLabel(string sceneId)
    {
        if (!IsInternalMultiviewSoloScene(sceneId))
        {
            return Scenes.FirstOrDefault(scene => scene.Id == sceneId)?.Name ?? "Unknown";
        }

        var route = GetMutableRoutes(sceneId).FirstOrDefault();
        if (route is null)
        {
            return "Manual one-up";
        }

        var sourceLabel = ResolveRouteSourceLabel(route);
        return string.IsNullOrWhiteSpace(sourceLabel)
            ? "Manual one-up"
            : $"Manual one-up: {sourceLabel}";
    }

    private string? ResolveRouteSourceLabel(SourceRoute route)
    {
        if (route.Mode == SourceRouteMode.CaptureDevice)
        {
            return route.CaptureDeviceId is { Length: > 0 } deviceId
                ? CaptureDevices.FirstOrDefault(device =>
                    string.Equals(device.Id, deviceId, StringComparison.Ordinal)) is { } device
                    ? $"{device.Name} - {device.FormatLabel}"
                    : deviceId
                : "Capture input";
        }

        if (route.ParticipantId is { Length: > 0 } participantId)
        {
            return RoomVideoParticipants.FirstOrDefault(participant =>
                string.Equals(participant.Id, participantId, StringComparison.Ordinal))?.Name ?? participantId;
        }

        return route.Mode switch
        {
            SourceRouteMode.ActiveSpeaker => "Active speaker",
            SourceRouteMode.ScreenShare => "Screen share",
            SourceRouteMode.Spotlight => "Spotlight",
            _ => null
        };
    }

    private void InitializeSceneRoutes()
    {
        foreach (var scene in Scenes)
        {
            if (_sceneRoutes.ContainsKey(scene.Id)) continue;
            _sceneRoutes[scene.Id] = SceneRoutingService
                .GetStarterRoutes(scene)
                .Select(route => route.Clone())
                .ToList();
        }
    }

    // TOTAL BY CONSTRUCTION — this had TWO ways to kill the process, and both
    // have been observed in the wild:
    //   * a null sceneId  -> Dictionary.TryGetValue THROWS ArgumentNullException
    //     (it does not return false, unlike what the non-nullable parameter
    //     suggests). Crash 2026-08-16 07:18: changing an SRT ingest Mode fires
    //     OnSrtIngestSourcePropertyChanged -> RefreshPreviewRoutingState ->
    //     RefreshSceneCompositionState -> here, with no preview scene selected.
    //   * an UNKNOWN sceneId -> Scenes.First throws InvalidOperationException
    //     ("Sequence contains no matching element"), which is the 2026-08-15
    //     14:05 unhandled entry in launch.log.
    // A caller asking for the routes of no scene, or of a scene that is gone,
    // gets an empty list — that is the honest answer and it cannot take the app
    // down. Nothing is cached for those cases, so a scene appearing later still
    // builds its defaults normally.
    private List<SourceRoute> GetMutableRoutes(string? sceneId)
    {
        if (string.IsNullOrEmpty(sceneId))
        {
            return [];
        }

        if (!_sceneRoutes.TryGetValue(sceneId, out var routes))
        {
            var scene = Scenes.FirstOrDefault(item => item.Id == sceneId);
            if (scene is null)
            {
                return [];
            }

            routes = SceneRoutingService
                .GetStarterRoutes(scene)
                .Select(route => route.Clone())
                .ToList();
            _sceneRoutes[sceneId] = routes;
        }

        return routes;
    }

    // S2b (scenes redesign, pitfall A): when the cued PREVIEW scene is the same
    // scene that is LIVE on program, `_sceneRoutes[id]` is one shared list —
    // canvas edits previously mutated PROGRAM in real time. Editing paths now
    // go through this accessor: for a live scene it hands out a DRAFT copy, so
    // program stays untouched until "Update scene" commits it. The preview
    // sync context reads the draft too, so the preview bus (and the canvas)
    // show the edit as it is made while air stays stable.
    private List<SourceRoute>? _livePreviewDraft;
    private string? _livePreviewDraftSceneId;

    private List<SourceRoute> GetPreviewEditableRoutes()
    {
        if (!string.Equals(PreviewSceneId, ActiveSceneId, StringComparison.Ordinal))
        {
            if(_workspacePreviewScene?.Id!=PreviewSceneId){DiscardLivePreviewDraft();return GetMutableRoutes(PreviewSceneId);}
        }

        if (_livePreviewDraft is null ||
            !string.Equals(_livePreviewDraftSceneId, PreviewSceneId, StringComparison.Ordinal))
        {
            _livePreviewDraft = GetMutableRoutes(PreviewSceneId)
                .Select(route => route.Clone())
                .ToList();
            _livePreviewDraftSceneId = PreviewSceneId;
        }

        return _livePreviewDraft;
    }

    // Read-only companion for sync-context building: returns the draft when one
    // is valid for the current preview scene, else the stored routes — with ZERO
    // side effects. BuildProductionSyncContext runs on the spine-sync background
    // thread as well as the UI thread; the editable accessor above mutates draft
    // state and (via DiscardLivePreviewDraft) raises binding notifications, which
    // throw RPC_E_WRONG_THREAD (0x8001010E) off the UI thread — that killed every
    // spine payload and silently stopped Zoom capture requests (#291 regression).
    private List<SourceRoute> GetPreviewRoutesForSync()
    {
        var draft = _livePreviewDraft;
        if (draft is not null &&
            string.Equals(_livePreviewDraftSceneId, PreviewSceneId, StringComparison.Ordinal) &&
            (string.Equals(PreviewSceneId, ActiveSceneId, StringComparison.Ordinal)||_workspacePreviewScene?.Id==PreviewSceneId))
        {
            return draft;
        }

        return GetMutableRoutes(PreviewSceneId);
    }

    private void DiscardLivePreviewDraft()
    {
        _livePreviewDraft = null;
        _livePreviewDraftSceneId = null;
        // Binding notifications must land on the UI thread; this can be reached
        // from non-UI callers (defense-in-depth for the 0x8001010E class above).
        RunOnUiThread(() =>
        {
            OnPropertyChanged(nameof(CanTake));
            TakeCommand.NotifyCanExecuteChanged();
        });
    }

    // Commits the live-scene draft into the stored scene (called by the Update
    // path after CopyPreviewRoutesToScene lands the routes).
    private void CommitLivePreviewDraft() => DiscardLivePreviewDraft();

    private void SchedulePreviewRoutingRefresh()
    {
        if (_previewRoutingRefreshScheduled)
        {
            return;
        }

        _previewRoutingRefreshScheduled = true;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            _previewRoutingRefreshScheduled = false;
            RefreshPreviewRoutingState();
        }, "preview-routing.coalesced");
    }

    private void RefreshPreviewRoutingState()
    {
        RefreshSceneBackgroundSelection();
        RefreshSceneCompositionState(PreviewScene, PreviewSceneId, isPreview: true);
        RefreshSceneCompositionState(ProgramScene, ActiveSceneId, isPreview: false);
    }

    public void SetCanvasInteractionActive(bool isActive) =>
        _canvasInteractionActive = isActive;

    private void RefreshSceneCompositionState(Scene scene, string sceneId, bool isPreview)
    {
        // Preview may be editing a draft of the on-air scene. Refreshing from the
        // stored program routes here silently erased newly added overlay layers.
        var mutableRoutes = isPreview ? GetPreviewEditableRoutes() : GetMutableRoutes(sceneId);
        if (scene.DynamicGallery is not null)
        {
            ReconcileDynamicGalleryRoutes(scene, mutableRoutes);
        }
        var defaults = SceneRoutingService.GetRouteDefaults(
            scene,
            mutableRoutes,
            RoomVideoParticipants);

        if (scene.DynamicGallery is null && mutableRoutes.Count>0)
        {
            ReconcileRoutes(mutableRoutes, defaults);
            SceneCanvasLayoutService.EnsureCanvasRects(mutableRoutes, scene.Layout, ShowInputs);
        }
        var workingRoutes = mutableRoutes.Select(ResolveRouteFromShowInput).ToList();

        if (isPreview)
        {
            SyncPreviewCanvasLayers(mutableRoutes);
            PublishPreviewCompositionState(scene, workingRoutes);
        }
        else
        {
            var sceneTiles = BuildSceneTiles(scene, workingRoutes, isProgramScene: true);
            ProgramSceneRoutes = workingRoutes;
            ProgramSceneTiles = sceneTiles;
            OnPropertyChanged(nameof(ProgramSceneRoutes));
            OnPropertyChanged(nameof(ProgramSceneTiles));
            OnPropertyChanged(nameof(ProgramSceneBackgroundAsset));
            OnPropertyChanged(nameof(StudioLowerThirdCompactStatus));
            OnPropertyChanged(nameof(StudioLowerThirdSourceLabel));
            OnPropertyChanged(nameof(StudioLowerThirdToolTip));
            UpdateProgramLowerThirdKey(ResolveProgramLowerThirdSource(workingRoutes));
        }
    }

    // Upgrade older wall scenes by retiring their shell-generated routes. The
    // workspace explicitly marks authored layers; those survive alongside Tiles.
    private void ReconcileDynamicGalleryRoutes(Scene scene, List<SourceRoute> routes)
    {
        if (scene.DynamicGallery is null || _canvasInteractionActive)
        {
            return;
        }

        routes.RemoveAll(route => !SceneWorkspacePolicy.IsAuthoredRoute(scene,route));
    }

    /// <summary>
    /// Flattens <see cref="TilesLayerPayloadBuilder"/>'s output into the MediaCore-project
    /// wire record <see cref="MediaCoreTilesLayerWire"/> for a scene-sync command. Null for
    /// any non-gallery scene (TilesLayerPayloadBuilder.Build returns null).
    /// </summary>
    private MediaCoreTilesLayerWire? BuildTilesLayerWire(Scene scene)
    {
        var routedSourceIds = TilesLocalSourcePolicy.RoutedSourceIds(ShowInputs);
        var payload = TilesLayerPayloadBuilder.Build(
            scene, RoomVideoParticipants, routedSourceIds, RoomParticipantsForInputs, CurrentTilesMeetingId(),
            // #1071: in-show slots bound to a local source with video are eligible too.
            localVideoSourceIds: TilesLocalVideoSources().Select(source => source.Id).ToList(),
            mukanaHandMembers: MukanaHandMembersFor(scene));
        return TilesLayerWire.From(payload);
    }

    // RE-ENTRANCY GUARD — without it this recurses until the stack dies (crash
    // repro 2026-08-16: a live meeting, Sources tab, a Tiles scene selected;
    // dump CoreVideoPro.WinUI.exe.38368.dmp is c00000fd STACK OVERFLOW with
    // RECURRING_STACK across Update_ViewModel_GalleryTileAspect →
    // Selector.set_SelectedValue → the setter → here).
    // The cycle: a Gallery* setter calls UpdateGallery, which raises
    // PropertyChanged for EVERY gallery property; XAML pushes the value into the
    // ComboBox's SelectedValue; that binding is Mode=TwoWay, so it writes the
    // value straight back into the setter, which calls UpdateGallery again.
    // WinUI does not short-circuit the echo, so nothing terminates it.
    // Dropping the re-entrant write is correct: it is the binding echoing back a
    // value the model already holds.
    // Third instance of the Selector.SelectedValue + x:Bind family in this
    // codebase (SourcesInputsPage role ComboBox; the scene ComboBox writing null
    // into PreviewSceneId). See CLAUDE.md.
    private readonly GalleryEditGuard _galleryEditGuard = new();

    private void UpdateGallery(Action<DynamicGallerySettings> update)
    {
        _galleryEditGuard.TryEdit(() =>
        {
            // Binding hydration must not initialize a draft or mutate bound
            // layers before the echo guard rejects it (#889).
            EnsureWorkspaceDraft();
            if (PreviewScene.DynamicGallery is { } settings)
            {
                UpdateGalleryCore(settings, update);
            }
        });
    }

    private void UpdateGalleryCore(DynamicGallerySettings settings, Action<DynamicGallerySettings> update)
    {
        update(settings);
        var routes = GetPreviewEditableRoutes();
        ReconcileDynamicGalleryRoutes(PreviewScene, routes);
        NotifyDynamicGalleryPropertiesChanged();
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(PreviewScene, routes.Select(ResolveRouteFromShowInput).ToList());
        CommandStatus = $"{PreviewScene.Name} gallery updated on Preview";
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
        NotifyWorkspaceContentChanged();
    }

    private void NotifyDynamicGalleryPropertiesChanged()
    {
        // Selection refresh also writes model values into TwoWay controls.
        // Suppress echoed edits while preserving an outer UpdateGallery scope.
        _galleryEditGuard.Notify(() =>
        {
            OnPropertyChanged(nameof(IsPreviewDynamicGallery));
            // #476: the pickers and swatches are projections of the hex values,
            // so they ride the same notification every gallery edit already
            // raises. Without this, typing a hex code leaves the swatch stale.
            OnPropertyChanged(nameof(GalleryBackgroundPickerColor));
            OnPropertyChanged(nameof(GalleryBackgroundSwatch));
            OnPropertyChanged(nameof(GalleryBorderPickerColor));
            OnPropertyChanged(nameof(GalleryBorderSwatch));
            OnPropertyChanged(nameof(GalleryGlowPickerColor));
            OnPropertyChanged(nameof(GalleryGlowSwatch));
            OnPropertyChanged(nameof(GalleryMembershipMode));
            RefreshMukanaHandsPanel(clearMessage: true);
            OnPropertyChanged(nameof(GalleryMembershipSummary));
            OnPropertyChanged(nameof(GalleryMemberChoices));
            OnPropertyChanged(nameof(GalleryMaxTiles));
            OnPropertyChanged(nameof(GalleryTileAspect));
            OnPropertyChanged(nameof(GalleryCustomAspectRatio));
            OnPropertyChanged(nameof(GalleryGutterPercent));
            OnPropertyChanged(nameof(GalleryMarginPercent));
            OnPropertyChanged(nameof(GalleryBorderShape));
            OnPropertyChanged(nameof(GalleryBorderColor));
            OnPropertyChanged(nameof(GalleryBorderThickness));
            OnPropertyChanged(nameof(GalleryCornerRadius));
            OnPropertyChanged(nameof(GalleryBackgroundColor));
            LoadGalleryTileEditor();
            OnPropertyChanged(nameof(GalleryGlowColor));
            OnPropertyChanged(nameof(GalleryGlowSize));
            OnPropertyChanged(nameof(GalleryGlowIntensity));
            OnPropertyChanged(nameof(GalleryGlowSoftness));
            OnPropertyChanged(nameof(GalleryAnimateLayout));
            OnPropertyChanged(nameof(GalleryAnimationDurationMs));
            OnPropertyChanged(nameof(GalleryNameEachTile));
        });
    }

    // NOT force: forcing re-ran the full building-out -> building-in slide on EVERY
    // refresh, and this fires ~continuously (snapshot applies, active-speaker changes,
    // scene refreshes call it from ~9 sites). That made the lower third perpetually slide
    // down-and-up (owner: "goes up and down") AND cancelled each new source's transition
    // before it could settle (owner: "isn't auto-updating as new people go into program").
    // Un-forced: a same-source refresh updates position/text in place with no animation;
    // only a genuine source change animates once. (2026-07-11)
    public void RefreshProgramLowerThirdKeyPosition() =>
        UpdateProgramLowerThirdKey(ResolveProgramLowerThirdSource(ProgramSceneRoutes));

    /// <summary>The legacy keyer was retired in 1.3 (P1 Task 10, #1166): instances are the only lower-third
    /// authority and the shell never enables key:lower-third. Whatever asked for a refresh, the key is driven hidden
    /// (a visible key left by an older path is cleared and synced once).</summary>
    internal static MediaCoreLowerThirdKeyWire? RetiredLegacyLowerThirdKey => null;

    private void UpdateProgramLowerThirdKey(LowerThirdSource? source, bool force = false)
    {
        _ = source; _ = force;
        _lowerThirdKeyTransitionCts?.Cancel();
        _lowerThirdTargetSourceId = string.Empty;
        if (!ProgramLowerThirdKey.IsVisible && !ProgramLowerThirdKey.Enabled) return;
        ProgramLowerThirdKey = LowerThirdKeyState.Hidden(Overlays.LowerThirdPosition);
        _ = TrySyncMediaCoreAsync();
    }

    public static async Task RetryLowerThirdPhaseSyncAsync(
        Func<Task> syncAttempt,
        CancellationToken cancellationToken,
        int retryDelayMs = 25)
    {
        ArgumentNullException.ThrowIfNull(syncAttempt);
        var delayMs = Math.Max(1, retryDelayMs);
        while (true)
        {
            cancellationToken.ThrowIfCancellationRequested();
            try
            {
                await syncAttempt().ConfigureAwait(false);
                return;
            }
            catch (MediaCoreSyncInFlightException)
            {
                await Task.Delay(delayMs, cancellationToken).ConfigureAwait(false);
            }
        }
    }

    public static int NormalizeLowerThirdTimingMs(double value) =>
        (int)Math.Round(
            double.IsFinite(value) ? Math.Clamp(value, 50, 2000) : 250,
            MidpointRounding.AwayFromZero);

    public static int RemainingLowerThirdPhaseDelayMs(long elapsedMs, double currentDurationMs) =>
        Math.Max(0, NormalizeLowerThirdTimingMs(currentDurationMs) - ClampElapsedToInt(elapsedMs));

    private static int ClampElapsedToInt(long value) =>
        value <= int.MinValue ? int.MinValue :
        value >= int.MaxValue ? int.MaxValue :
        (int)value;

    public static bool ShouldEnableProgramLowerThird(
        bool manuallyEnabled,
        ProductionMode productionMode,
        bool automationLowerThirdsEnabled,
        bool automationSuppressed,
        bool graphicLowerThirdEnabled) =>
        manuallyEnabled ||
        graphicLowerThirdEnabled ||
        (productionMode == ProductionMode.SetAndForget &&
         automationLowerThirdsEnabled &&
         !automationSuppressed);

    public static string FormatStudioLowerThirdActionLabel(bool isVisible) =>
        isVisible ? "LT out" : "LT in";

    public static string FormatLowerThirdPhaseLabel(string? phase) =>
        phase?.Trim().ToLowerInvariant() switch
        {
            "building-in" => "Building in",
            "building-out" => "Building out",
            "on-air" => "On",
            _ => "On"
        };

    private LowerThirdSource? ResolveProgramLowerThirdSource(IReadOnlyList<SourceRoute> workingRoutes)
    {
        // Working routes express intent; only native frame attribution tells us
        // which source actually occupies Program (including gallery/fallback).
        ObserveLowerThirdProgramIntent();
        var frame = _bridge.LastSnapshot?.ProgramFrame;
        if (!_lowerThirdFreshness.Accepts(frame)) return null;
        var source = RenderedLowerThirdSourceResolver.Resolve(ActiveSceneId,
            frame, _lowerThirdTargetSourceId,
            RoomVideoParticipants, CaptureDevices);
        if (source is null) return null;
        if (source.SourceId.StartsWith("capture:", StringComparison.Ordinal))
        {
            var device = CaptureDevices.FirstOrDefault(item => "capture:" + item.Id == source.SourceId);
            if (device is null) return null;
            return SourceWithOperatorText(source.SourceId,
                device.Name, string.Empty, string.Empty, false, false);
        }
        if (source.SourceId.StartsWith("media:", StringComparison.Ordinal))
        {
            // A media clip on Program (media-only test shows, stingers): its operator text is the
            // per-source name/title from Sources, like any other guest entry (owner, 2026-10-31).
            var (mediaName, mediaTitle) = GraphicsSourceText(source.SourceId, "Media");
            return SourceWithOperatorText(source.SourceId, mediaName, mediaTitle, string.Empty, false, false);
        }
        var participant = RoomVideoParticipants.FirstOrDefault(item => item.Id == source.ParticipantId);
        if (participant is null) return null;
        var isScreenShare = source.Kind == "screen-share";
        var lineTitle = isScreenShare ? "Screen share" : string.IsNullOrWhiteSpace(participant.Title) ? participant.RoleLabel : participant.Title;
        var lineOrg = string.IsNullOrWhiteSpace(participant.BreakoutRoomName) ? participant.RoleLabel : participant.BreakoutRoomName;
        // #1425: a matched guest's line is the Mukana location, as on the Guest rows (a screen share keeps its own label).
        if (!isScreenShare) (lineTitle, lineOrg) = OnAirNames.DefaultTitleOrg(_nameBook, source.SourceId, lineTitle, lineOrg);
        return SourceWithOperatorText(source.SourceId, participant.Name, lineTitle, lineOrg, participant.IsActiveSpeaker, isScreenShare);
    }

    private static void ReconcileRoutes(List<SourceRoute> mutableRoutes, IReadOnlyList<SourceRoute> defaults)
    {
        while (mutableRoutes.Count > defaults.Count)
        {
            mutableRoutes.RemoveAt(mutableRoutes.Count - 1);
        }

        while (mutableRoutes.Count < defaults.Count)
        {
            mutableRoutes.Add(defaults[mutableRoutes.Count].Clone());
        }

        for (var index = 0; index < defaults.Count; index++)
        {
            SceneRoutingService.ApplyRouteValues(mutableRoutes[index], defaults[index]);
        }
    }

    private void SyncPreviewCanvasLayers(IReadOnlyList<SourceRoute> routes)
    {
        if (!_canvasInteractionActive) SyncWorkspaceCanvasLayers(routes);
    }

    private void PublishPreviewCompositionState(Scene scene, IReadOnlyList<SourceRoute> workingRoutes)
    {
        PreviewSceneParticipants = SceneRoutingService.DescribeRouteAssignments(
            scene,
            workingRoutes,
            RoomVideoParticipants);

        PreviewRouteWarnings = SceneRoutingService
            .GetRouteWarnings(scene, workingRoutes, RoomVideoParticipants, HoldingProgramShare(scene.Id),
                RoomParticipantsForInputs.Any(p => p.IsScreenSharing), ShowInputs)
            .Take(3)
            .ToList();

        PreviewSceneRoutes = workingRoutes;
        PreviewSceneTiles = BuildSceneTiles(scene, workingRoutes, isProgramScene: false);
        OnPropertyChanged(nameof(PreviewRouteWarnings));
        OnPropertyChanged(nameof(HasPreviewRouteWarnings));
        OnPropertyChanged(nameof(PreviewSceneTiles));
        OnPropertyChanged(nameof(PreviewSceneRoutes));
        OnPropertyChanged(nameof(PreviewSceneBackgroundAsset));
        OnPropertyChanged(nameof(PreviewSceneParticipants));
        OnPropertyChanged(nameof(PreviewSlotCount));
        OnPropertyChanged(nameof(HasPreviewSlotEditors));
        OnPropertyChanged(nameof(SceneBuilderSlotSummary));
        OnPropertyChanged(nameof(CanTake));
        TakeCommand.NotifyCanExecuteChanged();
    }

    private IReadOnlyList<ParticipantSurfaceTile> BuildSceneTiles(
        Scene scene,
        IReadOnlyList<SourceRoute> routes,
        bool isProgramScene)
    {
        var tilesByParticipant = MultiviewTiles.ToDictionary(tile => tile.Participant.Id, tile => tile);
        var sceneTiles = new List<ParticipantSurfaceTile>();
        foreach (var route in routes)
        {
            if (ResolveRouteTile(route, tilesByParticipant, isProgramScene) is { } routeTile)
            {
                sceneTiles.Add(routeTile);
            }
        }

        if (sceneTiles.Count > 0)
        {
            return sceneTiles;
        }

        var participants = SceneRoutingService.GetSceneParticipants(scene, routes, RoomVideoParticipants);
        return participants
            .Select(participant => BuildParticipantSceneTile(participant, tilesByParticipant))
            .ToList();
    }

    private VideoSurfaceState ResolveLayerSurface(SourceRoute route, int index)
    {
        var resolved = ResolveRouteFromShowInput(route);
        var tilesByParticipant = MultiviewTiles.ToDictionary(tile => tile.Participant.Id, tile => tile);
        if (ResolveRouteTile(resolved, tilesByParticipant, isProgramScene: false) is { } tile)
        {
            return VideoSurfacePresentationRules.ToSceneLayerSurface(
                tile.Surface,
                index,
                $"{index + 1}. {tile.Participant.Name}");
        }

        return VideoSurfaceState.Waiting(
            VideoSurfaceKind.Multiview,
            VideoSurfacePresentationRules.SceneLayerPlaceholderKey(index),
            $"Source {index + 1}") with
            {
                DetailLine = resolved.Mode switch
                {
                    SourceRouteMode.ScreenShare => "Screen share will appear when available.",
                    SourceRouteMode.ActiveSpeaker => "Active speaker will appear during a Zoom meeting.",
                    SourceRouteMode.None => "This source is parked.",
                    _ => "Choose a live Show Input or connected capture device."
                }
            };
    }

    private ParticipantSurfaceTile? ResolveRouteTile(
        SourceRoute route,
        IReadOnlyDictionary<string, ParticipantSurfaceTile> tilesByParticipant,
        bool isProgramScene)
    {
        if (route.Mode == SourceRouteMode.CaptureDevice)
        {
            return BuildCaptureSceneTile(route.CaptureDeviceId);
        }

        if (route.Mode == SourceRouteMode.Fixed &&
            ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out var mediaAssetId))
        {
            return BuildMediaSceneTile(mediaAssetId, isProgramScene);
        }

        var participant = SceneRoutingService.ResolveRouteParticipant(route, RoomVideoParticipants);
        return participant is null ? null : BuildParticipantSceneTile(participant, tilesByParticipant);
    }

    private ParticipantSurfaceTile? BuildMediaSceneTile(string mediaAssetId, bool isProgramScene)
    {
        if (FindMediaAsset(mediaAssetId) is not { } asset)
        {
            return null;
        }

        // The core's transport row is the truth about whether this tile is rolling.
        var playing = MediaRoutePlaybackService.IsPlayingOnAir(asset.Id, LatestMediaSources);
        var mediaSourceId = ShowInputRosterService.ToMediaSourceId(asset.Id);
        var surfaceKey = isProgramScene ? $"program:{mediaSourceId}" : $"preview:{mediaSourceId}";
        return new ParticipantSurfaceTile
        {
            Participant = new Participant
            {
                Id = mediaSourceId,
                Name = asset.Name,
                Title = asset.Kind,
                Role = ParticipantRole.Guest,
                Health = playing ? FeedHealth.Live : FeedHealth.VideoOff
            },
            Surface = VideoSurfaceState.MediaAssetPreview(
                surfaceKey,
                asset.Name,
                asset.PlaybackPath,
                asset.Kind,
                playing,
                naturalSourceWidth: asset.NaturalWidth,
                naturalSourceHeight: asset.NaturalHeight)
        };
    }

    private SourceRoute ResolveRouteFromShowInput(SourceRoute route)
    {
        var resolved = route.Clone();

        // R1: role-targeted route — resolve to whichever participant currently
        // holds the production role. No holder (or holder left) -> ParticipantId
        // stays null and the layer renders the placeholder slate, exactly like
        // a fixed route to an absent participant.
        ShowInputRosterService.ClearAutomaticModeBinding(resolved);
        if (!string.IsNullOrWhiteSpace(resolved.ProductionRoleId))
        {
            resolved.ParticipantId = _participantProductionRoles
                .FirstOrDefault(pair => string.Equals(pair.Value, resolved.ProductionRoleId, StringComparison.OrdinalIgnoreCase))
                .Key;
            ApplyKnownColorGradeToRoute(resolved);
            return resolved;
        }

        // A freshly launched standalone studio has no Zoom role holders. Keep the
        // default Speaker + Slides scene immediately testable by resolving its transient
        // role routes to assigned local camera/screen inputs. The stored scene remains
        // role-based and takes over normally once Zoom video participants are present.
        if (!Settings.IsInMeeting && _bridge.LastSnapshot?.MeetingState != "in_meeting" &&
            ShowInputRosterService.TryApplyStandaloneRoleFallback(resolved, ShowInputs, RoomParticipantsForInputs))
        {
            ApplyKnownColorGradeToRoute(resolved);
            return resolved;
        }

        // Pure slot -> route mapping lives in the roster service so it stays unit-testable
        // (ShowInputRosterService.ResolveShowInputBinding is this method minus roles, the
        // standalone fallback and grades). Media slots resolve to a Fixed route carrying a
        // "media:{assetId}" identity in ParticipantId, matching how ad-hoc media is added to
        // the multiview (see RefreshMultiviewGridTiles / BuildMediaSceneTile). A layer on the
        // Zoom screen share input (Fixed + slot) resolves to SourceRouteMode.ScreenShare (#1460).
        if (!ShowInputRosterService.TryApplyShowInputSlot(resolved, ShowInputs))
        {
            return resolved;
        }

        ApplyKnownColorGradeToRoute(resolved);
        return resolved;
    }

    private void ApplyKnownColorGradeToRoute(SourceRoute route)
    {
        var sourceId = ResolveColorGradeSourceId(route);
        if (sourceId is not null && _sourceColorGrades.TryGetValue(sourceId, out var grade))
        {
            route.ColorGrade = grade;
        }
    }

    private static ParticipantSurfaceTile BuildParticipantSceneTile(
        Participant participant,
        IReadOnlyDictionary<string, ParticipantSurfaceTile> tilesByParticipant) =>
        tilesByParticipant.TryGetValue(participant.Id, out var tile)
            ? tile
            : new ParticipantSurfaceTile
            {
                Participant = participant,
                Surface = VideoSurfaceState.Waiting(
                    VideoSurfaceKind.Multiview,
                    $"participant:{participant.Id}",
                    participant.Name)
            };

    private ParticipantSurfaceTile? BuildCaptureSceneTile(string? captureDeviceId)
    {
        if (string.IsNullOrWhiteSpace(captureDeviceId) ||
            CaptureDevices.FirstOrDefault(device => string.Equals(device.Id, captureDeviceId, StringComparison.Ordinal)) is not { } device)
        {
            return null;
        }

        var label = $"{device.Name} - {device.ResolutionLabel}";
        var captureSurfaces = _surfaces.CaptureDeviceSurfaces;
        var hasLiveSurface = captureSurfaces.TryGetValue(device.Id, out var liveSurface) &&
            liveSurface.HasPreviewBitmap;
        var surface = hasLiveSurface
            ? liveSurface! with
            {
                SurfaceKey = $"capture:{device.Id}",
                Kind = VideoSurfaceKind.Multiview,
                Title = label
            }
            : (device.IsConnected
                ? VideoSurfaceState.CaptureSourceOnline(VideoSurfaceKind.Multiview, $"capture:{device.Id}", label)
                : VideoSurfaceState.Waiting(VideoSurfaceKind.Multiview, $"capture:{device.Id}", label)) with
                {
                    DetailLine = device.IsConnected
                        ? $"{device.ConnectionLabel} - {device.SignalLabel} - waiting for capture frames"
                        : "Connect device in Sources to bring online."
                };

        return new ParticipantSurfaceTile
        {
            Participant = new Participant
            {
                Id = $"capture:{device.Id}",
                Name = label,
                Title = device.Vendor,
                Role = ParticipantRole.Guest,
                Health = hasLiveSurface ? FeedHealth.Live : device.IsConnected ? FeedHealth.Live : FeedHealth.VideoOff
            },
            Surface = surface,
            SourceIndex = 1
        };
    }

    [RelayCommand]
    private void AddCanvasSource(string? optionValue)
    {
        if (string.IsNullOrWhiteSpace(optionValue))
        {
            return;
        }

        if (string.Equals(optionValue, "media", StringComparison.OrdinalIgnoreCase) &&
            string.IsNullOrWhiteSpace(SelectedMediaAssetId))
        {
            CommandStatus = "Select a media asset before adding Media to the scene";
            return;
        }

        var routes = GetPreviewEditableRoutes();
        var index = routes.Count;
        var route = SceneRoutingService.BuildAddedSourceRoute(PreviewSceneId, index, optionValue, SelectedMediaAssetId, ShowInputs);
        SceneRoutingService.ApplyNormalizeRouteUpdate(route, RoomVideoParticipants);
        route.ZIndex = routes.Select(r => r.ZIndex).Append(PreviewScene.DynamicGallery?.WallOrder ?? -256).Max() + SceneWorkspacePolicy.OrderStride;
        routes.Add(route);
        SourceFitDefaults.ApplyAll([route], MediaNaturalSize);  // #1383: a portrait clip in a 16:9 box starts as Fit + blur

        OnPropertyChanged(nameof(CanTake));
        TakeCommand.NotifyCanExecuteChanged();

        var label = string.Equals(optionValue, "media", StringComparison.OrdinalIgnoreCase) &&
            SelectedMediaAssetName is { Length: > 0 } mediaName
                ? mediaName
                : AddSourceOptions.FirstOrDefault(option => option.Value == optionValue)?.Label ?? optionValue;
        CommandStatus = $"{label} added to {PreviewScene.Name}";

        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
    }

    // POS-2 (sources-redesign-spec §B2): add a small top-most "bug" overlay layer to
    // the PREVIEW scene. Parameter is "<placement>|<option>" from the Add-overlay
    // flyouts (Studio preview header + Scenes tab). CRITICAL: this goes through
    // GetPreviewEditableRoutes — the S2b draft path — so a scene that is live on
    // PROGRAM is untouched until Take/Update, exactly like every other canvas edit.
    [RelayCommand]
    private void AddOverlayLayer(string? parameter)
    {
        if (!OverlayLayerService.TryParseAddOverlayParameter(
                parameter, out var placement, out var optionValue, out var mediaAssetId))
        {
            CommandStatus = $"Add overlay failed: malformed request '{parameter}'";
            return;
        }

        double? sourceAspect = null;
        string sourceLabel;
        if (mediaAssetId is not null)
        {
            if (FindMediaAsset(mediaAssetId) is not { } asset)
            {
                CommandStatus = "Add overlay failed: that media asset no longer exists - re-import it on the Media tab";
                return;
            }

            sourceAspect = OverlayLayerService.AspectFromNaturalSize(asset.NaturalWidth, asset.NaturalHeight);
            sourceLabel = asset.Name;
        }
        else
        {
            sourceLabel = optionValue.StartsWith("capture:", StringComparison.OrdinalIgnoreCase)
                ? CaptureDevices.FirstOrDefault(device =>
                    string.Equals(device.Id, optionValue["capture:".Length..], StringComparison.Ordinal))?.Name ?? optionValue
                : AddSourceOptions.FirstOrDefault(option => option.Value == optionValue)?.Label ?? optionValue;
        }

        var routes = GetPreviewEditableRoutes();
        var previousOrder=routes.ToDictionary(r=>r.Id,r=>r.ZIndex);
        var overlay=OverlayLayerService.AppendOverlayRoute(
            routes,
            PreviewSceneId,
            optionValue,
            mediaAssetId,
            sourceAspect,
            placement,
            PreviewScene.Layout,
            RoomVideoParticipants);

        foreach(var item in routes)if(previousOrder.TryGetValue(item.Id,out var order))item.ZIndex=order;
        overlay.ZIndex=routes.Where(r=>r.Id!=overlay.Id).Select(r=>r.ZIndex).Append(PreviewScene.DynamicGallery?.WallOrder??-256).Max()+SceneWorkspacePolicy.OrderStride;
        LaunchLog.Write(
            $"overlay: added parameter='{parameter}' scene={PreviewSceneId} routes={routes.Count} " +
            $"source={optionValue} placement={placement}");

        CommandStatus =
            $"{sourceLabel} overlay added to {PreviewScene.Name} ({OverlayLayerService.PlacementLabel(placement)}) - drag or use Edit layout to fine-tune";
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
    }

    [RelayCommand]
    private void AddBrowserOverlay(string? browserId)
    {
        if (string.IsNullOrWhiteSpace(browserId) ||
            !BrowserCaptureDevices.Any(device => string.Equals(device.Id, browserId, StringComparison.Ordinal)))
        {
            CommandStatus = "Add browser overlay failed: browser source is no longer available";
            return;
        }

        AddOverlayLayer($"full-canvas|capture:{browserId}");
    }

    /// <summary>DSK in / out. P1 Task 11: the toggle goes through the browser source's Web page row (created on first use), so
    /// the rail, the F-key, the control API and this button share one path and one applied state
    /// (<see cref="ApplyBrowserOverlayOnAir"/>, via <see cref="IBrowserOverlayAir"/>).</summary>
    [RelayCommand]
    private void ToggleBrowserOverlayOnAir(string? browserId)
    {
        if (string.IsNullOrWhiteSpace(browserId) ||
            BrowserCaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, browserId, StringComparison.Ordinal)) is not { } browser)
        {
            CommandStatus = "Browser overlay is no longer available";
            return;
        }

        _ = ToggleBrowserOverlayRowAsync(browser);
    }

    private async Task ToggleBrowserOverlayRowAsync(CaptureDevice browser)
    {
        try
        {
            var playout = GraphicsPlayout;
            if (await playout.EnsureWebRowAsync(browser.Id, browser.Name).ConfigureAwait(true) is not { } row)
            {
                CommandStatus = $"{browser.Name} could not be added to the Graphics playlist: {GraphicsLibrary.Status}";
                return;
            }
            var result = playout.NonInstanceOnAir(row)
                ? await playout.PlayOutAsync(GraphicsPlayoutService.InstanceIdFor(row.Id, "")).ConfigureAwait(true)
                : await playout.PlayInAsync(GraphicsPlayoutService.EntryFor(row)).ConfigureAwait(true);
            if (!result.Accepted)
            {
                CommandStatus = result.Reason;
            }
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            CommandStatus = $"Browser overlay failed: {ex.Message}";
            LaunchLog.Write($"overlay: browser key toggle failed: {ex.Message}");
        }
    }

    /// <summary>The one place the DSK key goes on or off Program (the Web page row's <see cref="IBrowserOverlayAir"/>).
    /// <c>_onAirBrowserOverlayIds</c> is what <c>BuildProductionSyncContext</c> sends to the core. One key at a time:
    /// putting a page on air takes the previous one off. Throws when the browser source is gone.</summary>
    internal void ApplyBrowserOverlayOnAir(string browserId, bool showing)
    {
        if (BrowserCaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, browserId, StringComparison.Ordinal)) is not { } browser)
        {
            throw new InvalidOperationException("Browser overlay is no longer available");
        }

        _primaryBrowserOverlayId = browser.Id;
        if (showing)
        {
            _onAirBrowserOverlayIds.Clear();
            _onAirBrowserOverlayIds.Add(browser.Id);
        }
        else
        {
            _onAirBrowserOverlayIds.Remove(browser.Id);
        }

        foreach (var device in BrowserCaptureDevices)
        {
            device.IsBrowserOverlayOnAir = _onAirBrowserOverlayIds.Contains(device.Id);
        }
        NotifyBrowserOverlayControlStateChanged();
        CommandStatus = $"{browser.Name} overlay {(showing ? "shown on" : "hidden from")} Program";
        LaunchLog.Write($"overlay: browser key {(showing ? "in" : "out")} id={browser.Id}");

        SyncBrowserOverlayKeyChange("browser-overlay-program-key");
    }

    internal bool IsBrowserOverlayOnAir(string browserId) => _onAirBrowserOverlayIds.Contains(browserId);

    /// <summary>DSK Preview stage. P1 Task 11: reachable only through the browser source's Web page row (the row's Cue and
    /// Remove cue), so the stage always has a visible control. Creates the row on first use.</summary>
    [RelayCommand]
    private void ToggleBrowserOverlayPreview(string? browserId)
    {
        if (string.IsNullOrWhiteSpace(browserId) ||
            BrowserCaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, browserId, StringComparison.Ordinal)) is not { } browser)
        {
            CommandStatus = "Browser overlay is no longer available";
            return;
        }

        _ = ToggleBrowserOverlayPreviewRowAsync(browser);
    }

    private async Task ToggleBrowserOverlayPreviewRowAsync(CaptureDevice browser)
    {
        try
        {
            var playout = GraphicsPlayout;
            if (await playout.EnsureWebRowAsync(browser.Id, browser.Name).ConfigureAwait(true) is not { } row)
            {
                CommandStatus = $"{browser.Name} could not be added to the Graphics playlist: {GraphicsLibrary.Status}";
                return;
            }
            var result = playout.NonInstanceInPreview(row)
                ? await playout.RemoveFromPreviewAsync(GraphicsPlayoutService.InstanceIdFor(row.Id, "")).ConfigureAwait(true)
                : await playout.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row)).ConfigureAwait(true);
            if (!result.Accepted)
            {
                CommandStatus = result.Reason;
            }
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            CommandStatus = $"Browser overlay failed: {ex.Message}";
            LaunchLog.Write($"overlay: browser DSK preview toggle failed: {ex.Message}");
        }
    }

    /// <summary>The one place the DSK stage goes on or off Preview (the Web page row's <see cref="IBrowserOverlayAir"/>).
    /// One page staged at a time. Throws when the browser source is gone.</summary>
    internal void ApplyBrowserOverlayPreview(string browserId, bool staging)
    {
        if (BrowserCaptureDevices.FirstOrDefault(device =>
                string.Equals(device.Id, browserId, StringComparison.Ordinal)) is not { } browser)
        {
            throw new InvalidOperationException("Browser overlay is no longer available");
        }

        _primaryBrowserOverlayId = browser.Id;
        if (staging)
        {
            _previewBrowserOverlayIds.Clear();
            _previewBrowserOverlayIds.Add(browser.Id);
        }
        else
        {
            _previewBrowserOverlayIds.Remove(browser.Id);
        }

        foreach (var device in BrowserCaptureDevices)
        {
            device.IsBrowserOverlayInPreview = _previewBrowserOverlayIds.Contains(device.Id);
        }
        NotifyBrowserOverlayControlStateChanged();
        CommandStatus = $"{browser.Name} overlay {(staging ? "staged on" : "cleared from")} Preview";
        LaunchLog.Write($"overlay: browser DSK preview {(staging ? "on" : "off")} id={browser.Id}");

        SyncBrowserOverlayKeyChange("browser-overlay-preview-key");
    }

    internal bool IsBrowserOverlayInPreview(string browserId) => _previewBrowserOverlayIds.Contains(browserId);

    private void SyncBrowserOverlayKeyChange(string reason)
    {
        if (_applyingProductionPatch)
        {
            QueueProductionSyncRetry(reason);
        }
        else
        {
            _ = TrySyncMediaCoreAsync();
        }
    }

    [RelayCommand]
    private void TogglePrimaryBrowserOverlayPreview()
    {
        if (PrimaryBrowserOverlay is { } browser)
        {
            ToggleBrowserOverlayPreview(browser.Id);
        }
        else
        {
            CommandStatus = "Add a browser overlay URL first";
        }
    }

    [RelayCommand]
    private void TogglePrimaryBrowserOverlay()
    {
        if (PrimaryBrowserOverlay is { } browser)
        {
            ToggleBrowserOverlayOnAir(browser.Id);
        }
        else
        {
            CommandStatus = "Add a browser overlay URL first";
        }
    }

    private void NotifyBrowserOverlayControlStateChanged()
    {
        OnPropertyChanged(nameof(StudioBrowserOverlayButtonLabel));
        OnPropertyChanged(nameof(StudioBrowserOverlayPreviewButtonLabel));
        OnPropertyChanged(nameof(StudioBrowserOverlayPreviewStatus));
        OnPropertyChanged(nameof(StudioBrowserOverlayStatus));
        OnPropertyChanged(nameof(StudioBrowserOverlayToolTip));
        _graphicsPlayout?.RefreshNonInstance(); // the Web page row's strip chip reads the same applied state
    }

    [RelayCommand]
    private async Task ReloadBrowserOverlayAsync(string? browserId)
    {
        if (!string.IsNullOrWhiteSpace(browserId))
        {
            await ReloadBrowserSourceAsync(browserId);
        }
    }

    [RelayCommand]
    private async Task AddBrowserOverlayFromUrlAsync()
    {
        var originalUrl = NewBrowserSourceUrl;
        NewBrowserSourceUrl = NormalizeBrowserOverlayUrl(originalUrl);
        if (!string.Equals(originalUrl, NewBrowserSourceUrl, StringComparison.Ordinal))
        {
            LaunchLog.Write("overlay: removed forced browser background from overlay URL");
        }

        var existingIds = BrowserCaptureDevices
            .Select(device => device.Id)
            .ToHashSet(StringComparer.Ordinal);

        await AddBrowserSourceAsync().ConfigureAwait(true);

        CaptureDevice? added = null;
        for (var attempt = 0; attempt < 20 && added is null; attempt++)
        {
            added = BrowserCaptureDevices.LastOrDefault(device => !existingIds.Contains(device.Id));
            if (added is not null)
            {
                break;
            }

            await Task.Delay(100).ConfigureAwait(true);
            await RefreshCaptureDevicesAsync().ConfigureAwait(true);
        }

        if (added is null)
        {
            if (!CommandStatus.Contains("FAILED", StringComparison.OrdinalIgnoreCase) &&
                !CommandStatus.StartsWith("Enter a URL", StringComparison.OrdinalIgnoreCase))
            {
                CommandStatus = "Browser source started, but CoreVideo could not add it to the Graphics playlist.";
            }
            LaunchLog.Write("overlay: browser source catalog timeout; Web page row not added");
            return;
        }

        // P1 Task 11: the page becomes a Web page row and is NOT staged anywhere. Cue or Show are the row's buttons.
        _primaryBrowserOverlayId = added.Id;
        var addedRow = await GraphicsPlayout.EnsureWebRowAsync(added.Id, added.Name).ConfigureAwait(true);
        CommandStatus = addedRow is null
            ? $"{added.Name} was added as a browser source, but not to the Graphics playlist: {GraphicsLibrary.Status}"
            : $"{added.Name} added as a Web page row. Show it from the rail, or Cue it first.";
    }

    public static string NormalizeBrowserOverlayUrl(string? value)
    {
        var url = value?.Trim() ?? string.Empty;
        if (!Uri.TryCreate(url, UriKind.Absolute, out var parsed) || string.IsNullOrEmpty(parsed.Query))
        {
            return url;
        }

        var kept = parsed.Query.TrimStart('?')
            .Split('&', StringSplitOptions.RemoveEmptyEntries)
            .Where(part =>
            {
                var separator = part.IndexOf('=');
                var key = separator >= 0 ? part[..separator] : part;
                return !string.Equals(Uri.UnescapeDataString(key), "bg", StringComparison.OrdinalIgnoreCase);
            })
            .ToArray();

        if (kept.Length == parsed.Query.TrimStart('?').Split('&', StringSplitOptions.RemoveEmptyEntries).Length)
        {
            return url;
        }

        var builder = new UriBuilder(parsed)
        {
            Query = string.Join('&', kept)
        };
        return builder.Uri.AbsoluteUri;
    }

    // Scenes redesign S1: the missing layer primitives. Removing a source and
    // reordering layers were previously IMPOSSIBLE — add was append-only and
    // z-order was hardwired to add-order.
    [RelayCommand]
    private void RemoveCanvasSource(SceneCanvasLayerViewModel? layer)
    {
        var routes = GetPreviewEditableRoutes();
        if (layer is null || layer.LayerIndex < 0 || layer.LayerIndex >= routes.Count)
        {
            return;
        }

        routes.RemoveAt(layer.LayerIndex);
        ReindexRouteZOrder(routes);
        CommandStatus = $"{layer.LayerLabel} removed from {PreviewScene.Name}";
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
    }

    [RelayCommand]
    private void MoveCanvasSourceForward(SceneCanvasLayerViewModel? layer) => MoveCanvasSource(layer, +1);

    [RelayCommand]
    private void MoveCanvasSourceBack(SceneCanvasLayerViewModel? layer) => MoveCanvasSource(layer, -1);

    private void MoveCanvasSource(SceneCanvasLayerViewModel? layer, int delta)
    {
        var routes = GetPreviewEditableRoutes();
        if (layer is null)
        {
            return;
        }

        var from = layer.LayerIndex;
        var to = from + delta;
        if (from < 0 || from >= routes.Count || to < 0 || to >= routes.Count)
        {
            return;
        }

        (routes[from], routes[to]) = (routes[to], routes[from]);
        ReindexRouteZOrder(routes);
        CommandStatus = $"{layer.LayerLabel} moved {(delta > 0 ? "forward" : "back")} in {PreviewScene.Name}";
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
    }

    // List order IS layer order: zIndex mirrors the index (later = drawn on
    // top), so a list swap is a real stacking change through the wire.
    private static void ReindexRouteZOrder(List<SourceRoute> routes)
    {
        for (var index = 0; index < routes.Count; index++)
        {
            routes[index].ZIndex = (index + 1) * SceneWorkspacePolicy.OrderStride;
        }
    }

    [RelayCommand]
    private void AddSelectedMediaAssetToPreview()
    {
        if (string.IsNullOrWhiteSpace(SelectedMediaAssetId) ||
            FindMediaAsset(SelectedMediaAssetId) is not { } asset)
        {
            CommandStatus = "Select a media asset before adding it to Preview";
            return;
        }

        if (GetPreviewEditableRoutes()
            .Select(ResolveRouteFromShowInput)
            .Select(TryResolveRouteMediaAsset)
            .Any(routeAsset => string.Equals(routeAsset?.Id, asset.Id, StringComparison.Ordinal)))
        {
            MediaPlaybackStatus = $"{asset.Name} is already cued in Preview";
            CommandStatus = MediaPlaybackStatus;
            OnPropertyChanged(nameof(MediaPlaybackStatus));
            return;
        }

        AddCanvasSourceCommand.Execute("media");
        MediaPlaybackStatus = asset.IsStillImage
            ? $"{asset.Name} cued in Preview; Take to show it on Program"
            : $"{asset.Name} cued in Preview; Take to start playback on Program";
        CommandStatus = MediaPlaybackStatus;
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaCueButtonLabel));
        OnPropertyChanged(nameof(CanAddSelectedMediaAssetToPreview));
        OnPropertyChanged(nameof(MediaPlaybackStatus));
    }

    public void ApplyCanvasPreset(string presetWire)
    {
        var routes = GetPreviewEditableRoutes();
        // Non-destructive presets (scenes redesign S2): the old flow wiped every
        // hand-placed rect AND re-pointed every route's source assignment
        // (ApplyInputSlotTemplate). Now: snapshot for one-step undo, keep
        // existing assignments (trim extras / append unassigned slots only for
        // the count difference), and apply GEOMETRY (rects + stacking; framing
        // resets because the boxes moved, but fit/borders/opacity survive).
        _canvasPresetUndo = (PreviewSceneId, routes.Select(route => route.Clone()).ToList());
        CanUndoCanvasPreset = true;
        UpdateSceneLayout(PreviewSceneId, presetWire);
        if (SceneCanvasLayoutService.TemplateSlotCount(presetWire) is { } slotCount)
        {
            while (routes.Count > slotCount)
            {
                routes.RemoveAt(routes.Count - 1);
            }

            while (routes.Count < slotCount)
            {
                routes.Add(SceneRoutingService.BuildAddedSourceRoute(
                    PreviewSceneId, routes.Count, $"input-{routes.Count + 1}"));
            }
        }

        SceneCanvasLayoutService.ApplyPresetGeometry(presetWire, routes);
        CommandStatus = $"{PreviewScene.Name} preset applied ({presetWire}) - sources kept; Undo preset reverts";
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
    }

    [ObservableProperty]
    private bool _canUndoCanvasPreset;

    private (string SceneId, List<SourceRoute> Routes)? _canvasPresetUndo;

    [RelayCommand]
    private void UndoCanvasPreset()
    {
        if (_canvasPresetUndo is not { } undo ||
            !string.Equals(undo.SceneId, PreviewSceneId, StringComparison.Ordinal))
        {
            CanUndoCanvasPreset = false;
            return;
        }

        var routes = GetPreviewEditableRoutes();
        routes.Clear();
        routes.AddRange(undo.Routes.Select(route => route.Clone()));
        _canvasPresetUndo = null;
        CanUndoCanvasPreset = false;
        CommandStatus = $"Preset undone in {PreviewScene.Name}";
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
    }

    private void UpdateSceneLayout(string sceneId, string layout)
    {
        var index = _scenes.ToList().FindIndex(scene => string.Equals(scene.Id, sceneId, StringComparison.Ordinal));
        if (index < 0 || string.Equals(_scenes[index].Layout, layout, StringComparison.Ordinal))
        {
            return;
        }

        var scene = _scenes[index];
        _scenes[index] = new Scene
        {
            Id = scene.Id,
            Name = scene.Name,
            Layout = layout,
            Automation = scene.Automation,
            DurationLabel = scene.DurationLabel,
            DynamicGallery = scene.DynamicGallery
        };

        OnPropertyChanged(nameof(ProgramScene));
        OnPropertyChanged(nameof(PreviewScene));
        OnPropertyChanged(nameof(ProgramSceneSummary));
        OnPropertyChanged(nameof(PreviewSceneSummary));
        OnPropertyChanged(nameof(SceneRailDisplaySummary));
    }

    public void CommitPreviewCanvasLayer(SceneCanvasLayerViewModel layer) =>
        OnPreviewCanvasLayerChanged(layer);

    private void OnPreviewCanvasLayerChanged(SceneCanvasLayerViewModel layer)
    {
        if (CommitWorkspaceWall(layer)) return;
        var routes = GetPreviewEditableRoutes();
        if (layer.LayerIndex < 0 || layer.LayerIndex >= routes.Count)
        {
            return;
        }

        layer.ApplyRoute();
        SceneRoutingService.ApplyNormalizeRouteUpdate(routes[layer.LayerIndex], RoomVideoParticipants);
        ApplyKnownColorGradeToRoute(routes[layer.LayerIndex]);
        layer.SyncFromRoute(
            routes[layer.LayerIndex],
            RoomVideoParticipants,
            CaptureDevices,
            ShowInputs,
            VisualMediaAssets);
        layer.SetSurface(ResolveLayerSurface(routes[layer.LayerIndex], layer.LayerIndex));

        CommandStatus = $"{PreviewScene.Name} source {layer.LayerIndex + 1} updated on canvas";
        PublishPreviewCompositionState(
            PreviewScene,
            routes.Select(ResolveRouteFromShowInput).ToList());
        OnPropertyChanged(nameof(PreviewCanvasLayers));
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
        NotifyWorkspaceContentChanged();
    }

    private void SyncLiveSceneEditIfNeeded(string sceneId)
    {
        // Every edit to the queued PREVIEW scene must reach set-preview-scene, even
        // when that scene differs from PROGRAM. The old program-only gate updated
        // WinUI's route list but never sent browser/bug layers to the native preview
        // compositor, so "Show in Preview" appeared to do nothing in normal PGM/PVW
        // operation. Keep the program check for callers that edit the live scene.
        if (SceneBackgroundSelectionService.SceneEditNeedsMediaCoreSync(
                sceneId,
                PreviewSceneId,
                ActiveSceneId))
        {
            // Explicit operator edits must not disappear when they land during a
            // snapshot patch. TrySyncMediaCoreAsync intentionally ignores calls made
            // while applying a patch to prevent feedback loops, so queue a coalesced
            // retry; the edited route remains in the draft until the retry sends it.
            if (_applyingProductionPatch)
            {
                QueueProductionSyncRetry("preview-scene-edit");
                return;
            }

            _ = TrySyncMediaCoreAsync();
        }
    }

    private void CopyPreviewRoutesToScene(string sceneId)
    {
        var previewRoutes = GetPreviewEditableRoutes()
            .Select(route => route.Clone())
            .ToList();
        GetMutableRoutes(sceneId).Clear();
        GetMutableRoutes(sceneId).AddRange(previewRoutes);
        if (string.Equals(sceneId, _livePreviewDraftSceneId, StringComparison.Ordinal))
        {
            // Draft committed into the stored scene (Update path): retire it so
            // the accessor re-clones from the now-identical stored routes.
            CommitLivePreviewDraft();
        }
    }

    public void HandleAppActivation(AppActivationArguments args)
    {
        _zoomOAuthCoordinator.HandleActivationArguments(args);
        _zoomOAuthCoordinator.TryDrainPendingCallback();
        if (args.Kind == ExtendedActivationKind.Protocol)
        {
            SelectTab("settings");
        }
    }

    public Task ForceStopMediaCoreAsync()
    {
        ForceShutdownMediaCore();
        return _bridge.DisposeAsync().AsTask();
    }

    public async ValueTask DisposeAsync()
    {
        LaunchLog.Write("shutdown: disposing studio view model");
        if (!_shutdownPrepared)
        {
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            try
            {
                await UiOwnedSnapshot.CaptureAsync(() => { PrepareForShutdown(); return true; },
                    _dispatcher.HasThreadAccess, action => _dispatcher.TryEnqueue(() => action()), timeout.Token).ConfigureAwait(false);
            }
            catch (Exception error) { LaunchLog.WriteException("shutdown UI preparation unavailable", error); }
        }
        void DisposeResource(string name, Action dispose)
        {
            try { dispose(); }
            catch (Exception error) { LaunchLog.WriteException($"shutdown: {name}", error); }
        }
        try { await _graphicsSocialShutdown.WaitAsync(TimeSpan.FromMilliseconds(350)).ConfigureAwait(false); }
        catch (TimeoutException) { /* The native social card has a bounded lifetime. */ }
        CaptureDeviceFrameRouter.FrameReceived -= OnCaptureDeviceFrameReceived;
        _captureFrameReader.ReaderLost -= OnCaptureBridgeReaderLost;
        _captureBridge.StopForShutdown();
        // App exit (T1.8): let the core exit on its own after stdin closes, then kill-tree.
        DisposeResource("media core stop", () => ForceShutdownMediaCore(ShutdownBudget.CoreExitGrace));
        // Measured, not assumed: the headroom the core's exit grace leaves inside ShutdownTimeout.
        var afterCoreStop = Stopwatch.StartNew();
        DisposeResource("surfaces", _surfaces.Dispose);
        DisposeResource("capture reader", _captureFrameReader.Dispose);
        DisposeResource("capture discovery", _captureDiscovery.Dispose);
        DisposeResource("audio capture discovery", _audioCaptureDiscovery.Dispose);
        DisposeResource("audio render discovery", _audioRenderDiscovery.Dispose);
        DisposeResource("OAuth coordinator", _zoomOAuthCoordinator.Dispose);
        try { await _bridge.DisposeAsync().ConfigureAwait(false); }
        catch (Exception error) { LaunchLog.WriteException("shutdown: bridge dispose", error); }
        LaunchLog.Write($"shutdown: studio view model disposed (disposal after the core stop took {afterCoreStop.ElapsedMilliseconds}ms)");
    }

    // exitGrace > 0 only on the normal app-exit path (DisposeAsync): the core gets that long to
    // exit on its own after stdin closes before the kill-tree. The failure fallback
    // (ForceStopMediaCoreAsync, 1 s budget) keeps the immediate kill.
    private void ForceShutdownMediaCore() => ForceShutdownMediaCore(TimeSpan.Zero);

    private void ForceShutdownMediaCore(TimeSpan exitGrace)
    {
        if (DetachHostedEngineOnExit()) return;
        try
        {
            _bridge.ConfigureZoomSpineSync(null);
            if (_bridge.Running)
            {
                if (exitGrace > TimeSpan.Zero)
                {
                    LaunchLog.Write($"shutdown: stopping media core (closing stdin, up to {exitGrace.TotalMilliseconds:0}ms to exit on its own)");
                    var outcome = _bridge.StopForAppExit(exitGrace);
                    LaunchLog.Write(outcome == MediaCoreExitOutcome.Killed
                        ? $"shutdown: media core did not exit within {exitGrace.TotalMilliseconds:0}ms; process tree killed"
                        : "shutdown: media core exited on its own");
                }
                else
                {
                    LaunchLog.Write("shutdown: stopping media core");
                    _bridge.Stop();
                }
            }
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"shutdown: media core stop failed ({ex.Message})");
            try
            {
                _bridge.Stop();
            }
            catch
            {
                // Best effort.
            }
        }
    }

    private void OnZoomVideoFrameReceived(ZoomVideoFrame frame)
    {
        _surfaces.OnZoomVideoFrame(frame);
        Settings.ObserveZoomVideoFrame(frame);
    }

    private void OnCaptureDeviceFrameReceived(CaptureDeviceFrame frame)
    {
        // Bridge every capture frame into the native core via shared memory (full
        // rate, independent of the throttled UI preview update) so the core
        // composites real capture pixels into the program frame / recording / stream.
        if (!_captureBridge.TryPublish(frame))
        {
            return;
        }

        if (_surfaces.OnCaptureDeviceFrame(frame))
        {
            RunOnUiThread(() => ApplyCaptureDeviceFrameTelemetry(frame));
        }
    }

    private void ApplyCaptureDeviceFrameTelemetry(CaptureDeviceFrame frame)
    {
        if (!CaptureDeviceSharedMemoryWriter.IsCurrentSession(frame.DeviceId, frame.BridgeSessionToken))
        {
            return;
        }

        if (CaptureDevices.FirstOrDefault(device => string.Equals(device.Id, frame.DeviceId, StringComparison.Ordinal)) is { } device)
        {
            device.ApplyFrameTelemetry(frame.Width, frame.Height, frame.Fps);
            RefreshCaptureFleetSummary();
        }
    }

    private void OnProgramFramePreviewReceived(ProgramFramePreview preview)
    {
        _surfaces.OnProgramFramePreview(preview);
        Settings.ObserveProgramPreviewFrame(preview);
    }

    // The shared-texture handle drives the GPU program present (SwapChainPanel + D3D),
    // which are UI-thread/COM-affinitized. Marshal handling to the UI thread so the
    // surface update and the present happen on the same thread as every other UI
    // access — touching them from the core read-loop thread throws RPC_E_WRONG_THREAD.
    private long _sharedTextureReceiveCount;
    private long _sharedTextureRateStampMs;

    private void OnProgramSharedTextureReceived(ProgramSharedTexture texture)
    {
        // Diagnostic: how fast the core actually delivers new program frames (the
        // content render rate). The vsync present re-copies the texture at 60fps
        // regardless, so this — not the present count — is the real frame rate.
        if (DiagnosticLog.VerboseEnabled && ++_sharedTextureReceiveCount % 120 == 0)
        {
            var nowMs = Environment.TickCount64;
            var dt = nowMs - _sharedTextureRateStampMs;
            LaunchLog.WriteVerbose($"sharedtex: received #{_sharedTextureReceiveCount} ~{(dt > 0 ? 120000.0 / dt : 0):F1}/s (core content rate)");
            _sharedTextureRateStampMs = nowMs;
        }
        RunOnUiThread(() => _surfaces.OnProgramSharedTexture(texture));
    }

    // The core-composited PREVIEW bus shared texture. Marshal to the UI thread before
    // touching the preview VideoSurfaceHost surface state (off-thread sets on the bound
    // PreviewSurface are a known CoreMessagingXP fail-fast). The coordinator dedups
    // structurally, and RefreshSurfaceBindings picks the composite over the single-source
    // path — so bind PreviewSurface here too once the composite state settles.
    private int _previewSharedTextureReceiveCount;
    private void OnPreviewSharedTextureReceived(ProgramSharedTexture texture)
    {
        if (DiagnosticLog.VerboseEnabled && ++_previewSharedTextureReceiveCount % 120 == 0)
        {
            LaunchLog.WriteVerbose($"preview-sharedtex: received #{_previewSharedTextureReceiveCount} (core preview composite)");
        }
        RunOnUiThread(() =>
        {
            _surfaces.OnPreviewSharedTexture(texture);
            // Bind the preview monitor to the composite (or revert to single-source when retired).
            PreviewSurface = _surfaces.HasPreviewComposite
                ? _surfaces.PreviewCompositeSurface
                : ResolvePreviewPrimarySurface();
        });
    }

    // Per-participant GPU texture handle for the multiview tiles. Marshal to the UI
    // thread (touches the SwapChainPanel/surface state for the tile's VideoSurfaceHost).
    private readonly HashSet<string> _loggedParticipantTextures = new(StringComparer.Ordinal);
    private void OnParticipantSharedTextureReceived(ParticipantSharedTexture texture)
    {
        // DIAG (multiview bring-up): log the first GPU shared-texture handle seen per
        // participant so we can confirm the core->bridge->coordinator path end-to-end.
        if (texture is not null && texture.IsValid && _loggedParticipantTextures.Add(texture.ParticipantId))
        {
            LaunchLog.WriteVerbose($"multiview: participant GPU texture '{texture.ParticipantId}' {texture.Width}x{texture.Height} handle={texture.SharedHandleHex}");
        }
        RunOnUiThread(() => _surfaces.OnParticipantSharedTexture(texture));
    }

    // The ONE core-composited multiview GPU shared texture. Low-rate (structural-change only).
    // Marshal to the UI thread (the coordinator fires SurfacesChanged, which feeds the single
    // multiview VideoSurfaceHost + click overlay).
    // GPU core-composited multiview is the intended default. Set COREVIDEO_MULTIVIEW_GPU=0/off/false
    // to suppress the set-multiview-layout command + GPU surface handling (the multiview monitor
    // then stays a slate — a debug escape hatch, not a CPU fallback).
    private static readonly bool MultiviewGpuEnabled = ResolveMultiviewGpuEnabled();

    private static bool ResolveMultiviewGpuEnabled()
    {
        var value = Environment.GetEnvironmentVariable("COREVIDEO_MULTIVIEW_GPU");
        if (string.IsNullOrWhiteSpace(value))
        {
            return true;
        }

        return !(value.Equals("0", StringComparison.Ordinal) ||
                 value.Equals("false", StringComparison.OrdinalIgnoreCase) ||
                 value.Equals("off", StringComparison.OrdinalIgnoreCase));
    }

    // The multiview layout is now delivered on the frequent, reliable zoom-media-spine-sync
    // channel (see BuildSpinePayload → ZoomMediaSpinePayloadBuilder; the core applies + dedups it
    // in MediaCore::syncZoomMediaSpine). The production sync's set-multiview-layout command stays
    // as a belt-and-suspenders. The old debounced re-entrant-sync machinery (which backpressured
    // against the spine flood and never reliably landed) is retired; this is now a no-op kept so
    // the structural roster/show-input refresh points have a harmless hook.
    private string _lastSentMultiviewLayoutSignature = "";
    private NativeMediaCoreCommand? _pendingMultiviewLayoutCommand;
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _multiviewLayoutTimer;

    // Deliver the multiview layout whenever it STRUCTURALLY changes, independent of Zoom.
    // The spine sync also carries it, but ONLY while in a Zoom meeting (MeetingState==in_meeting)
    // — so capture-only shows (UVC/Blackmagic/AJA, no Zoom) had no delivery path once the
    // production-sync loop was removed. This sends a standalone set-multiview-layout (now that the
    // JSON \uXXXX parse fix lets it reach the core) on a debounced, signature-gated trigger: fires
    // only when the source set/slots/grid change (NOT on active-speaker churn — that's baked into
    // the texture in-core), so it neither loops nor floods.
    // #725: one participant dip (seen on every Take in a long session) must not reflow the
    // multiview wall. Resolve layouts against the roster plus in-show participants seen within
    // the grace, and log every miss with whether the core's own roster still has them.
    private readonly MultiviewParticipantGrace _multiviewParticipantGrace = new();

    private IReadOnlyList<Participant> MultiviewParticipants(string caller) =>
        _multiviewParticipantGrace.Resolve(
            ShowInputs,
            RoomParticipantsForInputs,
            caller,
            pid => _bridge.LastSnapshot?.Participants.Any(participant =>
                string.Equals(participant.UserId?.Trim(), pid, StringComparison.Ordinal)) == true);

    private void SyncMultiviewLayoutIfChanged()
    {
        if (!MultiviewGpuEnabled || !_bridge.Running || _bridge.Profile is null)
        {
            return;
        }

        var sources = ShowInputRosterService.BuildMultiviewLayoutSources(
            ShowInputs, MultiviewParticipants("multiview-layout"), CaptureDevices, VisualMediaAssets, EffectiveSourceDisplayNames);
        var grid = ShowInputRosterService.ResolveGridShape(sources.Count);
        var signature = string.Join("|", sources.Select(s => $"{s.Slot}:{s.Kind}:{s.SourceId}:{s.Label}")) +
            $"#{grid.Columns}x{grid.Rows}";
        if (string.Equals(signature, _lastSentMultiviewLayoutSignature, StringComparison.Ordinal))
        {
            return;
        }

        _lastSentMultiviewLayoutSignature = signature;
        var canvas = BuildRequestedOutputProfile("canvas", CanvasResolution, CanvasFps, "h264");
        _pendingMultiviewLayoutCommand = MediaCoreCommandBuilder.BuildMultiviewLayoutCommand(
            sources, canvas.Width, canvas.Height, grid.Columns, grid.Rows);
        ArmMultiviewLayoutSend();
    }

    // UI thread only. One-shot debounce; also the backpressure re-arm for a skipped send.
    private void ArmMultiviewLayoutSend()
    {
        if (_shutdownPrepared || _pendingMultiviewLayoutCommand is null)
        {
            return;
        }

        if (_multiviewLayoutTimer is null)
        {
            _multiviewLayoutTimer = _dispatcher.CreateTimer();
            _multiviewLayoutTimer.IsRepeating = false;
            _multiviewLayoutTimer.Tick += (_, _) => _ = SendPendingMultiviewLayoutAsync();
        }
        _multiviewLayoutTimer.Interval = TimeSpan.FromMilliseconds(150);  // coalesce rapid changes
        _multiviewLayoutTimer.Start();
    }

    private async Task SendPendingMultiviewLayoutAsync()
    {
        var command = _pendingMultiviewLayoutCommand;
        if (command is null)
        {
            return;
        }

        // Standalone sync — does NOT apply the response snapshot, so it can't re-trigger the
        // production-sync path (no loop). A skip for backpressure re-arms the debounce: with
        // Engine off no spine sync repeats the layout, so "the next structural change retries"
        // could mean never (T1.5 review). A real failure keeps the old handling: drop the cached
        // signature so the next structural change retries.
        await SingleSendBackpressure.RunAsync(
            () => _bridge.SyncAsync([command]),
            onSkipped: () => RunOnUiThread(ArmMultiviewLayoutSend),
            onFailed: _ => _lastSentMultiviewLayoutSignature = "").ConfigureAwait(false);
    }

    private bool _loggedMultiviewTexture;
    private void OnMultiviewSharedTextureReceived(CoreVideoPro.MediaCore.Models.MultiviewSharedTexture multiview)
    {
        if (multiview is { IsValid: true }) Volatile.Write(ref _multiviewTextureRestartCount, _remoteCoreHealth?.RestartCount ?? 0);
        if (!MultiviewGpuEnabled)
        {
            return;
        }

        if (multiview is { } mv && mv.IsValid && !_loggedMultiviewTexture)
        {
            _loggedMultiviewTexture = true;
            LaunchLog.WriteVerbose($"multiview: GPU shared texture {mv.Texture.Width}x{mv.Texture.Height} handle={mv.Texture.SharedHandleHex} tiles={mv.Tiles.Count}");
        }
        RunOnUiThread(() => _surfaces.OnMultiviewSharedTexture(multiview));
    }

    private sealed record LowerThirdSource(
        string SourceId,
        string SourceName,
        string Title,
        string Org,
        bool IsActiveSpeaker,
        bool IsScreenShare);
}
