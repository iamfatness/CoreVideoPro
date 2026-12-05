using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>P4 Task 9: the plates of one Tile names row render as ONE ON AIR chip, "Tile names · 4 people" (red), expandable to the
/// per-person list, with Hide acting on the group. An armed group (up, nothing drawn) reads "Tile names · armed" with
/// the red outline only: armed is never on air (ruling 5). Pure helpers; <see cref="GraphicsOnAirStripControl"/> draws the chip.</summary>
internal static class GraphicsTileNamesChip
{
    /// <summary>The chip's words: "Tile names · {drawn} people", or the armed words.</summary>
    public static string Text(int drawn, bool armed) => armed ? GraphicsOperateWords.TileNamesArmed : GraphicsOperateWords.TileNamesPeople(drawn);

    /// <summary>A grouped chip's key is its row, never a plate or a count, so a person joining or leaving rewrites the chip's text in place
    /// instead of rebuilding it under keyboard focus.</summary>
    public static string ChipKey(GraphicsStripItem item) => "tilenames:" + item.RowId;

    /// <summary>Collapses each Tile names row's plates into its first item, whose label carries the count ("Tile names · N people").
    /// Order follows the first plate of each row; every other item passes through untouched. <paramref name="rowOf"/> finds a playlist row by
    /// id (null for an unknown row, which is left alone).</summary>
    public static IReadOnlyList<GraphicsStripItem> Group(IReadOnlyList<GraphicsStripItem> items, Func<string, GraphicsPlaylistRow?> rowOf, bool armed = false)
    {
        var small = new Dictionary<string, int>(StringComparer.Ordinal);
        var counts = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var item in items)
        {
            if (!IsPlate(item, rowOf)) continue;
            counts[item.RowId] = counts.GetValueOrDefault(item.RowId) + 1;
            if (armed && item.TileState == "too-small") small[item.RowId] = small.GetValueOrDefault(item.RowId) + 1;
        }
        var result = new List<GraphicsStripItem>(items.Count); var placed = new HashSet<string>(StringComparer.Ordinal);
        foreach (var item in items)
        {
            if (!IsPlate(item, rowOf)) { result.Add(item); continue; }
            if (placed.Add(item.RowId)) result.Add(item with { Label = small.TryGetValue(item.RowId, out var n) ? GraphicsOperateWords.SmallTiles(n) : Text(counts[item.RowId], armed) });
        }
        return result;
    }

    /// <summary>True for a plate of a Tile names row (a strip item bound to a person).</summary>
    public static bool IsPlate(GraphicsStripItem item, Func<string, GraphicsPlaylistRow?> rowOf) =>
        item.RowId.Length > 0 && item.SourceId.Length > 0 && rowOf(item.RowId) is { Kind: GraphicsPlaylistRow.TileNames };
}
