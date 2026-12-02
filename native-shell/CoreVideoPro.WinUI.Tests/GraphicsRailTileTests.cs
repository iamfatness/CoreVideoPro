using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using Windows.System;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W4 Task 4.6: the picture tile's behaviour. The tile's XAML cannot be built headless (no WinUI bootstrap in tests), so the
/// gestures, the edit rules, the words and the rebuild key live in <see cref="GraphicsRailTileBehavior"/> and are tested here; the
/// element-reuse itself is covered by <c>StructureKey</c> staying put across state-only changes (the control rebuilds only when it changes).</summary>
public sealed class GraphicsRailTileTests
{
    private static readonly GraphicsPlaylistRow Row = new() { Id = "lt1", Kind = GraphicsPlaylistRow.Guest, Name = "Lower third", Hotkey = "F3" };
    private static readonly GraphicsTileTally Off = new(GraphicsTileTallyKind.None, false, "", "", false, "");
    private static readonly GraphicsRowTypeableField Location = new("location", "Location", 20);

    private sealed class Recorder
    {
        public List<string> Calls { get; } = [];
        public List<(string Row, string Field, string Text)> Saves { get; } = [];
        public string? SaveError { get; set; }
        public string[] Cued { get; set; } = [];
        public Func<Task<ControlInvokeResult>>? Result { get; set; }
        public GraphicsRailTileBehavior Behavior => new()
        {
            Invoke = (id, args) => { Calls.Add($"{id} [{string.Join(",", args)}]"); return Result is { } r ? r() : Task.FromResult(ControlInvokeResult.Success); },
            CuedInstanceIds = _ => Cued,
            SaveField = (row, field, text) => { Saves.Add((row, field, text)); return Task.FromResult<string?>(SaveError); },
        };
    }

    [Fact]
    public void TileColumnsAreTwoAt300ThreeAt560()
    {
        Assert.Equal(2, GraphicsRailLayout.TileColumns(300));
        Assert.Equal(2, GraphicsRailLayout.TileColumns(100));
        Assert.Equal(3, GraphicsRailLayout.TileColumns(560));
        Assert.Equal(3, GraphicsRailLayout.TileColumns(2000));
    }

    [Fact]
    public async Task ClickTogglesThroughTheOperatorPath()
    {
        var rec = new Recorder();
        await rec.Behavior.ClickAsync("lt1", ctrl: false);
        Assert.Equal(["graphics.row.toggle [lt1]"], rec.Calls);
        rec.Calls.Clear();
        await rec.Behavior.ToggleAsync("lt1"); // Enter / Space
        Assert.Equal(GraphicsRailTileKey.Toggle, GraphicsRailTileBehavior.KeyFor(VirtualKey.Enter, false));
        Assert.Equal(GraphicsRailTileKey.Toggle, GraphicsRailTileBehavior.KeyFor(VirtualKey.Space, false));
        Assert.Equal(["graphics.row.toggle [lt1]"], rec.Calls);
    }

    [Fact]
    public async Task CtrlClickCues()
    {
        var rec = new Recorder();
        await rec.Behavior.ClickAsync("lt1", ctrl: true);
        Assert.Equal(["graphics.toPreview [lt1]"], rec.Calls);
        Assert.Equal(GraphicsRailTileKey.Cue, GraphicsRailTileBehavior.KeyFor(VirtualKey.F, true));
        Assert.Equal(GraphicsRailTileKey.None, GraphicsRailTileBehavior.KeyFor(VirtualKey.F, false));
        rec.Calls.Clear();
    }

    [Fact]
    public async Task InlineEditSavesTheFirstTypeableFieldAndNeverSendsProgram()
    {
        var rec = new Recorder();
        var field = GraphicsRailTileBehavior.FirstEditable([Location, new("other", "Other", null)]);
        Assert.Equal("location", field!.Id);
        Assert.True(await rec.Behavior.CommitEditAsync("lt1", field, "Old", "Oslo"));
        Assert.Equal([("lt1", "location", "Oslo")], rec.Saves);
        Assert.Empty(rec.Calls);   // no toggle, show, update or cue: Program never moves from an edit
        Assert.False(await rec.Behavior.CommitEditAsync("lt1", field, "Oslo", "Oslo"));   // unchanged saves nothing
        Assert.Single(rec.Saves);
        await rec.Behavior.CommitEditAsync("lt1", field, "", new string('x', 30));        // clipped to the field's limit
        Assert.Equal(20, rec.Saves[^1].Text.Length);
        Assert.Null(GraphicsRailTileBehavior.FirstEditable([]));
    }

