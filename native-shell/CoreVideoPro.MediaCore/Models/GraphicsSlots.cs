using System.Text.Json.Serialization;

namespace CoreVideoPro.MediaCore.Models;

/// <summary>Graphics operate P2: the closed set of slots a graphic can claim on Program. Names match the core's
/// <c>GraphicsSlots.h</c> enum strings. <see cref="Free"/> claims nothing (stacking).</summary>
public static class GraphicsSlots
{
    public const string LowerThird = "lower-third", TileNames = "tile-names", CornerTopLeft = "corner-tl", CornerTopRight = "corner-tr",
        CornerBottomLeft = "corner-bl", CornerBottomRight = "corner-br", Scoreboard = "scoreboard", Ticker = "ticker", Clock = "clock",
        FullScreen = "full-screen", Free = "free";
    public static readonly IReadOnlyList<string> All = [LowerThird, TileNames, CornerTopLeft, CornerTopRight, CornerBottomLeft, CornerBottomRight,
        Scoreboard, Ticker, Clock, FullScreen, Free];

    /// <summary>Whether two graphics in these slots can both be on Program (false) or showing one hides the other (true): same
    /// capacity-one slot (Tile names only across groups), Full screen with a Lower third or Tile names, and Lower third with Tile
    /// names while <paramref name="lowerThirdSuspendsTileNames"/>. The core's <c>graphicsSlotsInteract</c> (GraphicsSlots.h) is the
    /// same table; both are judged against <c>contracts/graphics-slot-interactions.fixtures.json</c>.</summary>
    public static bool Interact(string a, string b, bool sameTileGroup, bool lowerThirdSuspendsTileNames)
    {
        if (a == Free || b == Free || !All.Contains(a, StringComparer.Ordinal) || !All.Contains(b, StringComparer.Ordinal)) return false;
        if (a == b) return !(a == TileNames && sameTileGroup);
        bool Pair(string x, string y) => (a == x && b == y) || (a == y && b == x);
        if (Pair(LowerThird, TileNames)) return lowerThirdSuspendsTileNames;
        return Pair(FullScreen, LowerThird) || Pair(FullScreen, TileNames);
    }

    public const string Overlap = "overlap", Wait = "wait";
    public static readonly IReadOnlyList<string> ReplaceTimings = [Overlap, Wait];

    /// <summary>The operator-facing label of a slot (unknown values are returned unchanged).</summary>
    public static string Label(string slot) => slot switch
    {
        LowerThird => "Lower third",
        TileNames => "Tile names",
        CornerTopLeft => "Corner bug · top left",
        CornerTopRight => "Corner bug · top right",
        CornerBottomLeft => "Corner bug · bottom left",
        CornerBottomRight => "Corner bug · bottom right",
        Scoreboard => "Scoreboard",
        Ticker => "Ticker",
        Clock => "Clock",
        FullScreen => "Full screen",
        Free => "Free",
        _ => slot,
    };

    /// <summary>The badge text the rail shows beside a row name ("LT", "CLK"); "" for Free and unknown values (no badge).</summary>
    public static string ShortLabel(string slot) => slot switch
    {
        LowerThird => "LT",
        TileNames => "TN",
        CornerTopLeft => "TL",
        CornerTopRight => "TR",
        CornerBottomLeft => "BL",
        CornerBottomRight => "BR",
        Scoreboard => "SB",
        Ticker => "TK",
        Clock => "CLK",
        FullScreen => "FS",
        _ => "",
    };
}

/// <summary>Per-show slot settings, saved in the show document. The core defaults "Lower third hides tile names" on for a shell that never
/// configures; the shell defaults it off (solo names ruling S10, 2026-11-30) and always sends it.</summary>
public sealed record GraphicsSlotSettings
{
    public string ReplaceTiming { get; init; } = GraphicsSlots.Overlap;
    /// <summary>Governs both directions of the Lower third / Tile names interaction (wire key
    /// <c>lowerThirdSuspendsTileNames</c>). Off by default since solo names S10: a lower third makes only the plates it names or covers step
    /// aside; on is the old global rule, kept for back-compat.</summary>
    public bool LowerThirdSuspendsTileNames { get; init; } = false;
    [JsonIgnore] public bool IsValid => ReplaceTiming is not null && GraphicsSlots.ReplaceTimings.Contains(ReplaceTiming, StringComparer.Ordinal);
}
