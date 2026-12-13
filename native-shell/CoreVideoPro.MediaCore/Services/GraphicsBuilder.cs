using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>What an author can make in the Graphics tab's Design mode, in the operator's words.
/// One choice narrows the installed templates to a family and decides the playlist row kind the
/// result is saved as (titler spec: "Basic designer so authors can go beyond auto lower-thirds").</summary>
public sealed record GraphicsBuilderKind(string Id, string Label, string Family, string Blurb, string RowKind);

/// <summary>Pure decisions behind the template-first graphic builder (Design mode, #1076 slice 3).
/// No UI, no native calls: the builder control feeds it the workspace draft and the current playlist
/// and saves what comes back through <see cref="GraphicsWorkspaceLibrary.SavePlaylistAsync"/>.</summary>
public static partial class GraphicsBuilder
{
    public const string SponsorKindId = "sponsor";

    public static IReadOnlyList<GraphicsBuilderKind> Kinds { get; } = [
        new("lower-third", "Lower third", "lower-third", "A name and title over the picture. Can follow whoever is on Program.", GraphicsPlaylistRow.Guest),
        new("title", "Title", "title", "A heading for the top of the show, a segment or a thank-you.", GraphicsPlaylistRow.Title),
        new("bug", "Logo or bug", "bug", "Your logo in a corner, with an optional LIVE tag.", GraphicsPlaylistRow.Logo),
        new("clock", "Clock or countdown", "clock", "Time of day, a countdown to air, or elapsed time.", GraphicsPlaylistRow.LiveBug),
        new(SponsorKindId, "Sponsor card", "", "A full-frame image you already have (PNG or JPG).", GraphicsPlaylistRow.Sponsor),
    ];

    /// <summary>The Tile names editor (owner requirement 2026-11-30): only the Tile names row opens it, and it is never offered for a
    /// new graphic (a show has one Tile names row). Its looks are the catalog's full tile name templates, one per pack
    /// (<see cref="GraphicsTileNamesLook"/>).</summary>
    public static GraphicsBuilderKind TileNamesKind { get; } = new("tile-names", "Tile names", "lower-third",
        "One name plate per person on Program, solo or multi-up: on each person's tile, or the full plate in a solo shot. Pick its look, colours, place in the tile, size and motion.", GraphicsPlaylistRow.TileNames);

    public static GraphicsBuilderKind? Kind(string id) => id == TileNamesKind.Id ? TileNamesKind : Kinds.FirstOrDefault(k => k.Id == id);

    /// <summary>The kind a saved row belongs to, so editing it reopens the right shelf. The Tile names row opens the Tile names editor.</summary>
    public static GraphicsBuilderKind KindOf(GraphicsPlaylistRow row, NativeGraphicsState? state)
    {
        if (row.Kind == GraphicsPlaylistRow.TileNames) return TileNamesKind;
        if (row.Image is not null || (row.Kind == GraphicsPlaylistRow.Sponsor && row.TemplateId.Length == 0)) return Kinds[4];
        var family = state?.Templates.FirstOrDefault(t => t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion)?.Family
            ?? (row.TemplateId is "compact-solid" or "minimal-accent" or "broadcast" ? "lower-third" : "");
        return Kinds.FirstOrDefault(k => k.Family.Length > 0 && k.Family == family)
            ?? Kinds.FirstOrDefault(k => k.RowKind == row.Kind) ?? Kinds[0];
    }

    /// <summary>Installed templates for a kind, newest version of each id, name order. Sponsor
    /// cards are images, never templates. Designs are left out: they are listed once, under Your
    /// designs (#1087 N3). Tile name plates are the Tile names editor's only looks and are offered
    /// nowhere else (a full plate for Tile names; the compact one is never chosen, it follows the pack).</summary>
    public static IReadOnlyList<NativeGraphicsTemplate> TemplatesFor(GraphicsBuilderKind kind, NativeGraphicsState? state)
    {
        if (state is null || kind.Family.Length == 0) return [];
        var tileNames = kind.Id == TileNamesKind.Id;
        return state.Templates.Where(t => t.Family == kind.Family && !GraphicsDesignIds.IsDesignTemplateId(t.TemplateId) &&
                (tileNames ? GraphicsTileNamesEdits.IsFullTileNameTemplate(t) : !GraphicsTileNamesEdits.IsTileNameTemplate(t.TemplateId, [t])))
            .GroupBy(t => t.TemplateId, StringComparer.Ordinal).Select(g => g.OrderByDescending(t => t.TemplateVersion).First())
            .OrderBy(t => t.Name, StringComparer.CurrentCultureIgnoreCase).ToArray();
    }

