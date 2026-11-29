using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P2 Task 8 (owner ruling): the Lower third slot is strictly one at a time, so a shot layout that
/// used to stage a Guest row for several routed guests now stages the Tile names row instead. Pure: the caller saves the
/// result (with its flag) and logs every line. A layout qualifies when it holds a Guest row and its scene routes two or more
/// people; the Guest row itself stays in the playlist.</summary>
public static class GraphicsTileNamesMigration
{
    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<ShotLayout> Layouts, IReadOnlyList<string> Log) Migrate(
        IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, Func<string, int> personRoutesInScene)
    {
        var guests = rows.Where(r => r.Kind == GraphicsPlaylistRow.Guest).ToDictionary(r => r.Id, StringComparer.Ordinal);
        bool Qualifies(ShotLayout l) => l.RowIds.Any(guests.ContainsKey) && personRoutesInScene(l.SceneId) >= 2;
        if (!layouts.Any(Qualifies)) return (rows, layouts, []);

        var log = new List<string>();
        var tile = rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        var outRows = rows;
        var outLayouts = new List<ShotLayout>(layouts.Count);
        foreach (var layout in layouts)
        {
            if (!Qualifies(layout)) { outLayouts.Add(layout); continue; }
            if (tile is null)
            {
                var first = guests[layout.RowIds.First(guests.ContainsKey)];
                var id = "tile-names";
                for (var n = 2; rows.Any(r => r.Id == id); n++) id = "tile-names-" + n;
                tile = new GraphicsPlaylistRow { Id = id, Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = first.TemplateId, TemplateVersion = first.TemplateVersion };
                outRows = [.. rows, tile];
            }
            var ids = new List<string>(layout.RowIds.Count);
            var settings = layout.RowSettings.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
            foreach (var rowId in layout.RowIds)
            {
                if (!guests.TryGetValue(rowId, out var guest)) { ids.Add(rowId); continue; }
                if (!ids.Contains(tile.Id)) ids.Add(tile.Id);
                log.Add($"Layout '{layout.Name}': {guest.Name} replaced by Tile names.");
                if (settings.Remove(rowId)) log.Add($"Layout '{layout.Name}': per-layout settings for {guest.Name} dropped.");
            }
            outLayouts.Add(layout with { RowIds = ids, RowSettings = settings });
        }
        return (outRows, outLayouts, log);
    }
}
