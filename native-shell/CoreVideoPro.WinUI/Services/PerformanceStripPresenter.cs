using System.Globalization;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One footer cell of the performance strip: its label, value, bar fill (0..1) and colour level.</summary>
public sealed record PerformanceCell(string Label, string Value, double Bar, OperatorAlertLevel Level);

/// <summary>What the shell's own sampler measured (<see cref="SystemPerformanceSampler"/>); null fields were not measured.</summary>
public sealed record SystemPerformanceSample(
    double? CvpCpuPercent,
    double? SystemCpuPercent,
    double? GpuPercent,
    long? GpuUsedBytes,
    long? GpuTotalBytes);

/// <summary>
/// The Studio footer's performance strip (owner-approved mockup 2026-12-24; docs/reference/studio-status-strip.md):
/// RENDER <c>x.x / budget ms</c>, CPU <c>CVP% · PC n%</c>, GPU <c>n% · used/total GB</c>, MEMORY <c>n.n GB free</c>, each with a
/// small bar, plus the DROPPED warning. Each cell goes amber, then red, against the thresholds below and clears on recovery;
/// leaving a level needs a margin below its line, so a value hovering at the line does not flicker. Pure projection; the
/// view model calls it at most twice a second.
/// </summary>
public sealed class PerformanceStripPresenter
{
    // RENDER: share of the frame budget taken by the p95 tick of the last second; red also on any deadline miss in it.
    public const double RenderWarnShare = 0.80;
    public const double RenderErrorShare = 0.95;
    public const double RenderMargin = 0.05;
    // CPU: the whole PC (a saturated PC drops frames whoever uses it). CoreVideo's own share is shown, not judged.
    public const double CpuWarnPercent = 85;
    public const double CpuErrorPercent = 95;
    public const double CpuMargin = 5;
    // GPU: the busiest engine of the adapter, and its dedicated video memory in use; the worse of the two colours the cell.
    public const double GpuWarnPercent = 85;
    public const double GpuErrorPercent = 95;
    public const double GpuMargin = 5;
    public const double VramWarnShare = 0.90;
    public const double VramErrorShare = 0.97;
    public const double VramMargin = 0.03;
    /// <summary>DROPPED is amber while the dropped-frame count rose within this long.</summary>
    public static readonly TimeSpan DroppedRiseHold = TimeSpan.FromSeconds(10);

    private int? _lastDropped;
    private DateTimeOffset? _lastRise;
    private OperatorAlertLevel _gpuUtilLevel;
    private OperatorAlertLevel _vramLevel;

    public PerformanceCell Render { get; private set; } = new("RENDER", "—", 0, OperatorAlertLevel.Normal);
    public PerformanceCell Cpu { get; private set; } = new("CPU", "—", 0, OperatorAlertLevel.Normal);
    public PerformanceCell Gpu { get; private set; } = new("GPU", "—", 0, OperatorAlertLevel.Normal);
    public PerformanceCell Memory { get; private set; } = new("MEMORY", "—", 0, OperatorAlertLevel.Normal);
    public OperatorAlertLevel DroppedLevel { get; private set; }

    private ControlPerformanceState _control = ControlPerformanceState.Unknown;

