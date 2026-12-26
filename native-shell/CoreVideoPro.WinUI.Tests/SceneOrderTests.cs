using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1610: scene reorder (drag, Move up / Move down), its persistence, the order the control API reports, and hotkeys
/// that stay with the scene. StudioViewModel is not constructible here; the view model calls exactly these statics and the
/// in-app SceneOrderIntegrationProbe drives the compiled lists end to end.</summary>
public sealed class SceneOrderTests
{
    private static readonly string[] Rail = ["intro", "interview", "speaker-slides", "panel", "closing", "custom-1"];

    // ---- Move up / Move down ----------------------------------------------------------------

    [Fact]
    public void MoveUpAndDownSwapWithTheNeighbour()
    {
        Assert.Equal(["intro", "speaker-slides", "interview", "panel", "closing", "custom-1"], SceneOrderPolicy.Moved(Rail, "speaker-slides", -1));
        Assert.Equal(["intro", "interview", "panel", "speaker-slides", "closing", "custom-1"], SceneOrderPolicy.Moved(Rail, "speaker-slides", 1));
    }

    [Fact]
    public void MovesAtTheEndsAreRefusedWithAReasonAndChangeNothing()
    {
        Assert.Null(SceneOrderPolicy.Moved(Rail, "intro", -1));
        Assert.Null(SceneOrderPolicy.Moved(Rail, "custom-1", 1));
        Assert.Equal(SceneOrderPolicy.AlreadyFirst, SceneOrderPolicy.MoveRefusal(Rail, "intro", -1));
        Assert.Equal(SceneOrderPolicy.AlreadyLast, SceneOrderPolicy.MoveRefusal(Rail, "custom-1", 1));
        Assert.Null(SceneOrderPolicy.MoveRefusal(Rail, "intro", 1));
        Assert.Null(SceneOrderPolicy.MoveRefusal(Rail, "custom-1", -1));
        Assert.NotNull(SceneOrderPolicy.MoveRefusal(Rail, "gone", -1));
        Assert.Null(SceneOrderPolicy.Moved(Rail, "gone", 1));
        Assert.Null(SceneOrderPolicy.Moved(Rail, "panel", 0));
        Assert.Null(SceneOrderPolicy.Moved(["only"], "only", -1));
        Assert.Null(SceneOrderPolicy.Moved(["only"], "only", 1));
    }

    [Fact]
    public void RepeatedMovesWalkASceneToTheTopAndBottom()
    {
        IReadOnlyList<string> order = Rail;
        while (SceneOrderPolicy.Moved(order, "custom-1", -1) is { } up) order = up;
        Assert.Equal("custom-1", order[0]);
        Assert.Equal(["custom-1", "intro", "interview", "speaker-slides", "panel", "closing"], order);
        while (SceneOrderPolicy.Moved(order, "custom-1", 1) is { } down) order = down;
        Assert.Equal(Rail, order);
    }

    // ---- drag (drop on a row: take its place) ------------------------------------------------

    [Fact]
    public void DropDownwardTakesTheTargetsPlaceAndShiftsTheRowsBetweenUp()
    {
        Assert.Equal(["interview", "speaker-slides", "panel", "intro", "closing", "custom-1"], SceneOrderPolicy.MovedTo(Rail, "intro", "panel"));
        // Dropping on the last row makes it last (a drop-before rule could never reach the end).
        Assert.Equal(["interview", "speaker-slides", "panel", "closing", "custom-1", "intro"], SceneOrderPolicy.MovedTo(Rail, "intro", "custom-1"));
    }

    [Fact]
    public void DropUpwardTakesTheTargetsPlaceAndShiftsTheRowsBetweenDown()
    {
        Assert.Equal(["intro", "custom-1", "interview", "speaker-slides", "panel", "closing"], SceneOrderPolicy.MovedTo(Rail, "custom-1", "interview"));
        Assert.Equal(["custom-1", "intro", "interview", "speaker-slides", "panel", "closing"], SceneOrderPolicy.MovedTo(Rail, "custom-1", "intro"));
    }

    [Fact]
    public void DropOnItselfOrAnUnknownSceneChangesNothing()
    {
        Assert.Null(SceneOrderPolicy.MovedTo(Rail, "panel", "panel"));
        Assert.Null(SceneOrderPolicy.MovedTo(Rail, "gone", "panel"));
        Assert.Null(SceneOrderPolicy.MovedTo(Rail, "panel", "gone"));
    }

    [Fact]
    public void StarterScenesReorderLikeAnyOther()
    {
        foreach (var catalog in ProductionCatalog.Scenes.Select(scene => scene.Id))
        {
            var moved = SceneOrderPolicy.MovedTo(Rail, catalog, "custom-1");
            Assert.NotNull(moved);
            Assert.Equal(catalog, moved![^1]);
        }
    }

    // ---- persistence order -------------------------------------------------------------------

