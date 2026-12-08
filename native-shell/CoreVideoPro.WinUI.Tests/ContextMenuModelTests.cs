using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Windows.System;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 7: the one context-menu model shared by every right-click menu (access keys, keys, Program safety,
/// dispatch routing) and the P1 row and chip menus expressed in it.</summary>
public sealed class ContextMenuModelTests
{
    private static GraphicsPlaylistRow Title() => new() { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "Title", TemplateId = "lower-third", TemplateVersion = 1 };

    private static IEnumerable<GraphicsMenuItem> Flatten(IEnumerable<GraphicsMenuItem> items) =>
        items.SelectMany(i => new[] { i }.Concat(i.Children is null ? [] : Flatten(i.Children)));

    private static GraphicsMenuItem Item(string text, string id = "local.x") => new(text, id, true, null, false);

    [Fact]
    public void AccessKeysAreUniquePerLevelAndCoverEveryItem()
    {
        var keyed = ContextMenuKeys.AssignAccessKeys([Item("Edit source…"), Item("Send to Preview"), Item("Rename"), Item("Remove…")]);
        Assert.Equal(["E", "S", "R", "M"], keyed.Select(i => i.AccessKey));
    }

    [Fact]
    public void AccessKeysSkipSeparatorsRecurseIntoSubmenusAndKeepExplicitKeys()
    {
        var keyed = ContextMenuKeys.AssignAccessKeys(
        [
            Item("Send to Preview"),
            new GraphicsMenuItem("", null, true, null, true),
            Item("Show") with { AccessKey = "S" }, // explicit: kept, and reserved before the others are assigned
            new GraphicsMenuItem("Route to", "local.route", true, null, false, Children: [Item("Program"), Item("Preview"), Item("pp")]),
        ]);
        Assert.Equal("E", keyed[0].AccessKey); // S is reserved by the explicit Show
        Assert.Null(keyed[1].AccessKey);
        Assert.Equal("S", keyed[2].AccessKey);
        Assert.Equal("R", keyed[3].AccessKey);
        Assert.Equal(["P", "R", "1"], keyed[3].Children!.Select(c => c.AccessKey)); // every letter of "pp" is taken: first unused digit
    }

    [Fact]
    public void ShiftF10IsNeverAMenuKeyEvenWhenTheFocusedObjectHasAMenu()
    {
        // Coordinator rulings 2026-11-28: Shift+F10 is shot layout 10 regardless of focus; the window-level guard owns exactly Shift+F10.
        Assert.True(ContextMenuKeys.IsShiftF10(VirtualKey.F10, shift: true, ctrl: false, alt: false, win: false));
        Assert.True(GraphicsHotkeyRouter.IsHandled(VirtualKey.F10, VirtualKeyModifiers.Shift, null));
        Assert.False(ContextMenuKeys.IsShiftF10(VirtualKey.F10, shift: false, ctrl: false, alt: false, win: false));
        Assert.False(ContextMenuKeys.IsShiftF10(VirtualKey.F10, shift: true, ctrl: true, alt: false, win: false));
        Assert.False(ContextMenuKeys.IsShiftF10(VirtualKey.F9, shift: true, ctrl: false, alt: false, win: false));
    }

    [Fact]
    public void ShiftF10ArmsAShortMenuSuppressionThatDisarms()
    {
        ContextMenuKeys.DisarmShiftF10Suppression();
        Assert.False(ContextMenuKeys.ShiftF10Pressed);
        ContextMenuKeys.ArmShiftF10Suppression();
        Assert.True(ContextMenuKeys.ShiftF10Pressed);
        ContextMenuKeys.DisarmShiftF10Suppression();
        Assert.False(ContextMenuKeys.ShiftF10Pressed);
        Assert.InRange(ContextMenuKeys.ShiftF10SuppressMs, 200, 1000);
    }

    [Fact]
    public void SafetyFlagsAnUnlabelledProgramAction()
    {
        Assert.Equal(["Go"], ContextMenuSafety.Violations([new("Go", "transport.take", true, null, false)]));
        Assert.Empty(ContextMenuSafety.Violations([new("Take", "transport.take", true, null, false)]));
        // Recursive: a submenu child is checked too.
        Assert.Equal(["Now"], ContextMenuSafety.Violations([new("Layouts", "local.layouts", true, null, false, Children: [new("Now", "graphics.layout.take", true, null, false)])]));
        Assert.Empty(ContextMenuSafety.Violations([new("Go", "graphics.toPreview", true, null, false)]));
    }

    [Fact]
    public void P1RowAndChipMenusHaveNoSafetyViolations()
    {
        var all = new List<GraphicsMenuItem>();
        foreach (var onProgram in new[] { false, true }) foreach (var onPreview in new[] { false, true }) foreach (var dirty in new[] { false, true })
        {
            all.AddRange(GraphicsRowMenuBuilder.BuildItems(Title(), onProgram, onPreview, dirty));
            all.AddRange(GraphicsRowMenuBuilder.BuildItems(Title(), onProgram, onPreview, dirty, designId: "d1"));
        }
        foreach (var dirty in new[] { false, true }) foreach (var inRail in new[] { false, true })
        {
            all.AddRange(GraphicsRowMenuBuilder.BuildChipItems(Title(), dirty, true, "graphics:t", inRail));
            all.AddRange(GraphicsRowMenuBuilder.BuildChipItems(null, dirty, false, "graphics:x", inRail));
        }
        Assert.Empty(ContextMenuSafety.Violations(all));
    }

    [Fact]
    public void RowMenuItemsCarryTheirTargetArguments()
    {
        var off = GraphicsRowMenuBuilder.BuildItems(Title(), false, false, true);
        Assert.Equal(new object?[] { "t", "", GraphicsRowToggle.DirectionShow }, off[0].Args);
        Assert.Equal(new object?[] { "t" }, off.Single(i => i.Text == "Cue").Args);
        Assert.Equal(new object?[] { "t" }, off.Single(i => i.Text == "Update on air").Args);
        var hotkey = off.Single(i => i.Text == "Hotkey").Children!;
        Assert.Equal(new object?[] { "t", "F3" }, hotkey[2].Args);
        Assert.Equal(new object?[] { "t", "" }, hotkey[^1].Args);
        Assert.Equal(new object?[] { "t", "", GraphicsRowToggle.DirectionHide }, GraphicsRowMenuBuilder.BuildItems(Title(), true, false, false)[0].Args);
        Assert.All(Flatten(off).Where(i => i.ActionId is { } id && id.StartsWith("menu.", StringComparison.Ordinal)), i => Assert.Fail($"{i.Text} still uses a P1 menu.* id"));
    }

    [Fact]
    public void EditDesignJumpsToTheDesignWhenTheRowHasOne()
    {
        var withDesign = GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false, designId: "d 1").Single(i => i.Text == "Edit design…");
        Assert.Equal(ContextMenuDispatcher.EditOpen, withDesign.ActionId);
        Assert.Equal(new object?[] { "edit://design/d%201" }, withDesign.Args);
        Assert.Equal(Title().Id, withDesign.DesignRowId);
        var fallback = GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Single(i => i.Text == "Edit design…");
        Assert.Equal(GraphicsRowMenuBuilder.EditDesign, fallback.ActionId);
        var chip = GraphicsRowMenuBuilder.BuildChipItems(Title(), false, false, "graphics:t", inRail: true, designId: "d1").Single(i => i.Text == "Edit design…");
        Assert.Equal(new object?[] { "edit://design/d1" }, chip.Args);
    }

    [Fact]
    public void ChipEditTextStaysInTheRailAndJumpsToTheRowEditorOutsideIt()
    {
        var inRail = GraphicsRowMenuBuilder.BuildChipItems(Title(), false, false, "graphics:t", inRail: true).Single(i => i.Text == "Edit text…");
        Assert.Equal(GraphicsRowMenuBuilder.EditText, inRail.ActionId);
        var outside = GraphicsRowMenuBuilder.BuildChipItems(Title(), false, false, "graphics:t", inRail: false).Single(i => i.Text == "Edit text…");
        Assert.Equal(ContextMenuDispatcher.EditOpen, outside.ActionId);
        Assert.Equal(new object?[] { "edit://graphic-row/t" }, outside.Args);
        var hide = GraphicsRowMenuBuilder.BuildChipItems(Title(), false, false, "graphics:t").Single(i => i.Text == "Hide");
        Assert.Equal(new object?[] { "graphics:t" }, hide.Args);
    }

    [Fact]
    public void DispatcherRoutesEditLocalAndPlayoutIds()
    {
        Assert.Equal(ContextMenuRoute.Edit, ContextMenuDispatcher.RouteOf("ui.edit.open"));
        Assert.Equal(ContextMenuRoute.Edit, ContextMenuDispatcher.RouteOf("ui.edit.back"));
        Assert.Equal(ContextMenuRoute.Local, ContextMenuDispatcher.RouteOf(GraphicsRowMenuBuilder.Remove));
        Assert.Equal(ContextMenuRoute.Playout, ContextMenuDispatcher.RouteOf(GraphicsPlayoutActions.RowToggle));
        Assert.Equal(ContextMenuRoute.None, ContextMenuDispatcher.RouteOf(null));
    }

    [Fact]
    public void ConfirmTitleDropsTheEllipsis()
    {
        Assert.Equal("Remove", ContextMenuDispatcher.ConfirmTitle(new("Remove…", "local.remove", true, null, false, Confirm: true)));
    }
}