    /// <summary>F1..F12 not taken by another row, lowest first; "" when all twelve are used.</summary>
    public static string NextFreeHotkey(IEnumerable<GraphicsPlaylistRow> rows, string? exceptRowId = null)
    {
        var taken = rows.Where(r => r.Id != exceptRowId).Select(r => r.Hotkey).ToHashSet(StringComparer.Ordinal);
        return Enumerable.Range(1, 12).Select(n => "F" + n).FirstOrDefault(k => !taken.Contains(k)) ?? "";
    }

    /// <summary>A playlist id from a display name: lower-case a-z0-9 and dashes, 1..48 chars,
    /// starting with a letter, unique among <paramref name="rows"/>.</summary>
    public static string NewRowId(string name, IEnumerable<GraphicsPlaylistRow> rows)
    {
        var chars = name.ToLowerInvariant().Select(c => c is (>= 'a' and <= 'z') or (>= '0' and <= '9') ? c : '-').ToArray();
        var slug = string.Join('-', new string(chars).Split('-', StringSplitOptions.RemoveEmptyEntries));
        slug = slug.TrimStart('-', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9');
        if (slug.Length == 0) slug = "graphic";
        if (slug.Length > 40) slug = slug[..40].TrimEnd('-');
        var used = rows.Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
        if (!used.Contains(slug)) return slug;
        for (var n = 2; ; n++) { var candidate = $"{slug}-{n}"; if (!used.Contains(candidate)) return candidate; }
    }

    public static NativeGraphicsClockConfiguration? DefaultClock(NativeGraphicsTemplate template)
    {
        if (template.TemplateId == "studio-hour-countdown") return new() { Mode = "countdown", DurationSeconds = 300 };
        if (template.Definition is { ValueKind: JsonValueKind.Object } definition &&
            definition.TryGetProperty("metadata", out var metadata) && metadata.ValueKind == JsonValueKind.Object &&
            metadata.TryGetProperty("countdownSeconds", out var duration) && duration.ValueKind == JsonValueKind.Number &&
            duration.TryGetInt32(out var seconds) && seconds is >= 1 and <= 86400)
            return new() { Mode = "countdown", Format = "ms", DurationSeconds = seconds };
        return null;
    }

    /// <summary>The row a finished draft saves as. <paramref name="existing"/> keeps its id (so
    /// shot layouts that name it survive), its chosen image path, its slot settings (P2) and its
    /// scene ties (P3): the Builder and a design re-pin edit the graphic, never where it plays
    /// (final review I3). Ties a changed row can no longer keep (an "Only in" row that gained a
    /// names list or became a Guest row) are kept as they are, so the playlist save refuses with
    /// <see cref="GraphicsSceneTieRules.SaveRefusal"/> instead of silently dropping them.</summary>
    public static GraphicsPlaylistRow RowFrom(GraphicsBuilderKind kind, NativeGraphicsTemplate template, NativeGraphicsDraft draft,
        string name, string hotkey, int playOutAfterMs, bool followSources, IReadOnlyList<GraphicsPlaylistRow> rows, GraphicsPlaylistRow? existing = null,
        NativeGraphicsAnimations? motion = null, IReadOnlyList<GraphicsPlaylistVariant>? variants = null, NativeGraphicsClockConfiguration? clock = null,
        double? motionSpeed = null)
    {
        var list = variants ?? [];
        // A Tile names row stays one (owner bug 2026-11-30): no names list, no Sources following; its kind, hidden people, slot and
        // ties are put back by GraphicsTileNamesEdits.Keep below. Callers refuse a look that is not a tile name style first.
        var tileNames = existing?.Kind == GraphicsPlaylistRow.TileNames || kind.RowKind == GraphicsPlaylistRow.TileNames;
        if (tileNames) { list = []; followSources = false; playOutAfterMs = 0; } // plates never auto-hide
        if (list.Count > 0) followSources = false; // a names list is the binding
        if (existing?.Feed is not null) { list = []; followSources = false; } // a feed row's text is the feed's or typed (KeepBindings)
        var fields = draft.Fields.ValueKind == JsonValueKind.Object
            ? draft.Fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal)
            : new Dictionary<string, JsonElement>(StringComparer.Ordinal);
        var trimmed = name.Trim(); if (trimmed.Length == 0) trimmed = template.Name; if (trimmed.Length > 128) trimmed = trimmed[..128];
        // A feed row (Q&A question, Headline) stays a Title on any look: a feed is valid on a Title only, and dropping it silently would
        // cut the ohg.gfx.* actions and the Mukana questions off the row (review round 2).
        var rowKind = tileNames ? GraphicsPlaylistRow.TileNames
            : existing?.Feed is not null ? GraphicsPlaylistRow.Title
            : kind.Family == "lower-third" ? (followSources ? GraphicsPlaylistRow.Guest : GraphicsPlaylistRow.Title) : kind.RowKind;
        var hasClock = template.Family == "clock" || template.Fields.Any(f => f.Id == "time");
        if (hasClock) clock ??= existing?.Clock ?? DefaultClock(template);
        return KeepBindings(existing, template, GraphicsTileNamesEdits.Keep(existing, new GraphicsPlaylistRow {
            Id = existing?.Id ?? NewRowId(trimmed, rows),
            Kind = rowKind, Name = trimmed,
            Hotkey = GraphicsPlaylistRow.ValidHotkey(hotkey) ? hotkey : "",
            PlayOutAfterMs = GraphicsPlaylistRow.PlayOutAfterChoices.Contains(playOutAfterMs) ? playOutAfterMs : 0,
            TemplateId = template.TemplateId, TemplateVersion = template.TemplateVersion,
            Fields = fields, Style = draft.Style, BrandOverrides = draft.Declarative ? draft.BrandOverrides : null, Image = draft.Image, ImagePath = existing?.ImagePath,
            SourceMappings = existing?.SourceMappings.Where(mapping => template.Fields.Any(field => field.Id == mapping.Key && GraphicsMappedValues.Eligible(field))).ToDictionary(StringComparer.Ordinal) ?? new(StringComparer.Ordinal),
            FollowSources = rowKind == GraphicsPlaylistRow.Guest, ShowClock = hasClock, Motion = motion, Variants = list,
            MotionSpeed = motionSpeed is { } speed && speed != 1 && GraphicsPlaylistRow.ValidSpeed(speed) ? speed : null,
            // A plate placement is an anchor inside the tile, the minimum inset and S / M / L: a frame position from a drag or the
            // safe-area snap is never saved for Tile names (the core would read x / y as insets inside a small tile).
            Placement = tileNames ? PlateOverride(draft.Placement, template)
                : draft.Placement is { IsValid: true } p && !PlacementEquals(p, template.DefaultPlacement) ? p : null,
            Clock = hasClock && clock is { IsValid: true } ? clock : null,
            // A Tile names slot belongs to Tile names rows only; any other kept slot stays.
            Slot = existing?.Slot is { } slot && (slot != GraphicsSlots.TileNames || rowKind == GraphicsPlaylistRow.TileNames) ? slot : existing is null && fields.ContainsKey("score-a") && fields.ContainsKey("score-b") ? GraphicsSlots.Scoreboard : null,
            Stack = existing?.Stack ?? false,
            SceneTies = existing?.SceneTies,
        }));
    }

