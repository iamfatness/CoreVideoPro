using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Builds the surface tile the tile-click command (<c>PreviewMultiviewTile</c> / <c>BuildSoloRoute</c>) expects. Shared by
/// the multiview wall (click a tile) and the Source menu (Send to Preview), so both cue the same one-up.</summary>
internal static class MultiviewSurfaceTiles
{
    /// <summary>The tile for <paramref name="sourceId"/> (a <c>zoom:</c> / <c>capture:</c> / <c>media:</c> id, or a bare participant id).
    /// <paramref name="slot"/> is the zero-based wall slot (a Show Input slot number minus one).</summary>
    public static ParticipantSurfaceTile ForSource(string sourceId, string name, int slot)
    {
        var routingId = ResolveRoutingId(sourceId);
        return new ParticipantSurfaceTile
        {
            IsEmpty = string.IsNullOrWhiteSpace(routingId),
            SourceIndex = slot + 1,
            Participant = new Participant { Id = routingId, Name = name, Role = ParticipantRole.Guest, Health = FeedHealth.Live },
        };
    }

    /// <summary>A Participant.Id of the raw participant id for Zoom, or <c>capture:{id}</c> / <c>media:{id}</c> as they are.</summary>
    internal static string ResolveRoutingId(string? sourceId)
    {
        if (string.IsNullOrWhiteSpace(sourceId)) return string.Empty;
        return sourceId.StartsWith("zoom:", StringComparison.Ordinal) ? sourceId["zoom:".Length..] : sourceId;
    }
}
