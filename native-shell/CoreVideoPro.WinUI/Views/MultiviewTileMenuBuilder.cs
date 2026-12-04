using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Views;

/// <summary>Builds the menu of a multiview source tile (P6 Task 10) from the shared <see cref="SourceMenuBuilder"/> items, so the
/// wording, disabled reasons and handlers are the Sources list's own. Send to Preview and Solo (one-up) are ONE item because a tile
/// click already cues the source as a one-up on Preview. Nothing here changes Program. Pgm / pvw tiles are Task 12.</summary>
internal static class MultiviewTileMenuBuilder
{
    public const string SendToPreviewText = "Send to Preview (one-up)";

    /// <summary>The source id the menu addresses: the tile's, or null for a tile with no source (its source items are then disabled
    /// with <see cref="SourceMenuBuilder.NoSourceReason"/>; clicking an empty tile does nothing either).</summary>
    public static string? SourceIdFor(MultiviewTile tile) => tile.SourceId is { Length: > 0 } id ? id : null;

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(SourceMenuContext c)
    {
        var source = SourceMenuBuilder.BuildItems(c with { SceneId = null, RouteId = null, SceneOnProgram = false });
        GraphicsMenuItem Pick(string text) => source.Single(i => i.Text == text);
        return
        [
            Pick("Send to Preview") with { Text = SendToPreviewText },
            Pick("Edit source…"),
            Pick("Audio…"),
            new GraphicsMenuItem("", null, true, null, true),
            Pick("Rename"),
            Pick("Grade…"),
            Pick("ISO record"),
        ];
    }
}
