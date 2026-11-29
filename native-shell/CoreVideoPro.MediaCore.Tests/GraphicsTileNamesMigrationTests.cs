using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P2 Task 8: multi-guest shot layouts move to the Tile names row once, and every change is logged.</summary>
public sealed class GraphicsTileNamesMigrationTests
{
    private static readonly Func<string, int> Routes = scene => scene switch { "interview" => 2, "panel" => 4, "intro" => 1, _ => 0 };
    private static GraphicsPlaylistRow Row(string id, string kind, string name, string template = "compact-solid") =>
        new() { Id = id, Kind = kind, Name = name, TemplateId = template, TemplateVersion = 1 };
    private static IReadOnlyList<GraphicsPlaylistRow> Rows() => [
        Row("guest", GraphicsPlaylistRow.Guest, "Guest name"), Row("title", GraphicsPlaylistRow.Title, "Show title", "centered-title"),
        Row("logo", GraphicsPlaylistRow.Logo, "Logo", "corner-logo")];

    [Fact] public void TwoUpAndPanelMoveToTileNamesAndOpenDoesNot()
    {
        var (rows, layouts, log) = GraphicsTileNamesMigration.Migrate(Rows(), GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        Assert.Equal(["tile-names"], layouts.Single(l => l.Id == "two-up").RowIds);
        Assert.Equal(["tile-names", "logo"], layouts.Single(l => l.Id == "panel").RowIds);
        Assert.Equal(["title", "logo"], layouts.Single(l => l.Id == "open").RowIds);
        var tile = Assert.Single(rows, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal("tile-names", tile.Id); Assert.Equal("Tile names", tile.Name); Assert.True(tile.IsValid);
        Assert.Equal("compact-solid", tile.TemplateId); Assert.Equal(1, tile.TemplateVersion);
        Assert.Contains(rows, r => r.Id == "guest");
        Assert.Equal(2, log.Count(l => l.Contains("replaced by Tile names")));
        Assert.Contains("Layout 'Two-up': Guest name replaced by Tile names.", log);
    }

    [Fact] public void MigrationIsIdempotent()
    {
        var first = GraphicsTileNamesMigration.Migrate(Rows(), GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        var second = GraphicsTileNamesMigration.Migrate(first.Rows, first.Layouts, Routes);
        Assert.Empty(second.Log);
        Assert.Equal(first.Rows.Select(r => r.Id), second.Rows.Select(r => r.Id)); Assert.Equal(first.Layouts.Select(l => string.Join(",", l.RowIds)), second.Layouts.Select(l => string.Join(",", l.RowIds)));
    }

    [Fact] public void IdCollisionGetsASuffix()
    {
        var rows = Rows().Append(Row("tile-names", GraphicsPlaylistRow.Title, "Taken", "centered-title")).ToArray();
        var (migrated, _, _) = GraphicsTileNamesMigration.Migrate(rows, GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        Assert.Equal("tile-names-2", migrated.Single(r => r.Kind == GraphicsPlaylistRow.TileNames).Id);
    }

    [Fact] public void OneUpLayoutWithAGuestIsKept()
    {
        var layouts = new[] { new ShotLayout { Id = "solo", Name = "Solo", SceneId = "intro", RowIds = ["guest"] } };
        var (rows, migrated, log) = GraphicsTileNamesMigration.Migrate(Rows(), layouts, Routes);
        Assert.Equal(["guest"], migrated[0].RowIds); Assert.Equal(Rows().Count, rows.Count); Assert.Empty(log);
    }

    [Fact] public void PerLayoutSettingsForTheReplacedGuestAreDroppedAndLogged()
    {
        var layouts = new[] { new ShotLayout { Id = "two-up", Name = "Two-up", SceneId = "interview", RowIds = ["guest", "logo"],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["guest"] = new() } } };
        var (_, migrated, log) = GraphicsTileNamesMigration.Migrate(Rows(), layouts, Routes);
        Assert.Empty(migrated[0].RowSettings); Assert.True(migrated[0].IsValid);
        Assert.Contains("Layout 'Two-up': per-layout settings for Guest name dropped.", log);
    }
}
