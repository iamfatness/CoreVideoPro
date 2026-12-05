using System.Globalization;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The look of the Tile names row (owner requirement for 1.3.0, 2026-11-30: "I need to be able to edit tile names and the look of
/// those"). Editing the row opens the Builder's Tile names editor (<see cref="GraphicsBuilder.TileNamesKind"/>): it lists only the catalog's
/// full tile name looks, one per style pack, and offers only what a plate honours. Pure.
/// <list type="bullet">
/// <item>Look: the pack's <c>-tile-name</c> template; the compact plate is always the same pack's (<see cref="GraphicsTileNames.Templates"/>).</item>
/// <item>Colours: palette roles as a row override (<see cref="GraphicsPlaylistRow.BrandOverrides"/>); the core copies the palette to the compact.</item>
/// <item>Position inside the tile: one of six anchors (<see cref="PositionChoices"/>). The core reads a plate's placement anchor inside the
/// person's tile and its x / y as insets (at least 16 px), so a frame position (the safe-area 96 px) must never be saved for a plate.</item>
/// <item>Size: S / M / L as the placement scale, which the core applies to the full and the compact plate.</item>
/// <item>Motion: the pack's own (at most 5 motion units by the pack lint) or a whole-graphic preset (no node units), at a speed.</item>
/// </list>
/// Font and text sizes are not offered: a style pack look draws with its own fonts and sizes (the core takes no <c>nameSize</c> for a
/// declarative look). The row stays Tile names whatever is saved (<see cref="GraphicsTileNamesEdits"/>).</summary>
public static class GraphicsTileNamesLook
{
    /// <summary>Inset of a plate from its tile's edge, in 1080-line pixels (the core's minimum).</summary>
    public const double Inset = 16;

    public static IReadOnlyList<(string Id, string Label)> PositionChoices { get; } = [
        ("lower-left", "Bottom left"), ("lower-center", "Bottom centre"), ("lower-right", "Bottom right"),
        ("upper-left", "Top left"), ("upper-center", "Top centre"), ("upper-right", "Top right")];

    /// <summary>The same three sizes as every pack look; all of them fit the GPU budget (<see cref="BudgetRefusal"/>).</summary>
    public static IReadOnlyList<(string Id, string Label, double Scale)> SizeChoices => GraphicsBuilder.SizeChoices;

    /// <summary>The 16 full + 16 compact plates the heaviest pack admits at size M, from the native check
    /// <c>GraphicsTileNames.PlateRastersFitTheGpuBudget</c> (esports-neon: full 1,362,108 B, compact 614,332 B, at a 1920x1080 canvas).</summary>
    public const long HeaviestPlatesBytesAtSizeM = 31_623_040;
    public const long GpuBudgetBytes = 64L * 1024 * 1024;

    /// <summary>Every look in launch order (news first), one full tile name template per pack.</summary>
    public static IReadOnlyList<NativeGraphicsTemplate> Looks(NativeGraphicsState? state) =>
        GraphicsBuilder.PacksFor(GraphicsBuilder.TileNamesKind, state).SelectMany(p => p.Templates).ToArray();

    /// <summary>A plate placement: the anchor inside the tile, the minimum inset on each edge it hangs from, and the size.</summary>
    public static NativeGraphicsPlacement Placement(string anchor, double scale)
    {
        if (PositionChoices.All(c => c.Id != anchor)) anchor = PositionChoices[0].Id;
        var x = anchor.EndsWith("left", StringComparison.Ordinal) ? Inset : anchor.EndsWith("right", StringComparison.Ordinal) ? -Inset : 0;
        var y = anchor.StartsWith("upper", StringComparison.Ordinal) ? Inset : -Inset;
        return new NativeGraphicsPlacement { Anchor = anchor, X = x, Y = y, Scale = SizeChoices.OrderBy(c => Math.Abs(c.Scale - scale)).First().Scale };
    }

    /// <summary>Any placement (a drag in the preview, an older row, the Builder's safe-area placement) as the plate placement nearest it.</summary>
    public static NativeGraphicsPlacement Normalize(NativeGraphicsPlacement? placement) => Placement(PositionOf(placement), placement?.Scale ?? 1);

    /// <summary>The anchor choice nearest a placement: its row (a middle row reads as the bottom edge) and its column. Bottom left when none.</summary>
    public static string PositionOf(NativeGraphicsPlacement? placement)
    {
        var anchor = placement?.Anchor ?? "";
        if (anchor.Length == 0) return PositionChoices[0].Id;
        var row = anchor.StartsWith("upper", StringComparison.Ordinal) ? "upper" : "lower";
        var column = anchor.EndsWith("left", StringComparison.Ordinal) ? "left" : anchor.EndsWith("right", StringComparison.Ordinal) ? "right" : "center";
        return row + "-" + column;
    }

    public static string SizeOf(NativeGraphicsPlacement? placement) => GraphicsBuilder.SizeOf(placement);

    /// <summary>The bytes 16 full + 16 compact plates of the heaviest pack take at <paramref name="scale"/> (a raster grows with its area).</summary>
    public static long PlateBytes(double scale) => (long)Math.Ceiling(HeaviestPlatesBytesAtSizeM * scale * scale);

    /// <summary>Null when 16 full + 16 compact plates at <paramref name="scale"/> fit the 64 MiB plate budget; else the honest refusal shown
    /// before anything is saved.</summary>
    public static string? BudgetRefusal(double scale) => PlateBytes(scale) <= GpuBudgetBytes ? null
        : string.Create(CultureInfo.InvariantCulture, $"Tile names: that size would need {PlateBytes(scale) / (1024.0 * 1024.0):0.#} MiB of graphics memory for 16 people (full and compact plates); the limit is 64 MiB. Pick a smaller size; the row was not changed.");

    /// <summary>What a plate draws, beyond the people: the look (with a designed row's compact pin), its colours, its place and size, and its motion. The view model re-syncs
    /// the plates when this changes, so a saved look reaches every plate (hidden plates at once, drawn plates under the Update rule).</summary>
    public static string Signature(GraphicsPlaylistRow row) => string.Join(";",
        row.TemplateId, row.TemplateVersion.ToString(CultureInfo.InvariantCulture),
        row.TileCompact is { } compact ? compact.TemplateId + "@" + compact.TemplateVersion.ToString(CultureInfo.InvariantCulture) : "",
        row.BrandOverrides is null ? "" : string.Join(",", row.BrandOverrides.OrderBy(p => p.Key, StringComparer.Ordinal).Select(p => p.Key + "=" + p.Value)),
        row.Placement is null ? "" : JsonSerializer.Serialize(row.Placement),
        row.Motion is null ? "" : JsonSerializer.Serialize(row.Motion),
        row.MotionSpeed?.ToString(CultureInfo.InvariantCulture) ?? "",
        JsonSerializer.Serialize(row.Style)); // the saved style colours the plates when it is the row's look (Task 8.1)

    /// <summary>What of the rest of the show a Tile names look can follow (Task 8.1): every other row's kind and template. A row with no
    /// look of its own takes the pack most of the show's guest and lower third rows use (<see cref="GraphicsTileNames.ShowPack"/>), so
    /// changing one of those looks re-syncs the plates. Sorted, so reordering rows (which never changes the show's look, fix round 1 I3)
    /// never re-syncs them.</summary>
    public static string ShowSignature(IEnumerable<GraphicsPlaylistRow> show) => string.Join(";",
        show.Where(r => r.Kind != GraphicsPlaylistRow.TileNames).Select(r => r.Kind + "=" + (r.Image?.TemplateId ?? r.TemplateId) + "@" +
            (r.Image?.TemplateVersion ?? r.TemplateVersion).ToString(CultureInfo.InvariantCulture)).Order(StringComparer.Ordinal));

    /// <summary>"Start from a look" (W3): the row on a style pack's full tile name look, with the compact pin cleared so its plates follow that
    /// pack's own pair (<see cref="GraphicsTileNames.Templates"/>). Colours, place, size and motion are kept; so is everything that makes it
    /// the Tile names row. The designs themselves are untouched (they stay under Your designs).</summary>
    public static GraphicsPlaylistRow FromLook(GraphicsPlaylistRow row, NativeGraphicsTemplate packFull) =>
        row with { TemplateId = packFull.TemplateId, TemplateVersion = packFull.TemplateVersion, TileCompact = null };

    /// <summary>True when the row's plates are the linked designs (Save to Tile names pinned them): a design as the full template, or a
    /// compact pin.</summary>
    public static bool HasDesignedPlates(GraphicsPlaylistRow row) => GraphicsDesignIds.IsDesignTemplateId(row.TemplateId) || row.TileCompact is not null;

    /// <summary>The row the look editor saves for the Tile names row (W3 carry-over a). <paramref name="edited"/> is the Builder's row
    /// (<see cref="GraphicsBuilder.RowFrom"/>, which knows nothing of the compact pin) on the draft's <paramref name="look"/>. When the look is the
    /// one the row already has, the edit was to colours, place, size or motion, so the designed pair's compact pin is kept. A different look
    /// was picked: that is Start from a look (<see cref="FromLook"/>), which replaces the designed pair. Any other row is returned unchanged.</summary>
    /// Task 8.1 fix round 1 (M5): a row with no look of its own (it follows the show) opens on the look it resolves to
    /// (<see cref="EditorLook"/>, passed back as <paramref name="followed"/>); saving that same look keeps it following the show
    /// (<c>templateId ""</c>), so an edit of colours, place, size or motion never pins it to a pack. Picking another look pins it, as Start
    /// from a look always did.
    public static GraphicsPlaylistRow EditorSave(GraphicsPlaylistRow? existing, GraphicsPlaylistRow edited, NativeGraphicsTemplate look,
        (string TemplateId, int TemplateVersion)? followed = null) =>
        existing is not { Kind: GraphicsPlaylistRow.TileNames } ? edited
        : look.TemplateId == existing.TemplateId && look.TemplateVersion == existing.TemplateVersion ? edited with { TileCompact = existing.TileCompact }
        : existing.TemplateId.Length == 0 && followed is { } f && f.TemplateId == look.TemplateId && f.TemplateVersion == look.TemplateVersion
            ? edited with { TemplateId = "", TemplateVersion = 0, TileCompact = null }
        : FromLook(edited, look);

    /// <summary>The template the look editor opens a Tile names row on: its own, or, for a row with no look (it follows the show, Task 8.1),
    /// the full plate it resolves to now (<see cref="GraphicsTileNames.Templates"/>). Pure.</summary>
    public static (string TemplateId, int TemplateVersion) EditorLook(GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<GraphicsPlaylistRow> show)
    {
        if (row.Kind != GraphicsPlaylistRow.TileNames || row.TemplateId.Length > 0) return (row.TemplateId, row.TemplateVersion);
        var pair = GraphicsTileNames.Templates(row, catalog, show);
        return (pair.Full, pair.FullVersion);
    }

    /// <summary>The look editor's size check (W3 carry-over b): a row with designed plates is checked with the designs' measured plate bytes
    /// (<see cref="GraphicsTileNamesDesign.BudgetRefusal"/>; a plate the core has not measured, or does not list, is refused honestly); a
    /// pack row keeps the heaviest pack's measured figure (<see cref="BudgetRefusal(double)"/>).</summary>
    public static string? EditorBudgetRefusal(GraphicsPlaylistRow row, NativeGraphicsState? state, double scale)
    {
        if (!HasDesignedPlates(row)) return BudgetRefusal(scale);
        var pair = GraphicsTileNames.Templates(row, state?.TemplateSummary ?? [], []); // designed plates: the row's own pair
        long Bytes(string id, int version) => state?.SummaryOf(id, version)?.PlateAdmissionBytes ?? 0;
        return GraphicsTileNamesDesign.BudgetRefusal(Bytes(pair.Full, pair.FullVersion), Bytes(pair.Compact, pair.CompactVersion), scale);
    }

    /// <summary>The look editor's looks heading on the Tile names row (W3).</summary>
    public const string StartFromLookHeading = "Start from a look";
    /// <summary>The entry point that opens the full and compact plates in the Designer (row menu, Manage, the look editor).</summary>
    public const string DesignTileNames = "Design tile names…";

    /// <summary>The editor's note when the row has designed plates and the operator picks a look.</summary>
    public const string StartFromLookNote = "Picking a look replaces the designed plates on this row. Your designs stay under Your designs.";

    /// <summary>The editor's note under the looks.</summary>
    public const string LooksNote = "One look per style pack. Small tiles get the same pack's compact plate, in the same colours, place and size.";
    /// <summary>The editor's note where a graphic's fields would be.</summary>
    public const string NamesNote = "Each plate shows that person's name: their Sources name, else their Zoom name. Fix a name from the People list on the Tile names row, or from a source's menu (Fix name). The preview shows a sample name.";
    /// <summary>The status after a save: which plates follow at once and which wait (the P1 Update-on-air rule).</summary>
    public const string SavedNote = "Saved. Tile names not on air take the new look now. On air: new colours wait for Update; a new look, place, size or motion waits for Hide, then Show.";
    /// <summary>Why the editor shows no font or text size controls.</summary>
    public const string TextNote = "Fonts and text sizes are part of each look. Use Size to make the whole plate bigger or smaller.";
}
