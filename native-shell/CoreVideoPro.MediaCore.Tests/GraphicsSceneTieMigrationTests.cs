using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P3 Task 8 (ruling 12): shot layouts can travel as scene ties. The offer is per layout, nothing converts until
/// accepted, rows that cannot be tied stay in the layout and say why, and every conversion is logged.</summary>
public sealed class GraphicsSceneTieMigrationTests
{
    private static readonly Func<string, int> Routes = scene => scene switch { "interview" => 2, "panel" => 4, "intro" => 1, _ => 0 };
    private static readonly IReadOnlyDictionary<string, string> Names = new Dictionary<string, string> { ["intro"] = "Intro", ["interview"] = "Interview", ["panel"] = "Panel" };
    private static GraphicsPlaylistRow Row(string id, string kind, string name, GraphicsSceneTies? ties = null, bool variants = false) => new() {
        Id = id, Kind = kind, Name = name, TemplateId = "compact-solid", TemplateVersion = 1, SceneTies = ties,
        Variants = variants ? [new GraphicsPlaylistVariant { Id = "a", Name = "A" }] : [] };
    private static IReadOnlyList<GraphicsPlaylistRow> Rows() => [
        Row("guest", GraphicsPlaylistRow.Guest, "Guest name"), Row("title", GraphicsPlaylistRow.Title, "Show title"), Row("logo", GraphicsPlaylistRow.Logo, "Logo")];
    private static GraphicsSceneTies Only(params string[] ids) => new() { Mode = GraphicsSceneTies.Only, Scenes = ids.Select(i => new GraphicsSceneTie(i, i)).ToArray() };
    private static GraphicsSceneTies Except(params string[] ids) => new() { Mode = GraphicsSceneTies.Except, Scenes = ids.Select(i => new GraphicsSceneTie(i, i)).ToArray() };

