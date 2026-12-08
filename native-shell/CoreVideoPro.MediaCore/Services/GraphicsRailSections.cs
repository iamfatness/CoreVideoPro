using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The rail's playlist sections (spec W4 Direction A: On air is the strip; the rest are these four) and the one tile tally
/// every rail draws a row from. Pure: the old rail and any new rail read the same projection, so they cannot disagree.</summary>
public enum GraphicsRailSection { ForThisShot, Show, Branding, Data }

/// <summary>What a row's tile says: nothing, cued (green), on air (red), armed (up, nothing drawn) or held (suspended or waiting).</summary>
public enum GraphicsTileTallyKind { None, Cued, OnAir, Armed, Held }

/// <summary>A row's tile tally. <paramref name="AirTime"/> is "m:ss" on air or "held"; <paramref name="HidesIn"/> is "hides in Ns" while an auto-hide is armed;
/// <paramref name="Changed"/> is the amber Update state; <paramref name="Pending"/> is an operation in flight on the row;
/// <paramref name="Refusal"/> is the core's text verbatim ("" when none).</summary>
public sealed record GraphicsTileTally(GraphicsTileTallyKind Kind, bool Changed, string AirTime, string HidesIn, bool Pending, string Refusal);

public static class GraphicsRailSections
{
    /// <summary>Which section a row lives in. Tile names is per shot; Logo, Live bug and Sponsor are branding; a row fed by the show engine,
    /// bound to data or running a clock is data (countdowns keep their transport); everything else is the show's own.</summary>
    public static GraphicsRailSection SectionOf(GraphicsPlaylistRow row) =>
        row.Kind == GraphicsPlaylistRow.TileNames ? GraphicsRailSection.ForThisShot
        : row.Clock is { Mode: "countdown" } || GraphicsPlayoutService.IsScoreboard(row) ? GraphicsRailSection.Data
        : row.Kind is GraphicsPlaylistRow.Logo or GraphicsPlaylistRow.LiveBug or GraphicsPlaylistRow.Sponsor ? GraphicsRailSection.Branding
        : row.Feed is not null || row.DataBinding is not null || row.Clock is not null ? GraphicsRailSection.Data
        : GraphicsRailSection.Show;

    /// <summary>The one air-state predicate: on Program wins, then armed (a Tile names group up with nothing drawn, when <paramref name="armedRowId"/> is given),
    /// then cued, then held. <c>Tied</c> marks a cue the core previews with the next scene (no operator cue behind it).</summary>
    public static (GraphicsTileTallyKind Kind, bool Tied) AirOf(GraphicsStripState strip, Func<GraphicsStripItem, bool> match, string? armedRowId = null)
    {
        if (strip.OnProgram.Any(match)) return (GraphicsTileTallyKind.OnAir, false);
        if (armedRowId is not null && GraphicsPlayoutService.RowArmed(strip, armedRowId)) return (GraphicsTileTallyKind.Armed, false);
        if (strip.OnPreview.Any(match)) return (GraphicsTileTallyKind.Cued, !strip.OnPreview.Any(i => match(i) && !i.WithScene));
        return strip.Held.Any(match) ? (GraphicsTileTallyKind.Held, false) : (GraphicsTileTallyKind.None, false);
    }

    /// <summary>The tally for a row, from strip truth and the observed core state only.</summary>
    public static GraphicsTileTally TallyOf(GraphicsPlayoutService playout, NativeGraphicsState? state, GraphicsPlaylistRow row, DateTimeOffset now)
    {
        var strip = playout.Strip;
        var (kind, _) = AirOf(strip, i => i.RowId == row.Id, row.Id);
        var utc = now.UtcDateTime;
        var item = kind switch
        {
            GraphicsTileTallyKind.OnAir => strip.OnProgram.FirstOrDefault(i => i.RowId == row.Id),
            GraphicsTileTallyKind.Held => strip.Held.FirstOrDefault(i => i.RowId == row.Id),
            _ => null,
        };
        var air = item is null ? "" : GraphicsRailText.AirTime(item, utc);
        var hides = kind == GraphicsTileTallyKind.OnAir
            ? GraphicsRailText.HidesIn(strip.OnProgram.Where(i => i.RowId == row.Id && i.AutoOutArmed).Select(i => i.AutoOutDeadlineUtc).Min(), utc) : "";
        return new(kind, playout.RowDirtyOnAir(row.Id, state), air, hides, playout.IsRowPending(row.Id), playout.Refusal(row.Id) ?? "");
    }
}
