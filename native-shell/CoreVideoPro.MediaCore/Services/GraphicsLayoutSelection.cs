using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Which shot layout the Cue / Cue and Take buttons act on. The card the operator selected
/// wins; the prepared layout is only the fallback when nothing (still existing) is selected, so what is
/// outlined is always what Take acts on (spec 6.1: a card click selects, Cue cues).</summary>
/// <param name="Target">The layout the buttons act on, and the one outlined; null when none.</param>
/// <param name="TakeOffered">Take is offered: an unguarded layout (Cue and Take cues then takes) or the prepared one.</param>
/// <param name="ReplacesPrepared">A different layout is prepared; acting on <paramref name="Target"/> cancels it first.</param>
public sealed record GraphicsLayoutSelection(ShotLayout? Target, bool TakeOffered, bool ReplacesPrepared)
{
    public static GraphicsLayoutSelection Resolve(IReadOnlyList<ShotLayout> layouts, string selectedId, ShotLayout? prepared)
    {
        var target = layouts.FirstOrDefault(l => l.Id == selectedId) ?? prepared;
        if (target is null) return new(null, false, false);
        var isPrepared = prepared is not null && prepared.Id == target.Id;
        return new(target, target.RowSettings.Count == 0 || isPrepared, prepared is not null && !isPrepared);
    }
}
