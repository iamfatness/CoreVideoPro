using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The Studio footer's performance strip (owner-approved mockup 2026-12-24): values, bars, the amber and red thresholds,
/// recovery, the DROPPED rise and the <c>performance</c> control node.</summary>
public sealed class PerformanceStripPresenterTests
{
    private static readonly DateTimeOffset T0 = new(2026, 12, 24, 22, 0, 0, TimeSpan.Zero);

    private static MediaCoreRenderTiming Render(double p95, double budget = 16.666667, double misses = 0, double samples = 60) =>
        new() { WindowMs = 1000, Samples = samples, TickP95Ms = p95, TickMaxMs = p95, BudgetMs = budget, DeadlineMisses = misses };

    private static SystemPerformanceSample System(double? cvp = 12, double? pc = 38, double? gpu = 31, long? usedGb10 = 32, long? totalGb = 24) =>
        new(cvp, pc, gpu, usedGb10 is { } u ? u * 1024L * 1024 * 1024 / 10 : null, totalGb is { } t ? t * 1024L * 1024 * 1024 : null);

    private static MediaCoreOperatorAlerts Memory(string level, double freeMb, double limitMb = 65_536) =>
        new() { MemoryLevel = level, CommitAvailableMb = freeMb, CommitLimitMb = limitMb };

