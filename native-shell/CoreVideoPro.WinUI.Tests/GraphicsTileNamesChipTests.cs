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
        Assert.Equal("Names · 4", GraphicsTileNamesChip.Text(4, armed: false));
        Assert.Equal("Names · 12", GraphicsTileNamesChip.Text(12, armed: false));
        Assert.Equal("Names · 1", GraphicsTileNamesChip.Text(1, armed: false));
    }

    [Fact]
    public void ArmedReadsArmed()
    {
        Assert.Equal("Tile names · armed", GraphicsTileNamesChip.Text(0, armed: true));
        Assert.Equal("Tile names · armed", GraphicsTileNamesChip.Text(5, armed: true));
    }

    [Fact]
    public void ArmedGroupCountsOnlyUndersizedTilesInItsOwnRow()
    {
        var plates = Enumerable.Range(1, 8).Select(i => Plate("tile-names", i.ToString()) with { TileState = "too-small" }).ToList();
        plates.Add(Plate("tile-names", "offscreen") with { TileState = "not-in-scene" });
        plates.Add(Plate("tile-names-2", "other") with { TileState = "lower-third" });
        var chips = GraphicsTileNamesChip.Group(plates, RowOf, armed: true);
        Assert.Equal(["8 tiles too small", GraphicsOperateWords.TileNamesArmed], chips.Select(c => c.Label));
    }

    [Fact]
    public void GroupCollapsesOneRowsPlates()
    {
        var items = new[] { Other("lt"), Plate("tile-names", "ada"), Plate("tile-names", "bo"), Plate("tile-names", "cy"), Plate("tile-names", "di") };
        var grouped = GraphicsTileNamesChip.Group(items, RowOf);
        Assert.Equal(2, grouped.Count);
        Assert.Equal("lt", grouped[0].RowId);                                       // another row is untouched
        Assert.Equal(items[1].InstanceId, grouped[1].InstanceId);                   // the first plate stands for the group
        Assert.Equal("Names · 4", grouped[1].Label);                   // carrying the count
        Assert.Equal(items[0], grouped[0]);
    }

    [Fact]
    public void GroupKeepsEachTileNamesRowSeparateAndPassesOtherItemsThrough()
    {
        var items = new[] { Plate("tile-names", "ada"), Plate("tile-names-2", "bo"), Plate("tile-names", "cy"), Other("unknown-row") };
        var grouped = GraphicsTileNamesChip.Group(items, RowOf);
        Assert.Equal(["tile-names", "tile-names-2", "unknown-row"], grouped.Select(i => i.RowId));
        Assert.Equal(["Names · 2", "Names · 1", "unknown-row"], grouped.Select(i => i.Label));
        Assert.Empty(GraphicsTileNamesChip.Group([], RowOf));
    }

    [Fact]
    public void ARowOfOnePlateKeepsItsOneChipWithTheCount()
    {
        var grouped = GraphicsTileNamesChip.Group([Plate("tile-names", "ada")], RowOf);
        Assert.Equal("Names · 1", Assert.Single(grouped).Label);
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