    [Fact]
    public async Task EscapeCancelsTheInlineEdit()
    {
        var rec = new Recorder(); var behavior = rec.Behavior;
        var edit = new GraphicsRailTileEdit(behavior);
        edit.Begin("lt1", Location, "Old");
        Assert.True(edit.Active);
        edit.Cancel();                                        // Escape
        Assert.False(edit.Active);
        Assert.False(await edit.CommitAsync("Typed"));        // the blur that follows Escape must not save what was typed
        Assert.Empty(rec.Saves); Assert.Empty(rec.Calls);
        Assert.Equal(GraphicsRailTileKey.Edit, GraphicsRailTileBehavior.KeyFor(VirtualKey.F2, false));
    }

    [Fact]
    public async Task LeavingTheBoxCommitsWhatWasTypedAndEnterThenBlurSavesOnce()
    {
        var rec = new Recorder(); var edit = new GraphicsRailTileEdit(rec.Behavior);
        edit.Begin("lt1", Location, "Old");
        Assert.True(await edit.CommitAsync("Oslo"));          // blur (or Enter) commits
        Assert.False(await edit.CommitAsync("Oslo"));         // the second signal of the same gesture does nothing
        Assert.Equal([("lt1", "location", "Oslo")], rec.Saves);
    }

    [Fact]
    public async Task ASaveFailureStaysOnTheTileUntilTheNextAction()
    {
        var rec = new Recorder { SaveError = "The library is full" }; var behavior = rec.Behavior;
        var edit = new GraphicsRailTileEdit(behavior);
        edit.Begin("lt1", Location, "Old");
        await edit.CommitAsync("Oslo");
        Assert.Equal("Could not save: The library is full", behavior.NoticeFor("lt1"));
        Assert.Equal("Could not save: The library is full", GraphicsRailTileBehavior.StateLine(Off, behavior.NoticeFor("lt1")));   // survives a snapshot rewrite
        await behavior.ToggleAsync("lt1");                    // the next operator action clears it
        Assert.Equal("", behavior.NoticeFor("lt1"));
    }

    [Fact]
    public async Task AnOperatorPathRefusalIsKeptOnTheTileUntilTheNextAction()
    {
        var rec = new Recorder { Result = () => Task.FromResult(ControlInvokeResult.Fail("Hiding several graphics needs the window open to ask first.")) };
        var behavior = rec.Behavior;
        await behavior.ToggleAsync("lt1");
        Assert.Equal("Hiding several graphics needs the window open to ask first.", behavior.NoticeFor("lt1"));
        Assert.Equal("Hiding several graphics needs the window open to ask first.", GraphicsRailTileBehavior.StateLine(Off, behavior.NoticeFor("lt1")));
        rec.Result = null;
        await behavior.ToggleAsync("lt1");
        Assert.Equal("", behavior.NoticeFor("lt1"));
    }

    [Fact]
    public async Task RemoveCueSendsEveryCuedInstanceOfTheRow()
    {
        var rec = new Recorder { Cued = ["g:lt1:zoom:ada", "g:lt1:zoom:bo"] };
        await rec.Behavior.RemoveCueAsync("lt1");
        Assert.Equal(["graphics.preview.remove [g:lt1:zoom:ada]", "graphics.preview.remove [g:lt1:zoom:bo]"], rec.Calls);
        rec.Calls.Clear(); rec.Cued = [];
        await rec.Behavior.RemoveCueAsync("lt1");
        Assert.Empty(rec.Calls);                               // nothing cued: nothing invented
    }

    [Fact]
    public async Task RemoveCueKeepsTheFirstFailureWhenALaterIdSucceeds()
    {
        var calls = 0;
        var rec = new Recorder { Cued = ["g:lt1:zoom:ada", "g:lt1:zoom:bo"],
            Result = () => Task.FromResult(++calls == 1 ? ControlInvokeResult.Fail("Ada's cue is busy.") : ControlInvokeResult.Success) };
        var behavior = rec.Behavior;
        await behavior.RemoveCueAsync("lt1");
        Assert.Equal(2, rec.Calls.Count);                      // the later id still ran
        Assert.Equal("Ada's cue is busy.", behavior.NoticeFor("lt1"));   // and did not wipe the earlier failure
    }

    [Fact]
    public async Task APressDuringAPendingShowSendsHideLikeTheFKey()
    {
        // P1 hide-after-show from a tile: the toggle goes out as is and the surface turns it into "Hide once the Show settles".
        var rec = new Recorder(); var behavior = rec.Behavior;
        behavior.PendingIntent = _ => GraphicsRailTileBehavior.PendingShow;
        await behavior.ClickAsync("lt1", ctrl: false);
        Assert.Equal(["graphics.row.toggle [lt1]"], rec.Calls);
    }

