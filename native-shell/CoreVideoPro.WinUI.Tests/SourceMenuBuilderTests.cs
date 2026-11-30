using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 9: the Source menu on the Sources list, as data.</summary>
public sealed class SourceMenuBuilderTests
{
    private static SourceMenuContext Ctx(int? slot = 2, bool assigned = true, bool nameEditable = true, bool iso = true, bool isoOn = false,
        string? audio = "p1", string? scene = null, bool onProgram = false, bool tileNames = true, bool tileHidden = false) =>
        new("zoom:p1", "Alice", slot, assigned, nameEditable, iso, isoOn, audio, scene, scene is null ? null : "route-1", onProgram,
            TileNamesRow: tileNames, TileNameHidden: tileHidden, TileNamesRowId: tileNames ? "tile-names" : null);

    private static GraphicsMenuItem Find(IReadOnlyList<GraphicsMenuItem> items, string text) => items.Single(i => i.Text == text);

    [Fact]
    public void OrderIncludesTileNameItemsAfterRename()
    {
        var items = SourceMenuBuilder.BuildItems(Ctx());
        Assert.Equal(["Edit source…", "Send to Preview", "Rename", "Fix name (for tile names)…", "Hide tile name", "Grade…", "Audio…", "ISO record"], items.Select(i => i.Text));
        Assert.All(items, i => Assert.True(i.Enabled));
        Assert.Equal("local.source.preview", items[1].ActionId);
        Assert.Equal(["zoom:p1", "Alice", 2], items[1].Args);
        Assert.Equal([2], Find(items, "Rename").Args);
        var fix = Find(items, "Fix name (for tile names)…");
        Assert.Equal("local.source.fixTileName", fix.ActionId);
        Assert.Equal(["zoom:p1"], fix.Args);
        var hide = Find(items, "Hide tile name");
        Assert.Equal("graphics.tileNames.person.set", hide.ActionId);
        Assert.Equal(["tile-names", "zoom:p1", false], hide.Args);
        var show = Find(SourceMenuBuilder.BuildItems(Ctx(tileHidden: true)), "Show tile name");
        Assert.Equal(["tile-names", "zoom:p1", true], show.Args);
        Assert.Equal("local.source.grade", Find(items, "Grade…").ActionId);
        Assert.Equal("edit://audio/p1", Find(items, "Audio…").Args![0]);
        var iso = Find(items, "ISO record");
        Assert.Equal("local.source.iso", iso.ActionId);
        Assert.False(iso.IsChecked);
        Assert.True(Find(SourceMenuBuilder.BuildItems(Ctx(isoOn: true)), "ISO record").IsChecked);
    }

    [Fact]
    public void TileNameItemsDisabledWithoutATileNamesRow()
    {
        var items = SourceMenuBuilder.BuildItems(Ctx(tileNames: false));
        foreach (var text in new[] { "Fix name (for tile names)…", "Hide tile name" })
        {
            var item = Find(items, text);
            Assert.False(item.Enabled);
            Assert.Equal("No Tile names row", item.DisabledReason);
            Assert.Contains("No Tile names row", item.DisplayText);
        }
        // No source at all: both say so (and carry no argument that could act on a made-up id).
        var noSource = SourceMenuBuilder.BuildItems(Ctx() with { SourceId = null });
        foreach (var text in new[] { "Fix name (for tile names)…", "Hide tile name" })
        {
            var item = Find(noSource, text);
            Assert.False(item.Enabled);
            Assert.Equal("No source assigned", item.DisabledReason);
            Assert.Null(item.Args);
        }
        var follows = SourceMenuBuilder.BuildItems(Ctx() with { SourceId = null, NoSourceReason = SourceMenuBuilder.FollowsRuleReason });
        Assert.Equal("Follows a role or live rule", Find(follows, "Hide tile name").DisabledReason);
        // A source that is not a person says so instead of "No Tile names row".
        var screen = SourceMenuBuilder.BuildItems(Ctx() with { TileNamesReason = "Not a person" });
        Assert.Equal("Not a person", Find(screen, "Fix name (for tile names)…").DisabledReason);
        Assert.False(Find(screen, "Hide tile name").Enabled);
    }

    [Fact]
    public void EditSourceCarriesTheCanonicalLink()
    {
        var edit = SourceMenuBuilder.BuildItems(Ctx())[0];
        Assert.Equal("ui.edit.open", edit.ActionId);
        Assert.Equal(["edit://source/zoom%3Ap1"], edit.Args);
    }