    private static NativeGraphicsPlacement? PlateOverride(NativeGraphicsPlacement? placement, NativeGraphicsTemplate template)
    {
        var plate = GraphicsTileNamesLook.Normalize(placement is { IsValid: true } ? placement : template.DefaultPlacement);
        var standard = GraphicsTileNamesLook.Normalize(template.DefaultPlacement);
        return PlacementEquals(plate, standard) ? null : plate;
    }

    /// <summary>Rows with <paramref name="row"/> inserted or replaced by id; a new row goes before
    /// the sponsor placeholder (if any) so F-key order reads top to bottom.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> Upsert(IReadOnlyList<GraphicsPlaylistRow> rows, GraphicsPlaylistRow row)
    {
        // The saved row's F-key moves to it from any other row (as graphics.playlist.hotkey.set does): two rows on one
        // key made the Builder's hotkey list throw and crash the app (2026-11-02).
        var list = rows.Select(r => r.Id != row.Id && row.Hotkey.Length > 0 && r.Hotkey == row.Hotkey ? r with { Hotkey = "" } : r).ToList();
        var index = list.FindIndex(r => r.Id == row.Id);
        if (index >= 0) { list[index] = row; return list; }
        var sponsor = list.FindIndex(r => r.Kind == GraphicsPlaylistRow.Sponsor && r.TemplateId.Length == 0 && r.Image is null);
        if (sponsor >= 0) list.Insert(sponsor, row); else list.Add(row);
        return list;
    }

