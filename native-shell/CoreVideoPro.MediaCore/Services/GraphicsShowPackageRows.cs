using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Per-kind row hooks for the show graphics file. Rows serialize through <see cref="GraphicsDocumentStore.JsonOptions"/>,
/// so additive row fields (P4) travel with no change here; these hooks are where a kind strips or remaps what is this PC's.</summary>
public static class GraphicsShowPackageRows
{
    public static GraphicsPlaylistRow ForExport(GraphicsPlaylistRow row)
    {
        switch (row.Kind)
        {
            case GraphicsPlaylistRow.TileNames:
                // P4 extension point: strip or remap Tile names row settings that name this PC's sources or scenes here.
                return row with { ImagePath = null };
            default:
                return row with { ImagePath = null };
        }
    }

    public static GraphicsPlaylistRow ForImport(GraphicsPlaylistRow row)
    {
        switch (row.Kind)
        {
            case GraphicsPlaylistRow.TileNames:
                // P4 extension point: strip or remap Tile names row settings that name this PC's sources or scenes here.
                return row with { ImagePath = null };
            default:
                return row with { ImagePath = null };
        }
    }
}
