using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P4 Task 10 (ruling 10): "Name each tile" becomes an "Only in" tie of the Tile names row, once; scene.tiles.names.set
/// toggles the same tie. Pure helpers: the caller saves and logs.</summary>
public sealed class TileNamesSceneMigrationTests
{
    private static string Style() => "minimal-line-tile-name";
    private static GraphicsPlaylistRow Row(string id, string kind, GraphicsSceneTies? ties = null, string templateId = "") =>
        new() { Id = id, Kind = kind, Name = id, TemplateId = templateId, SceneTies = ties };
    private static GraphicsSceneTies Ties(string mode, params string[] ids) => new() { Mode = mode, Scenes = ids.Select(id => new GraphicsSceneTie(id, id.ToUpperInvariant())).ToArray() };
    private static (string, string, bool)[] Scenes(params (string, string, bool)[] s) => s;
    private static NativeGraphicsTemplate T(string id, string pack) => new() { TemplateId = id, TemplateVersion = 1, Pack = new() { Id = pack } };

    [Fact]
    public void TwoNamedScenesBecomeOnlyTiesOnANewRow()
    {
        var (rows, migrated, log) = TileNamesSceneMigration.Migrate([Row("lt", GraphicsPlaylistRow.Title)],
            Scenes(("s1", "Gallery", true), ("s2", "Plain", false), ("s3", "Panel", true)), Style);
        var tile = Assert.Single(rows, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal(("tile-names", "Tile names", "minimal-line-tile-name", 1), (tile.Id, tile.Name, tile.TemplateId, tile.TemplateVersion));
        Assert.Equal(GraphicsSceneTies.Only, tile.SceneTies!.Mode);
        Assert.Equal(["s1", "s3"], tile.SceneTies.Scenes.Select(s => s.SceneId));
        Assert.Equal(["Gallery", "Panel"], tile.SceneTies.Scenes.Select(s => s.SceneName));
        Assert.Equal(["s1", "s3"], migrated);
        Assert.Equal(["Scene 'Gallery': Name each tile became a Tile names tie.", "Scene 'Panel': Name each tile became a Tile names tie."], log);
        Assert.True(tile.IsValid);
    }

    [Fact]
    public void NewRowIdGetsASuffixOnAClash()
    {
        var (rows, _, _) = TileNamesSceneMigration.Migrate([Row("tile-names", GraphicsPlaylistRow.Title)], Scenes(("s1", "G", true)), Style);
        Assert.Contains(rows, r => r.Id == "tile-names-2" && r.Kind == GraphicsPlaylistRow.TileNames);
    }

    [Fact]
    public void ExistingOnlyRowGainsTheScene()
    {
        var existing = Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "s1"));
        var (rows, migrated, log) = TileNamesSceneMigration.Migrate([existing], Scenes(("s1", "One", true), ("s2", "Two", true)), Style);
        Assert.Equal(["s1", "s2"], rows.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.Equal(["s1", "s2"], migrated);   // s1 was already tied; it is still reported as migrated (the option is turned off)
        Assert.Equal(2, log.Count);
    }