    /// <summary>Who owns each F-key, for the hotkey picker's labels. First row wins, so an older show file holding a
    /// duplicate key still renders instead of throwing.</summary>
    public static IReadOnlyDictionary<string, string> HotkeyOwners(IEnumerable<GraphicsPlaylistRow> rows, string? exceptRowId = null)
    {
        var owners = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var row in rows) if (row.Hotkey.Length > 0 && row.Id != exceptRowId) owners.TryAdd(row.Hotkey, row.Name);
        return owners;
    }

    public static bool PlacementEquals(NativeGraphicsPlacement? a, NativeGraphicsPlacement? b) =>
        a is null ? b is null : b is not null && a.Anchor == b.Anchor && Math.Abs(a.X - b.X) < .5 && Math.Abs(a.Y - b.Y) < .5 && Math.Abs(a.Scale - b.Scale) < .005;
    /// <summary>Typefaces every Windows 10/11 install has (the compositor rasterizes with
    /// DirectWrite; a missing family would silently fall back, so only safe names are offered).</summary>
    public static IReadOnlyList<string> TypefaceChoices { get; } = ["Segoe UI", "Segoe UI Semibold", "Bahnschrift", "Arial", "Verdana", "Trebuchet MS", "Georgia", "Cambria", "Consolas"];
    public static IReadOnlyList<(string Id, string Label)> AnchorChoices { get; } = [
        ("upper-left", "Top left"), ("upper-center", "Top center"), ("upper-right", "Top right"),
        ("center-left", "Middle left"), ("center", "Center"), ("center-right", "Middle right"),
        ("lower-left", "Bottom left"), ("lower-center", "Bottom center"), ("lower-right", "Bottom right")];

    /// <summary>Operator-facing motion presets. "Default" leaves the row's Motion null so the
    /// playout default applies; slides come in from and leave toward the same edge.</summary>
    public static IReadOnlyList<(string Id, string Label)> MotionPresets { get; } = [
        ("default", "Fade (default)"), ("cut", "Cut"), ("slide-left", "Slide in from left"), ("slide-right", "Slide in from right"),
        ("slide-up", "Slide up from below"), ("slide-down", "Slide down from above")];
    public static IReadOnlyList<(string Label, int Ms)> MotionSpeeds { get; } = [("Quick", 150), ("Normal", 300), ("Slow", 600)];

    public static NativeGraphicsAnimations? MotionFor(string presetId, int durationMs)
    {
        var ms = Math.Clamp(durationMs, 0, 3000);
        switch (presetId) {
            case "cut": return new() { In = new() { Type = "none" }, Out = new() { Type = "none" } };
            case "slide-left": case "slide-right": case "slide-up": case "slide-down": {
                var direction = presetId[6..];
                return new() { In = new() { Type = "slide", Direction = direction, DurationMs = ms, Easing = "ease-out" },
                    Out = new() { Type = "slide", Direction = direction, DurationMs = Math.Max(0, ms * 2 / 3), Easing = "ease-in" } };
            }
            default: return null;
        }
    }

    /// <summary>The preset and speed a saved row's motion came from (round trip for editing).</summary>
    public static (string PresetId, int Ms) MotionPresetOf(NativeGraphicsAnimations? motion)
    {
        if (motion is null) return ("default", 300);
        if (motion.In.Type == "none") return ("cut", 300);
        if (motion.In.Type == "slide") return ("slide-" + motion.In.Direction, (int)Math.Round(motion.In.DurationMs));
        return ("default", (int)Math.Round(motion.In.DurationMs));
    }

    /// <summary>Names list text → variants. One line per name; the title follows the first
    /// comma, tab or semicolon (so a two-column CSV pastes straight in). A first line reading
    /// "name,title" (any case) is a header and skipped. Quotes around a cell are stripped.
    /// Ids are slugs of the name, made unique; <paramref name="existing"/> keeps ids for names
    /// already in the list so an on-air variant survives a re-save.</summary>
    public static IReadOnlyList<GraphicsPlaylistVariant> ParseNamesList(string text, IReadOnlyList<GraphicsPlaylistVariant>? existing = null, IReadOnlyCollection<string>? variableIds = null)
    {
        var result = new List<GraphicsPlaylistVariant>(); var used = new HashSet<string>(StringComparer.Ordinal);
        // A WinUI TextBox hands each line break back as a lone '\r' (edit round trip, 2026-11-30): every break style splits a line.
        var lines = GraphicsTextLines.Split(text);
        var columns = NameListColumns(lines, variableIds);
        var first = true;
        foreach (var raw in lines) {
            var line = raw.Trim(); if (line.Length == 0) continue;
            if (first && columns is not null) { first = false; continue; }
            string name, title;
            var cells = new Dictionary<string, string>(StringComparer.Ordinal);
            if (columns is not null) {
                var values = ReadNameListCells(line);
                if (values is null) continue;
                name = values[0].Value;
                title = values.Count > 1 ? values[1].Value : "";
                for (var i = 2; i < Math.Min(columns.Length, values.Count); i++) {
                    var cell = values[i];
                    if (columns[i] is { } key && (cell.Quoted || cell.Value.Length > 0))
                        cells[key] = cell.Value.Length <= 4096 ? cell.Value : cell.Value[..4096];
                }
            } else
            if (line[0] == '"' && ClosingQuote(line) is > 0 and var close) {
                // A quoted first cell may itself contain the separator ("Lovelace, Ada", Analyst).
                name = line[1..close].Replace("\"\"", "\"").Trim();
                var rest = line[(close + 1)..].TrimStart();
                title = Unquote(rest.Length > 0 && rest[0] is ',' or '\t' or ';' ? rest[1..] : rest);
            } else {
                var cut = line.IndexOfAny([',', '\t', ';']);
                name = Unquote(cut < 0 ? line : line[..cut]); title = Unquote(cut < 0 ? "" : line[(cut + 1)..]);
            }
            if (first && name.Equals("name", StringComparison.OrdinalIgnoreCase) && title.Equals("title", StringComparison.OrdinalIgnoreCase)) { first = false; continue; }
            first = false;
            if (name.Length == 0) continue;
            if (name.Length > 128) name = name[..128]; if (title.Length > 256) title = title[..256];
            var id = existing?.FirstOrDefault(v => v.Name == name && !used.Contains(v.Id))?.Id ?? NewRowId(name, []);
            var baseId = id; for (var n = 2; used.Contains(id); n++) id = $"{baseId}-{n}";
            used.Add(id); result.Add(new() { Id = id, Name = name, Title = title, Cells = cells });
            if (result.Count == 64) break;
        }
        return result;
    }
    private static int ClosingQuote(string line)
    {
        for (var i = 1; i < line.Length; i++) {
            if (line[i] != '"') continue;
            if (i + 1 < line.Length && line[i + 1] == '"') { i++; continue; } // escaped quote
            return i;
        }
        return -1;
    }
    private static string Unquote(string cell) { cell = cell.Trim(); return cell.Length >= 2 && cell[0] == '"' && cell[^1] == '"' ? cell[1..^1].Replace("\"\"", "\"").Trim() : cell; }

    /// <summary>Variants → the text the builder shows (round trip of <see cref="ParseNamesList"/>).</summary>
    public static string NamesListText(IReadOnlyList<GraphicsPlaylistVariant> variants) =>
        WriteNameListCells(variants);

    /// <summary>A row's saved fields as the object element the workspace draft expects.</summary>
    public static JsonElement FieldsElement(GraphicsPlaylistRow row) => JsonSerializer.SerializeToElement(row.Fields);
}
