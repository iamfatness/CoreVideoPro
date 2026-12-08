using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W4 Task 4.9 fix round 1: a cued row is removable where it lives (C1), a second tile press during the tile's own Show hides once it
/// settles (I1), and two quick step presses never leave two graphics up (I2).</summary>
public sealed class GraphicsRailCueRemovalTests
{
    private sealed class Recorder
    {
        public List<string> Calls { get; } = [];
        public Func<string, ControlInvokeResult>? Answer { get; set; }
        public Task<ControlInvokeResult> Invoke(string id, object?[] args)
        {
            Calls.Add($"{id} [{string.Join(",", args.Select(a => a ?? "null"))}]");
            return Task.FromResult(Answer?.Invoke((string)args[0]!) ?? ControlInvokeResult.Success);
        }
    }

    // ---- C1: Remove cue in BRANDING, DATA and FOR THIS SHOT ----------------------------------------------------------
    [Fact]
    public async Task BrandingSwitchRemovesEveryCueOfItsRow()
    {
        var rec = new Recorder { Answer = id => id == "g:logo:a" ? ControlInvokeResult.Fail("Busy.") : ControlInvokeResult.Success };
        var model = new GraphicsRailSwitchModel { Invoke = rec.Invoke, CuedInstanceIds = _ => ["g:logo:a", "g:logo:b"] };
        Assert.True(model.CanRemoveCue("logo"));
        await model.RemoveCueAsync("logo");
        Assert.Equal(["graphics.preview.remove [g:logo:a]", "graphics.preview.remove [g:logo:b]"], rec.Calls);
        Assert.Equal("Busy.", model.Reason);                       // the first failure stays; the later success does not wipe it
        Assert.Equal("Remove cue: Logo", GraphicsRailCues.RemoveName(new GraphicsPlaylistRow { Name = "Logo" }));
        Assert.False(new GraphicsRailSwitchModel { CuedInstanceIds = _ => [] }.CanRemoveCue("logo"));   // a tie preview: nothing to remove
    }

    [Fact]
    public async Task DataCardRemovesEveryCueOfItsRow()
    {
        var rec = new Recorder();
        var behavior = new GraphicsRailDataBehavior { Invoke = rec.Invoke, CuedInstanceIds = _ => ["g:clock:"] };
        var result = await behavior.RemoveCueAsync("clock");
        Assert.True(result.Ok);
        Assert.Equal(["graphics.preview.remove [g:clock:]"], rec.Calls);
    }

    [Fact]
    public async Task ForThisShotRemovesTheTileNamesCue()
    {
        var rec = new Recorder();
        var behavior = new GraphicsRailShotBehavior { Invoke = rec.Invoke };
        await behavior.RemoveNamesCueAsync(["g:tn:zoom:a", "g:tn:zoom:b"]);
        Assert.Equal(["graphics.preview.remove [g:tn:zoom:a]", "graphics.preview.remove [g:tn:zoom:b]"], rec.Calls);
        Assert.Equal("", behavior.NamesRowNotice);
    }