    [Fact]
    public void ExceptRowIsLoggedAndSkipped()
    {
        var except = Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "s9"));
        var (rows, migrated, log) = TileNamesSceneMigration.Migrate([except], Scenes(("s1", "Gallery", true)), Style);
        Assert.Same(except, rows.Single());
        Assert.Empty(migrated);
        Assert.Equal(["Scene 'Gallery': Name each tile could not become a tie because Tile names uses All except; set it in Manage."], log);
    }

    [Fact]
    public void NothingToMigrateChangesNothing()
    {
        var input = new[] { Row("lt", GraphicsPlaylistRow.Title) };
        var (rows, migrated, log) = TileNamesSceneMigration.Migrate(input, Scenes(("s1", "A", false)), Style);
        Assert.Same(input, rows); Assert.Empty(migrated); Assert.Empty(log);
    }

    [Fact]
    public void PackMostUsedIsTheDefaultStyle()
    {
        var catalog = new[] { T("a-title", "a"), T("a-tile-name", "a"), T("b-title", "b"), T("b-name", "b"), T("b-tile-name", "b"), T("c-x", "c") };
        var rows = new[] { Row("1", GraphicsPlaylistRow.Title, templateId: "b-title"), Row("2", GraphicsPlaylistRow.Title, templateId: "a-title"),
            Row("3", GraphicsPlaylistRow.Title, templateId: "b-name"), Row("4", GraphicsPlaylistRow.Title, templateId: "unknown") };
        Assert.Equal("b-tile-name", TileNamesSceneMigration.DefaultTileNameTemplate(rows, catalog));
        Assert.Equal("minimal-line-tile-name", TileNamesSceneMigration.DefaultTileNameTemplate([], catalog));
        Assert.Equal("minimal-line-tile-name", TileNamesSceneMigration.DefaultTileNameTemplate(rows, []));
    }

    [Fact]
    public void APackWithoutATileNameTemplateIsNeverTheDefaultStyle()
    {
        // Final review M6 (T10 M1): a user-installed pack with no <pack>-tile-name would make the migrated row's Show refused at Ensure.
        var catalog = new[] { T("mine-title", "mine"), T("mine-name", "mine"), T("a-title", "a"), T("a-tile-name", "a") };
        var mostlyMine = new[] { Row("1", GraphicsPlaylistRow.Title, templateId: "mine-title"), Row("2", GraphicsPlaylistRow.Title, templateId: "mine-name"),
            Row("3", GraphicsPlaylistRow.Title, templateId: "a-title") };
        Assert.Equal("a-tile-name", TileNamesSceneMigration.DefaultTileNameTemplate(mostlyMine, catalog));
        Assert.Equal("minimal-line-tile-name", TileNamesSceneMigration.DefaultTileNameTemplate(mostlyMine[..2], catalog));
    }

    [Fact]
    public void ToggleTieOnAddsTheSceneAndOffRemovesIt()
    {
        var start = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "s1")) };
        var on = TileNamesSceneMigration.ToggleTie(start, "s2", "Two", true, Style);
        Assert.Equal(["s1", "s2"], on.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.True(TileNamesSceneMigration.Tied(on, "s2"));
        var off1 = TileNamesSceneMigration.ToggleTie(on, "s1", "One", false, Style);
        Assert.Equal(["s2"], off1.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        // The last Only scene removed leaves the row untied (manual Show only), never wider or All except (round 3).
        var off = TileNamesSceneMigration.ToggleTie(off1, "s2", "Two", false, Style);
        Assert.Null(off.Single().SceneTies);
        Assert.False(TileNamesSceneMigration.Tied(off, "s2"));
        // Turning on twice does not duplicate.
        Assert.Single(TileNamesSceneMigration.ToggleTie(on, "s2", "Two", true, Style).Single().SceneTies!.Scenes, s => s.SceneId == "s2");
    }

    [Fact]
    public void ToggleTieOnCreatesTheRowWhenMissing()
    {
        var rows = TileNamesSceneMigration.ToggleTie([Row("lt", GraphicsPlaylistRow.Title)], "s1", "Gallery", true, Style);
        var tile = Assert.Single(rows, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal(("tile-names", "minimal-line-tile-name"), (tile.Id, tile.TemplateId));
        // Solo names S12: names default on for every scene, so the new row is "All except" nothing.
        Assert.Equal(GraphicsSceneTies.Except, tile.SceneTies!.Mode);
        Assert.Empty(tile.SceneTies.Scenes);
        Assert.True(TileNamesSceneMigration.Tied(rows, "s1"));
        // Off with no row creates nothing.
        var none = new[] { Row("lt", GraphicsPlaylistRow.Title) };
        Assert.Same(none, TileNamesSceneMigration.ToggleTie(none, "s1", "Gallery", false, Style));
    }

    [Fact]
    public void ToggleTieOnAnExceptRowTakesTheSceneOutOfItsExceptions()
    {
        // Solo names S12 (supersedes P4's "on makes it Only this scene"): a Tile names "All except" row follows every scene but its exceptions.
        var except = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "s1", "s2")) };
        Assert.False(TileNamesSceneMigration.Tied(except, "s1"));
        Assert.True(TileNamesSceneMigration.Tied(except, "s3"));
        Assert.Same(except, TileNamesSceneMigration.ToggleTie(except, "s3", "Three", true, Style)); // already on
        var on = TileNamesSceneMigration.ToggleTie(except, "s1", "One", true, Style);
        Assert.Equal(GraphicsSceneTies.Except, on.Single().SceneTies!.Mode);
        Assert.Equal(["s2"], on.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.True(TileNamesSceneMigration.Tied(on, "s1"));
        var off = TileNamesSceneMigration.ToggleTie(except, "s3", "Three", false, Style);
        Assert.Equal(["s1", "s2", "s3"], off.Single().SceneTies!.Scenes.Select(s => s.SceneId));
    }

}