    [Fact]
    public void SavedOrderIsAppliedAndScenesItDoesNotNameKeepTheirPlaceAfterIt()
    {
        Assert.Equal(["custom-1", "closing", "intro", "interview", "speaker-slides", "panel"],
            SceneOrderPolicy.Apply(Rail, ["custom-1", "closing", "gone-scene"]));
        Assert.Equal(["panel", "intro", "interview", "speaker-slides", "closing", "custom-1"],
            SceneOrderPolicy.Apply(Rail, ["panel", "intro", "interview", "speaker-slides", "closing", "custom-1"]));
    }

    [Fact]
    public void AShowSavedBeforeReorderKeepsItsImplicitOrder()
    {
        Assert.Equal(Rail, SceneOrderPolicy.Apply(Rail, null));
        Assert.Equal(Rail, SceneOrderPolicy.Apply(Rail, []));
        Assert.Equal(Rail, SceneOrderPolicy.Apply(Rail, ["", "intro", "intro"]));
    }

    [Fact]
    public void PreferencesRoundTripTheOrderAndHotkeys()
    {
        var preferences = new ProductionOutputPreferences
        {
            SceneOrder = ["custom-1", "intro", "panel"],
            SceneHotkeys = new() { ["intro"] = "w", ["custom-1"] = "q", ["panel"] = "e" },
        };
        var restored = ProductionOutputPreferencesSerializer.Deserialize(ProductionOutputPreferencesSerializer.Serialize(preferences))!;
        Assert.Equal(["custom-1", "intro", "panel"], restored.SceneOrder);
        Assert.Equal("q", restored.SceneHotkeys!["custom-1"]);
        Assert.Equal("w", restored.SceneHotkeys["intro"]);
        Assert.Equal(21, ProductionOutputPreferences.CurrentVersion);
    }

    [Fact]
    public void APreReorderShowLoadsWithNoOrderOrKeysAndMigrates()
    {
        // The shape of a v20 show file: catalog removals, renamed scenes, custom scenes; no SceneOrder / SceneHotkeys.
        var restored = ProductionOutputPreferencesSerializer.Deserialize("""
            {"Version":20,"RemovedCatalogSceneIds":["interview"],"SceneNames":{"intro":"Welcome"},
             "CustomScenes":[{"Id":"custom-1","Name":"Desk","Layout":"two-up","Routes":[]}]}
            """, out var migrated)!;
        Assert.True(migrated);
        Assert.Equal(ProductionOutputPreferences.CurrentVersion, restored.Version);
        Assert.Null(restored.SceneOrder);
        Assert.Null(restored.SceneHotkeys);
        // The view model's launch path for this file: the implicit rail (catalog minus removals, then custom) stands,
        // and keys go out in that order, which is what Remote TD showed before the upgrade.
        string[] rail = ["intro", "speaker-slides", "panel", "closing", "custom-1"];
        Assert.Equal(rail, SceneOrderPolicy.Apply(rail, restored.SceneOrder));
        var keys = SceneOrderPolicy.Hotkeys(rail, restored.SceneHotkeys);
        Assert.Equal(["q", "w", "e", "r", "t"], rail.Select(id => keys[id]));
    }

    // ---- hotkeys stay with the scene ----------------------------------------------------------

    [Fact]
    public void HotkeysAreHandedOutInRailOrderWhenNoneAreSaved()
    {
        var keys = SceneOrderPolicy.Hotkeys(Rail, null);
        Assert.Equal(["q", "w", "e", "r", "t", "y"], Rail.Select(id => keys[id]));
    }

    [Fact]
    public void ReorderingNeverChangesAScenesHotkey()
    {
        var keys = SceneOrderPolicy.Hotkeys(Rail, null);
        IReadOnlyList<string> order = SceneOrderPolicy.MovedTo(Rail, "custom-1", "intro")!;
        order = SceneOrderPolicy.Moved(order, "panel", -1)!;
        var after = SceneOrderPolicy.Hotkeys(order, keys);
        Assert.Equal(keys.OrderBy(p => p.Key), after.OrderBy(p => p.Key));
        Assert.Equal("y", after["custom-1"]);
        Assert.Equal("custom-1", order[0]);
        // ...and across a save and relaunch.
        var reloaded = SceneOrderPolicy.Hotkeys(SceneOrderPolicy.Apply(Rail, order), new Dictionary<string, string>(after));
        Assert.Equal(after.OrderBy(p => p.Key), reloaded.OrderBy(p => p.Key));
    }

    [Fact]
    public void ARemovedScenesKeyIsFreedAndANewSceneTakesTheFirstFreeKey()
    {
        var keys = SceneOrderPolicy.Hotkeys(Rail, null);
        var withoutInterview = Rail.Where(id => id != "interview").ToList();
        var after = SceneOrderPolicy.Hotkeys(withoutInterview, keys);
        Assert.False(after.ContainsKey("interview"));
        Assert.Equal("e", after["speaker-slides"]);
        var withNew = SceneOrderPolicy.Hotkeys([.. withoutInterview, "custom-2"], after);
        Assert.Equal("w", withNew["custom-2"]);
    }

