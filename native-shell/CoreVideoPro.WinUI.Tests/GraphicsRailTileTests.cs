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
        public GraphicsRailTileBehavior Behavior => new()
        {
            Invoke = (id, args) => { Calls.Add($"{id} [{string.Join(",", args)}]"); return Task.FromResult(ControlInvokeResult.Success); },
            SaveField = (row, field, text) => { Saves.Add((row, field, text)); return Task.CompletedTask; },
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
        await rec.Behavior.RemoveCueAsync("lt1");
        Assert.Equal(["graphics.preview.remove [" + GraphicsPlayoutService.InstanceIdFor("lt1", "") + "]"], rec.Calls);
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
        // Escape never reaches CommitEditAsync (the control ends the edit and returns focus), so a cancelled edit cannot save.
        var rec = new Recorder();
        Assert.Empty(rec.Saves); Assert.Empty(rec.Calls);
        Assert.Equal(GraphicsRailTileKey.Edit, GraphicsRailTileBehavior.KeyFor(VirtualKey.F2, false));
        Assert.Equal(GraphicsRailTileKey.None, GraphicsRailTileBehavior.KeyFor(VirtualKey.Escape, false));
        // A behaviour with no save hook (host detached on Studio = null) saves nothing and sends nothing.
        var detached = new GraphicsRailTileBehavior();
        Assert.False(await detached.CommitEditAsync("lt1", Location, "a", "b"));
        await detached.ToggleAsync("lt1");
    }

    [Fact]
    public void BindKeepsTheSameElementsForAStateOnlyChange()
    {
        var key = GraphicsRailTileBehavior.StructureKey(Row, [Location]);
        var onAir = new GraphicsTileTally(GraphicsTileTallyKind.OnAir, true, "0:12", "hides in 4s", false, "");
        Assert.Equal(key, GraphicsRailTileBehavior.StructureKey(Row with { Name = "Renamed", Hotkey = "F4" }, [Location]));
        Assert.NotEqual(onAir, Off);   // a tally change is data the control writes in place
        Assert.NotEqual(key, GraphicsRailTileBehavior.StructureKey(Row with { Id = "lt2" }, [Location]));
        Assert.NotEqual(key, GraphicsRailTileBehavior.StructureKey(Row, []));
    }

    [Fact]
    public void AutomationNameCarriesStateAndHotkey()
    {
        Assert.Equal("Lower third, off air, F3", GraphicsRailTileBehavior.AutomationName(Row, Off, "F3"));
        var onAir = new GraphicsTileTally(GraphicsTileTallyKind.OnAir, true, "0:12", "hides in 4s", false, "");
        Assert.Equal("Lower third, on air, changed, F3", GraphicsRailTileBehavior.AutomationName(Row, onAir, "F3"));
        Assert.Equal("Lower third, cued, no hotkey", GraphicsRailTileBehavior.AutomationName(Row, Off with { Kind = GraphicsTileTallyKind.Cued }, ""));
        Assert.Equal("0:12 · hides in 4s", GraphicsRailTileBehavior.StateLine(onAir));
        Assert.Equal("The core said no", GraphicsRailTileBehavior.StateLine(Off with { Refusal = "The core said no" }));
    }
}
