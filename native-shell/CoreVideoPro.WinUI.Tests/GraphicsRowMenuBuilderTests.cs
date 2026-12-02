using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P1 Task 13: the pure item model behind the row and chip context menus.</summary>
public sealed class GraphicsRowMenuBuilderTests
{
    private static GraphicsPlaylistRow Title() => new() { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "Title", TemplateId = "lower-third", TemplateVersion = 1 };

    private static IEnumerable<GraphicsMenuItem> Flatten(IEnumerable<GraphicsMenuItem> items) =>
        items.SelectMany(i => new[] { i }.Concat(i.Children is null ? [] : Flatten(i.Children)));

    [Fact]
    public void RowMenuOrderMatchesTheSpec()
    {
        var items = GraphicsRowMenuBuilder.BuildItems(Title(), onProgram: false, onPreview: false, dirty: false);
        Assert.Equal(["Show", "Cue", "Update on air", "Edit text…", "Edit design…", "Slot", "Hotkey", "", "Duplicate", "Export…", "Remove…"], items.Select(i => i.Text));
        Assert.True(items[7].Separator);
        Assert.Equal("Hide", GraphicsRowMenuBuilder.BuildItems(Title(), true, false, false)[0].Text);
        Assert.Equal(["Hide", "Update", "Edit text…", "Edit design…", "Stop auto-hide"], GraphicsRowMenuBuilder.BuildChipItems(Title(), true, true).Select(i => i.Text));
    }

    [Fact]
    public void EveryTopLevelItemHasAnAccessKey()
    {
        Assert.All(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Where(i => !i.Separator), i => Assert.False(string.IsNullOrEmpty(i.AccessKey), i.Text));
        Assert.All(GraphicsRowMenuBuilder.BuildChipItems(Title(), true, true), i => Assert.False(string.IsNullOrEmpty(i.AccessKey), i.Text));
    }

    [Fact]
    public void RemoveIsDisabledWithReasonWhileOnProgram()
    {
        var remove = GraphicsRowMenuBuilder.BuildItems(Title(), onProgram: true, onPreview: false, dirty: false).Single(i => i.Text == "Remove…");
        Assert.False(remove.Enabled);
        Assert.Equal("On air: hide it first", remove.DisabledReason);
        Assert.Contains("On air: hide it first", remove.DisplayText);
        Assert.True(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Single(i => i.Text == "Remove…").Enabled);
    }

    [Fact]
    public void UpdateOnAirIsEnabledOnlyWhenDirty()
    {
        Assert.True(GraphicsRowMenuBuilder.BuildItems(Title(), true, false, dirty: true).Single(i => i.Text == "Update on air").Enabled);
        Assert.False(GraphicsRowMenuBuilder.BuildItems(Title(), true, false, dirty: false).Single(i => i.Text == "Update on air").Enabled);
    }

    [Fact]
    public void RowsWithoutADesignOrPreviewDisableThoseItemsWithAReason()
    {
        var web = new GraphicsPlaylistRow { Id = "w", Kind = GraphicsPlaylistRow.WebPage, Name = "Web", BrowserSourceId = "b1" };
        var caption = new GraphicsPlaylistRow { Id = "c", Kind = GraphicsPlaylistRow.Caption, Name = "Caption" };
        var webItems = GraphicsRowMenuBuilder.BuildItems(web, false, false, false);
        var captionItems = GraphicsRowMenuBuilder.BuildItems(caption, false, false, false);
        Assert.False(webItems.Single(i => i.Text == "Edit design…").Enabled);
        Assert.False(captionItems.Single(i => i.Text == "Edit design…").Enabled);
        Assert.False(captionItems.Single(i => i.Text == "Cue").Enabled);
        Assert.All(new[] { webItems.Single(i => i.Text == "Edit design…"), captionItems.Single(i => i.Text == "Cue") }, i => Assert.False(string.IsNullOrEmpty(i.DisabledReason)));
    }

