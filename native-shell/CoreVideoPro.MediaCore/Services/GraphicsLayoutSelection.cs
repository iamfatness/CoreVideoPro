using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Which shot layout the Cue / Cue and Take buttons act on. The card the operator selected
/// wins; the prepared layout is only the fallback when nothing (still existing) is selected, so what is
/// outlined is always what Take acts on (spec 6.1: a card click selects, Cue cues).</summary>
/// <param name="Target">The layout the buttons act on, and the one outlined; null when none.</param>
/// <param name="TakeOffered">Take is offered: an unguarded layout (Cue and Take cues then takes) or the prepared one.</param>
/// <param name="ReplacesPrepared">A different layout is prepared; acting on <paramref name="Target"/> cancels it first.</param>
/// <param name="Blocked">Acting on <paramref name="Target"/> would cancel a prepared layout whose Take is still waiting for
/// the core, so Cue and Take are refused until it settles (the same window the Cancel layout button is disabled for).</param>
public sealed record GraphicsLayoutSelection(ShotLayout? Target, bool TakeOffered, bool ReplacesPrepared, bool Blocked = false)
{
    public const string BlockedReason = "A Shot Layout Take is waiting for the core. Wait for it to finish before cueing another layout.";

    public static GraphicsLayoutSelection Resolve(IReadOnlyList<ShotLayout> layouts, string selectedId, ShotLayout? prepared, bool takePending = false)
    {
        var target = layouts.FirstOrDefault(l => l.Id == selectedId) ?? prepared;
        if (target is null) return new(null, false, false);
        var isPrepared = prepared is not null && prepared.Id == target.Id;
        var replaces = prepared is not null && !isPrepared;
        return new(target, target.RowSettings.Count == 0 || isPrepared, replaces, replaces && takePending);
    }

    /// <summary>The selection after a refresh: a layout that became prepared since the last refresh (by a Shift+F
    /// hotkey, the control API, Companion or automation as much as by Cue here) becomes the selected card, so the
    /// outline and the buttons follow what the next Take will air. Otherwise the operator's selection stands.</summary>
    public static string FollowPrepared(string selectedId, string lastPreparedId, string? preparedId) =>
        preparedId is { Length: > 0 } id && id != lastPreparedId ? id : selectedId;
}
