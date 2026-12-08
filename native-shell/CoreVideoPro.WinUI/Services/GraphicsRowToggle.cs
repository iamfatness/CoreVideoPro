using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What graphics.row.toggle does for a row (P1 Studio graphics rail): Hide when any instance of
/// the row is on Program, else Show. A names list hides the visible name; because nothing is then on
/// Program, the next toggle shows the line after the one last shown (wrapping), not the first again.</summary>
public static class GraphicsRowToggle
{
    /// <param name="Hide">True = play out; <paramref name="HideSourceId"/> "" hides every on-Program instance of the row.</param>
    public readonly record struct Decision(bool Hide, string HideSourceId, string ShowSourceId);

    /// <summary>How many on-Program instances a toggle would hide (0 when it shows). The operator path confirms above 1.</summary>
    public static int HideCount(GraphicsPlaylistRow row, IReadOnlyCollection<string> onProgramSourceIds, string sourceId)
    {
        var plan = Plan(row, onProgramSourceIds, sourceId, null);
        if (row.Kind == GraphicsPlaylistRow.TileNames) return plan.Hide ? 1 : 0; // one group Hide is one gesture: never "Hide 5 graphics?"
        return !plan.Hide ? 0 : plan.HideSourceId.Length > 0 ? onProgramSourceIds.Count(s => s == plan.HideSourceId) : onProgramSourceIds.Count;
    }

    public const string DirectionShow = "show", DirectionHide = "hide";

    /// <summary>True for rows with one instance per source: a Guest row (per roster source) or a names list (per line).</summary>
    public static bool UsesSource(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants;

    /// <summary>True when a caller that asked for <paramref name="direction"/> (a menu item labelled Show or Hide) would get the
    /// opposite of it from <paramref name="plan"/>, because the row changed state since the label was drawn. Such a request must
    /// do nothing: a Show never hides and a Hide never shows. A null or unknown direction never contradicts (the control API).</summary>
    public static bool Contradicts(Decision plan, string? direction) =>
        direction is DirectionShow or DirectionHide && plan.Hide != (direction == DirectionHide);

    /// <param name="onProgramSourceIds">Source ids of the row's instances on Program ("" for a plain row).</param>
    /// <param name="sourceId">The caller's optional sourceId.</param>
    /// <param name="lastShownVariant">The names-list line this shell last showed for the row, or null.</param>
    public static Decision Plan(GraphicsPlaylistRow row, IReadOnlyCollection<string> onProgramSourceIds, string sourceId, string? lastShownVariant)
    {
        // A plain row has one instance: a stray sourceId must not turn a Hide into a replayed Show (T8 deferred minor).
        if (!UsesSource(row)) sourceId = "";
        // A named source toggles THAT instance only: hide it if it is on Program, else show it and leave the others alone.
        if (sourceId.Length > 0)
            return onProgramSourceIds.Contains(sourceId) ? new(true, sourceId, "") : new(false, "", sourceId);
        if (onProgramSourceIds.Count > 0) return new(true, "", "");
        if (row.HasVariants)
        {
            var next = GraphicsPlayoutService.NextVariant(row, lastShownVariant is null ? [] : [lastShownVariant]);
            return new(false, "", next?.SourceId ?? "");
        }
        return new(false, "", sourceId);
    }
}
