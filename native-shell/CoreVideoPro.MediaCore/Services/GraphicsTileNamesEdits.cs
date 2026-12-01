using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A Tile names row stays a Tile names row through every edit (owner bug 2026-11-30: opening the row in the builder and
/// saving turned it into a plain Title lower third, which dropped the plates, its slot and its hidden people). The builder, a design
/// re-pin, the rail and Manage fields, duplicate and import all keep <see cref="GraphicsPlaylistRow.Kind"/>, the hidden people, the slot
/// and the scene ties; a Tile names row only takes a tile name style (the catalog's <c>tileName: "full"</c>), and any other choice is
/// refused with the reason instead of converting the row. <see cref="GraphicsWorkspaceLibrary.SavePlaylistAsync"/> applies
/// <see cref="SaveRefusal"/> to every playlist save, so no path can flip the kind silently. Pure.</summary>
public static class GraphicsTileNamesEdits
{
    public const string WrongStyle = "Tile names can only use a tile name style. Pick one under Tile name style in Graphics → Manage; the row was not changed.";
    public const string OneRow = "There is only one Tile names row: it names every tile, so it cannot be duplicated.";

    private static readonly Regex FullTileNameId = new(@"-tile-name$", RegexOptions.CultureInvariant);
    private static readonly Regex AnyTileNameId = new(@"-tile-name(-compact)?$", RegexOptions.CultureInvariant);

    /// <summary>True for a full tile name template: the catalog says <c>tileName: "full"</c>; a template the catalog does not describe
    /// (an older summary) counts when its id ends in <c>-tile-name</c>, as every pack's does.</summary>
    public static bool IsFullTileNameTemplate(NativeGraphicsTemplate template) =>
        template.TileName == "full" || template.TileName.Length == 0 && FullTileNameId.IsMatch(template.TemplateId) && !GraphicsDesignIds.IsDesignTemplateId(template.TemplateId);

    /// <summary><see cref="IsFullTileNameTemplate(NativeGraphicsTemplate)"/> by id: the catalog's word when it lists the id, else the id pattern.</summary>
    public static bool IsFullTileNameTemplate(string templateId, IReadOnlyList<NativeGraphicsTemplate>? catalog) =>
        IsFullTileNameTemplate(templateId, catalog, null);

    /// <summary>As the two-argument overload, and a saved design whose <c>TileName.Variant</c> is "full" counts.</summary>
    public static bool IsFullTileNameTemplate(string templateId, IReadOnlyList<NativeGraphicsTemplate>? catalog, IReadOnlyList<GraphicsDesign>? designs) =>
        designs?.Any(d => d.TemplateId == templateId && d.TileName?.Variant == "full") == true || templateId.Length > 0 && (catalog?.FirstOrDefault(t => t.TemplateId == templateId) is { } known
            ? IsFullTileNameTemplate(known)
            : FullTileNameId.IsMatch(templateId) && !GraphicsDesignIds.IsDesignTemplateId(templateId));

    /// <summary>True for any tile name template (full or compact), for the startup repair.</summary>
    public static bool IsTileNameTemplate(string templateId, IReadOnlyList<NativeGraphicsTemplate>? catalog) =>
        templateId.Length > 0 && (catalog?.FirstOrDefault(t => t.TemplateId == templateId) is { } known
            ? known.TileName.Length > 0 || IsFullTileNameTemplate(known)
            : AnyTileNameId.IsMatch(templateId) && !GraphicsDesignIds.IsDesignTemplateId(templateId));

    /// <summary>The refusal when <paramref name="existing"/> is a Tile names row and <paramref name="template"/> is not a full tile name
    /// template; null otherwise (any row that is not Tile names may take any look).</summary>
    public static string? TemplateRefusal(GraphicsPlaylistRow? existing, NativeGraphicsTemplate template) =>
        existing?.Kind == GraphicsPlaylistRow.TileNames && !IsFullTileNameTemplate(template) ? $"{existing.Name}: {WrongStyle}" : null;

    /// <summary>Why Duplicate is refused for <paramref name="row"/>, or null.</summary>
    public static string? DuplicateRefusal(GraphicsPlaylistRow row) =>
        row.Kind == GraphicsPlaylistRow.TileNames ? $"{row.Name}: {OneRow}" : null;

    /// <summary><paramref name="edited"/> with everything that makes <paramref name="existing"/> a Tile names row put back: its id, kind,
    /// hidden people, slot and scene ties; and nothing a Tile names row cannot carry (a names list, Sources following, Stack, an image,
    /// a data binding, a feed, typed text: each plate's text is its person's, and a typed title would show on a person who has none;
    /// an auto-hide: plates stay until Hide). A row that is not Tile names is returned unchanged.</summary>
    public static GraphicsPlaylistRow Keep(GraphicsPlaylistRow? existing, GraphicsPlaylistRow edited) =>
        existing?.Kind != GraphicsPlaylistRow.TileNames ? edited : edited with {
            Id = existing.Id, Kind = GraphicsPlaylistRow.TileNames, HiddenSourceIds = existing.HiddenSourceIds,
            Slot = existing.Slot, SceneTies = existing.SceneTies, TileCompact = edited.TileCompact, Stack = false, FollowSources = false, Variants = [],
            Image = null, ImagePath = null, DataBinding = null, Feed = null,
            Fields = new Dictionary<string, System.Text.Json.JsonElement>(StringComparer.Ordinal), SourceMappings = new Dictionary<string, string>(StringComparer.Ordinal), PlayOutAfterMs = 0,
        };

    /// <summary>The playlist-save backstop: a row that is the saved Tile names row must still be one (whatever path rebuilt it), and a
    /// changed template must be a full tile name template. Null when <paramref name="next"/> keeps every Tile names row honest.</summary>
    public static string? SaveRefusal(IReadOnlyList<GraphicsPlaylistRow> saved, IReadOnlyList<GraphicsPlaylistRow> next, IReadOnlyList<NativeGraphicsTemplate>? catalog, IReadOnlyList<GraphicsDesign>? designs = null)
    {
        foreach (var before in saved.Where(r => r.Kind == GraphicsPlaylistRow.TileNames))
        {
            if (next.FirstOrDefault(r => r.Id == before.Id) is not { } after) continue;
            if (after.Kind != GraphicsPlaylistRow.TileNames)
                return $"{before.Name} is the Tile names row; it cannot be saved as a {KindLabel(after.Kind)} graphic.";
            if (after.TemplateId != before.TemplateId && after.TemplateId.Length > 0 && !IsFullTileNameTemplate(after.TemplateId, catalog, designs))
                return $"{before.Name}: {WrongStyle}";
            if (after.TileCompact is { } compact && designs?.FirstOrDefault(d => d.TemplateId == compact.TemplateId)?.TileName?.Variant != "compact")
                return $"{before.Name}: the compact plate must be a compact tile name design.";
        }
        return null;
    }

    public static string KindLabel(string kind) => kind switch
    {
        GraphicsPlaylistRow.Guest => "Lower third",
        GraphicsPlaylistRow.Title => "Title",
        GraphicsPlaylistRow.Logo => "Logo",
        GraphicsPlaylistRow.LiveBug => "LIVE bug",
        GraphicsPlaylistRow.Sponsor => "Sponsor card",
        GraphicsPlaylistRow.WebPage => "Web page",
        GraphicsPlaylistRow.Caption => "Caption",
        GraphicsPlaylistRow.TileNames => "Tile names",
        _ => kind,
    };
}
