using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Windows.System;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W4 Task 4.9: the step ("next") key. Each press is one explicit operator action: it hides the last stepped SHOW tile if it is still
/// on Program, then shows the next SHOW tile in order; after the last tile it hides that one and says so. Off by default; never acts while
/// the core is reconnecting. <see cref="GraphicsShowStepper"/> is pure so the whole rule runs headless.</summary>
public sealed class GraphicsRailStepTests
{
    // Playlist order: a branding row and a data row sit between the SHOW rows; only SHOW rows are stepped.
    private static readonly GraphicsPlaylistRow[] Rows =
    [
        new() { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline", Hotkey = "F1" },
        new() { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F3" },
        new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", Hotkey = "F2", FollowSources = true },
        new() { Id = "clock", Kind = GraphicsPlaylistRow.Title, Name = "Countdown", Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 60 } },
        new() { Id = "names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", Hotkey = "F6" },
        new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title" },
    ];

    private sealed class FakeShow
    {
        public HashSet<string> Up { get; } = new(StringComparer.Ordinal);
        public List<string> Calls { get; } = [];
        public List<string> Reports { get; } = [];
        public string? Refuse { get; set; }
        public string Blocked { get; set; } = "";

        public GraphicsShowStepContext Context(IReadOnlyList<GraphicsPlaylistRow>? rows = null) => new(rows ?? Rows, Up.Contains, Blocked, Invoke, Reports.Add);

        private Task<ControlInvokeResult> Invoke(string actionId, object?[] args)
        {
            var rowId = (string)args[0]!;
            Calls.Add($"{actionId} [{string.Join(",", args.Select(a => a ?? "null"))}]");
            if (Refuse == rowId) return Task.FromResult(ControlInvokeResult.Fail("No graphic yet."));
            if ((string?)args[2] == GraphicsRowToggle.DirectionHide) Up.Remove(rowId); else Up.Add(rowId);
            return Task.FromResult(ControlInvokeResult.Success);
        }
    }

    [Fact]
    public async Task StepShowsTheFirstTileThenHidesItAndShowsTheNext()
    {
        var show = new FakeShow(); var stepper = new GraphicsShowStepper();

        Assert.True((await stepper.StepAsync(show.Context())).Ok);
        Assert.Equal(["graphics.row.toggle [headline,,show]"], show.Calls);
        Assert.Equal(["headline"], show.Up);

        show.Calls.Clear();
        Assert.True((await stepper.StepAsync(show.Context())).Ok);
        // Logo is branding: the step goes straight to the next SHOW tile, the Guest row (its Program subject, sourceId blank).
        Assert.Equal(["graphics.row.toggle [headline,,hide]", "graphics.row.toggle [guest,,show]"], show.Calls);
        Assert.Equal(["guest"], show.Up);
        Assert.Equal("guest", stepper.LastSteppedRowId);

        // The operator hid the stepped tile by hand: the next press does not send a second Hide.
        show.Up.Clear(); show.Calls.Clear();
        await stepper.StepAsync(show.Context());
        Assert.Equal(["graphics.row.toggle [title,,show]"], show.Calls);
    }

    [Fact]
    public async Task StepAtTheEndHidesTheLastAndSaysSo()
    {
        var show = new FakeShow(); var stepper = new GraphicsShowStepper();
        for (var press = 0; press < 3; press++) await stepper.StepAsync(show.Context());
        Assert.Equal(["title"], show.Up);
        show.Calls.Clear(); show.Reports.Clear();

        var end = await stepper.StepAsync(show.Context());
        Assert.True(end.Ok);
        Assert.Equal(["graphics.row.toggle [title,,hide]"], show.Calls);
        Assert.Empty(show.Up);
        Assert.Equal([GraphicsShowStepper.EndOfList], show.Reports);
        Assert.Equal("End of the Show list.", GraphicsShowStepper.EndOfList);

        // The next press starts the list again.
        show.Calls.Clear();
        await stepper.StepAsync(show.Context());
        Assert.Equal(["graphics.row.toggle [headline,,show]"], show.Calls);
    }

    [Fact]
    public async Task ARefusalStopsTheStepAtThatTile()
    {
        var show = new FakeShow(); var stepper = new GraphicsShowStepper();
        await stepper.StepAsync(show.Context());           // Headline up
        show.Refuse = "guest";
        var refused = await stepper.StepAsync(show.Context());
        Assert.False(refused.Ok);
        Assert.Contains("No graphic yet.", show.Reports[^1]);
        Assert.Equal("headline", stepper.LastSteppedRowId); // not past the refused tile
        show.Refuse = null; show.Calls.Clear();
        await stepper.StepAsync(show.Context());            // the next press retries the Guest tile
        Assert.Equal(["graphics.row.toggle [guest,,show]"], show.Calls);
    }

    [Fact]
    public void StepIsOffByDefault()
    {
        Assert.False(new ProductionOutputPreferences().GraphicsRailStepKeyEnabled);
        Assert.Null(GraphicsHotkeyRouter.TryRoute(VirtualKey.Space, VirtualKeyModifiers.Control, false, Rows, [], stepKeyEnabled: false));
        Assert.False(GraphicsHotkeyRouter.IsHandled(VirtualKey.Space, VirtualKeyModifiers.Control, null));   // Ctrl+Space passes through when off

        var on = GraphicsHotkeyRouter.TryRoute(VirtualKey.Space, VirtualKeyModifiers.Control, false, Rows, [], stepKeyEnabled: true);
        Assert.Equal(GraphicsHotkeyRouter.ShowNextAction, on!.ActionId);
        Assert.Equal("graphics.show.next", on.ActionId);
        Assert.Empty(on.Args);
        // Never while typing, never without Ctrl, and the F-keys are unchanged by the step key.
        Assert.Null(GraphicsHotkeyRouter.TryRoute(VirtualKey.Space, VirtualKeyModifiers.Control, true, Rows, [], stepKeyEnabled: true));
        Assert.Null(GraphicsHotkeyRouter.TryRoute(VirtualKey.Space, VirtualKeyModifiers.None, false, Rows, [], stepKeyEnabled: true));
        Assert.Equal("graphics.row.toggle", GraphicsHotkeyRouter.TryRoute(VirtualKey.F1, VirtualKeyModifiers.None, false, Rows, [], stepKeyEnabled: true)!.ActionId);
        Assert.True(GraphicsHotkeyRouter.IsHandled(VirtualKey.F10, VirtualKeyModifiers.Shift, null));   // Shift+F10 is never a menu
    }

    [Fact]
    public async Task StepNeverActsWhileTheCoreIsReconnecting()
    {
        var show = new FakeShow { Blocked = "Graphics are paused while the media core reconnects." };
        var stepper = new GraphicsShowStepper();
        var result = await stepper.StepAsync(show.Context());
        Assert.False(result.Ok);
        Assert.Equal(show.Blocked, result.Error);
        Assert.Empty(show.Calls);
        Assert.Equal("", stepper.LastSteppedRowId);
    }

    [Fact]
    public async Task AnEmptyShowListSaysSoAndSendsNothing()
    {
        var show = new FakeShow(); var stepper = new GraphicsShowStepper();
        var result = await stepper.StepAsync(show.Context([Rows[1], Rows[4]]));
        Assert.False(result.Ok);
        Assert.Equal(GraphicsShowStepper.EmptyList, result.Error);
        Assert.Empty(show.Calls);
    }
}