    [Fact]
    public void ACuedRowsMenuOffersRemoveCueWhereCueWas()
    {
        var row = new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "Title" };
        var cued = GraphicsRowMenuBuilder.BuildItems(row, onProgram: false, onPreview: true, dirty: false);
        var item = cued[1];
        Assert.Equal(GraphicsOperateWords.RemoveCue, item.Text);
        Assert.Equal(GraphicsRowMenuBuilder.RemoveCue, item.ActionId);
        Assert.True(item.Enabled);
        Assert.Equal(GraphicsOperateWords.Cue, GraphicsRowMenuBuilder.BuildItems(row, false, false, false)[1].Text);
    }

    // ---- I1: a second tile press during the tile's own in-flight Show ----------------------------------------------
    [Fact]
    public async Task ASecondTilePressDuringItsOwnShowHidesOnceTheShowSettles()
    {
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var calls = new List<string>();
        var showing = false;   // the playout marks the row's Show pending from the moment the Show is sent
        var behavior = new GraphicsRailTileBehavior
        {
            PendingIntent = _ => showing ? GraphicsRailTileBehavior.PendingShow : "",
            Invoke = (id, args) =>
            {
                calls.Add($"{id} [{string.Join(",", args)}]");
                if (calls.Count == 1) { showing = true; return gate.Task; }
                return Task.FromResult(ControlInvokeResult.Success);
            },
        };
        var first = behavior.ToggleAsync("lt1");          // a real first press: in flight until the core answers
        await behavior.ToggleAsync("lt1");                // the second press is queued as the toggle, not dropped
        await behavior.ToggleAsync("lt1");                // a third press while one is queued adds nothing
        Assert.Single(calls);
        Assert.True(behavior.IsQueued("lt1"));
        gate.SetResult(ControlInvokeResult.Success); await first;
        Assert.Equal(["graphics.row.toggle [lt1]", "graphics.row.toggle [lt1,,hide]"], calls);   // sent once the Show settled, as a Hide: Hide after show
        Assert.False(behavior.IsQueued("lt1"));
    }

    [Fact]
    public async Task AQueuedPressAfterARefusedShowSendsNothingAndKeepsTheRefusal()
    {
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var calls = new List<string>();
        var behavior = new GraphicsRailTileBehavior { Invoke = (id, args) => { calls.Add($"{id} [{string.Join(",", args)}]"); return gate.Task; } };
        var first = behavior.ToggleAsync("lt1");
        await behavior.ToggleAsync("lt1");                // queued behind the in-flight Show (even before the playout marks it pending)
        gate.SetResult(ControlInvokeResult.Fail("The graphics engine is busy. Try again in a moment.")); await first;
        Assert.Equal(["graphics.row.toggle [lt1]"], calls);   // no second Show, no Hide: the refused Show left nothing to hide
        // Final review I4: the refusal stays and the tile says the second press was not sent (never a silent drop).
        Assert.Equal("The graphics engine is busy. Try again in a moment." + GraphicsRailTileBehavior.QueuedNotSentSuffix, behavior.NoticeFor("lt1"));
        Assert.False(behavior.IsQueued("lt1"));
    }

    [Fact]
    public async Task AQueuedPressAfterACutStillOnlyHidesNeverShowsAnyone()
    {
        // A Guest row: the Show went out for the Program subject; Program cuts to someone else before the queued press is sent. The queued press
        // carries DirectionHide and no source, so the surface hides only what this row has up (the instance that Show made) and shows nobody.
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var calls = new List<object?[]>();
        var behavior = new GraphicsRailTileBehavior { Invoke = (id, args) => { calls.Add(args); return calls.Count == 1 ? gate.Task : Task.FromResult(ControlInvokeResult.Success); } };
        var first = behavior.ToggleAsync("guest");
        await behavior.ToggleAsync("guest");
        gate.SetResult(ControlInvokeResult.Success); await first;
        Assert.Equal(2, calls.Count);
        Assert.Equal(new object?[] { "guest", "", GraphicsRowToggle.DirectionHide }, calls[1]);
        Assert.DoesNotContain(calls.Skip(1), a => a.Length > 2 && (string?)a[2] == GraphicsRowToggle.DirectionShow);
    }

    [Fact]
    public void ATiePreviewsRemoveCueIsDisabledWithItsReason()
    {
        var row = new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "Title" };
        var item = GraphicsRowMenuBuilder.BuildItems(row, onProgram: false, onPreview: false, dirty: false, tiedPreview: true)[1];
        Assert.Equal(GraphicsOperateWords.RemoveCue, item.Text);
        Assert.False(item.Enabled);
        Assert.Equal("Cued by the scene tie; change the tie in Manage.", item.DisabledReason);
        // The sections' X shows only for operator cues: a tie preview has no cued id, so it stays hidden.
        Assert.False(new GraphicsRailSwitchModel { CuedInstanceIds = _ => [] }.CanRemoveCue("logo"));
    }

    // ---- I2: two quick step presses -------------------------------------------------------------------------------
    [Fact]
    public async Task TwoQuickStepPressesNeverLeaveTwoGraphicsUp()
    {
        GraphicsPlaylistRow[] rows = [new() { Id = "a", Kind = GraphicsPlaylistRow.Title, Name = "A" }, new() { Id = "b", Kind = GraphicsPlaylistRow.Title, Name = "B" }];
        var up = new HashSet<string>(); var showing = new HashSet<string>(); var calls = new List<string>();
        Task<ControlInvokeResult> Invoke(string id, object?[] args)
        {
            var row = (string)args[0]!; calls.Add($"{row}:{args[2]}");
            // Accepted, but the next snapshot has not shown it on Program yet.
            if ((string?)args[2] == GraphicsRowToggle.DirectionShow) showing.Add(row); else { showing.Remove(row); up.Remove(row); }
            return Task.FromResult(ControlInvokeResult.Success);
        }
        GraphicsShowStepContext Context() => new(rows, up.Contains, "", Invoke, _ => { }, showing.Contains);
        var stepper = new GraphicsShowStepper();
        await stepper.StepAsync(Context());
        await stepper.StepAsync(Context());               // before any snapshot: A is accepted but not on Program
        Assert.Equal(["a:show", "a:hide", "b:show"], calls);
        Assert.Equal(["b"], showing);

        // A press while a step is still in flight does nothing and is never queued.
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        calls.Clear();
        var slow = new GraphicsShowStepContext(rows, up.Contains, "", (id, args) => { calls.Add("slow"); return gate.Task; }, _ => { }, showing.Contains);
        var running = stepper.StepAsync(slow);
        var second = await stepper.StepAsync(slow);
        Assert.False(second.Ok);
        Assert.Equal(GraphicsShowStepper.StillStepping, second.Error);
        gate.SetResult(ControlInvokeResult.Success); await running;
        Assert.Single(calls);                             // the running step's Hide of B (B ends the list); the refused press sent nothing
    }

    // Final fix round 2 (re-review minor 3): the DATA card's crawl note says the core's refusal in words, never the raw code.
    [Fact]
    public void TheCrawlNoteSaysAnOnAirRefusalInWords()
    {
        var note = GraphicsRailDataBehavior.CrawlNote("playing", "7", null, "ready", "crawl-exceeds-preparation-space:64:256 Retaining the accepted raster.");
        Assert.DoesNotContain("crawl-exceeds-preparation-space", note);
        Assert.Contains("This crawl is too long for a 4K canvas: 64 items need 256 MiB", note);
        Assert.Contains(CoreVideoPro.MediaCore.Services.GraphicsCoreReasons.CrawlRetainedSuffix, note);
        Assert.Equal("Crawl playing · Program data 7 · pending 8 (preparing)", GraphicsRailDataBehavior.CrawlNote("playing", "7", "8", "preparing", ""));
    }
}
