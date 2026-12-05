using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W4 Task 4.8: the BRANDING switches and DATA cards. The controls' XAML cannot be built headless (no WinUI bootstrap in tests),
/// so their behaviour lives in <see cref="GraphicsRailSwitchModel"/> and <see cref="GraphicsRailDataBehavior"/> and is tested here.</summary>
public sealed class GraphicsRailBrandingTests
{
    private static GraphicsTileTally Tally(GraphicsTileTallyKind kind, string refusal = "") => new(kind, false, "", "", false, refusal);
    private static GraphicsPlaylistRow Row(string kind, string id = "logo", string name = "Logo", string key = "F9") => new() { Id = id, Kind = kind, Name = name, Hotkey = key };

    private static GraphicsRailSwitchModel Model(List<string> calls, ControlInvokeResult result) => new()
    {
        Invoke = (id, args) => { calls.Add($"{id} [{string.Join(",", args)}]"); return Task.FromResult(result); },
    };

    [Fact]
    public async Task SwitchFollowsCoreStateNotTheClick()
    {
        var calls = new List<string>();
        var model = Model(calls, ControlInvokeResult.Success);
        model.Apply(Tally(GraphicsTileTallyKind.None));
        await model.ClickAsync("logo", Tally(GraphicsTileTallyKind.None)); // accepted, but the core has not changed yet
        Assert.Equal(["graphics.row.toggle [logo]"], calls);
        Assert.False(model.IsOn);
        model.Apply(Tally(GraphicsTileTallyKind.OnAir)); // the core's state arrives
        Assert.True(model.IsOn);
        model.Apply(Tally(GraphicsTileTallyKind.Held));
        Assert.True(model.IsOn);
        model.Apply(Tally(GraphicsTileTallyKind.Cued));
        Assert.False(model.IsOn); // cued is not on air
    }

    [Fact]
    public async Task RefusalSnapsTheSwitchBackAndShowsTheReason()
    {
        var model = Model([], ControlInvokeResult.Fail("No free slot for the logo"));
        model.Apply(Tally(GraphicsTileTallyKind.None));
        await model.ClickAsync("logo", Tally(GraphicsTileTallyKind.None));
        Assert.False(model.IsOn);
        Assert.Equal("No free slot for the logo", model.Reason);
        model.Apply(Tally(GraphicsTileTallyKind.OnAir)); // the state changed: the old refusal is stale
        Assert.Equal("", model.Reason);
    }

    [Fact]
    public void TheCoresOwnRefusalOnTheRowIsShownVerbatim()
    {
        var model = new GraphicsRailSwitchModel();
        model.Apply(Tally(GraphicsTileTallyKind.None, "Sponsor card has no image yet"));
        Assert.Equal("Sponsor card has no image yet", model.Reason);
        Assert.False(model.IsOn);
    }

    [Fact]
    public async Task AThrownFailureIsShownNotSwallowed()
    {
        var model = new GraphicsRailSwitchModel { Invoke = (_, _) => throw new InvalidOperationException("Core reconnecting") };
        await model.ClickAsync("logo", Tally(GraphicsTileTallyKind.None));
        Assert.Equal("Core reconnecting", model.Reason);
    }

    [Fact]
    public void SwitchLabelsCarryTheNameAndFKey_AndOnlyBrandingRowsGetSwitches()
    {
        Assert.Equal("Logo · F9", GraphicsRailSwitchModel.Label(Row(GraphicsPlaylistRow.Logo)));
        Assert.Equal("Sponsor", GraphicsRailSwitchModel.Label(Row(GraphicsPlaylistRow.Sponsor, "s", "Sponsor", "")));
        var rows = new[] { Row(GraphicsPlaylistRow.Logo), Row(GraphicsPlaylistRow.Guest, "g", "Guest", "F1"), Row(GraphicsPlaylistRow.LiveBug, "b", "Live bug", "F10"), Row(GraphicsPlaylistRow.Sponsor, "s", "Sponsor", "F11") };
        Assert.Equal(["logo", "b", "s"], GraphicsRailSwitchModel.SwitchRows(rows).Select(r => r.Id));
        Assert.Equal("Logo, on air, F9", GraphicsRailSwitchModel.AutomationName(rows[0], Tally(GraphicsTileTallyKind.OnAir)));
    }

    [Fact]
    public void QaCardShowsTheWaitingCount()
    {
        Assert.Equal("Question approval · none waiting", GraphicsRailDataBehavior.QueueHeader(null));
        Assert.Equal("Question approval · 1 waiting", GraphicsRailDataBehavior.QueueHeader(new GraphicsFeedQuestion("Why?", "Ada")));
    }

