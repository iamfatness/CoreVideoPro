using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Audio return buses ret-1..ret-4 on the A1 (#1538, docs/reference/audio-returns.md).</summary>
public sealed class AudioReturnsViewModelTests
{
    private static AudioRoutingMatrixViewModel Matrix()
    {
        var matrix = new AudioRoutingMatrixViewModel();
        matrix.Build([new RoutingSource("mic-1", "Mic 1"), new RoutingSource("zoom-mix", "Zoom")]);
        return matrix;
    }

    // #1538 phase 2: while the Zoom feed sends ret-2 to meeting B, the core keeps the Zoom feed strip out of ret-2. The card
    // shows it checked and locked and counts it; it is never synced or saved (the core enforces it), and it moves with the feed.
    [Fact]
    public void FeedReturnShowsZoomFeedExcludedAndLocked()
    {
        var matrix = new AudioRoutingMatrixViewModel();
        matrix.Build([new RoutingSource("mic-1", "Mic 1"), new RoutingSource("zoom-feed", "Zoom feed")]);
        var changes = 0;
        matrix.ReturnsChanged += () => changes++;
        var ret2 = matrix.FindReturn("ret-2")!;
        matrix.SetReturnExcluded(ret2, "mic-1", true);
        changes = 0;

        matrix.SetZoomFeedReturn("ret-2");
        Assert.True(ret2.Excludes("zoom-feed"));
        Assert.True(ret2.IsLockedExclusion("zoom-feed"));
        Assert.False(ret2.IsLockedExclusion("mic-1"));
        Assert.Equal("Exclude (2)", ret2.ExcludeLabel);
        Assert.False(matrix.FindReturn("ret-1")!.Excludes("zoom-feed"));
        Assert.Equal("Exclude", matrix.FindReturn("ret-1")!.ExcludeLabel);
        Assert.Equal(0, changes);
        Assert.Equal(["mic-1"], matrix.BuildReturns().Single(r => r.BusId == "ret-2").Exclude);

        // Already excluded by the operator: counted once.
        matrix.SetReturnExcluded(ret2, "zoom-feed", true);
        Assert.Equal("Exclude (2)", ret2.ExcludeLabel);
        matrix.SetReturnExcluded(ret2, "zoom-feed", false);

        // The feed moves to ret-3, then leaves.
        matrix.SetZoomFeedReturn("ret-3");
        Assert.False(ret2.IsLockedExclusion("zoom-feed"));
        Assert.Equal("Exclude (1)", ret2.ExcludeLabel);
        Assert.True(matrix.FindReturn("ret-3")!.IsLockedExclusion("zoom-feed"));
        matrix.SetZoomFeedReturn(null);
        Assert.All(matrix.Returns, ret => Assert.Null(ret.LockedExcludedStripId));
    }

    [Fact]
    public void FourProgramMinusReturnsByDefault()
    {
        var returns = Matrix().BuildReturns();
        Assert.Equal(["ret-1", "ret-2", "ret-3", "ret-4"], returns.Select(r => r.BusId));
        Assert.All(returns, r =>
        {
            Assert.Equal("program-minus", r.Mode);
            Assert.Empty(r.Exclude);
            Assert.Equal(0, r.LevelDb);
            Assert.False(r.Muted);
        });
    }

    [Fact]
    public void ReturnsAreNotMatrixColumnsInProgramMinus()
    {
        var matrix = Matrix();
        Assert.DoesNotContain(matrix.BusHeaders, bus => bus.Id.StartsWith("ret-", StringComparison.Ordinal));
        Assert.DoesNotContain(matrix.Rows.SelectMany(r => r.Cells), cell => cell.Bus.Id.StartsWith("ret-", StringComparison.Ordinal));
    }

    [Fact]
    public void ExcludeTogglesReachTheSyncCommand()
    {
        var matrix = Matrix();
        var changes = 0;
        matrix.ReturnsChanged += () => changes++;
        var ret = matrix.FindReturn("ret-1")!;
        matrix.SetReturnExcluded(ret, "zoom-mix", true);
        matrix.SetReturnExcluded(ret, "zoom-mix", true);
        Assert.Equal(1, changes);
        Assert.Equal("Exclude (1)", ret.ExcludeLabel);

        var context = new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "scene",
            AudioReturns = matrix.BuildReturns()
                .Select(r => new MediaCoreAudioReturnWire(r.BusId, r.Mode, r.Exclude, r.LevelDb, r.Muted)).ToList()
        };
        var command = MediaCoreCommandBuilder.BuildSyncCommands(context)
            .Single(c => c.Type == "sync-audio-routing-matrix");
        var first = command.ExtensionData!["returns"][0];
        Assert.Equal("ret-1", first.GetProperty("busId").GetString());
        Assert.Equal("program-minus", first.GetProperty("mode").GetString());
        Assert.Equal(["zoom-mix"], first.GetProperty("exclude").EnumerateArray().Select(e => e.GetString()));
        Assert.Equal(4, command.ExtensionData["returns"].GetArrayLength());

        matrix.SetReturnExcluded(ret, "zoom-mix", false);
        Assert.Equal(2, changes);
        Assert.Empty(matrix.BuildReturns()[0].Exclude);
    }

    [Fact]
    public void ManualModeAddsAMatrixColumnAndProgramMinusRemovesIt()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-2")!;
        matrix.SetReturnManual(ret, true);
        Assert.Contains(matrix.BusHeaders, bus => bus.Id == "ret-2");
        var cell = matrix.Rows.Single(r => r.SourceId == "mic-1").Cells.Single(c => c.Bus.Id == "ret-2");
        Assert.False(cell.IsRouted);
        matrix.SelectCrosspointCommand.Execute(cell);
        Assert.True(cell.IsRouted);
        Assert.Equal("manual", matrix.BuildReturns()[1].Mode);

        var unrouted = new List<string>();
        matrix.RouteChanged += c => { if (!c.IsRouted) unrouted.Add(c.Bus.Id); };
        matrix.SetReturnManual(ret, false);
        Assert.DoesNotContain(matrix.BusHeaders, bus => bus.Id == "ret-2");
        Assert.Equal(["ret-2"], unrouted);
        Assert.Equal("program-minus", matrix.BuildReturns()[1].Mode);
    }

    [Fact]
    public void ManualReturnColumnSurvivesARebuildAndIsNotRemovable()
    {
        var matrix = Matrix();
        matrix.SetReturnManual(matrix.FindReturn("ret-3")!, true);
        matrix.Build([new RoutingSource("mic-1", "Mic 1"), new RoutingSource("mic-2", "Mic 2")]);
        var column = matrix.BusHeaders.Single(bus => bus.Id == "ret-3");
        Assert.False(column.IsRemovable);
        Assert.False(AudioRoutingMatrixViewModel.IsBusRemovable("ret-3"));
        Assert.False(matrix.Rows.Single(r => r.SourceId == "mic-2").Cells.Single(c => c.Bus.Id == "ret-3").IsRouted);
        matrix.RemoveBusCommand.Execute(column);
        Assert.Contains(matrix.BusHeaders, bus => bus.Id == "ret-3");
    }

    [Fact]
    public void LevelIsClampedToMinus60Plus10AndMuteSyncs()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-4")!;
        var changes = 0;
        matrix.ReturnsChanged += () => changes++;
        matrix.SetReturnLevelDb(ret, 25);
        Assert.Equal(10, ret.LevelDb);
        matrix.SetReturnLevelDb(ret, -200);
        Assert.Equal(-60, ret.LevelDb);
        matrix.SetReturnLevelDb(ret, double.NaN);
        Assert.Equal(-60, ret.LevelDb);
        matrix.SetReturnMuted(ret, true);
        Assert.True(matrix.BuildReturns()[3].Muted);
        Assert.Equal(3, changes);
    }

    [Fact]
    public void ListeningToAProgramMinusReturnSelectsItsBus()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-1")!;
        matrix.SetReturnListening(ret, true);
        Assert.Equal("ret-1", matrix.MonitorListenBusId);
        Assert.True(ret.IsListening);
        matrix.SetListening(matrix.BusHeaders.Single(b => b.Id == "aux-1"), true);
        Assert.False(ret.IsListening);
        Assert.Equal("aux-1", matrix.MonitorListenBusId);
    }

    [Fact]
    public void MetersShowDashUntilTheCoreMeasuresThem()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-1")!;
        Assert.Equal("—", ret.LufsSLabel);
        Assert.Equal("—", ret.TruePeakLabel);
        var frame = new CoreAudioMetersEvent(1, 40, [],
            [
                new CoreAudioMeterReading("master", -10, -20, -23, -23, -23, -9),
                new CoreAudioMeterReading("ret-1", -12, -22, -24.5, -24.0, null, -11.2)
            ], "pgm", null, false);
        matrix.ApplyReturnMeters(AudioReturnMeterReadings.From(frame), 1_000);
        Assert.Equal("−24.0 LUFS-S", ret.LufsSLabel);
        Assert.Equal("—", ret.LufsILabel);
        Assert.Equal("−11.2 dBTP", ret.TruePeakLabel);
        Assert.Equal(0.8, ret.MeterFraction, 3);
        Assert.Equal("—", matrix.FindReturn("ret-2")!.LufsSLabel);
    }

    [Fact]
    public void AReturnMissingFromOneFrameKeepsItsReadingUntilTheHoldEnds()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-1")!;
        var withReturn = new CoreAudioMetersEvent(1, 40, [],
            [new CoreAudioMeterReading("ret-1", -12, -22, -24.5, -24.0, -23.0, -11.2)], "pgm", null, false);
        var withoutReturn = new CoreAudioMetersEvent(2, 40, [],
            [new CoreAudioMeterReading("master", -10, -20, -23, -23, -23, -9)], "pgm", null, false);

        matrix.ApplyReturnMeters(AudioReturnMeterReadings.From(withReturn), 10_000);
        matrix.ApplyReturnMeters(AudioReturnMeterReadings.From(withoutReturn), 10_080);
        Assert.Equal("−24.0 LUFS-S", ret.LufsSLabel);
        Assert.Equal(80, ret.MeterLevel, 3);

        matrix.ApplyReturnMeters(AudioReturnMeterReadings.From(withoutReturn), 10_000 + AudioReturnViewModel.MeterHoldMs);
        Assert.Equal("—", ret.LufsSLabel);
        Assert.Equal(0, ret.MeterLevel, 3);
    }

    [Fact]
    public void ClearingTheMetersDashesEveryReturnAtOnce()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-1")!;
        var frame = new CoreAudioMetersEvent(1, 40, [],
            [new CoreAudioMeterReading("ret-1", -12, -22, -24.5, -24.0, -23.0, -11.2)], "pgm", null, false);
        matrix.ApplyReturnMeters(AudioReturnMeterReadings.From(frame), 10_000);
        matrix.ClearReturnMeters();
        Assert.Equal("—", ret.TruePeakLabel);
    }

    [Fact]
    public void SilenceShowsADashLikeTheMasterMeters()
    {
        var matrix = Matrix();
        var ret = matrix.FindReturn("ret-1")!;
        var frame = new CoreAudioMetersEvent(1, 40, [],
            [new CoreAudioMeterReading("ret-1", -120, -120, -120, -120, -120, -120)], "pgm", null, false);
        matrix.ApplyReturnMeters(AudioReturnMeterReadings.From(frame), 1_000);
        Assert.Equal("—", ret.LufsSLabel);
        Assert.Equal("—", ret.LufsILabel);
        Assert.Equal("—", ret.TruePeakLabel);
    }

    [Fact]
    public void ReturnsRoundTripThroughPreferences()
    {
        var matrix = Matrix();
        matrix.SetReturnManual(matrix.FindReturn("ret-2")!, true);
        matrix.SetReturnExcluded(matrix.FindReturn("ret-1")!, "zoom-mix", true);
        matrix.SetReturnLevelDb(matrix.FindReturn("ret-1")!, -6);
        var saved = AudioReturnPreferences.ToPreferences(matrix.BuildReturns());
        var json = System.Text.Json.JsonSerializer.Serialize(new ProductionOutputPreferences { AudioReturns = saved });
        var loaded = System.Text.Json.JsonSerializer.Deserialize<ProductionOutputPreferences>(json)!;

        var restored = Matrix();
        var changes = 0;
        restored.ReturnsChanged += () => changes++;
        restored.RestoreReturns(AudioReturnPreferences.FromPreferences(loaded.AudioReturns));
        Assert.Equal(0, changes);
        Assert.Equal(matrix.BuildReturns(), restored.BuildReturns(), new SettingComparer());
        Assert.Contains(restored.BusHeaders, bus => bus.Id == "ret-2");
    }

    [Fact]
    public void AnOlderPreferencesFileKeepsTheDefaults()
    {
        var loaded = System.Text.Json.JsonSerializer.Deserialize<ProductionOutputPreferences>("{\"Version\":20}")!;
        Assert.Null(loaded.AudioReturns);
        var matrix = Matrix();
        matrix.RestoreReturns(AudioReturnPreferences.FromPreferences(loaded.AudioReturns));
        Assert.All(matrix.BuildReturns(), r => Assert.Equal("program-minus", r.Mode));
    }

    private sealed class SettingComparer : IEqualityComparer<AudioReturnSetting>
    {
        public bool Equals(AudioReturnSetting? x, AudioReturnSetting? y) =>
            x is not null && y is not null && x.BusId == y.BusId && x.Mode == y.Mode && x.LevelDb == y.LevelDb &&
            x.Muted == y.Muted && x.Exclude.SequenceEqual(y.Exclude);

        public int GetHashCode(AudioReturnSetting obj) => obj.BusId.GetHashCode(StringComparison.Ordinal);
    }
}