    [Fact]
    public async Task APendingRowBlocksOnlyARepeatOfTheSameIntent()
    {
        var rec = new Recorder(); var behavior = rec.Behavior;
        // A Hide (or another change) is already in flight on the row: a second toggle, a Cue, an Update or Remove cue sends nothing.
        behavior.PendingIntent = _ => GraphicsRailTileBehavior.PendingOther;
        await behavior.ToggleAsync("lt1");
        await behavior.CueAsync("lt1");
        await behavior.UpdateAsync("lt1");
        Assert.Empty(rec.Calls);
        // A pending Show blocks a Cue (the row is already on its way to Program) but not the toggle.
        behavior.PendingIntent = _ => GraphicsRailTileBehavior.PendingShow;
        await behavior.CueAsync("lt1");
        Assert.Empty(rec.Calls);
        behavior.PendingIntent = _ => "";
        await behavior.ToggleAsync("lt1");
        Assert.Single(rec.Calls);
    }

    [Fact]
    public async Task KeyRepeatIsIgnoredAndAPressDuringAPendingToggleIsIgnored()
    {
        Assert.True(GraphicsRailTileBehavior.ShouldAct(GraphicsRailTileKey.Toggle, wasKeyDown: false));
        Assert.False(GraphicsRailTileBehavior.ShouldAct(GraphicsRailTileKey.Toggle, wasKeyDown: true));   // held Enter / Space
        Assert.False(GraphicsRailTileBehavior.ShouldAct(GraphicsRailTileKey.Cue, wasKeyDown: true));
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var rec = new Recorder { Result = () => gate.Task }; var behavior = rec.Behavior;
        var first = behavior.ToggleAsync("lt1");
        await behavior.ToggleAsync("lt1");                     // second press while the first is in flight: queued as a Hide (fix round 2)
        await behavior.ClickAsync("lt1", ctrl: false);         // a third press adds nothing
        Assert.Single(rec.Calls);
        rec.Result = null;
        gate.SetResult(ControlInvokeResult.Success); await first;
        Assert.Equal(["graphics.row.toggle [lt1]", "graphics.row.toggle [lt1,,hide]"], rec.Calls);
        await behavior.ToggleAsync("lt1");
        Assert.Equal(3, rec.Calls.Count);
    }

    [Fact]
    public void TheTileKeyAndAutomationStateDoNotDependOnStateNameOrHotkey()
    {
        // The control rebuilds its elements only when this key changes. The live proof that Bind keeps the same element objects
        // (ElementsForProbe) needs a XAML host and belongs to the Task 4.10 probe; headless, this is the part that decides it.
        var key = GraphicsRailTileBehavior.StructureKey(Row, [Location]);
        Assert.Equal(key, GraphicsRailTileBehavior.StructureKey(Row with { Name = "Renamed", Hotkey = "F4" }, [Location]));
        Assert.NotEqual(key, GraphicsRailTileBehavior.StructureKey(Row with { Id = "lt2" }, [Location]));
        Assert.NotEqual(key, GraphicsRailTileBehavior.StructureKey(Row, []));
        Assert.Equal(Microsoft.UI.Xaml.Automation.ToggleState.On, GraphicsRailTileBehavior.ToggleStateOf(Off with { Kind = GraphicsTileTallyKind.OnAir }));
        Assert.Equal(Microsoft.UI.Xaml.Automation.ToggleState.Off, GraphicsRailTileBehavior.ToggleStateOf(Off with { Kind = GraphicsTileTallyKind.Cued }));
    }

    [Fact]
    public void AutomationNameCarriesStateAndHotkey()
    {
        Assert.Equal("Lower third, off air, F3", GraphicsRailTileBehavior.AutomationName(Row, Off, "F3"));
        var onAir = new GraphicsTileTally(GraphicsTileTallyKind.OnAir, true, "0:12", "hides in 4s", false, "");
        Assert.Equal("Lower third, on air, changed, F3", GraphicsRailTileBehavior.AutomationName(Row, onAir, "F3"));
        Assert.Equal("Lower third, cued, no hotkey", GraphicsRailTileBehavior.AutomationName(Row, Off with { Kind = GraphicsTileTallyKind.Cued }, ""));
        Assert.Equal("0:12 · hides in 4s", GraphicsRailTileBehavior.StateLine(onAir, ""));
        Assert.Equal("The core said no", GraphicsRailTileBehavior.StateLine(Off with { Refusal = "The core said no" }, ""));
    }

    // ---- Final review I4: a press the tile cannot act on now is never silent ---------------------------------------------------