    private static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<ShotLayout> Layouts) AfterTileNames()
    {
        var (rows, layouts, _) = GraphicsTileNamesMigration.Migrate(Rows(), GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        return (rows, layouts);
    }

    [Fact] public void DefaultLayoutsOfferTitleAndLogoButKeepGuestRows()
    {
        var (rows, layouts) = AfterTileNames();
        var offers = GraphicsSceneTieMigration.Offers(rows, layouts, Names);
        var open = Assert.Single(offers, o => o.LayoutId == "open");
        Assert.Equal("intro", open.SceneId);
        Assert.Equal(["title", "logo"], open.RowIdsToTie);
        Assert.Equal(2, open.Notes.Count(n => n.Contains("will hide when you cut away from Intro; today it stays up.")));
        Assert.Contains("Show title will hide when you cut away from Intro; today it stays up.", open.Notes);
        // two-up holds only the Tile names row: nothing to offer. Panel keeps Tile names but can tie the Logo.
        Assert.DoesNotContain(offers, o => o.LayoutId == "two-up");
        var panel = Assert.Single(offers, o => o.LayoutId == "panel");
        Assert.Equal(["logo"], panel.RowIdsToTie);
        Assert.Contains("Tile names stays in the layout (Tile names).", panel.Notes);
        Assert.DoesNotContain(offers, o => o.LayoutId == "clean");
    }

    [Fact] public void NothingConvertsWithoutAcceptance()
    {
        var (rows, layouts) = AfterTileNames();
        var result = GraphicsSceneTieMigration.Apply(rows, layouts, new HashSet<string>(), Names);
        Assert.Same(rows, result.Rows); Assert.Same(layouts, result.Layouts); Assert.Empty(result.Log);
        // Computing the offer is read-only too.
        GraphicsSceneTieMigration.Offers(rows, layouts, Names);
        Assert.All(rows, r => Assert.Null(r.SceneTies));
    }

    [Fact] public void ApplyTiesRowsAndTrimsTheLayout()
    {
        var (rows, layouts) = AfterTileNames();
        var result = GraphicsSceneTieMigration.Apply(rows, layouts, new HashSet<string> { "open" }, Names);
        var open = result.Layouts.Single(l => l.Id == "open");
        Assert.Empty(open.RowIds);
        Assert.Equal("intro", open.SceneId); Assert.Equal("Shift+F1", open.Hotkey);
        var title = result.Rows.Single(r => r.Id == "title");
        Assert.Equal(GraphicsSceneTies.Only, title.SceneTies!.Mode);
        Assert.Equal([new GraphicsSceneTie("intro", "Intro")], title.SceneTies.Scenes);
        Assert.Equal(2, result.Log.Count);
        Assert.Contains("Layout 'Open': Show title now shows on every cut into Intro.", result.Log);
        Assert.Contains("Layout 'Open': Logo now shows on every cut into Intro.", result.Log);
        Assert.All(result.Rows, r => Assert.True(r.IsValid));
        // Other layouts untouched.
        Assert.Equal(layouts.Single(l => l.Id == "panel"), result.Layouts.Single(l => l.Id == "panel"));
        Assert.Null(result.Rows.Single(r => r.Id == "guest").SceneTies);
    }

    [Fact] public void RowsWithLayoutValuesOrExceptOrManyGraphicsStay()
    {
        var rows = new[] { Row("a", GraphicsPlaylistRow.Title, "Plain"), Row("b", GraphicsPlaylistRow.Title, "Valued"), Row("c", GraphicsPlaylistRow.Title, "Hidden here", Except("intro")),
            Row("d", GraphicsPlaylistRow.Guest, "Many", variants: true), Row("e", GraphicsPlaylistRow.WebPage, "Web"), Row("f", GraphicsPlaylistRow.Title, "Elsewhere", Only("panel")) };
        rows[4] = rows[4] with { TemplateId = "", TemplateVersion = 0, BrowserSourceId = "browser-1" };
        var settings = new ShotLayoutRowSettings { Overrides = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Tonight") } };
        var layout = new ShotLayout { Id = "l", Name = "L", SceneId = "intro", RowIds = ["a", "b", "c", "d", "e", "f"],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["b"] = settings } };
        var offer = Assert.Single(GraphicsSceneTieMigration.Offers(rows, [layout], Names));
        Assert.Equal(["a", "f"], offer.RowIdsToTie);
        Assert.Contains("Valued stays in the layout (it has values set by this layout).", offer.Notes);
        Assert.Contains("Hidden here stays in the layout (it is set to hide in Intro).", offer.Notes);
        Assert.Contains("Many stays in the layout (it shows more than one graphic).", offer.Notes);
        Assert.Contains("Web stays in the layout (it is a Web page or Caption row).", offer.Notes);
        var applied = GraphicsSceneTieMigration.Apply(rows, [layout], new HashSet<string> { "l" }, Names);
        Assert.Equal(["b", "c", "d", "e"], applied.Layouts.Single().RowIds);
        Assert.Equal(["panel", "intro"], applied.Rows.Single(r => r.Id == "f").SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.Equal(GraphicsSceneTies.Except, applied.Rows.Single(r => r.Id == "c").SceneTies!.Mode);
        Assert.Contains(applied.Log, l => l.StartsWith("Layout 'L': Valued stays in the layout", StringComparison.Ordinal));
    }

    [Fact] public void TwoLayoutsOnOneSceneUnion()
    {
        var rows = new[] { Row("a", GraphicsPlaylistRow.Title, "A"), Row("b", GraphicsPlaylistRow.Logo, "B") };
        ShotLayout[] layouts = [new() { Id = "one", Name = "One", SceneId = "intro", RowIds = ["a"] }, new() { Id = "two", Name = "Two", SceneId = "intro", RowIds = ["a", "b"] }];
        var result = GraphicsSceneTieMigration.Apply(rows, layouts, new HashSet<string> { "one", "two" }, Names);
        Assert.Single(result.Rows.Single(r => r.Id == "a").SceneTies!.Scenes);
        Assert.Single(result.Rows.Single(r => r.Id == "b").SceneTies!.Scenes);
        Assert.All(result.Layouts, l => Assert.Empty(l.RowIds));
        Assert.All(result.Rows, r => Assert.True(r.IsValid));
    }

    [Fact] public void ApplyIsIdempotent()
    {
        var (rows, layouts) = AfterTileNames();
        var accepted = new HashSet<string> { "open", "panel" };
        var once = GraphicsSceneTieMigration.Apply(rows, layouts, accepted, Names);
        var twice = GraphicsSceneTieMigration.Apply(once.Rows, once.Layouts, accepted, Names);
        Assert.Equal(once.Rows, twice.Rows); Assert.Equal(once.Layouts, twice.Layouts);
        Assert.DoesNotContain(GraphicsSceneTieMigration.Offers(once.Rows, once.Layouts, Names), o => o.LayoutId == "open");
    }

    [Fact] public void ARowAlreadyTiedToTheLayoutsSceneIsNotOfferedAgain()
    {
        var rows = new[] { Row("a", GraphicsPlaylistRow.Title, "A", Only("intro")) };
        var layout = new ShotLayout { Id = "l", Name = "L", SceneId = "intro", RowIds = ["a"] };
        Assert.Empty(GraphicsSceneTieMigration.Offers(rows, [layout], Names));
    }

    [Fact] public void APlayOutOthersLayoutIsListedButNeverOffered()
    {
        // Final review I4: its own Take suppresses every tie entry, so a row moved to a tie would vanish from that very Take.
        var rows = Rows();
        var layouts = new List<ShotLayout> {
            new() { Id = "open", Name = "Interview open", SceneId = "interview", RowIds = ["title"], PlayOutOthers = true },
            new() { Id = "plain", Name = "Plain", SceneId = "intro", RowIds = ["logo"] } };
        var offers = GraphicsSceneTieMigration.Offers(rows, layouts, Names);
        Assert.DoesNotContain(offers, o => o.LayoutId == "open");
        Assert.Single(offers, o => o.LayoutId == "plain");
        var skipped = Assert.Single(GraphicsSceneTieMigration.NotOffered(rows, layouts));
        Assert.Equal("open", skipped.LayoutId);
        Assert.Equal("not offered: this layout plays out other graphics", skipped.Note);
        // Even if asked, Apply leaves it and its rows untouched.
        var result = GraphicsSceneTieMigration.Apply(rows, layouts, new HashSet<string> { "open" }, Names);
        Assert.Equal(["title"], result.Layouts.Single(l => l.Id == "open").RowIds);
        Assert.Null(result.Rows.Single(r => r.Id == "title").SceneTies);
        Assert.Empty(result.Log);
        // A PlayOutOthers layout with nothing convertible (no scene) is not listed.
        Assert.Empty(GraphicsSceneTieMigration.NotOffered(rows, [new ShotLayout { Id = "clean", Name = "Clean", SceneId = "", PlayOutOthers = true }]));
    }
}
