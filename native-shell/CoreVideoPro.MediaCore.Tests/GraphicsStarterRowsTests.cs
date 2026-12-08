using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>W6 D1: a new show whose only row is the Tile names row that "Name people on screen" adds still gets the starter card and the
/// starter rows (graphics.playlist.default, + Add, the empty-state card all ask <see cref="GraphicsWorkspaceLibrary.HasOperatorRows"/>).</summary>
public sealed class GraphicsStarterRowsTests
{
    private static readonly GraphicsPlaylistRow TileNames = new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names",
        SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [] } };
    private static GraphicsPlaylistRow Row(string id, string kind, string hotkey) => new() { Id = id, Kind = kind, Name = id, Hotkey = hotkey };
    private static readonly GraphicsPlaylistRow[] Starter = [Row("guest", GraphicsPlaylistRow.Guest, "F1"), Row("title", GraphicsPlaylistRow.Title, "F2"), Row("logo", GraphicsPlaylistRow.Logo, "F3")];

    [Fact]
    public void TheAutomaticTileNamesRowIsNotAnOperatorRow()
    {
        Assert.False(GraphicsWorkspaceLibrary.HasOperatorRows([]));
        Assert.False(GraphicsWorkspaceLibrary.HasOperatorRows([TileNames]));
        Assert.True(GraphicsWorkspaceLibrary.HasOperatorRows([TileNames, Row("title", GraphicsPlaylistRow.Title, "F2")]));
        Assert.True(GraphicsWorkspaceLibrary.HasOperatorRows([Row("caption", GraphicsPlaylistRow.Caption, "")]));
    }

    [Fact]
    public void StarterRowsAreAddedBesideTheTileNamesRowWhichIsKeptAsItIs()
    {
        var rows = GraphicsWorkspaceLibrary.WithStarterRows(Starter, [TileNames]);
        Assert.Equal(["guest", "title", "logo", "tile-names"], rows.Select(r => r.Id));
        Assert.Same(TileNames, rows[^1]);
        Assert.Equal(["F1", "F2", "F3", ""], rows.Select(r => r.Hotkey));
    }

    [Fact]
    public void AnExistingRowKeepsItsIdAndFKey()
    {
        var keyed = TileNames with { Hotkey = "F2" };
        var rows = GraphicsWorkspaceLibrary.WithStarterRows([.. Starter, Row("tile-names", GraphicsPlaylistRow.Title, "F9")], [keyed]);
        Assert.Equal(["guest", "title", "logo", "tile-names"], rows.Select(r => r.Id));
        Assert.Equal("", rows.Single(r => r.Id == "title").Hotkey);   // F2 stays with the existing row
        Assert.Equal(GraphicsPlaylistRow.TileNames, rows.Single(r => r.Id == "tile-names").Kind);
    }

    [Fact]
    public void OperatorRowsStillRefuseTheStarter() =>
        Assert.Throws<InvalidOperationException>(() => GraphicsWorkspaceLibrary.WithStarterRows(Starter, [TileNames, Row("title", GraphicsPlaylistRow.Title, "F2")]));
}