    [Fact]
    public void DuplicateIsDisabledWithReasonForWebPageAndCaptionRows()
    {
        // P1 final review I1: one row drives one browser key or the caption track.
        var web = new GraphicsPlaylistRow { Id = "w", Kind = GraphicsPlaylistRow.WebPage, Name = "Web", BrowserSourceId = "b1" };
        var caption = new GraphicsPlaylistRow { Id = "c", Kind = GraphicsPlaylistRow.Caption, Name = "Caption" };
        foreach (var row in new[] { web, caption })
        {
            var duplicate = GraphicsRowMenuBuilder.BuildItems(row, false, false, false).Single(i => i.Text == "Duplicate");
            Assert.False(duplicate.Enabled);
            Assert.Equal("Only one row can drive this graphic", duplicate.DisabledReason);
        }
        Assert.True(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Single(i => i.Text == "Duplicate").Enabled);
    }

    [Fact]
    public void HotkeySubmenuAssignsF1ToF12AndNone()
    {
        var hotkey = GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Single(i => i.Text == "Hotkey");
        Assert.Equal(13, hotkey.Children!.Count);
        Assert.All(hotkey.Children, c => Assert.Equal(GraphicsPlayoutActions.HotkeySet, c.ActionId));
        Assert.Equal(["F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", ""], hotkey.Children.Select(c => c.Argument));
    }

    [Fact]
    public void NoMenuItemChangesProgramUnlessItsLabelSaysShowHideOrUpdate()
    {
        // Allow-list: the only action ids a menu may use, and the labels the three that can change Program must start with.
        var programChanging = new Dictionary<string, string[]>
        {
            [GraphicsPlayoutActions.RowToggle] = ["Show", "Hide"],
            [GraphicsPlayoutActions.PlayOut] = ["Hide"],
            [GraphicsPlayoutActions.RowUpdate] = ["Update"],
        };
        var harmless = new HashSet<string>
        {
            GraphicsPlayoutActions.ToPreview, GraphicsPlayoutActions.HotkeySet, GraphicsRowMenuBuilder.EditText, GraphicsRowMenuBuilder.EditDesign,
            GraphicsRowMenuBuilder.Duplicate, GraphicsRowMenuBuilder.Export, GraphicsRowMenuBuilder.Remove, GraphicsRowMenuBuilder.StopAutoHide, GraphicsRowMenuBuilder.HotkeyParent,
            GraphicsRowMenuBuilder.SlotParent, GraphicsPlayoutActions.SlotSet,
            GraphicsRowMenuBuilder.TieParent, GraphicsPlayoutActions.TiesSet,
            GraphicsRowMenuBuilder.RemoveCue,   // fix round 1: takes a cue off Preview only; Program never changes
        };
        var all = new List<GraphicsMenuItem>();
        foreach (var onProgram in new[] { false, true }) foreach (var onPreview in new[] { false, true }) foreach (var dirty in new[] { false, true })
            all.AddRange(Flatten(GraphicsRowMenuBuilder.BuildItems(Title(), onProgram, onPreview, dirty)));
        all.AddRange(Flatten(GraphicsRowMenuBuilder.BuildChipItems(Title(), true, true)));
        all.AddRange(Flatten(GraphicsRowMenuBuilder.BuildChipItems(null, false, false)));
        foreach (var item in all.Where(i => i.ActionId is not null))
        {
            if (programChanging.TryGetValue(item.ActionId!, out var labels)) Assert.Contains(labels, l => item.Text.StartsWith(l, StringComparison.Ordinal));
            else Assert.Contains(item.ActionId!, harmless);
        }
    }

