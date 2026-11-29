using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 10: the multiview tile menu, as data.</summary>
public sealed class MultiviewTileMenuBuilderTests
{
    private static SourceMenuContext Ctx(string id = "zoom:p1", int? slot = 2, bool assigned = true, bool editable = true, bool iso = true,
        bool isoOn = false, string? audio = "p1") => new(id, "Alice", slot, assigned, editable, iso, isoOn, audio);

    [Fact]
    public void TileMenuOrderAndNoDuplicateItems()
    {
        var items = MultiviewTileMenuBuilder.BuildItems(Ctx());
        Assert.Equal(["Send to Preview (one-up)", "Edit source…", "Audio…", "", "Rename", "Grade…", "ISO record"], items.Select(i => i.Text));
        Assert.True(items[3].Separator);
        var named = items.Where(i => !i.Separator).Select(i => i.Text).ToList();
        Assert.Equal(named.Count, named.Distinct().Count());
        Assert.DoesNotContain(items, i => i.Text == "Solo (one-up)" || i.Text == "Send to Preview");
        Assert.Equal("local.source.preview", items[0].ActionId);
        Assert.Equal(["zoom:p1", "Alice", 2], items[0].Args);
        Assert.Equal(["edit://source/zoom%3Ap1"], items[1].Args);
        Assert.Equal("edit://audio/p1", items[2].Args![0]);
    }

    [Fact]
    public void EmptyTileDisablesItsSourceItemsInsteadOfCueingAMadeUpId()
    {
        var tile = new MultiviewTile { SourceId = "", Slot = 2, Role = "source" };
        var id = MultiviewTileMenuBuilder.SourceIdFor(tile);
        Assert.Null(id);
        var items = MultiviewTileMenuBuilder.BuildItems(Ctx(id!, slot: 3, assigned: false, editable: false, audio: null));
        foreach (var item in items.Where(i => i.Text is "Send to Preview (one-up)" or "Edit source…"))
        {
            Assert.False(item.Enabled);
            Assert.Equal(SourceMenuBuilder.NoSourceReason, item.DisabledReason);
            Assert.Null(item.Args);
        }
        Assert.Equal("zoom:x", MultiviewTileMenuBuilder.SourceIdFor(new MultiviewTile { SourceId = "zoom:x", Slot = 0 }));
    }

    [Fact]
    public void NoSafetyViolations()
    {
        bool[] flags = [false, true];
        foreach (var slot in new int?[] { null, 3 }) foreach (var assigned in flags) foreach (var editable in flags)
        foreach (var iso in flags) foreach (var isoOn in flags) foreach (var audio in new[] { null, "p1" })
        {
            var items = MultiviewTileMenuBuilder.BuildItems(Ctx(slot: slot, assigned: assigned, editable: editable, iso: iso, isoOn: isoOn, audio: audio));
            Assert.Empty(ContextMenuSafety.Violations(items));
            Assert.All(items.Where(i => !i.Enabled && !i.Separator), i => Assert.False(string.IsNullOrEmpty(i.DisabledReason)));
            Assert.DoesNotContain(items, i => i.Confirm);
            Assert.True(items[0].Enabled);
        }
    }
}