    [Fact]
    public async Task APressWhileAnotherActionIsPendingOnTheRowSaysSo()
    {
        var rec = new Recorder(); var behavior = rec.Behavior;
        behavior.PendingIntent = _ => GraphicsRailTileBehavior.PendingOther;   // a Hide, an Update or a cue from an F-key or Companion
        foreach (var press in new Func<Task>[] { () => behavior.ToggleAsync("lt1"), () => behavior.CueAsync("lt1"), () => behavior.UpdateAsync("lt1") })
        {
            behavior.SetNotice("lt1", "");
            await press();
            Assert.Equal(GraphicsRailTileBehavior.StillApplyingNotice, behavior.NoticeFor("lt1"));
        }
        rec.Cued = ["playlist-lt1"];
        behavior.SetNotice("lt1", "");
        await behavior.RemoveCueAsync("lt1");
        Assert.Equal(GraphicsRailTileBehavior.StillApplyingNotice, behavior.NoticeFor("lt1"));
        Assert.Empty(rec.Calls);
    }

    [Fact]
    public async Task ACueUpdateOrRemoveDuringTheTilesOwnActionSaysSo()
    {
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var rec = new Recorder { Result = () => gate.Task, Cued = ["playlist-lt1"] }; var behavior = rec.Behavior;
        var first = behavior.ToggleAsync("lt1");
        foreach (var press in new Func<Task>[] { () => behavior.CueAsync("lt1"), () => behavior.UpdateAsync("lt1"), () => behavior.RemoveCueAsync("lt1") })
        {
            behavior.SetNotice("lt1", "");
            await press();
            Assert.Equal(GraphicsRailTileBehavior.StillApplyingNotice, behavior.NoticeFor("lt1"));
        }
        Assert.Single(rec.Calls);
        gate.SetResult(ControlInvokeResult.Success); await first;
    }

    [Fact]
    public async Task ASecondPressDuringAHideIsNotQueuedAndTheTileSaysPressAgainToShow()
    {
        // Review I4 (a): the row is on Program, the operator presses to Hide and at once again to bring it back. A queued Hide would do
        // nothing after the accepted Hide; a queued Show could name a different person after a cut. So nothing is queued and the tile says so.
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var rec = new Recorder { Result = () => gate.Task }; var behavior = rec.Behavior;
        behavior.OnProgram = _ => true;
        var hide = behavior.ToggleAsync("lt1");
        await behavior.ToggleAsync("lt1");
        Assert.False(behavior.IsQueued("lt1"));
        Assert.Equal(GraphicsRailTileBehavior.StillHidingNotice, behavior.NoticeFor("lt1"));
        rec.Result = null;
        gate.SetResult(ControlInvokeResult.Success); await hide;
        Assert.Equal(["graphics.row.toggle [lt1]"], rec.Calls);   // no silent extra command
        Assert.Equal(GraphicsRailTileBehavior.HiddenPressAgainNotice, behavior.NoticeFor("lt1"));
        await behavior.ToggleAsync("lt1");                         // the next press is a fresh Show and clears the notice
        Assert.Equal(2, rec.Calls.Count);
        Assert.Equal("", behavior.NoticeFor("lt1"));
    }

    [Fact]
    public async Task APressQueuedBehindARefusedShowIsNotSentAndTheTileSaysSo()
    {
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var rec = new Recorder { Result = () => gate.Task }; var behavior = rec.Behavior;
        var show = behavior.ToggleAsync("lt1");
        await behavior.ToggleAsync("lt1");
        Assert.True(behavior.IsQueued("lt1"));
        gate.SetResult(ControlInvokeResult.Fail("No slot is free.")); await show;
        Assert.Single(rec.Calls);
        Assert.Equal("No slot is free." + GraphicsRailTileBehavior.QueuedNotSentSuffix, behavior.NoticeFor("lt1"));
        Assert.False(behavior.IsQueued("lt1"));
    }

    [Fact]
    public async Task AThirdPressBehindAQueuedHideSaysSo()
    {
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var rec = new Recorder { Result = () => gate.Task }; var behavior = rec.Behavior;
        var show = behavior.ToggleAsync("lt1");
        await behavior.ToggleAsync("lt1");                         // queued as the Hide after show
        Assert.Equal("", behavior.NoticeFor("lt1"));
        await behavior.ToggleAsync("lt1");                         // nothing more can be queued
        Assert.Equal(GraphicsRailTileBehavior.StillApplyingNotice, behavior.NoticeFor("lt1"));
        rec.Result = null;
        gate.SetResult(ControlInvokeResult.Success); await show;
        Assert.Equal(["graphics.row.toggle [lt1]", "graphics.row.toggle [lt1,,hide]"], rec.Calls);
    }
}