    [Fact]
    public void ExportItemSitsBetweenDuplicateAndRemoveAndIsNotAProgramAction()
    {
        foreach (var row in new[] { Title(), Title() with { Kind = GraphicsPlaylistRow.Caption }, Title() with { Kind = GraphicsPlaylistRow.WebPage } })
            foreach (var onProgram in new[] { false, true })
            {
                var items = GraphicsRowMenuBuilder.BuildItems(row, onProgram, false, false, null, GraphicsSlots.Free, Scenes);
                var texts = items.Select(i => i.Text).ToList();
                var export = items.Single(i => i.Text == "Export…");
                Assert.Equal(texts.IndexOf("Duplicate") + 1, texts.IndexOf("Export…"));
                Assert.Equal(texts.IndexOf("Remove…"), texts.IndexOf("Export…") + 1);
                Assert.True(export.Enabled, "exporting changes nothing, so it is always enabled");
                Assert.Equal("local.export", export.ActionId);
                Assert.Equal("E", export.AccessKey);
                Assert.Equal(new object?[] { row.Id }, export.Args);
                Assert.Equal(items.Count(i => !i.Separator), items.Where(i => !i.Separator).Select(i => i.AccessKey).Distinct().Count());
            }
        // The Program-changing allow-list of P1 never contains it.
        Assert.DoesNotContain(GraphicsRowMenuBuilder.Export, new[] { GraphicsPlayoutActions.RowToggle, GraphicsPlayoutActions.PlayOut, GraphicsPlayoutActions.RowUpdate });
    }

    private static GraphicsPlaylistRow Guest() => new() { Id = "g", Kind = GraphicsPlaylistRow.Guest, Name = "Guest" };

    [Fact]
    public void SlotSubmenuListsAutomaticEverySlotAndStackInstead()
    {
        var slot = GraphicsRowMenuBuilder.BuildItems(Guest(), false, false, false, null, GraphicsSlots.LowerThird).Single(i => i.Text == "Slot");
        Assert.True(slot.Enabled);
        var children = slot.Children!;
        // Automatic names the family default; then every slot label except Tile names (its rows are fixed); a separator; Stack instead.
        var expected = new List<string> { "Automatic (Lower third)" };
        expected.AddRange(GraphicsSlots.All.Where(s => s != GraphicsSlots.TileNames).Select(GraphicsSlots.Label));
        Assert.Equal(expected, children.Where(c => !c.Separator && c.Text != "Stack instead").Select(c => c.Text));
        Assert.DoesNotContain(children, c => c.Text == GraphicsSlots.Label(GraphicsSlots.TileNames));
        var separator = children.ToList().FindIndex(c => c.Separator);
        Assert.Equal(children.Count - 2, separator);
        Assert.Equal("Stack instead", children[^1].Text);
        Assert.All(children.Where(c => !c.Separator), c => Assert.Equal(GraphicsPlayoutActions.SlotSet, c.ActionId));
        // Arguments are rowId, slot ("" = automatic), stack.
        Assert.Equal(new object?[] { "g", "", false }, children[0].Args);
        Assert.Equal(new object?[] { "g", GraphicsSlots.CornerTopLeft, false }, children.Single(c => c.Text == "Corner bug · top left").Args);
        Assert.Equal(new object?[] { "g", "", true }, children[^1].Args);
    }

    [Fact]
    public void SlotSubmenuChecksTheCurrentChoiceAndStack()
    {
        IReadOnlyList<GraphicsMenuItem> Children(GraphicsPlaylistRow row, string effective) =>
            GraphicsRowMenuBuilder.BuildItems(row, false, false, false, null, effective).Single(i => i.Text == "Slot").Children!;
        var automatic = Children(Guest(), GraphicsSlots.LowerThird);
        Assert.Equal(["Automatic (Lower third)"], automatic.Where(c => c.IsChecked == true).Select(c => c.Text));
        Assert.False(automatic[^1].IsChecked);
        var chosen = Children(Guest() with { Slot = GraphicsSlots.Ticker, Stack = true }, GraphicsSlots.Free);
        Assert.Equal(["Ticker", "Stack instead"], chosen.Where(c => c.IsChecked == true).Select(c => c.Text));
        // Stack keeps the chosen slot in the arguments: toggling it must not lose the choice.
        Assert.Equal(new object?[] { "g", GraphicsSlots.Ticker, false }, chosen[^1].Args);
        Assert.Equal(new object?[] { "g", GraphicsSlots.Clock, true }, chosen.Single(c => c.Text == "Clock").Args);
        // "Automatic" under Stack has no slot to name.
        Assert.Equal("Automatic", Children(Guest() with { Stack = true }, GraphicsSlots.Free)[0].Text);
    }