    [Fact]
    public void ScenesPastTheTenthHaveNoKeyAndInvalidOrDuplicateSavedKeysAreReplaced()
    {
        var many = Enumerable.Range(1, 12).Select(i => $"custom-{i}").ToList();
        var keys = SceneOrderPolicy.Hotkeys(many, null);
        Assert.Equal(10, keys.Count);
        Assert.False(keys.ContainsKey("custom-11"));
        var repaired = SceneOrderPolicy.Hotkeys(["a", "b", "c"], new Dictionary<string, string> { ["a"] = "w", ["b"] = "w", ["c"] = "Z" });
        Assert.Equal("w", repaired["a"]);
        Assert.Equal("q", repaired["b"]);
        Assert.Equal("e", repaired["c"]);
    }

    // ---- control API order ----------------------------------------------------------------------

    [Fact]
    public void SceneListFollowsTheRailOrderAndCarriesEachScenesKey()
    {
        var byId = ProductionCatalog.Scenes.Concat([new Scene { Id = "custom-1", Name = "Desk", Layout = "two-up" }]).ToDictionary(s => s.Id);
        var order = SceneOrderPolicy.MovedTo(Rail, "custom-1", "intro")!;
        var keys = SceneOrderPolicy.Hotkeys(Rail, null);
        var scenes = order.Select(id => byId[id]).Append(new Scene { Id = "multiview-solo-a", Name = "Solo", Layout = "host-focus" }).ToList();
        using var doc = System.Text.Json.JsonDocument.Parse(SceneCatalogPolicy.SceneListJson(scenes, "intro", "panel", keys));
        var rows = doc.RootElement.GetProperty("scenes").EnumerateArray().ToList();
        Assert.Equal(order, rows.Select(row => row.GetProperty("id").GetString()));
        Assert.Equal("y", rows[0].GetProperty("key").GetString());
        Assert.Equal("q", rows[1].GetProperty("key").GetString());
    }

    // ---- the Scene menu ---------------------------------------------------------------------------

    private static SceneMenuContext At(int index, int count) => new("scene-a", "Interview", false, false, null, Index: index, Count: count);

    [Fact]
    public void SceneMenuHasMoveUpAndMoveDownAfterDuplicate()
    {
        var items = SceneMenuBuilder.BuildItems(At(2, 5));
        Assert.Equal(["Cue to Preview", "Take", "Edit scene…", "Rename", "Duplicate", "Move up", "Move down", "", "Remove…"], items.Select(i => i.Text));
        Assert.Equal("local.scene.moveUp", items[5].ActionId);
        Assert.Equal("local.scene.moveDown", items[6].ActionId);
        Assert.All(items.Skip(5).Take(2), i => { Assert.True(i.Enabled); Assert.Equal(["scene-a"], i.Args); Assert.False(i.Confirm); });
    }

    [Fact]
    public void SceneMenuMovesAreDisabledWithTheReasonAtTheEnds()
    {
        var first = SceneMenuBuilder.BuildItems(At(0, 5));
        Assert.False(first.Single(i => i.Text == "Move up").Enabled);
        Assert.Equal("Already first", first.Single(i => i.Text == "Move up").DisabledReason);
        Assert.True(first.Single(i => i.Text == "Move down").Enabled);
        var last = SceneMenuBuilder.BuildItems(At(4, 5));
        Assert.True(last.Single(i => i.Text == "Move up").Enabled);
        Assert.Equal("Already last", last.Single(i => i.Text == "Move down").DisabledReason);
        var only = SceneMenuBuilder.BuildItems(At(0, 1));
        Assert.All(only.Where(i => i.Text.StartsWith("Move", StringComparison.Ordinal)), i => Assert.False(i.Enabled));
        Assert.DoesNotContain(SceneMenuBuilder.BuildItems(At(-1, 0)), i => i.Text.StartsWith("Move", StringComparison.Ordinal));
    }

    [Fact]
    public void SceneMenuMovesHaveDistinctAccessKeysAndNoSafetyViolations()
    {
        foreach (var (index, count) in new[] { (0, 1), (0, 5), (2, 5), (4, 5) })
        {
            var items = ContextMenuKeys.AssignAccessKeys(SceneMenuBuilder.BuildItems(At(index, count)));
            var keys = items.Where(i => !i.Separator).Select(i => i.AccessKey).ToList();
            Assert.Equal(keys.Count, keys.Distinct(StringComparer.OrdinalIgnoreCase).Count());
            Assert.Empty(ContextMenuSafety.Violations(items));
        }
    }
}