    [Fact]
    public void RemoveFromSceneOnlyInASceneContextAndDisabledWithReasonOnProgram()
    {
        Assert.DoesNotContain(SourceMenuBuilder.BuildItems(Ctx()), i => i.Text.StartsWith("Remove"));
        var inScene = SourceMenuBuilder.BuildItems(Ctx(scene: "scene-a"));
        Assert.True(inScene[^2].Separator);
        var remove = inScene[^1];
        Assert.Equal("Remove from scene…", remove.Text);
        Assert.Equal("local.source.removeFromScene", remove.ActionId);
        Assert.Equal(["scene-a", "route-1"], remove.Args);
        Assert.True(remove.Confirm);
        Assert.True(remove.Enabled);
        var onAir = SourceMenuBuilder.BuildItems(Ctx(scene: "scene-a", onProgram: true))[^1];
        Assert.False(onAir.Enabled);
        Assert.Equal("On air: the scene is on Program", onAir.DisabledReason);
        Assert.Contains("On air: the scene is on Program", onAir.DisplayText);
    }

    [Fact]
    public void UnassignedSourceDisablesRenameGradeWithReasons()
    {
        var items = SourceMenuBuilder.BuildItems(Ctx(assigned: false, nameEditable: false));
        Assert.Equal("Assign a source first", Find(items, "Rename").DisabledReason);
        Assert.Equal("Assign a source first", Find(items, "Grade…").DisabledReason);
        Assert.False(Find(items, "Rename").Enabled);
        Assert.False(Find(items, "Grade…").Enabled);
        var noSlot = SourceMenuBuilder.BuildItems(Ctx(slot: null));
        Assert.Equal("Not on a Show Input", Find(noSlot, "Rename").DisabledReason);
        Assert.True(Find(noSlot, "Send to Preview").Enabled);
        Assert.Equal("This source has no ISO", Find(SourceMenuBuilder.BuildItems(Ctx(iso: false)), "ISO record").DisabledReason);
    }

    [Fact]
    public void AudioDisabledWithReasonWithoutAChannel()
    {
        var audio = Find(SourceMenuBuilder.BuildItems(Ctx(audio: null)), "Audio…");
        Assert.False(audio.Enabled);
        Assert.Equal("Audio for this source isn't on the mixer yet", audio.DisabledReason);
    }

    [Fact]
    public void NoResolvedSourceDisablesEditAndPreviewWithAReasonAndNoArgs()
    {
        var items = SourceMenuBuilder.BuildItems(Ctx(assigned: false, nameEditable: false, audio: null) with { SourceId = null });
        foreach (var text in new[] { "Edit source…", "Send to Preview" })
        {
            var item = Find(items, text);
            Assert.False(item.Enabled);
            Assert.Equal("No source assigned", item.DisabledReason);
            Assert.Null(item.Args);
        }
        var rule = SourceMenuBuilder.BuildItems(Ctx(slot: null, audio: null) with { SourceId = null, NoSourceReason = SourceMenuBuilder.FollowsRuleReason });
        Assert.Equal("Follows a role or live rule", Find(rule, "Edit source…").DisabledReason);
        Assert.Equal("Follows a role or live rule", Find(rule, "Send to Preview").DisabledReason);
        Assert.Empty(ContextMenuSafety.Violations(items));
    }

    [Fact]
    public void NoSafetyViolations()
    {
        bool[] flags = [false, true];
        foreach (var slot in new int?[] { null, 3 })
        foreach (var assigned in flags) foreach (var editable in flags) foreach (var iso in flags) foreach (var isoOn in flags)
        foreach (var audio in new[] { null, "p1" }) foreach (var scene in new[] { null, "s" }) foreach (var onProgram in flags) foreach (var tile in flags)
        {
            var items = SourceMenuBuilder.BuildItems(Ctx(slot, assigned, editable, iso, isoOn, audio, scene, onProgram, tile, !tile));
            Assert.Empty(ContextMenuSafety.Violations(items));
            Assert.All(items.Where(i => !i.Enabled && !i.Separator), i => Assert.False(string.IsNullOrEmpty(i.DisabledReason)));
            Assert.All(items.Where(i => i.Confirm), i => Assert.Equal("Remove from scene…", i.Text));
        }
    }
}
