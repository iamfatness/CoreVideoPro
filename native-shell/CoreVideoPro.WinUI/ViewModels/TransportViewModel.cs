using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class TransportViewModel : ObservableObject
{
    private readonly OutputSessionClock _outputClock = new();
    [ObservableProperty]
    private bool _magicSceneEnabled = true;

    [ObservableProperty]
    private bool _setAndForgetSelected;

    [ObservableProperty]
    private string _automationStatusLabel = "On";

    [ObservableProperty]
    private string _programStatValue = "1080p60";

    [ObservableProperty]
    private string _programStatHealthLabel = "Unavailable";

    [ObservableProperty]
    private string _streamStatValue = "Idle";

    [ObservableProperty]
    private string _streamStatHealthLabel = "Idle";

    [ObservableProperty]
    private string _recordStatValue = "Idle";

    [ObservableProperty]
    private string _recordStatHealthLabel = "Idle";

    [ObservableProperty]
    private string _cpuLoadLabel = "0%";

    [ObservableProperty]
    private string _memoryLoadLabel = "0%";

    [ObservableProperty]
    private string _diskLoadLabel = "0%";

    [ObservableProperty]
    private int _cpuLoadPercent;

    [ObservableProperty]
    private int _memoryLoadPercent;

    [ObservableProperty]
    private int _diskLoadPercent;

    private const double ResourceBarMaxWidth = 56;

    [ObservableProperty]
    private double _cpuLoadBarWidth;

    [ObservableProperty]
    private double _memoryLoadBarWidth;

    [ObservableProperty]
    private double _diskLoadBarWidth;

    public string CpuLoadLine => $"CPU {CpuLoadLabel}";

    public string MemoryLoadLine => $"Memory {MemoryLoadLabel}";

    public string DiskLoadLine => $"Disk {DiskLoadLabel}";

    /// <summary>#1074: "Stream 445 ms behind and 3 Zoom feeds stalled" while the stream is in
    /// backpressure and two or more Zoom feeds are stalled by the 1.5 s on-air rule; empty
    /// otherwise. From <see cref="StalledFeedsReadout"/>, snapshot facts only, no claimed cause.</summary>
    [ObservableProperty]
    private string _stalledFeedsLabel = "";

    public Visibility StalledFeedsVisibility =>
        string.IsNullOrEmpty(StalledFeedsLabel) ? Visibility.Collapsed : Visibility.Visible;

    partial void OnStalledFeedsLabelChanged(string value) => OnPropertyChanged(nameof(StalledFeedsVisibility));

    [ObservableProperty]
    private string _frameDropsLabel = "—";

    [ObservableProperty]
    private string _liveClockLabel = TransportFormatting.FormatElapsed(0);

    [ObservableProperty]
    private int _masterLevelLeft;

    [ObservableProperty]
    private int _masterLevelRight;

    [ObservableProperty]
    private string _masterVolumeLabel = "0.0 dB";

    [ObservableProperty]
    private string _masterLufsLabel = "LUFS —";

    [ObservableProperty]
    private string _programStatHealthDetail = "Idle";

    private Brush _programStatHealthBrush = TransportFormatting.HealthBrush(OutputHealthKind.Idle);

    private Brush _streamStatHealthBrush = TransportFormatting.HealthBrush(OutputHealthKind.Idle);

    private Brush _recordStatHealthBrush = TransportFormatting.HealthBrush(OutputHealthKind.Idle);

    public Brush ProgramStatHealthBrush
    {
        get => _programStatHealthBrush;
        private set => SetProperty(ref _programStatHealthBrush, value);
    }

    public Brush StreamStatHealthBrush
    {
        get => _streamStatHealthBrush;
        private set => SetProperty(ref _streamStatHealthBrush, value);
    }

    public Brush RecordStatHealthBrush
    {
        get => _recordStatHealthBrush;
        private set => SetProperty(ref _recordStatHealthBrush, value);
    }

    public Brush SetAndForgetButtonBackground => SetAndForgetSelected
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(31, 61, 220, 151))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(0, 0, 0, 0));

    public Brush SetAndForgetButtonBorder => SetAndForgetSelected
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(140, 61, 220, 151))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 42, 52, 60));

    public Brush SetAndForgetToggleBackground => SetAndForgetSelected
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(77, 61, 220, 151))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(31, 255, 255, 255));

    public Brush SetAndForgetThumbBrush => SetAndForgetSelected
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 61, 220, 151))
        : new SolidColorBrush(Windows.UI.Color.FromArgb(255, 148, 165, 155));

    public Thickness SetAndForgetThumbMargin => SetAndForgetSelected
        ? new Thickness(16, 2, 2, 2)
        : new Thickness(2);

    public double MasterLevelLeftBarWidth => MasterLevelLeft * 1.2;

    public double MasterLevelRightBarWidth => MasterLevelRight * 1.2;

    partial void OnSetAndForgetSelectedChanged(bool value)
    {
        OnPropertyChanged(nameof(SetAndForgetButtonBackground));
        OnPropertyChanged(nameof(SetAndForgetButtonBorder));
        OnPropertyChanged(nameof(SetAndForgetToggleBackground));
        OnPropertyChanged(nameof(SetAndForgetThumbBrush));
        OnPropertyChanged(nameof(SetAndForgetThumbMargin));
    }

    partial void OnMasterLevelLeftChanged(int value) =>
        OnPropertyChanged(nameof(MasterLevelLeftBarWidth));

    partial void OnMasterLevelRightChanged(int value) =>
        OnPropertyChanged(nameof(MasterLevelRightBarWidth));

    partial void OnCpuLoadLabelChanged(string value)
    {
        OnPropertyChanged(nameof(CpuLoadLine));
    }

    partial void OnMemoryLoadLabelChanged(string value)
    {
        OnPropertyChanged(nameof(MemoryLoadLine));
    }

    partial void OnDiskLoadLabelChanged(string value)
    {
        OnPropertyChanged(nameof(DiskLoadLine));
    }

    public void ApplySystemResourceSample(int cpuPercent, int memoryPercent, int diskPercent)
    {
        CpuLoadPercent = Math.Clamp(cpuPercent, 0, 100);
        MemoryLoadPercent = Math.Clamp(memoryPercent, 0, 100);
        DiskLoadPercent = Math.Clamp(diskPercent, 0, 100);
        CpuLoadLabel = TransportFormatting.PercentLabel(CpuLoadPercent);
        MemoryLoadLabel = TransportFormatting.PercentLabel(MemoryLoadPercent);
        DiskLoadLabel = TransportFormatting.PercentLabel(DiskLoadPercent);
        CpuLoadBarWidth = ResourceBarMaxWidth * CpuLoadPercent / 100d;
        MemoryLoadBarWidth = ResourceBarMaxWidth * MemoryLoadPercent / 100d;
        DiskLoadBarWidth = ResourceBarMaxWidth * DiskLoadPercent / 100d;
    }

    public void ApplyAutomationState(ProductionMode mode)
    {
        SetAndForgetSelected = mode == ProductionMode.SetAndForget;
        AutomationStatusLabel = SetAndForgetSelected ? "On" : "Off";
    }

    public void ApplyMeetingState(bool inMeeting) => MagicSceneEnabled = inMeeting;

    public void ApplyIdleState(bool recording, bool streaming, string programResolutionLabel)
    {
        _outputClock.Reset();
        ProgramStatValue = string.IsNullOrWhiteSpace(programResolutionLabel) ? "—" : programResolutionLabel;
        ProgramStatHealthLabel = "Unavailable";
        ProgramStatHealthDetail = ProgramStatHealthLabel;
        ProgramStatHealthBrush = TransportFormatting.HealthBrush(OutputHealthKind.Idle);

        StreamStatValue = "—";
        StreamStatHealthLabel = streaming ? "Unverified" : "Idle";
        StreamStatHealthBrush = TransportFormatting.HealthBrush(streaming ? OutputHealthKind.Warning : OutputHealthKind.Idle);
        StalledFeedsLabel = "";

        RecordStatValue = "—";
        RecordStatHealthLabel = recording ? "Unverified" : "Idle";
        RecordStatHealthBrush = TransportFormatting.HealthBrush(recording ? OutputHealthKind.Warning : OutputHealthKind.Idle);

        FrameDropsLabel = "—";
        DroppedFrames = null;
        LiveClockLabel = TransportFormatting.FormatElapsed(0);
        MasterLevelLeft = 0;
        MasterLevelRight = 0;
        MasterVolumeLabel = "—";
    }

    /// <summary>Program's dropped-frame count behind DROPPED (null before the core reports frames); the performance strip turns
    /// DROPPED amber while it rises.</summary>
    public int? DroppedFrames { get; private set; }

    public void ApplySnapshot(
        NativeMediaCoreStateSnapshot snapshot,
        bool recording,
        bool streaming,
        string programResolutionLabel,
        bool masterLimiterEnabled)
    {
        var elapsedSeconds = (int)Math.Floor(_outputClock.Observe(snapshot));
        var programReadout = StudioOutputTelemetry.Program(snapshot);
        var droppedFrames = ResolveDroppedFrames(snapshot);
        var totalFrames = Math.Max(snapshot.ProgramFrameCount, droppedFrames);
        var recordingReadout = StudioOutputTelemetry.Recording(snapshot.Recording);
        var streamingReadout = StudioOutputTelemetry.Streaming(snapshot);

        ProgramStatValue = programResolutionLabel;
        ProgramStatHealthLabel = programReadout.State;
        ProgramStatHealthDetail = programReadout.Detail ?? programReadout.State;
        ProgramStatHealthBrush = TransportFormatting.HealthBrush(TransportFormatting.MapNetworkHealth(programReadout.Health));

        StreamStatValue = streamingReadout.Progress;
        StreamStatHealthLabel = streamingReadout.State;
        // #1612: a stream encoding no Program picture is the loudest state the cell has (red, like Program sources not drawing).
        StreamStatHealthBrush = streamingReadout.State == StudioOutputTelemetry.NoPictureState
            ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 240, 98, 92))
            : TransportFormatting.HealthBrush(TransportFormatting.MapNetworkHealth(streamingReadout.Health));
        StalledFeedsLabel = StalledFeedsReadout.Format(snapshot) ?? "";

        RecordStatValue = recordingReadout.Progress;
        RecordStatHealthLabel = recordingReadout.State;
        RecordStatHealthBrush = TransportFormatting.HealthBrush(TransportFormatting.MapNetworkHealth(recordingReadout.Health));

        FrameDropsLabel = totalFrames > 0 ? TransportFormatting.FrameDropsLabel(droppedFrames, totalFrames) : "—";
        DroppedFrames = totalFrames > 0 ? droppedFrames : null;
        LiveClockLabel = TransportFormatting.FormatElapsed(elapsedSeconds);

        var meterReadout = ResolveMasterMeterReadout(snapshot);
        MasterLevelLeft = meterReadout.LeftLevel;
        MasterLevelRight = meterReadout.RightLevel;
        MasterLufsLabel = snapshot.AudioMixSession.MixedFrameCount <= 0 || !double.IsFinite(snapshot.AudioMixSession.LoudnessLufs) || snapshot.AudioMixSession.LoudnessLufs <= -59
            ? "LUFS —"
            : $"{snapshot.AudioMixSession.LoudnessLufs:0.0} LUFS";
        MasterVolumeLabel = meterReadout.PeakLabel ??
            (masterLimiterEnabled
                ? snapshot.AudioMixSession.LimiterActive ? "Limiter reducing" : "Limiter enabled"
                : "Limiter bypassed");
    }

    public static (int LeftLevel, int RightLevel, string? PeakLabel) ResolveMasterMeterReadout(NativeMediaCoreStateSnapshot snapshot)
    {
        var leftPeakDbfs = ResolveBusPeakDbfs(snapshot, "pgm-l") ??
            ResolveBusPeakDbfs(snapshot, "master");
        var rightPeakDbfs = ResolveBusPeakDbfs(snapshot, "pgm-r") ??
            ResolveBusPeakDbfs(snapshot, "master");
        var fallbackLevel = 0;
        var leftLevel = leftPeakDbfs is { } leftPeak
            ? DbfsToMeterLevel(leftPeak)
            : fallbackLevel;
        var rightLevel = rightPeakDbfs is { } rightPeak
            ? DbfsToMeterLevel(rightPeak)
            : leftLevel;

        return (leftLevel, rightLevel, FormatMeasuredPeakLabel(leftPeakDbfs, rightPeakDbfs));
    }

    private static double? ResolveBusPeakDbfs(NativeMediaCoreStateSnapshot snapshot, string busId) =>
        snapshot.AudioRoutingMatrix.BusTaps
            .Where(tap => string.Equals(tap.BusId, busId, StringComparison.OrdinalIgnoreCase) &&
                tap.Frames > 0 &&
                double.IsFinite(tap.PeakDbfs))
            .Select(tap => (double?)tap.PeakDbfs)
            .FirstOrDefault();

    private static int DbfsToMeterLevel(double dbfs) => AudioMeterScale.ToLevel(dbfs);

    private static string? FormatMeasuredPeakLabel(double? leftPeakDbfs, double? rightPeakDbfs)
    {
        var values = new[] { leftPeakDbfs, rightPeakDbfs }
            .OfType<double>()
            .Where(double.IsFinite)
            .ToArray();
        if (values.Length == 0)
        {
            return null;
        }

        return $"Peak {values.Max():0.0} dBFS";
    }

    private static int EstimateEncoderLoad(
        NativeMediaCoreStateSnapshot snapshot,
        bool recording,
        bool streaming)
    {
        if (!recording && !streaming && snapshot.EncoderSession.Status is not "encoding")
        {
            return 0;
        }

        var load = 14 + snapshot.ProgramFrameCount % 18;
        if (streaming)
        {
            load += 8;
        }

        if (recording)
        {
            load += 6;
        }

        if (snapshot.Compositor.DroppedFrameCount > 0)
        {
            load += 4;
        }

        return Math.Min(100, load);
    }

    private static int ResolveDroppedFrames(NativeMediaCoreStateSnapshot snapshot)
    {
        var healthDrops = snapshot.OutputHealth.Sum(item => item.DroppedFrames);
        var compositorDrops = snapshot.Compositor.DroppedFrameCount;
        var recordingDrops = snapshot.Recording?.TotalDroppedFrames ?? 0;
        return Math.Max(healthDrops, Math.Max(compositorDrops, recordingDrops));
    }

}