    /// <summary>Projects one view. Returns true when any cell changed. <paramref name="droppedFrames"/> is Program's dropped
    /// frame count (null before the core reports one).</summary>
    public bool Apply(MediaCoreRenderTiming? render, SystemPerformanceSample? system, MediaCoreOperatorAlerts? alerts,
        int? droppedFrames, DateTimeOffset now)
    {
        var before = (Render, Cpu, Gpu, Memory, DroppedLevel);

        // RENDER
        double? p95 = null, budget = null;
        var misses = 0;
        if (render is { Samples: > 0, BudgetMs: > 0 } r && double.IsFinite(r.TickP95Ms) && double.IsFinite(r.BudgetMs))
        {
            p95 = r.TickP95Ms;
            budget = r.BudgetMs;
            misses = (int)Math.Clamp(r.DeadlineMisses, 0, int.MaxValue);
            var share = r.TickP95Ms / r.BudgetMs;
            var level = misses > 0 ? OperatorAlertLevel.Error : Level(share, RenderWarnShare, RenderErrorShare, RenderMargin, Render.Level);
            Render = new("RENDER", Invariant($"{r.TickP95Ms:0.0} / {r.BudgetMs:0.0} ms"), Bar(share), level);
        }
        else
        {
            Render = new("RENDER", "—", 0, OperatorAlertLevel.Normal);
        }

        // CPU
        if (system?.SystemCpuPercent is { } pc && double.IsFinite(pc))
        {
            var cvp = system.CvpCpuPercent is { } own && double.IsFinite(own) ? Invariant($"{Math.Round(own):0}%") : "—";
            Cpu = new("CPU", Invariant($"{cvp} · PC {Math.Round(pc):0}%"), Bar(pc / 100),
                Level(pc, CpuWarnPercent, CpuErrorPercent, CpuMargin, Cpu.Level));
        }
        else
        {
            Cpu = new("CPU", "—", 0, OperatorAlertLevel.Normal);
        }

        // GPU
        if (system?.GpuPercent is { } gpu && double.IsFinite(gpu))
        {
            _gpuUtilLevel = Level(gpu, GpuWarnPercent, GpuErrorPercent, GpuMargin, _gpuUtilLevel);
            var memory = "";
            if (system.GpuUsedBytes is { } used && system.GpuTotalBytes is { } total && total > 0)
            {
                memory = $" · {Gb(used, total)}";
                _vramLevel = Level((double)used / total, VramWarnShare, VramErrorShare, VramMargin, _vramLevel);
            }
            else
            {
                _vramLevel = OperatorAlertLevel.Normal;
            }
            Gpu = new("GPU", Invariant($"{Math.Round(gpu):0}%") + memory, Bar(gpu / 100), Worse(_gpuUtilLevel, _vramLevel));
        }
        else
        {
            _gpuUtilLevel = _vramLevel = OperatorAlertLevel.Normal;
            Gpu = new("GPU", "—", 0, OperatorAlertLevel.Normal);
        }

        // MEMORY (the core's own classification: low below 4 GB of free commit, critical below 1 GB, SystemMemoryPolicy.h)
        var memoryLevel = alerts?.MemoryLevel ?? "unknown";
        if (alerts is not null && memoryLevel != "unknown")
        {
            var level = memoryLevel switch { "low" => OperatorAlertLevel.Warning, "critical" => OperatorAlertLevel.Error, _ => OperatorAlertLevel.Normal };
            var usedShare = alerts.CommitLimitMb > 0 ? 1 - alerts.CommitAvailableMb / alerts.CommitLimitMb : 0;
            Memory = new(level == OperatorAlertLevel.Normal ? "MEMORY" : "MEMORY LOW", OperatorAlertsPresenter.FreeLabel(alerts.CommitAvailableMb) + " free",
                Bar(usedShare), level);
        }
        else
        {
            Memory = new("MEMORY", "—", 0, OperatorAlertLevel.Normal);
        }

        // DROPPED: amber while the count rose within the hold; a reset (a new Program session) is not a rise.
        if (droppedFrames is { } dropped)
        {
            if (_lastDropped is { } last && dropped > last) _lastRise = now;
            _lastDropped = dropped;
        }
        else
        {
            _lastDropped = null;
        }
        DroppedLevel = _lastRise is { } rise && now - rise < DroppedRiseHold ? OperatorAlertLevel.Warning : OperatorAlertLevel.Normal;

        _control = new ControlPerformanceState(
            new ControlRenderPerformance(Round1(p95), Round1(budget), misses, Wire(Render.Level, p95 is not null)),
            new ControlCpuPerformance(Round1(system?.CvpCpuPercent), Round1(system?.SystemCpuPercent), Wire(Cpu.Level, system?.SystemCpuPercent is not null)),
            new ControlGpuPerformance(Round1(system?.GpuPercent), Mb(system?.GpuUsedBytes), Mb(system?.GpuTotalBytes), Wire(Gpu.Level, system?.GpuPercent is not null)),
            new ControlMemoryPerformance(alerts is null || memoryLevel == "unknown" ? null : Math.Round(alerts.CommitAvailableMb),
                alerts is null || memoryLevel == "unknown" || alerts.CommitLimitMb <= 0 ? null : Math.Round(alerts.CommitLimitMb),
                Wire(Memory.Level, alerts is not null && memoryLevel != "unknown")),
            Wire(DroppedLevel, true));

        return before != (Render, Cpu, Gpu, Memory, DroppedLevel);
    }

    public ControlPerformanceState ToControlState() => _control;

    /// <summary>The levels only, so a state push happens when a colour changes, never for every new value.</summary>
    public string LevelSignature => $"{Render.Level}|{Cpu.Level}|{Gpu.Level}|{Memory.Level}|{DroppedLevel}";

    /// <summary>Normal below <paramref name="warn"/>, Warning from it, Error from <paramref name="error"/>. Leaving a level needs
    /// <paramref name="margin"/> below its line.</summary>
    public static OperatorAlertLevel Level(double value, double warn, double error, double margin, OperatorAlertLevel previous)
    {
        if (value >= error || (previous == OperatorAlertLevel.Error && value >= error - margin)) return OperatorAlertLevel.Error;
        if (value >= warn || (previous >= OperatorAlertLevel.Warning && value >= warn - margin)) return OperatorAlertLevel.Warning;
        return OperatorAlertLevel.Normal;
    }

    /// <summary>"3.2/24 GB": used with one decimal; the total whole from 10 GB up, else one decimal.</summary>
    public static string Gb(long usedBytes, long totalBytes)
    {
        const double gb = 1024d * 1024 * 1024;
        var total = totalBytes / gb;
        var totalText = total >= 10 ? Math.Round(total).ToString("0", CultureInfo.InvariantCulture) : total.ToString("0.0", CultureInfo.InvariantCulture);
        return Invariant($"{usedBytes / gb:0.0}/{totalText} GB");
    }

    private static OperatorAlertLevel Worse(OperatorAlertLevel a, OperatorAlertLevel b) => a > b ? a : b;
    private static double Bar(double share) => double.IsFinite(share) ? Math.Clamp(share, 0, 1) : 0;
    private static double? Round1(double? value) => value is { } v && double.IsFinite(v) ? Math.Round(v, 1) : null;
    private static double? Mb(long? bytes) => bytes is { } b ? Math.Round(b / (1024d * 1024)) : null;
    private static string Wire(OperatorAlertLevel level, bool measured) => !measured ? "unknown" : level switch
    {
        OperatorAlertLevel.Warning => "warning",
        OperatorAlertLevel.Error => "error",
        _ => "ok"
    };
    private static string Invariant(FormattableString text) => text.ToString(CultureInfo.InvariantCulture);
}
