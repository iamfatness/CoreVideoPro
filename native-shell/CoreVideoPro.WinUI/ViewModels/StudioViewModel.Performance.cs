using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// The Studio footer's performance strip (owner-approved mockup 2026-12-24; docs/reference/studio-status-strip.md): RENDER,
/// CPU, GPU and MEMORY beside PROGRAM and DROPPED, each with a bar, and DROPPED's amber while frames are being dropped.
/// Strangler partial; thresholds and text live in <see cref="PerformanceStripPresenter"/>. Inputs: the core's
/// <c>renderTiming</c> and <c>operatorAlerts</c> (kept from each snapshot apply, nothing else done there), the shell's
/// <see cref="SystemPerformanceSampler"/> (its own background thread) and Program's dropped-frame count. One UI-thread timer
/// re-projects them twice a second, so the strip never updates faster than 2 Hz and nothing here runs on the render thread
/// or under coreMutex. A level change pushes control state (<c>state.performance</c>); a new value alone does not.
/// </summary>
public sealed partial class StudioViewModel
{
    private const double PerformanceBarWidth = 100;
    private readonly PerformanceStripPresenter _performanceStrip = new();
    private SystemPerformanceSampler? _performanceSampler;
    private DispatcherQueueTimer? _performanceTimer;
    private SystemPerformanceSample? _systemSample;
    private MediaCoreRenderTiming? _renderTiming;
    private MediaCoreOperatorAlerts? _performanceAlerts;
    private int? _programDroppedFrames;
    private string _performanceLevels = "";

    /// <summary>Raised on the UI thread when a cell changes colour (a control state push).</summary>
    public event Action? PerformanceLevelsChanged;

    public string RenderStatValue => _performanceStrip.Render.Value;
    public Brush RenderStatBrush => AlertBrush(_performanceStrip.Render.Level);
    public Brush RenderStatBarBrush => BarBrush(_performanceStrip.Render.Level);
    public double RenderStatBarWidth => PerformanceBarWidth * _performanceStrip.Render.Bar;
    public string CpuStatValue => _performanceStrip.Cpu.Value;
    public Brush CpuStatBrush => AlertBrush(_performanceStrip.Cpu.Level);
    public Brush CpuStatBarBrush => BarBrush(_performanceStrip.Cpu.Level);
    public double CpuStatBarWidth => PerformanceBarWidth * _performanceStrip.Cpu.Bar;
    public string GpuStatValue => _performanceStrip.Gpu.Value;
    public Brush GpuStatBrush => AlertBrush(_performanceStrip.Gpu.Level);
    public Brush GpuStatBarBrush => BarBrush(_performanceStrip.Gpu.Level);
    public double GpuStatBarWidth => PerformanceBarWidth * _performanceStrip.Gpu.Bar;
    public string MemoryStatLabel => _performanceStrip.Memory.Label;
    public string MemoryStatValue => _performanceStrip.Memory.Value;
    /// <summary>MEMORY LOW takes the cell's amber or red; plain MEMORY keeps the footer's dim label colour.</summary>
    public Brush MemoryStatLabelBrush => _operatorAlerts.MemoryLevel == OperatorAlertLevel.Normal
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x5C, 0x65, 0x6B))   // StudioDimBrush, as OutputStatLabel
        : AlertBrush(_operatorAlerts.MemoryLevel);
    public Brush MemoryStatBarBrush => BarBrush(_performanceStrip.Memory.Level);
    public double MemoryStatBarWidth => PerformanceBarWidth * _performanceStrip.Memory.Bar;
    public Brush DroppedStatBrush => AlertBrush(_performanceStrip.DroppedLevel);

    internal ControlPerformanceState PerformanceForControl() => _performanceStrip.ToControlState();

    /// <summary>MainWindow, once the window exists: starts the sampler and the 2 Hz strip timer.</summary>
    internal void StartPerformanceStrip()
    {
        if (_dispatcher is null || _performanceTimer is not null) return;
        _performanceSampler = new SystemPerformanceSampler(LaunchLog.Write);
        _performanceSampler.Sampled += sample => Volatile.Write(ref _systemSample, sample);
        _performanceSampler.Start();
        _performanceTimer = _dispatcher.CreateTimer();
        _performanceTimer.Interval = SystemPerformanceSampler.Interval;
        _performanceTimer.Tick += (_, _) => RefreshPerformanceStrip();
        _performanceTimer.Start();
    }

    /// <summary>MainWindow, at shutdown.</summary>
    internal void StopPerformanceStrip()
    {
        _performanceTimer?.Stop();
        _performanceTimer = null;
        _performanceSampler?.Dispose();
        _performanceSampler = null;
    }

    // Snapshot apply (UI thread): keep the inputs only; the timer projects them.
    private void ObservePerformanceSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        _renderTiming = snapshot.RenderTiming;
        _performanceAlerts = snapshot.OperatorAlerts;
        _programDroppedFrames = Transport.DroppedFrames;
    }

    private void RefreshPerformanceStrip()
    {
        if (_shutdownPrepared) return;
        if (!_performanceStrip.Apply(_renderTiming, Volatile.Read(ref _systemSample), _performanceAlerts, _programDroppedFrames, DateTimeOffset.UtcNow))
            return;
        OnPropertyChanged(nameof(RenderStatValue));
        OnPropertyChanged(nameof(RenderStatBrush));
        OnPropertyChanged(nameof(RenderStatBarBrush));
        OnPropertyChanged(nameof(RenderStatBarWidth));
        OnPropertyChanged(nameof(CpuStatValue));
        OnPropertyChanged(nameof(CpuStatBrush));
        OnPropertyChanged(nameof(CpuStatBarBrush));
        OnPropertyChanged(nameof(CpuStatBarWidth));
        OnPropertyChanged(nameof(GpuStatValue));
        OnPropertyChanged(nameof(GpuStatBrush));
        OnPropertyChanged(nameof(GpuStatBarBrush));
        OnPropertyChanged(nameof(GpuStatBarWidth));
        OnPropertyChanged(nameof(MemoryStatLabel));
        OnPropertyChanged(nameof(MemoryStatValue));
        OnPropertyChanged(nameof(MemoryStatLabelBrush));
        OnPropertyChanged(nameof(MemoryStatBarBrush));
        OnPropertyChanged(nameof(MemoryStatBarWidth));
        OnPropertyChanged(nameof(DroppedStatBrush));
        var levels = _performanceStrip.LevelSignature;
        if (levels == _performanceLevels) return;
        if (_performanceLevels.Length > 0) LaunchLog.Write($"performance: levels {levels} render={RenderStatValue} cpu={CpuStatValue} gpu={GpuStatValue}");
        _performanceLevels = levels;
        PerformanceLevelsChanged?.Invoke();
    }

    // The bar: green when normal (the footer's live green), then the same amber / red as the value.
    private static Brush BarBrush(OperatorAlertLevel level) => level == OperatorAlertLevel.Normal
        ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x22, 0xC8, 0x6E))   // StudioLiveBrush
        : AlertBrush(level);
}
