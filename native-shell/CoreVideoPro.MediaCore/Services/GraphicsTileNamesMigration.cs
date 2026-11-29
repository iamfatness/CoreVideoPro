using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P2 Task 8 (owner ruling): the Lower third slot is strictly one at a time, so a shot layout that
/// used to stage a Guest row for several routed guests now stages the Tile names row instead. Pure: the caller saves the
/// result (with its flag) and logs every line. A layout qualifies when it holds a Guest row and its scene routes two or more
/// people; the Guest row itself stays in the playlist.</summary>
public static class GraphicsTileNamesMigration
{
    /// <summary>The backup tag: <c>&lt;document&gt;.pre-tile-names-&lt;yyyyMMddHHmmss&gt;.bak</c>.</summary>
    public const string BackupTag = "pre-tile-names";

    /// <summary>Runs the migration on the loaded show and saves it with its flag. When it changes anything, the document as it was is
    /// first copied once to <see cref="BackupTag"/> beside it (final review I3: a <c>tileNames</c> row cannot be read by v1.2.0 or any
    /// pre-P2 build, so rolling back needs that copy); a backup that cannot be written stops the migration (nothing is saved, the show
    /// is unchanged). Returns the operator notice ("" when nothing changed or nothing was saved); every line goes to <paramref name="log"/>.</summary>
    public static async Task<string> ApplyAsync(GraphicsWorkspaceLibrary library, Func<string, int> personRoutesInScene, Action<string> log, DateTime localNow)
    {
        var document = library.Document;
        var (rows, layouts, lines) = Migrate(document.Playlist, document.ShotLayouts, personRoutesInScene);
        string? backup = null;
        if (lines.Count > 0)
        {
            try { (backup, var created) = await library.BackupOnceAsync(BackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the pre-migration backup could not be written (" + ex.Message + "). The show is unchanged.");
                return "";
            }
        }
        if (!await library.SavePlaylistAsync(rows, layouts, tileNamesMigrated: true))
        {
            log("not saved: " + library.Status);
            return "";
        }
        foreach (var line in lines) log(line);
        if (lines.Count == 0) return "";
        var changed = layouts.Where((layout, index) => !ReferenceEquals(layout, document.ShotLayouts[index])).Select(layout => layout.Name).ToArray();
        var notice = $"Tile names: changed layouts {string.Join(", ", changed)}.";
        return backup is null ? notice : $"{notice} The previous show is saved as {Path.GetFileName(backup)}; CoreVideo Pro v1.2.0 and older need it to open this show.";
    }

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