    [Fact]
    public void SlotItemsNeverChangeProgram()
    {
        // The slot action only saves the row's choice: not one of P1's Program-changing ids, and the safety rule finds no violation.
        Assert.DoesNotContain(GraphicsPlayoutActions.SlotSet, ContextMenuSafety.ProgramChangingIds);
        var items = GraphicsRowMenuBuilder.BuildItems(Guest(), true, true, true, null, GraphicsSlots.LowerThird);
        Assert.Empty(ContextMenuSafety.Violations(items));
        Assert.All(Flatten(items).Where(i => i.ActionId == GraphicsPlayoutActions.SlotSet), i => Assert.DoesNotContain(new[] { "Show", "Hide", "Take", "Update" }, w => i.Text.StartsWith(w, StringComparison.Ordinal)));
    }

    [Fact]
    public void RowsThatClaimNoSlotDisableTheSubmenuWithAReason()
    {
        foreach (var row in new[] { new GraphicsPlaylistRow { Id = "w", Kind = GraphicsPlaylistRow.WebPage, Name = "Web", BrowserSourceId = "b1" },
                     new GraphicsPlaylistRow { Id = "c", Kind = GraphicsPlaylistRow.Caption, Name = "Caption" } })
        {
            var slot = GraphicsRowMenuBuilder.BuildItems(row, false, false, false, null, GraphicsSlots.Free).Single(i => i.Text == "Slot");
            Assert.False(slot.Enabled);
            Assert.False(string.IsNullOrEmpty(slot.DisabledReason));
        }
    }

