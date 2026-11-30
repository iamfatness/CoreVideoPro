using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One row drives one graphic (P1 final review I1, P4 Tile names): the playlist-wide rules every save and every import obeys.
/// One row per show-engine feed, one Web page row per browser source, one Caption row and one Tile names row per show.
/// <see cref="GraphicsWorkspaceLibrary.SavePlaylistAsync"/> and the show graphics import planner both call these, so an import can never
/// save a playlist the next ordinary save would refuse.</summary>
public static class GraphicsPlaylistRules
{
    /// <summary>The first broken rule as an operator sentence (without "Previous playlist retained."), or null when the rows obey every rule.</summary>
    public static string? Refusal(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (rows.Where(r => r.Feed is not null).GroupBy(r => r.Feed).Any(g => g.Count() > 1))
            return "Two playlist rows carry the same show-engine feed.";
        if (rows.Where(r => r.Kind == GraphicsPlaylistRow.WebPage).GroupBy(r => r.BrowserSourceId, StringComparer.Ordinal).Any(g => g.Count() > 1))
            return $"Two Web page rows use the same browser source. {GraphicsPlaylistRow.OneRowDrivesThisGraphic}.";
        if (rows.Count(r => r.Kind == GraphicsPlaylistRow.Caption) > 1)
            return $"The playlist has two Caption rows. {GraphicsPlaylistRow.OneRowDrivesThisGraphic}.";
        if (rows.Count(r => r.Kind == GraphicsPlaylistRow.TileNames) > 1)
            return $"The playlist has two Tile names rows. {GraphicsPlaylistRow.OneRowDrivesThisGraphic}.";
        return null;
    }

    /// <summary>True when <paramref name="a"/> and <paramref name="b"/> would drive the same graphic, so a playlist can hold only one of them.</summary>
    public static bool SameGraphic(GraphicsPlaylistRow a, GraphicsPlaylistRow b) =>
        (a.Feed is not null && a.Feed == b.Feed) ||
        (a.Kind == GraphicsPlaylistRow.Caption && b.Kind == GraphicsPlaylistRow.Caption) ||
        (a.Kind == GraphicsPlaylistRow.TileNames && b.Kind == GraphicsPlaylistRow.TileNames) ||
        (a.Kind == GraphicsPlaylistRow.WebPage && b.Kind == GraphicsPlaylistRow.WebPage && string.Equals(a.BrowserSourceId, b.BrowserSourceId, StringComparison.Ordinal));

    /// <summary>What the two rows share, for the import note: "a Caption row", "a Tile names row", "a Web page row for browser source X", "the feed X".</summary>
    public static string Describe(GraphicsPlaylistRow row) =>
        row.Feed is not null ? $"a row for the show-engine feed {row.Feed}"
        : row.Kind == GraphicsPlaylistRow.Caption ? "a Caption row"
        : row.Kind == GraphicsPlaylistRow.TileNames ? "a Tile names row"
        : $"a Web page row for browser source {row.BrowserSourceId}";
}
