using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Shot layout card menu needs to know, as plain data (P6 Task 14). <paramref name="Cued"/> is true while this
/// layout is the prepared one; <paramref name="TakePending"/> while a guarded layout Take awaits the core.
/// <paramref name="BlockedByPending"/>: that Take is pending and a different layout is prepared, so Cue and Cue and Take on this card are
/// disabled with the rail's reason. <paramref name="BlockedReason"/> (P2 Task 8): the layout itself cannot be cued (a Tile names-only layout), so Cue and
/// Cue and Take are disabled with that reason.</summary>
public sealed record ShotLayoutMenuContext(string LayoutId, bool Cued, bool TakePending, bool BlockedByPending = false, string? BlockedReason = null);

/// <summary>Builds the Shot layout card menu (Studio rail and Graphics → Manage): Cue, Cue and Take, Edit layout…, Remove….
/// Pure data. Cue and Cue and Take go through the same <c>graphics.layout.*</c> actions as the buttons (the owning control cancels
/// a different prepared layout first); Cue and Take is the one Program change and says so.</summary>
internal static class ShotLayoutMenuBuilder
{
    public const string Edit = "local.layout.edit";
    public const string TakePendingReason = "Take in progress", CuedReason = "Cued: cancel it first";

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(ShotLayoutMenuContext c)
    {
        object?[] target = [c.LayoutId];
        GraphicsMenuItem On(string text, string id) => new(text, id, true, null, false) { Args = target };
        GraphicsMenuItem Act(string text, string id) => c.BlockedReason is { Length: > 0 } own
            ? new GraphicsMenuItem(text, id, false, own, false) { Args = target }
            : c.BlockedByPending
            ? new GraphicsMenuItem(text, id, false, GraphicsLayoutSelection.BlockedReason, false) { Args = target } : On(text, id);
        var remove = c.TakePending ? new GraphicsMenuItem("Remove…", GraphicsPlayoutActions.LayoutRemove, false, TakePendingReason, false)
            : c.Cued ? new GraphicsMenuItem("Remove…", GraphicsPlayoutActions.LayoutRemove, false, CuedReason, false)
            : On("Remove…", GraphicsPlayoutActions.LayoutRemove);
        return
        [
            Act(GraphicsOperateWords.Cue, GraphicsPlayoutActions.LayoutCue),
            Act(GraphicsOperateWords.CueAndTake, GraphicsPlayoutActions.LayoutTake),
            On("Edit layout…", Edit),
            new GraphicsMenuItem("", null, true, null, true),
            remove with { Args = target, Confirm = true },
        ];
    }
}