    [Fact]
    public void EveryItemIncludingTheHotkeySubmenuHasAnAccessKey()
    {
        var all = Flatten(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false)).Where(i => !i.Separator).ToArray();
        Assert.All(all, i => Assert.False(string.IsNullOrEmpty(i.AccessKey), i.Text));
        var hotkey = all.Single(i => i.Text == "Hotkey").Children!;
        Assert.Equal(hotkey.Count, hotkey.Select(c => c.AccessKey).Distinct().Count());
        var slotKeys = GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false, null, GraphicsSlots.Free).Single(i => i.Text == "Slot").Children!.Where(c => !c.Separator).Select(c => c.AccessKey).ToArray();
        Assert.Equal(slotKeys.Length, slotKeys.Distinct().Count());
        Assert.Equal(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Where(i => !i.Separator).Select(i => i.AccessKey).Distinct().Count(),
            GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false).Count(i => !i.Separator));
    }

    [Fact]
    public void MenuItemCarriesItsLabelledDirection()
    {
        Assert.Equal("show", GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false)[0].Argument);
        Assert.Equal("hide", GraphicsRowMenuBuilder.BuildItems(Title(), true, false, false)[0].Argument);
    }

    [Fact]
    public void MenuShowNeverHidesWhenStateChangedWhileOpen()
    {
        // The menu said Show; by the time it is clicked the row is on Program. The request must do nothing, not hide.
        var plan = GraphicsRowToggle.Plan(Title(), [""], "", null);
        Assert.True(plan.Hide);
        Assert.True(GraphicsRowToggle.Contradicts(plan, GraphicsRowToggle.DirectionShow));
        Assert.False(GraphicsRowToggle.Contradicts(GraphicsRowToggle.Plan(Title(), [], "", null), GraphicsRowToggle.DirectionShow));
    }

    [Fact]
    public void MenuHideNeverShows()
    {
        // The menu said Hide; the row left Program meanwhile. The request must do nothing, not show.
        var plan = GraphicsRowToggle.Plan(Title(), [], "", null);
        Assert.False(plan.Hide);
        Assert.True(GraphicsRowToggle.Contradicts(plan, GraphicsRowToggle.DirectionHide));
        Assert.False(GraphicsRowToggle.Contradicts(GraphicsRowToggle.Plan(Title(), [""], "", null), GraphicsRowToggle.DirectionHide));
        Assert.False(GraphicsRowToggle.Contradicts(plan, null)); // the control API and hotkeys carry no direction
    }
    private static readonly (string SceneId, string Name)[] Scenes = [("interview", "Interview"), ("slides", "Slides"), ("wide", "Wide")];

    [Fact]
    public void TieToSceneSubmenuChecksTiedScenesAndNeverChangesProgram()
    {
        var tied = Title() with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview"), new("wide", "Wide")] } };
        var items = GraphicsRowMenuBuilder.BuildItems(tied, false, false, false, null, GraphicsSlots.Free, Scenes);
        Assert.Equal(["Show", "Cue", "Update on air", "Edit text…", "Edit design…", "Slot", "Tie to scene", "Hotkey", "", "Duplicate", "Export…", "Remove…"], items.Select(i => i.Text));
        var tie = items.Single(i => i.Text == "Tie to scene");
        Assert.True(tie.Enabled);
        var kids = tie.Children!;
        Assert.Equal(["All scenes", "Interview", "Slides", "Wide", "", "Choose scenes…"], kids.Select(i => i.Text));
        Assert.Equal(["Interview", "Wide"], kids.Where(c => c.IsChecked == true).Select(c => c.Text));
        Assert.False(kids[0].IsChecked);
        Assert.Equal(new object?[] { "t", "", "" }, kids[0].Args);
        // Choosing a tied scene removes it; choosing an untied one adds it. Ids are comma separated.
        Assert.Equal(new object?[] { "t", "only", "wide" }, kids[1].Args);
        Assert.Equal(new object?[] { "t", "only", "interview,wide,slides" }, kids[2].Args);
        Assert.Equal([GraphicsPlayoutActions.TiesSet], kids.Where(c => c.ActionId == GraphicsPlayoutActions.TiesSet).Select(c => c.ActionId).Distinct());
        Assert.Equal(new object?[] { "edit://graphic-row/t" }, kids[^1].Args);
        Assert.Equal(ContextMenuDispatcher.EditOpen, kids[^1].ActionId);
        // Untying the last scene unties the row; an untied row has All scenes checked.
        var last = Title() with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("slides", "Slides")] } };
        Assert.Equal(new object?[] { "t", "", "" }, GraphicsRowMenuBuilder.BuildItems(last, false, false, false, null, GraphicsSlots.Free, Scenes).Single(i => i.Text == "Tie to scene").Children![2].Args);
        Assert.True(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false, null, GraphicsSlots.Free, Scenes).Single(i => i.Text == "Tie to scene").Children![0].IsChecked);
        // No Program-changing id, whatever the state; no scenes argument, no submenu.
        Assert.DoesNotContain(GraphicsPlayoutActions.TiesSet, ContextMenuSafety.ProgramChangingIds);
        Assert.Empty(ContextMenuSafety.Violations(items));
        Assert.DoesNotContain(GraphicsRowMenuBuilder.BuildItems(tied, false, false, false), i => i.Text == "Tie to scene");
    }

    [Fact]
    public void TieToSceneDisabledWithReasonOnAGuestRow()
    {
        var item = GraphicsRowMenuBuilder.BuildItems(Guest(), false, false, false, null, GraphicsSlots.Free, Scenes).Single(i => i.Text == "Tie to scene");
        Assert.False(item.Enabled);
        Assert.Equal(GraphicsSceneTieRules.Refusal(Guest(), GraphicsSceneTies.Only), item.DisabledReason);
        Assert.Contains("use All except", item.DisplayText);
    }

    [Fact]
    public void TieToSceneOnAnAllExceptRowDisablesSceneItemsWithTheReasonAndKeepsChooseScenes()
    {
        var except = Title() with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [new("slides", "Slides")] } };
        var tie = GraphicsRowMenuBuilder.BuildItems(except, false, false, false, null, GraphicsSlots.Free, Scenes).Single(i => i.Text == "Tie to scene");
        Assert.True(tie.Enabled);
        var kids = tie.Children!;
        Assert.Equal("This graphic shows in all scenes except some. Use Choose scenes… to change it.", GraphicsRowMenuBuilder.ExceptReason);
        foreach (var scene in kids.Where(c => Scenes.Any(s => s.Name == c.Text)))
        {
            Assert.False(scene.Enabled);
            Assert.Equal(GraphicsRowMenuBuilder.ExceptReason, scene.DisabledReason);
            Assert.NotEqual(true, scene.IsChecked);
        }
        Assert.Equal(3, kids.Count(c => !c.Enabled && c.DisabledReason == GraphicsRowMenuBuilder.ExceptReason));
        var choose = kids[^1];
        Assert.True(choose.Enabled);
        Assert.Equal("Choose scenes…", choose.Text);
        Assert.Equal(new object?[] { "edit://graphic-row/t" }, choose.Args);
    }

    [Fact]
    public void TileNamesRowOffersShowHideAndEditDesign()
    {
        var row = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "talk-studio-tile-name", TemplateVersion = 1 };
        var off = GraphicsRowMenuBuilder.BuildItems(row, onProgram: false, onPreview: false, dirty: false);
        var show = off.Single(i => i.Text == "Show");
        Assert.True(show.Enabled); Assert.Equal("graphics.row.toggle", show.ActionId); Assert.Equal(["tile-names", "", "show"], show.Args);
        var on = GraphicsRowMenuBuilder.BuildItems(row, onProgram: true, onPreview: false, dirty: false);
        Assert.Equal(["tile-names", "", "hide"], on.Single(i => i.Text == "Hide").Args);
        var design = off.Single(i => i.Text == "Edit design…");
        Assert.True(design.Enabled);
        Assert.Equal(["tile-names"], design.Args);   // no saved design: the builder opens the row's template
        Assert.Empty(ContextMenuSafety.Violations(off.Concat(on)));
        Assert.Equal("Tile names rows always use the Tile names slot", off.Single(i => i.Text == "Slot").DisabledReason);
    }

    /// <summary>W3 Task 3.7: the Tile names row's plates are designed in the Designer. The row menu offers Design tile names… (UI only,
    /// <c>ui.graphics.tileNames.design</c>, full plate, routed to the control action like any Playout id) right after Edit design…, and only on the Tile names row; Edit design… keeps
    /// opening the look editor even when the row pins designs (never an <c>edit://design</c> jump).</summary>
    [Fact]
    public void TileNamesRowOffersDesignTileNamesAndEditDesignStaysTheLookEditor()
    {
        var row = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "design-plate-a1b2c3", TemplateVersion = 2,
            TileCompact = new GraphicsTemplateRef("design-plate-compact-d4e5f6", 2) };
        foreach (var items in new[] { GraphicsRowMenuBuilder.BuildItems(row, false, false, false, designId: "design-plate-a1b2c3"), GraphicsRowMenuBuilder.BuildItems(row, true, false, true, designId: "design-plate-a1b2c3") })
        {
            Assert.Equal(["Edit text…", "Edit design…", "Design tile names…", "Slot"], items.Select(i => i.Text).SkipWhile(t => t != "Edit text…").Take(4));
            var design = items.Single(i => i.Text == "Design tile names…");
            Assert.True(design.Enabled);                                           // on air too: it only opens the Designer
            Assert.Equal("ui.graphics.tileNames.design", design.ActionId);
            Assert.Equal(GraphicsPlayoutActions.TileNamesDesign, design.ActionId);
            Assert.Equal(ContextMenuRoute.Playout, ContextMenuDispatcher.RouteOf(design.ActionId));
            Assert.Equal(new object?[] { "full" }, design.Args);
            var edit = items.Single(i => i.Text == "Edit design…");
            Assert.Equal(GraphicsRowMenuBuilder.EditDesign, edit.ActionId);
            Assert.Equal(new object?[] { "tile-names" }, edit.Args);
            Assert.Empty(ContextMenuSafety.Violations(items));
            Assert.Equal(items.Count(i => !i.Separator), ContextMenuKeys.AssignAccessKeys(items).Where(i => !i.Separator).Select(i => i.AccessKey).Distinct().Count());
        }
        Assert.DoesNotContain(GraphicsRowMenuBuilder.BuildItems(Title(), false, false, false), i => i.ActionId == GraphicsRowMenuBuilder.DesignTileNames);
        // An ordinary design row still jumps to its design.
        Assert.Equal(ContextMenuDispatcher.EditOpen, GraphicsRowMenuBuilder.BuildItems(Title() with { TemplateId = "design-x-a1b2c3" }, false, false, false, designId: "design-x-a1b2c3").Single(i => i.Text == "Edit design…").ActionId);
    }
}