    [Fact]
    public void BeforeAnythingIsMeasuredEveryCellIsADash()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(null, null, null, null, T0);
        Assert.All(new[] { strip.Render, strip.Cpu, strip.Gpu, strip.Memory }, cell =>
        {
            Assert.Equal("—", cell.Value);
            Assert.Equal(0, cell.Bar);
            Assert.Equal(OperatorAlertLevel.Normal, cell.Level);
        });
        var control = strip.ToControlState();
        Assert.Equal("unknown", control.Render.Level);
        Assert.Equal("unknown", control.Cpu.Level);
        Assert.Equal("unknown", control.Gpu.Level);
        Assert.Equal("unknown", control.Memory.Level);
        Assert.Null(control.Render.P95Ms);
    }

    [Fact]
    public void AHealthyShowReadsLikeTheMockup()
    {
        var strip = new PerformanceStripPresenter();
        Assert.True(strip.Apply(Render(9.4), System(), Memory("ok", 19_046), 0, T0));
        Assert.Equal(new PerformanceCell("RENDER", "9.4 / 16.7 ms", 9.4 / 16.666667, OperatorAlertLevel.Normal), strip.Render);
        Assert.Equal("12% · PC 38%", strip.Cpu.Value);
        Assert.Equal(0.38, strip.Cpu.Bar, 6);
        Assert.Equal("31% · 3.2/24 GB", strip.Gpu.Value);
        Assert.Equal(0.31, strip.Gpu.Bar, 6);
        Assert.Equal("MEMORY", strip.Memory.Label);
        Assert.Equal("18.6 GB free", strip.Memory.Value);
        Assert.Equal(1 - 19_046d / 65_536, strip.Memory.Bar, 6);
        Assert.Equal(OperatorAlertLevel.Normal, strip.DroppedLevel);

        var control = strip.ToControlState();
        Assert.Equal(9.4, control.Render.P95Ms);
        Assert.Equal(16.7, control.Render.BudgetMs);
        Assert.Equal("ok", control.Render.Level);
        Assert.Equal(12, control.Cpu.ProcessPercent);
        Assert.Equal(38, control.Cpu.SystemPercent);
        Assert.Equal(31, control.Gpu.Percent);
        Assert.Equal(3277, control.Gpu.UsedMb);
        Assert.Equal(24_576, control.Gpu.TotalMb);
        Assert.Equal(19_046, control.Memory.FreeMb);
        Assert.Equal(65_536, control.Memory.LimitMb);
        Assert.Equal("ok", control.DroppedLevel);

        Assert.False(strip.Apply(Render(9.4), System(), Memory("ok", 19_046), 0, T0.AddSeconds(1))); // unchanged
    }

    [Theory]
    [InlineData(13.2, OperatorAlertLevel.Normal)]   // 79 %
    [InlineData(13.4, OperatorAlertLevel.Warning)]  // 80 %
    [InlineData(15.1, OperatorAlertLevel.Warning)]  // 91 %, the mockup's trouble screen
    [InlineData(15.9, OperatorAlertLevel.Error)]    // 95 %
    [InlineData(22.0, OperatorAlertLevel.Error)]
    public void RenderGoesAmberAtEightyAndRedAtNinetyFivePercentOfTheBudget(double p95, OperatorAlertLevel level)
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(Render(p95), null, null, null, T0);
        Assert.Equal(level, strip.Render.Level);
        Assert.InRange(strip.Render.Bar, 0, 1);
    }

    [Fact]
    public void AnyDeadlineMissInTheLastSecondTurnsRenderRedAndRecoveryClearsIt()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(Render(8, misses: 1), null, null, null, T0);
        Assert.Equal(OperatorAlertLevel.Error, strip.Render.Level);
        Assert.Equal("error", strip.ToControlState().Render.Level);
        Assert.Equal(1, strip.ToControlState().Render.DeadlineMisses);

        strip.Apply(Render(8), null, null, null, T0.AddSeconds(1));
        Assert.Equal(OperatorAlertLevel.Normal, strip.Render.Level);
    }

    [Fact]
    public void LeavingALevelNeedsAMarginBelowItsLine()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(Render(16.0), null, null, null, T0);           // 96 %: red
        strip.Apply(Render(15.2), null, null, null, T0);           // 91 %: still red (needs < 90 %)
        Assert.Equal(OperatorAlertLevel.Error, strip.Render.Level);
        strip.Apply(Render(14.8), null, null, null, T0);           // 89 %: amber
        Assert.Equal(OperatorAlertLevel.Warning, strip.Render.Level);
        strip.Apply(Render(12.8), null, null, null, T0);           // 77 %: still amber (needs < 75 %)
        Assert.Equal(OperatorAlertLevel.Warning, strip.Render.Level);
        strip.Apply(Render(12.4), null, null, null, T0);           // 74 %: clear
        Assert.Equal(OperatorAlertLevel.Normal, strip.Render.Level);

        Assert.Equal(OperatorAlertLevel.Warning, PerformanceStripPresenter.Level(85, 85, 95, 5, OperatorAlertLevel.Normal));
        Assert.Equal(OperatorAlertLevel.Normal, PerformanceStripPresenter.Level(84.9, 85, 95, 5, OperatorAlertLevel.Normal));
        Assert.Equal(OperatorAlertLevel.Warning, PerformanceStripPresenter.Level(81, 85, 95, 5, OperatorAlertLevel.Warning));
    }

    [Theory]
    [InlineData(71, OperatorAlertLevel.Normal)]  // the mockup's trouble screen: PC 71 % stays normal
    [InlineData(85, OperatorAlertLevel.Warning)]
    [InlineData(96, OperatorAlertLevel.Error)]
    public void CpuIsJudgedOnTheWholePc(double pc, OperatorAlertLevel level)
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(null, System(cvp: 99, pc: pc), null, null, T0);
        Assert.Equal(level, strip.Cpu.Level);
        Assert.Equal(pc / 100, strip.Cpu.Bar, 6);
    }

    [Fact]
    public void GpuTakesTheWorseOfEngineLoadAndVideoMemory()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(null, System(gpu: 40, usedGb10: 220, totalGb: 24), null, null, T0); // 22/24 GB = 92 %
        Assert.Equal(OperatorAlertLevel.Warning, strip.Gpu.Level);
        Assert.Equal("40% · 22.0/24 GB", strip.Gpu.Value);
        strip.Apply(null, System(gpu: 97, usedGb10: 30, totalGb: 24), null, null, T0);
        Assert.Equal(OperatorAlertLevel.Error, strip.Gpu.Level);
        strip.Apply(null, System(gpu: 20, usedGb10: 30, totalGb: 24), null, null, T0);
        Assert.Equal(OperatorAlertLevel.Normal, strip.Gpu.Level);

        strip.Apply(null, System(gpu: 20, usedGb10: null, totalGb: null), null, null, T0); // no memory counter: load only
        Assert.Equal("20%", strip.Gpu.Value);
        Assert.Equal("3.5/8.0 GB", PerformanceStripPresenter.Gb(3_758_096_384, 8L * 1024 * 1024 * 1024));
    }

    [Fact]
    public void MemoryLowIsAmberCriticalIsRedBothReadMemoryLowAndRecoveryClears()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(null, null, Memory("low", 3_500), null, T0);
        Assert.Equal(new PerformanceCell("MEMORY LOW", "3.4 GB free", 1 - 3_500d / 65_536, OperatorAlertLevel.Warning), strip.Memory);
        Assert.Equal("warning", strip.ToControlState().Memory.Level);

        strip.Apply(null, null, Memory("critical", 1_024), null, T0);
        Assert.Equal("MEMORY LOW", strip.Memory.Label);
        Assert.Equal("1.0 GB free", strip.Memory.Value);
        Assert.Equal(OperatorAlertLevel.Error, strip.Memory.Level);

        strip.Apply(null, null, Memory("ok", 6_000), null, T0);
        Assert.Equal("MEMORY", strip.Memory.Label);
        Assert.Equal(OperatorAlertLevel.Normal, strip.Memory.Level);

        strip.Apply(null, null, Memory("unknown", 0), null, T0);
        Assert.Equal("—", strip.Memory.Value);
    }

    [Fact]
    public void DroppedIsAmberForTenSecondsAfterTheCountRises()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(null, null, null, 0, T0);
        Assert.Equal(OperatorAlertLevel.Normal, strip.DroppedLevel);
        strip.Apply(null, null, null, 12, T0.AddSeconds(1));
        Assert.Equal(OperatorAlertLevel.Warning, strip.DroppedLevel);
        Assert.Equal("warning", strip.ToControlState().DroppedLevel);
        strip.Apply(null, null, null, 12, T0.AddSeconds(10.9));
        Assert.Equal(OperatorAlertLevel.Warning, strip.DroppedLevel);
        strip.Apply(null, null, null, 12, T0.AddSeconds(11));
        Assert.Equal(OperatorAlertLevel.Normal, strip.DroppedLevel);
        strip.Apply(null, null, null, 0, T0.AddSeconds(12)); // a new Program session resets the count: not a rise
        Assert.Equal(OperatorAlertLevel.Normal, strip.DroppedLevel);
    }

    [Fact]
    public void TheLevelSignatureMovesOnlyWithAColour()
    {
        var strip = new PerformanceStripPresenter();
        strip.Apply(Render(9.4), System(), Memory("ok", 19_046), 0, T0);
        var signature = strip.LevelSignature;
        strip.Apply(Render(9.9), System(cvp: 14, pc: 40), Memory("ok", 19_000), 0, T0);
        Assert.Equal(signature, strip.LevelSignature);
        strip.Apply(Render(15.1), System(), Memory("ok", 19_000), 0, T0);
        Assert.NotEqual(signature, strip.LevelSignature);
    }
}
