using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The one-time startup repair for shows the 1.3.0 test build broke (owner bug 2026-11-30). Two shapes are repaired, in this order:
/// (1) a row whose id is <c>tile-names*</c>, on a tile name template, whose kind is not Tile names (the builder saved the Tile names row as a
/// Title) gets its kind back; any other row on a tile name style is the operator's choice and is left alone,
/// keeping its id, name, hotkey and style; (2) when the show then has no Tile names row but a shot layout names a missing <c>tile-names*</c>
/// id, a proper Tile names row is recreated under that id on the pack's tile name template. Never touches Program: nothing is shown, a row that
/// is on air or cued is left for the next launch (<c>Deferred</c>), and the caller backs the document up first and saves rows and the flag in one
/// write. Every change is logged. Pure except <see cref="ApplyAsync"/>.</summary>
public static class GraphicsTileNamesRepair
{
    /// <summary>The backup tag: <c>&lt;document&gt;.tile-names-repair-&lt;yyyyMMddHHmmss&gt;.bak</c>. Not a prefix extension of <c>pre-tile-names</c> or
    /// <c>pre-name-each-tile</c>: <see cref="GraphicsDocumentStore.BackupOnceAsync"/> matches by glob.</summary>
    public const string BackupTag = "tile-names-repair";

    public sealed record Result(IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> Log, bool Deferred);

    /// <summary>Review I1: the repair starts only once the P2 Tile names migration and the P4 Name each tile migration have FINISHED (both
    /// save the playlist; two saves at once fail with "A graphics save is in progress", and a stale read would overwrite the other's rows), and
    /// once the template catalog is known. <paramref name="p4Finished"/> is true when the P4 migration's task has completed, or it never
    /// started because its flag was already set. True = wait (the caller tries again on the next snapshot).</summary>
    public static bool Waits(bool p2Running, bool p2Attempted, bool p2Flag, bool p4Flag, bool p4Finished, int playlistCount, int layoutCount, bool catalogKnown, bool libraryBusy) =>
        libraryBusy || !catalogKnown || p2Running ||
        TileNamesSceneMigrationWaits(p2Attempted, p2Flag, playlistCount, layoutCount) ||
        !(p4Flag || p4Finished);

    // The P2 wait of TileNamesSceneMigration.WaitsForTileNamesMigration (WinUI), restated: P2 is about to run on a show with rows and layouts.
    private static bool TileNamesSceneMigrationWaits(bool p2Attempted, bool p2Flag, int playlistCount, int layoutCount) =>
        !p2Flag && !p2Attempted && playlistCount > 0 && layoutCount > 0;

