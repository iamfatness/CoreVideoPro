using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P2 Task 8: what a Tile names row does until P4 (smart tile names). It is configurable and
/// listed on the rail, but every Show, Cue and To Preview of it is refused with <see cref="NotYet"/>: no instance is
/// created and nothing reaches the core. P4 replaces these refusals with the per-tile Show.</summary>
public static class GraphicsTileNamesStub
{
    public const string NotYet = "Tile names arrive with smart tile names; nothing was shown.";
    public static bool Is(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.TileNames;
}
