using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Shot layouts that name graphics the playlist no longer has (owner bug 2026-11-30: layout 'Panel' kept naming <c>tile-names</c>
/// after the row was gone, and nothing said so). Cue and Take refuse such a layout with the missing graphics named, Manage flags it, and a
/// missing Tile names row can be recreated under its id by an explicit operator action. A playlist save that drops a row takes it out of the
/// layouts in the same write (<see cref="WithoutRows"/>), and every removal is logged (<see cref="ChangeLog"/>). Pure.</summary>
public static class GraphicsLayoutReferences
{
    private static readonly Regex TileNamesId = new(@"^tile-names(-[0-9]+)?$", RegexOptions.CultureInvariant);

    /// <summary>The id the Tile names row gets from the P2 migration, the Sources switch and Add Tile names.</summary>
    public static bool IsTileNamesId(string id) => TileNamesId.IsMatch(id ?? "");

    /// <summary>The graphics <paramref name="layout"/> names that are not in <paramref name="rows"/>, in layout order.</summary>
    public static IReadOnlyList<string> Missing(ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        layout.RowIds.Where(id => rows.All(r => r.Id != id)).Distinct(StringComparer.Ordinal).ToArray();

    /// <summary>Every layout with at least one missing graphic, in layout order.</summary>
    public static IReadOnlyList<(ShotLayout Layout, IReadOnlyList<string> Missing)> Dangling(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts) =>
        layouts.Select(l => (Layout: l, Missing: Missing(l, rows))).Where(p => p.Missing.Count > 0).ToArray();

    /// <summary>How a missing graphic is named to the operator: "Tile names (tile-names)" for a Tile names id, else the id.</summary>
    public static string Describe(string id) => IsTileNamesId(id) ? $"Tile names ({id})" : id;

    /// <summary>The Cue / Take refusal for a layout with missing graphics (null when none is missing).</summary>
    public static string? CueRefusal(ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var missing = Missing(layout, rows);
        if (missing.Count == 0) return null;
        var recreate = missing.Any(IsTileNamesId) && rows.All(r => r.Kind != GraphicsPlaylistRow.TileNames) ? ", or use Recreate Tile names in Graphics → Manage" : "";
        return $"{layout.Name}: {(missing.Count == 1 ? "this graphic is" : "these graphics are")} no longer in the playlist: {string.Join(", ", missing.Select(Describe))}. Edit the layout{recreate}.";
    }

    /// <summary>Manage's notice ("" when every layout is whole).</summary>
    public static string ManageNotice(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts)
    {
        var dangling = Dangling(rows, layouts);
        if (dangling.Count == 0) return "";
        var parts = dangling.Select(d => $"{d.Layout.Name} names {string.Join(", ", d.Missing.Select(Describe))}");
        var recreate = RecreateCandidate(rows, layouts) is not null ? " Recreate Tile names adds a new Tile names row for it (nothing is shown)." : "";
        return $"Shot layouts name graphics that are no longer in the playlist: {string.Join("; ", parts)}. Cue and Take refuse those layouts until you edit them.{recreate}";
    }

    /// <summary>The layout-save refusal (<see cref="GraphicsWorkspaceLibrary.SaveShotLayoutsAsync"/>, and the Mac shell's
    /// <c>GraphicsLayouts.saveRefusal</c>, same words: contracts/graphics-shell/layouts.vectors.json). Names every layout that holds a missing
    /// graphic and the way out. Null when every layout names only rows in the playlist.</summary>
    public static string? SaveRefusal(IReadOnlyList<ShotLayout> layouts, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var parts = layouts.Select(l => (l.Name, Missing: Missing(l, rows))).Where(p => p.Missing.Count > 0).Select(p => $"'{p.Name}' names {string.Join(", ", p.Missing)}").ToArray();
        return parts.Length == 0 ? null
            : $"Shot layouts name graphics that are no longer in the playlist: {string.Join("; ", parts)}. Open each named layout in Edit layouts and remove or replace the missing graphics, then save again. Previous layouts retained.";
    }

    /// <summary>The layout editor's note for a layout that names missing graphics ("" when none): shown before Save, like the missing-scene note.</summary>
    public static string EditorNote(ShotLayout? layout, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (layout is null || Missing(layout, rows) is not { Count: > 0 } missing) return "";
        return $"No longer in the playlist: {string.Join(", ", missing.Select(Describe))}. Save removes {(missing.Count == 1 ? "it" : "them")} from this layout; tick another graphic to replace {(missing.Count == 1 ? "it" : "them")}.";
    }

    /// <summary>What a layout editor Save says when it dropped missing graphics from <paramref name="before"/> ("" when it dropped none).</summary>
    public static string SavedNote(ShotLayout? before, ShotLayout after, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (before is null) return "";
        var dropped = Missing(before, rows).Where(id => !after.RowIds.Contains(id, StringComparer.Ordinal)).ToArray();
        return dropped.Length == 0 ? "" : $"Saved {after.Name}; removed {string.Join(", ", dropped.Select(Describe))} (no longer in the playlist). Program and Preview are unchanged.";
    }

    /// <summary>The id a recreated Tile names row takes: the first missing Tile names id a layout names, only when the show has no Tile names
    /// row (one per show). Null when there is nothing to recreate.</summary>
    public static string? RecreateCandidate(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts) =>
        rows.Any(r => r.Kind == GraphicsPlaylistRow.TileNames) ? null
            : layouts.SelectMany(l => Missing(l, rows)).FirstOrDefault(IsTileNamesId);

    /// <summary>A fresh Tile names row (no ties: it enters on no cut, manual Show only; nobody hidden).</summary>
    public static GraphicsPlaylistRow TileNamesRow(string id, string templateId, int templateVersion) => new()
    {
        Id = id, Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = templateId ?? "", TemplateVersion = templateId is { Length: > 0 } ? Math.Max(1, templateVersion) : 0,
    };

    /// <summary><paramref name="layouts"/> with <paramref name="removedRowIds"/> taken out of every layout (and their per-layout settings).
    /// Returns the same list when no layout names any of them.</summary>
    public static IReadOnlyList<ShotLayout> WithoutRows(IReadOnlyList<ShotLayout> layouts, IReadOnlyCollection<string> removedRowIds)
    {
        if (removedRowIds.Count == 0 || !layouts.Any(l => l.RowIds.Any(removedRowIds.Contains))) return layouts;
        return layouts.Select(l => !l.RowIds.Any(removedRowIds.Contains) ? l : l with {
            RowIds = l.RowIds.Where(id => !removedRowIds.Contains(id)).ToArray(),
            RowSettings = l.RowSettings.Where(p => !removedRowIds.Contains(p.Key)).ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal),
        }).ToArray();
    }

    /// <summary>The launch.log lines for one saved change: each row that left the playlist, each row whose kind changed, each layout that lost
    /// a graphic, and each layout reference the save left dangling that was not dangling before.</summary>
    public static IReadOnlyList<string> ChangeLog(GraphicsShowDocument before, GraphicsShowDocument after)
    {
        var lines = new List<string>();
        foreach (var gone in before.Playlist.Where(r => after.Playlist.All(n => n.Id != r.Id)))
            lines.Add($"graphics: playlist: removed row '{gone.Name}' ({gone.Id}, {GraphicsTileNamesEdits.KindLabel(gone.Kind)}).");
        foreach (var row in after.Playlist)
            if (before.Playlist.FirstOrDefault(r => r.Id == row.Id) is { } old && old.Kind != row.Kind)
                lines.Add($"graphics: playlist: row '{row.Name}' ({row.Id}) changed from {GraphicsTileNamesEdits.KindLabel(old.Kind)} to {GraphicsTileNamesEdits.KindLabel(row.Kind)}.");
        foreach (var layout in after.ShotLayouts)
        {
            var old = before.ShotLayouts.FirstOrDefault(l => l.Id == layout.Id);
            if (old is not null)
                foreach (var dropped in old.RowIds.Where(id => !layout.RowIds.Contains(id, StringComparer.Ordinal) && after.Playlist.All(r => r.Id != id)))
                    lines.Add($"graphics: playlist: shot layout '{layout.Name}' no longer names {Describe(dropped)} (the graphic was removed).");
            var wasMissing = old is null ? [] : Missing(old, before.Playlist);
            var nowMissing = Missing(layout, after.Playlist).Where(id => !wasMissing.Contains(id, StringComparer.Ordinal)).ToArray();
            if (nowMissing.Length > 0)
                lines.Add($"graphics: playlist: shot layout '{layout.Name}' names graphics that are not in the playlist: {string.Join(", ", nowMissing.Select(Describe))}. Cue and Take refuse it until it is edited.");
        }
        return lines;
    }
}