    public static Result Repair(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, IReadOnlyList<NativeGraphicsTemplate> catalog,
        Func<(string TemplateId, int TemplateVersion)> defaultTemplate, Func<string, bool> rowOnAir)
    {
        var log = new List<string>(); var deferred = false;
        var current = rows.ToList();
        if (current.All(r => r.Kind != GraphicsPlaylistRow.TileNames))
        {
            // Only a row whose id is tile-names* (what the bug always left behind): an operator may put a Title or Guest row on a tile name
            // style on purpose, and such a row is never touched (review I2).
            var flipped = current.Where(r => r.Kind != GraphicsPlaylistRow.TileNames && GraphicsLayoutReferences.IsTileNamesId(r.Id) &&
                GraphicsTileNamesEdits.IsTileNameTemplate(r.TemplateId, catalog)).ToArray();
            foreach (var row in flipped)
            {
                if (current.Any(r => r.Kind == GraphicsPlaylistRow.TileNames)) { log.Add($"Row '{row.Name}' ({row.Id}) uses a tile name style but the show already has a Tile names row; left as a {GraphicsTileNamesEdits.KindLabel(row.Kind)}."); continue; }
                if (row.Feed is not null || row.DataBinding is not null || row.Image is not null) { log.Add($"Row '{row.Name}' ({row.Id}) uses a tile name style but carries a feed, data or an image; left as a {GraphicsTileNamesEdits.KindLabel(row.Kind)}."); continue; }
                if (rowOnAir(row.Id)) { deferred = true; log.Add($"Row '{row.Name}' ({row.Id}) is on air or cued; its Tile names repair waits for the next launch."); continue; }
                var restored = row with {
                    Kind = GraphicsPlaylistRow.TileNames, FollowSources = false, Variants = [], Stack = false, HiddenSourceIds = null,
                    Slot = row.Slot == GraphicsSlots.TileNames ? row.Slot : null, PlayOutAfterMs = 0, ShowClock = false,
                    SourceMappings = new Dictionary<string, string>(StringComparer.Ordinal), Placement = null, Clock = null,
                    Fields = new Dictionary<string, System.Text.Json.JsonElement>(StringComparer.Ordinal),
                };
                // Ties the row cannot keep as Tile names are dropped and said; it entered on no cut while it was a Title anyway.
                if (restored.SceneTies is { } ties && GraphicsSceneTieRules.Refusal(restored, ties.Mode) is not null) { restored = restored with { SceneTies = null }; log.Add($"Row '{row.Name}' ({row.Id}): its scene ties do not fit Tile names and were cleared."); }
                if (!restored.IsValid) { log.Add($"Row '{row.Name}' ({row.Id}) uses a tile name style but could not become Tile names; left as it is."); continue; }
                current[current.FindIndex(r => r.Id == row.Id)] = restored;
                log.Add($"Row '{row.Name}' ({row.Id}) uses the tile name style {row.TemplateId} but was saved as a {GraphicsTileNamesEdits.KindLabel(row.Kind)}; restored to Tile names.");
            }
        }
        if (GraphicsLayoutReferences.RecreateCandidate(current, layouts) is { } id)
        {
            var (templateId, version) = defaultTemplate();
            current.Add(GraphicsLayoutReferences.TileNamesRow(id, templateId, version));
            var users = layouts.Where(l => l.RowIds.Contains(id, StringComparer.Ordinal)).Select(l => l.Name);
            log.Add($"Shot layout {string.Join(", ", users)} named Tile names ({id}) but the show had no Tile names row; recreated it on {(templateId.Length == 0 ? "the show's look" : templateId)} (nothing was shown).");
        }
        return new(log.Count == 0 || current.SequenceEqual(rows) ? rows : current, log, deferred);
    }

    // ---- Tile names placement (review fix round 1 of the Tile names look editor) ------------------------------------------------
    /// <summary>The backup tag of the placement step: <c>&lt;document&gt;.tile-names-placement-&lt;yyyyMMddHHmmss&gt;.bak</c>.</summary>
    public const string PlacementBackupTag = "tile-names-placement";

    /// <summary>A Tile names row whose stored placement is not a plate placement (a frame position from an earlier test build's safe-area snap,
    /// read by the core as insets inside the tile) is rewritten as the plate placement the editor shows and the core already receives
    /// (<see cref="GraphicsTileNamesLook.Normalize"/>; the template default stores as no override). Any other row is untouched. A row on air or
    /// cued is left for the next launch (<c>Deferred</c>): Program never changes here. Pure.</summary>
    public static Result NormalizePlacement(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog, Func<string, bool> rowOnAir)
    {
        var log = new List<string>(); var deferred = false; var current = rows.ToList();
        for (var i = 0; i < current.Count; i++)
        {
            var row = current[i];
            if (row.Kind != GraphicsPlaylistRow.TileNames || row.Placement is not { } stored) continue;
            var template = catalog.FirstOrDefault(t => t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion) ?? catalog.FirstOrDefault(t => t.TemplateId == row.TemplateId);
            var plate = GraphicsTileNamesLook.Normalize(stored);
            if (GraphicsBuilder.PlacementEquals(stored, plate)) continue;
            if (rowOnAir(row.Id)) { deferred = true; log.Add($"Row '{row.Name}' ({row.Id}) is on air or cued; its plate placement is rewritten at the next launch (its next Show already uses the plate placement)."); continue; }
            var standard = GraphicsTileNamesLook.Normalize(template?.DefaultPlacement);
            current[i] = row with { Placement = GraphicsBuilder.PlacementEquals(plate, standard) ? null : plate };
            var where = GraphicsTileNamesLook.PositionChoices.First(c => c.Id == plate.Anchor).Label;
            var size = GraphicsTileNamesLook.SizeChoices.First(c => c.Id == GraphicsTileNamesLook.SizeOf(plate)).Label;
            log.Add(string.Create(System.Globalization.CultureInfo.InvariantCulture,
                $"Row '{row.Name}' ({row.Id}) stored a frame placement ({stored.Anchor} x {stored.X:0.#} y {stored.Y:0.#} scale {stored.Scale:0.##}), which put its plates {Math.Max(Math.Abs(stored.X), Math.Abs(stored.Y)):0.#} px in from the tile edge; now {where}, size {size}, {GraphicsTileNamesLook.Inset:0} px in, as the editor shows."));
        }
        return new(log.Count == 0 || deferred && current.SequenceEqual(rows) ? rows : current, log, deferred);
    }

    /// <summary>Runs <see cref="NormalizePlacement"/> once per show: backs the document up once (a failed backup stops it, the show unchanged),
    /// recomputes from the live document, then saves rows and <see cref="GraphicsShowDocument.TileNamesPlacementNormalized"/> in ONE write. A row
    /// on air leaves everything unwritten and the flag false (the next launch tries again). True when the show is done (now or before).</summary>
    public static async Task<bool> ApplyPlacementAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<NativeGraphicsTemplate> catalog, Func<string, bool> rowOnAir,
        Action<string> log, DateTime localNow)
    {
        if (library.Document.TileNamesPlacementNormalized) return true;
        var first = NormalizePlacement(library.Document.Playlist, catalog, rowOnAir);
        if (first.Deferred) { foreach (var line in first.Log) log(line); return false; }
        if (!ReferenceEquals(first.Rows, library.Document.Playlist))
        {
            try { var (backup, created) = await library.BackupOnceAsync(PlacementBackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the backup could not be written (" + ex.Message + "). The show is unchanged.");
                return false;
            }
        }
        var result = NormalizePlacement(library.Document.Playlist, catalog, rowOnAir);
        if (result.Deferred) { foreach (var line in result.Log) log(line); return false; }
        if (!await library.SavePlaylistAsync(result.Rows, tileNamesPlacementNormalized: true)) { log("not saved: " + library.Status); return false; }
        foreach (var line in result.Log) log(line);
        return true;
    }

    /// <summary>Runs the repair on the loaded show: backs the document up once (a backup that cannot be written stops it, the show is unchanged),
    /// recomputes from the live document after the backup, then saves rows and <see cref="GraphicsShowDocument.TileNamesRepaired"/> in ONE write.
    /// A deferred row leaves the flag false so the next launch tries again. Returns the operator notice ("" when nothing changed).</summary>
    public static async Task<string> ApplyAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<NativeGraphicsTemplate> catalog,
        Func<(string TemplateId, int TemplateVersion)> defaultTemplate, Func<string, bool> rowOnAir, Action<string> log, DateTime localNow)
    {
        var first = Repair(library.Document.Playlist, library.Document.ShotLayouts, catalog, defaultTemplate, rowOnAir);
        string? backup = null;
        if (!ReferenceEquals(first.Rows, library.Document.Playlist))
        {
            try { (backup, var created) = await library.BackupOnceAsync(BackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the pre-repair backup could not be written (" + ex.Message + "). The show is unchanged.");
                return "";
            }
        }
        var result = Repair(library.Document.Playlist, library.Document.ShotLayouts, catalog, defaultTemplate, rowOnAir);
        if (ReferenceEquals(result.Rows, library.Document.Playlist) && (result.Deferred || library.Document.TileNamesRepaired))
        {
            foreach (var line in result.Log) log(line);
            return "";
        }
        if (!await library.SavePlaylistAsync(result.Rows, tileNamesRepaired: !result.Deferred))
        {
            log("not saved: " + library.Status);
            return "";
        }
        foreach (var line in result.Log) log(line);
        if (ReferenceEquals(result.Rows, first.Rows) && result.Log.Count == 0) return "";
        var changed = result.Log.Where(l => l.Contains("restored to Tile names", StringComparison.Ordinal) || l.Contains("recreated it", StringComparison.Ordinal)).ToArray();
        if (changed.Length == 0) return "";
        var notice = "Tile names repaired: " + string.Join(" ", changed);
        return backup is null ? notice : $"{notice} The show as it was is saved as {Path.GetFileName(backup)}.";
    }
}