    [Fact]
    public void DataCardsAreTheDataSectionRowsOnly()
    {
        var qa = new GraphicsPlaylistRow { Id = "qa", Kind = GraphicsPlaylistRow.Guest, Name = "Q&A", Feed = GraphicsPlaylistRow.QuestionFeed };
        var countdown = new GraphicsPlaylistRow { Id = "cd", Kind = GraphicsPlaylistRow.Guest, Name = "Countdown", Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 90 } };
        var plain = new GraphicsPlaylistRow { Id = "p", Kind = GraphicsPlaylistRow.Guest, Name = "Plain" };
        Assert.Equal(["qa", "cd"], GraphicsRailDataBehavior.CardRows([qa, plain, Row(GraphicsPlaylistRow.Logo), countdown]).Select(r => r.Id));
    }

    [Fact]
    public void CrawlTransportEnablesByPlaybackState()
    {
        Assert.True(GraphicsRailDataBehavior.CrawlEnabled("pause", "playing"));
        Assert.False(GraphicsRailDataBehavior.CrawlEnabled("pause", "paused"));
        Assert.True(GraphicsRailDataBehavior.CrawlEnabled("resume", "paused"));
        Assert.False(GraphicsRailDataBehavior.CrawlEnabled("resume", "playing"));
        Assert.True(GraphicsRailDataBehavior.CrawlEnabled("restart", "anything"));
    }

    [Fact]
    public void CountdownReadoutIsMeasuredOrNotCued()
    {
        var settings = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 90 };
        Assert.Equal("1:30 · not cued", GraphicsRailDataBehavior.CountdownReadout(null, settings));
        Assert.False(GraphicsRailDataBehavior.CountdownEnabled(null, false));
        Assert.False(GraphicsRailDataBehavior.CountdownEnabled(new NativeGraphicsInstance(), true));
        Assert.True(GraphicsRailDataBehavior.CountdownEnabled(new NativeGraphicsInstance(), false));
    }

    [Fact]
    public async Task DataCardGesturesGoThroughTheOperatorPath()
    {
        var calls = new List<string>();
        var data = new GraphicsRailDataBehavior { Invoke = (id, args) => { calls.Add($"{id} [{string.Join(",", args)}]"); return Task.FromResult(ControlInvokeResult.Success); } };
        await data.ToggleAsync("qa"); await data.UpdateAsync("qa"); await data.ClockAsync("cd", "start");
        Assert.Equal(["graphics.row.toggle [qa]", "graphics.row.update [qa]", "graphics.playlist.clock [cd,start]"], calls);
        Assert.False((await new GraphicsRailDataBehavior().ToggleAsync("qa")).Ok); // detached: refused, never silent
    }

    [Fact]
    public async Task AnyFailureButOutOfMemoryBecomesTheRefusalText()
    {
        var model = new GraphicsRailSwitchModel { Invoke = (_, _) => throw new ArgumentException("bad row") };
        await model.ClickAsync("logo", Tally(GraphicsTileTallyKind.None));
        Assert.Equal("bad row", model.Reason);
        var quiet = new GraphicsRailSwitchModel { Invoke = (_, _) => throw new TimeoutException("") };
        await quiet.ClickAsync("logo", Tally(GraphicsTileTallyKind.None));
        Assert.Equal("Refused.", quiet.Reason);
        var oom = new GraphicsRailSwitchModel { Invoke = (_, _) => throw new OutOfMemoryException() };
        await Assert.ThrowsAsync<OutOfMemoryException>(() => oom.ClickAsync("logo", Tally(GraphicsTileTallyKind.None)));
    }

    [Fact]
    public async Task DataCardRunSurfacesEveryFailureAsAReason()
    {
        Assert.Equal("", await GraphicsRailDataBehavior.RunAsync(() => Task.FromResult(ControlInvokeResult.Success)));
        Assert.Equal("No slot", await GraphicsRailDataBehavior.RunAsync(() => Task.FromResult(ControlInvokeResult.Fail("No slot"))));
        Assert.Equal("Refused.", await GraphicsRailDataBehavior.RunAsync(() => Task.FromResult(new ControlInvokeResult(false))));
        Assert.Equal("boom", await GraphicsRailDataBehavior.RunAsync(() => throw new FormatException("boom")));
        await Assert.ThrowsAsync<OutOfMemoryException>(() => GraphicsRailDataBehavior.RunAsync(() => throw new OutOfMemoryException()));
    }

    [Fact]
    public async Task PublishRefusesWhenNoRowTextFlushIsWired()
    {
        var reason = await GraphicsRailDataBehavior.FlushRefusalAsync(null);
        Assert.False(string.IsNullOrEmpty(reason));
        Assert.Contains("stale", reason);
    }

    [Fact]
    public async Task PublishProceedsOnlyAfterTheHostFlushSucceeds()
    {
        var flushed = 0;
        Assert.Null(await GraphicsRailDataBehavior.FlushRefusalAsync(() => { flushed++; return Task.FromResult<string?>(null); }));
        Assert.Equal(1, flushed);
        Assert.Equal("Row text is invalid", await GraphicsRailDataBehavior.FlushRefusalAsync(() => Task.FromResult<string?>("Row text is invalid")));
        var thrown = await GraphicsRailDataBehavior.FlushRefusalAsync(() => throw new IOException("disk full"));
        Assert.Contains("disk full", thrown);
    }
}
