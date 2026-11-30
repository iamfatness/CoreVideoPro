using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P4 Task 9: the grouped ON AIR chip of a Tile names row, as pure helpers.</summary>
public sealed class GraphicsTileNamesChipTests
{
    private static GraphicsStripItem Plate(string rowId, string person) =>
        new(GraphicsPlayoutService.InstanceIdFor(rowId, "zoom:" + person), "Tile names · " + person, "playlist", rowId, "zoom:" + person, 3, "visible", false, false);
    private static GraphicsStripItem Other(string id) => new("playlist-" + id, id, "playlist", id, "", 2, "visible", false, false);
    private static readonly GraphicsPlaylistRow Tiles = new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" };
    private static GraphicsPlaylistRow? RowOf(string id) => id == "tile-names" || id == "tile-names-2" ? Tiles with { Id = id } : id == "lt" ? new() { Id = "lt", Kind = GraphicsPlaylistRow.Title, Name = "LT" } : null;

    [Fact]
    public void FourDrawnPlatesReadFourPeople()
    {
        Assert.Equal("Tile names · 4 people", GraphicsTileNamesChip.Text(4, armed: false));
        Assert.Equal("Tile names · 12 people", GraphicsTileNamesChip.Text(12, armed: false));
        Assert.Equal("Tile names · 1 person", GraphicsTileNamesChip.Text(1, armed: false));
    }

    [Fact]
    public void ArmedReadsArmed()
    {
        Assert.Equal("Tile names · armed (no multi-up scene)", GraphicsTileNamesChip.Text(0, armed: true));
        Assert.Equal("Tile names · armed (no multi-up scene)", GraphicsTileNamesChip.Text(5, armed: true));
    }

    [Fact]
    public void GroupCollapsesOneRowsPlates()
    {
        var items = new[] { Other("lt"), Plate("tile-names", "ada"), Plate("tile-names", "bo"), Plate("tile-names", "cy"), Plate("tile-names", "di") };
        var grouped = GraphicsTileNamesChip.Group(items, RowOf);
        Assert.Equal(2, grouped.Count);
        Assert.Equal("lt", grouped[0].RowId);                                       // another row is untouched
        Assert.Equal(items[1].InstanceId, grouped[1].InstanceId);                   // the first plate stands for the group
        Assert.Equal("Tile names · 4 people", grouped[1].Label);                   // carrying the count
        Assert.Equal(items[0], grouped[0]);
    }

    [Fact]
    public void GroupKeepsEachTileNamesRowSeparateAndPassesOtherItemsThrough()
    {
        var items = new[] { Plate("tile-names", "ada"), Plate("tile-names-2", "bo"), Plate("tile-names", "cy"), Other("unknown-row") };
        var grouped = GraphicsTileNamesChip.Group(items, RowOf);
        Assert.Equal(["tile-names", "tile-names-2", "unknown-row"], grouped.Select(i => i.RowId));
        Assert.Equal(["Tile names · 2 people", "Tile names · 1 person", "unknown-row"], grouped.Select(i => i.Label));
        Assert.Empty(GraphicsTileNamesChip.Group([], RowOf));
    }

    [Fact]
    public void ARowOfOnePlateKeepsItsOneChipWithTheCount()
    {
        var grouped = GraphicsTileNamesChip.Group([Plate("tile-names", "ada")], RowOf);
        Assert.Equal("Tile names · 1 person", Assert.Single(grouped).Label);
    }

    [Fact]
    public void RowKeyIsTheRowSoACountChangeUpdatesInPlace()
    {
        var two = GraphicsTileNamesChip.Group([Plate("tile-names", "ada"), Plate("tile-names", "bo")], RowOf)[0];
        var three = GraphicsTileNamesChip.Group([Plate("tile-names", "ada"), Plate("tile-names", "bo"), Plate("tile-names", "cy")], RowOf)[0];
        Assert.Equal(GraphicsTileNamesChip.ChipKey(two), GraphicsTileNamesChip.ChipKey(three));
        Assert.Equal("tilenames:tile-names", GraphicsTileNamesChip.ChipKey(three));
    }
}
