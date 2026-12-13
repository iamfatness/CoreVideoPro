using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One routed source the resolver may give a plate. <see cref="NeedsSourcesName"/> is true for every person kind but a Zoom
/// participant (a camera's device name is never a person's name). <see cref="IsSelf"/> is the CoreVideo user's own Zoom video (the SDK's
/// <c>is_me</c>): it never gets a plate, even when the operator routes it (final review M1).</summary>
public sealed record GraphicsTileNameCandidate(string SourceId, int SlotNumber, bool IsPerson, bool NeedsSourcesName, string? SourcesName, string SourcesTitle, string? ZoomName, bool IsSelf = false, string? RegisteredName = null)
{
    /// <summary>Solo names ruling S15: the person is on Program now (a route of the Program scene shows them, the current active speaker
    /// included). Past the 16-plate cap they always get a plate; the least recently visible others give theirs up.</summary>
    public bool Priority { get; init; }
}

/// <summary><paramref name="Origin"/> is "sources", "mukana" or "zoom". A person with no title (<see cref="HasTitle"/> false) gets the pack's compact
/// template as their full plate too, so the plate has no empty band.</summary>
public sealed record GraphicsTileNamePlate(string SourceId, int SlotNumber, string Name, string Title, string Origin, IReadOnlyList<string> Flags)
{
    public bool HasTitle => Title.Length > 0;
}

/// <summary><paramref name="Reason"/> is "self-view", "no-name", "hidden" or "over-limit".</summary>
public sealed record GraphicsTileNameSkip(string SourceId, string Reason);

/// <summary>One person of the people list. <paramref name="Reason"/> is "", "self-view", "no-name", "hidden", "over-limit", or a staging reason ("video-off",
/// "no-room", or the core's words); <paramref name="TileState"/> is the core's tile state of their plate ("" when none).</summary>
public sealed record GraphicsTilePerson(string SourceId, int SlotNumber, string Label, string Name, string Origin, IReadOnlyList<string> Flags,
    string TileState, bool Hidden, string Reason, string PendingText = "", string AsideName = "")
{
    public bool HasName => Name.Length > 0;
    /// <summary>The name, or the slot label for a person with none.</summary>
    public string Display => Name.Length > 0 ? Name : Label;
    public string OriginText => Origin switch { "sources" => GraphicsOperateWords.OriginSources, "zoom" => GraphicsOperateWords.OriginZoom, "mukana" => GraphicsOperateWords.OriginMukana, _ => "" };
    public IReadOnlyList<string> FlagTexts => [.. Flags.Select(GraphicsTileNames.FlagText).Where(t => t.Length > 0)];
    /// <summary>The core's tile state in words; a plate that steps aside names what it steps aside for (S10, "steps aside for Headline").</summary>
    public string TileStateText => TileState == "lower-third" && AsideName.Length > 0 ? GraphicsOperateWords.StepsAsideFor(AsideName) : GraphicsTileNames.TileStateText(TileState);
    public string ReasonText => Reason switch { "" => "", "no-name" => GraphicsOperateWords.NoName, _ => GraphicsPlayoutService.TileSkipText(Reason) };
    /// <summary>Everything the row shows, as one string: a row is rewritten in place only when this changes.</summary>
    public string Signature => string.Join('\u001f', SourceId, Display, OriginText, string.Join(',', Flags), TileStateText, Hidden ? "1" : "0", ReasonText, PendingText);
}

/// <summary>P4 smart tile names: who gets a plate and what it says. Pure; the shell feeds it the routed people.</summary>
public static class GraphicsTileNames
{
    public const int MaxPlates = 16;
    public const string DeviceName = "device-name", GenericName = "generic-name", EmojiOnly = "emoji-only", Email = "email", TooLong = "too-long";
    public const string FallbackPack = "minimal-line";
    public const string SelfView = "self-view";

    private static readonly Regex Device = new(@"\b(iphone|ipad|android|galaxy|pixel|samsung|macbook|laptop)\b", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex Desktop = new(@"^DESKTOP-[A-Z0-9]+$", RegexOptions.CultureInvariant);
    private static readonly Regex Generic = new(@"^(zoom user|guest|user|unknown|participant)( \d+)?$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex EmailPattern = new(@"[^@\s]+@[^@\s]+\.[A-Za-z]{2,}", RegexOptions.CultureInvariant);

    public static (IReadOnlyList<GraphicsTileNamePlate> Plates, IReadOnlyList<GraphicsTileNameSkip> Skipped) Resolve(
        IEnumerable<GraphicsTileNameCandidate> candidates, IReadOnlyCollection<string> hiddenSourceIds, Func<string, long>? recency = null)
    {
        var plates = new List<GraphicsTileNamePlate>(); var skipped = new List<GraphicsTileNameSkip>();
        var hidden = new HashSet<string>(hiddenSourceIds ?? [], StringComparer.Ordinal);
        var people = candidates.Where(c => c.IsPerson).OrderBy(c => c.SlotNumber).ThenBy(c => c.SourceId, StringComparer.Ordinal).ToArray();
        var chosen = Chosen(people, hidden, recency);
        foreach (var c in people)
        {
            if (c.IsSelf) { skipped.Add(new(c.SourceId, SelfView)); continue; }
            if (Pick(c) is not var (name, title, origin)) { skipped.Add(new(c.SourceId, "no-name")); continue; }
            if (hidden.Contains(c.SourceId)) { skipped.Add(new(c.SourceId, "hidden")); continue; }
            if (!chosen.Contains(c.SourceId)) { skipped.Add(new(c.SourceId, "over-limit")); continue; }
            plates.Add(new(c.SourceId, c.SlotNumber, name, title, origin, JunkFlags(name)));
        }
        return (plates, skipped);
    }

    /// <summary>Who of the nameable people (not the self view, named, not hidden) gets one of the <see cref="MaxPlates"/> plates (S15): the
    /// people on Program first, then the most recently visible (<paramref name="recency"/>, larger = more recent; null = all equal), then
    /// slot order. So past the cap the person on Program, the current active speaker included, always has a plate, and the least recently
    /// visible pre-created plate is the one given up.</summary>
    private static HashSet<string> Chosen(IReadOnlyList<GraphicsTileNameCandidate> people, HashSet<string> hidden, Func<string, long>? recency) =>
        people.Where(c => !c.IsSelf && !hidden.Contains(c.SourceId) && Pick(c) is not null)
            .OrderByDescending(c => c.Priority).ThenByDescending(c => recency?.Invoke(c.SourceId) ?? 0).ThenBy(c => c.SlotNumber)
            .ThenBy(c => c.SourceId, StringComparer.Ordinal).Take(MaxPlates).Select(c => c.SourceId).ToHashSet(StringComparer.Ordinal);

    /// <summary>Sources name and title first, then a registered Mukana name (with the location as title), else the Zoom name (no title: ruling 7), else null (no plate). Every name is <see cref="Clean"/>ed
    /// first, so a name of nothing but control characters is no name.</summary>
    private static (string Name, string Title, string Origin)? Pick(GraphicsTileNameCandidate c)
    {
        var sources = Clean(c.SourcesName); var zoom = NameOnly(Clean(c.ZoomName));
        if (sources.Length > 0) return (sources, Clean(c.SourcesTitle), "sources");
        var registered = Clean(c.RegisteredName); // a Mukana registration: its location is the title (owner answer, spec section 9)
        if (registered.Length > 0) return (registered, Clean(c.SourcesTitle), "mukana");
        if (!c.NeedsSourcesName && zoom.Length > 0) return (zoom, "", "zoom"); // ruling 7: Zoom role labels never become titles
        return null;
    }

    /// <summary>Zoom names are untrusted and land on Program: C0 and C1 control characters and the bidi embeddings, overrides and isolates
    /// (U+202A-U+202E, U+2066-U+2069) are removed, then the ends are trimmed. Right-to-left letters and the plain direction marks stay.</summary>
    public static string Clean(string? text)
    {
        if (string.IsNullOrEmpty(text)) return "";
        var clean = new StringBuilder(text.Length);
        foreach (var ch in text)
            if (!char.IsControl(ch) && ch is not (>= '\u202A' and <= '\u202E') and not (>= '\u2066' and <= '\u2069')) clean.Append(ch);
        return clean.ToString().Trim();
    }

    private static readonly Regex Pin = new(@"^[0-9]{4}$", RegexOptions.CultureInvariant); // ASCII digits only (\d matches any Unicode digit)

    /// <summary>OH guests join Zoom as "Name | PIN | Place"; a plate shows only the name. Splits on '|'; splits on '/' only when a later
    /// segment is exactly a standalone 4-digit PIN (so "AC/DC Fan" and "Ana / Interpreter" stay whole). The first trimmed segment is the
    /// name; if it is empty the cleaned name is returned unchanged. Zoom names only, never an operator-typed Sources name.</summary>
    public static string NameOnly(string cleanedZoomName)
    {
        if (string.IsNullOrEmpty(cleanedZoomName)) return cleanedZoomName ?? "";
        var first = cleanedZoomName.Split('|')[0];
        var slash = first.Split('/');
        if (slash.Length > 1 && slash.Skip(1).Any(s => Pin.IsMatch(s.Trim()))) first = slash[0];
        first = first.Trim();
        return first.Length > 0 ? first : cleanedZoomName;
    }

    /// <summary>Every routed person for the rail and Manage people list, in slot order, each with what the operator needs to see: the name
    /// and where it came from, the junk flags, the core's tile state, and the honest reason when the person has no plate (no name, hidden,
    /// over the limit, or a reason found while staging such as video off or no room). Pure: <paramref name="stagingReasons"/> is by source id,
    /// <paramref name="tileState"/> reads the core's tile state of that person's plate ("" when it has none).</summary>
    public static IReadOnlyList<GraphicsTilePerson> People(IEnumerable<GraphicsTileNameCandidate> candidates, IReadOnlyCollection<string> hiddenSourceIds,
        IReadOnlyDictionary<string, string> stagingReasons, Func<string, string> tileState, Func<string, string>? asideName = null, Func<string, long>? recency = null)
    {
        var hidden = new HashSet<string>(hiddenSourceIds ?? [], StringComparer.Ordinal);
        var people = new List<GraphicsTilePerson>();
        var ordered = candidates.Where(c => c.IsPerson).OrderBy(c => c.SlotNumber).ThenBy(c => c.SourceId, StringComparer.Ordinal).ToArray();
        var chosen = Chosen(ordered, hidden, recency);
        foreach (var c in ordered)
        {
            var label = c.SlotNumber is >= 1 and < 1000 ? "Input " + c.SlotNumber : c.SourceId;
            if (c.IsSelf) { people.Add(new(c.SourceId, c.SlotNumber, label, "", "", [], "", false, SelfView)); continue; }
            if (Pick(c) is not var (name, _, origin)) { people.Add(new(c.SourceId, c.SlotNumber, label, "", "", [], "", false, "no-name")); continue; }
            var flags = JunkFlags(name);
            if (hidden.Contains(c.SourceId)) { people.Add(new(c.SourceId, c.SlotNumber, label, name, origin, flags, "", true, "hidden")); continue; }
            if (!chosen.Contains(c.SourceId)) { people.Add(new(c.SourceId, c.SlotNumber, label, name, origin, flags, "", false, "over-limit")); continue; }
            var reason = stagingReasons.TryGetValue(c.SourceId, out var why) ? why : "";
            var state = reason.Length > 0 ? "" : tileState(c.SourceId);
            people.Add(new(c.SourceId, c.SlotNumber, label, name, origin, flags, state, false, reason,
                AsideName: state == "lower-third" && asideName is not null ? asideName(c.SourceId) : ""));
        }
        return people;
    }

    /// <summary>Ruling 12 (best effort): true when a routed source that is a screen capture has "Zoom" in its name. The shell lists what
    /// Program routes; raw SDK feeds carry no Zoom name overlays, so only a window capture can burn Zoom's names in.</summary>
    public static bool ProgramShowsZoomWindow(IEnumerable<(bool IsScreen, string Name)> programSources) =>
        programSources.Any(s => s.IsScreen && (s.Name ?? "").Contains("Zoom", StringComparison.OrdinalIgnoreCase));

    public static string TileStateText(string state) => state switch
    {
        "too-small" => GraphicsOperateWords.TileTooSmall,
        "not-in-scene" => GraphicsOperateWords.NotInThisScene,
        "lower-third" => GraphicsOperateWords.NamedByLowerThird,
        _ => "", // shown (multi-up or solo), one-up (on screen but not the main picture; armed is said by the chip), not-bound
    };

    public static IReadOnlyList<string> JunkFlags(string name)
    {
        var flags = new List<string>();
        if (Device.IsMatch(name) || Desktop.IsMatch(name)) flags.Add(DeviceName);
        if (Generic.IsMatch(name)) flags.Add(GenericName);
        if (!name.EnumerateRunes().Any(Rune.IsLetterOrDigit)) flags.Add(EmojiOnly);
        if (EmailPattern.IsMatch(name)) flags.Add(Email);
        if (new StringInfo(name).LengthInTextElements > 40) flags.Add(TooLong);
        return flags;
    }

    public static string FlagText(string flag) => flag switch
    {
        DeviceName => "Looks like a device name",
        GenericName => "Generic Zoom name",
        EmojiOnly => "No letters",
        Email => "An email address",
        TooLong => "Over 40 characters",
        _ => "",
    };

    /// <summary>Where a Tile names row's look came from (Task 8.1, owner ruling 2026-12-03), in the order they are tried.</summary>
    public const string LookRow = "row", LookShow = "show", LookStyle = "style", LookFallback = "fallback";

    /// <summary>Ruling 9 and Task 8.1 (owner ruling 2026-12-03: Tile names follow the show's look or the row's own saved style, never
    /// plain text). The row stores only the full template; the compact one is the same pack's. In order:
    /// <list type="number">
    /// <item><see cref="LookRow"/>: the row's own look: a designed pair, a full tile name template (<c>Chosen</c>), or any template of a
    /// pack that has a tile name pair (that pack's pair).</item>
    /// <item><see cref="LookShow"/>: the show's look (<see cref="ShowPack"/>): the pack most of the show's guest and lower third rows use.</item>
    /// <item><see cref="LookStyle"/>: the row's customised style (<see cref="IsCustomStyle"/>) on the fallback pack's plates (<see cref="Overrides"/> carries its colours).</item>
    /// <item><see cref="LookFallback"/>: the fallback pack in the show palette.</item>
    /// </list>
    /// Every shipped pack's plates draw a band behind the name (the native band rule) and <see cref="PlatePalette"/> keeps every plate
    /// colour at least 25 % opaque, so none of these is bare text.
    /// <paramref name="show"/> is the show's playlist (the row may be in it).</summary>
    public static (string Full, int FullVersion, string Compact, int CompactVersion, bool Chosen, string Pack, string Look) Templates(
        GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<GraphicsPlaylistRow> show)
    {
        if (row.TileCompact is { } pinned && GraphicsDesignIds.IsDesignTemplateId(row.TemplateId))
            return (row.TemplateId, row.TemplateVersion, pinned.TemplateId, pinned.TemplateVersion, true, "", LookRow);
        var current = Template(row.TemplateId, row.TemplateVersion, catalog);
        var chosen = current?.TileName == "full";
        var own = current?.Pack?.Id is { Length: > 0 } id ? id : null;
        string pack, look;
        if (own is not null && HasPair(own, catalog)) (pack, look) = (own, LookRow);
        else if (chosen) (pack, look) = (FallbackPack, LookRow); // a full tile name look of no pack: its compact is the fallback's
        else if (ShowPack(show, catalog) is { } shown) (pack, look) = (shown, LookShow);
        else (pack, look) = (FallbackPack, IsCustomStyle(row.Style) ? LookStyle : LookFallback);
        var (full, compact) = (PairTemplate(pack, "full", catalog), PairTemplate(pack, "compact", catalog));
        var fullId = chosen ? current!.TemplateId : full?.TemplateId ?? pack + "-tile-name";
        var fullVersion = chosen ? current!.TemplateVersion : full?.TemplateVersion ?? 1;
        return (fullId, fullVersion, compact?.TemplateId ?? pack + "-tile-name-compact", compact?.TemplateVersion ?? 1, chosen, pack, look);
    }

    /// <summary>The show's look for Tile names (Task 8.1 b; fix round 1, I3: the one rule for "the show's pack"): among the show's guest rows
    /// and rows whose template is a lower third, the pack most of them use, counting only packs with a tile name pair; ties go to the
    /// smaller pack id (ordinal). Row order never matters. Null when no such row exists (a design or curated look has no pack).</summary>
    public static string? ShowPack(IReadOnlyList<GraphicsPlaylistRow> show, IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        string? PackOf(GraphicsPlaylistRow r) =>
            Template(r.Image?.TemplateId ?? r.TemplateId, r.Image?.TemplateVersion ?? r.TemplateVersion, catalog) is { Pack.Id: { Length: > 0 } id } t &&
            (r.Kind == GraphicsPlaylistRow.Guest || t.Family == "lower-third") ? id : null;
        return (show ?? []).Where(r => r.Kind != GraphicsPlaylistRow.TileNames).Select(PackOf).OfType<string>()
            .GroupBy(id => id, StringComparer.Ordinal).Where(g => HasPair(g.Key, catalog))
            .OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal).Select(g => g.Key).FirstOrDefault();
    }

    /// <summary>The palette overrides a Tile names row's plates carry (row override -> show palette -> pack default, as every row): the row's
    /// own <see cref="GraphicsPlaylistRow.BrandOverrides"/>, and, when the look is the row's saved style (<see cref="LookStyle"/>), that style's
    /// colours beneath them (<see cref="StyleOverrides"/>). Null when there are none.</summary>
    public static IReadOnlyDictionary<string, string>? Overrides(GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<GraphicsPlaylistRow> show)
    {
        if (Templates(row, catalog, show).Look != LookStyle) return row.BrandOverrides;
        var merged = StyleOverrides(row.Style).ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        foreach (var (token, value) in row.BrandOverrides ?? new Dictionary<string, string>()) merged[token] = value;
        return merged;
    }

    /// <summary>A saved style as palette roles: background (with its opacity) as the plate (<c>brand.primary</c>) and the band
    /// (<c>brand.surface</c>, which minimal-line's plates draw on), the name and title colours as <c>brand.onPrimary</c> and
    /// <c>brand.onPrimaryMuted</c>, the accent as <c>brand.accent</c>. Font and sizes are not palette roles: a pack's plates draw with
    /// their own (gap reported in Task 8.1).</summary>
    public static IReadOnlyDictionary<string, string> StyleOverrides(LowerThirdAppearance style)
    {
        var tokens = GraphicsPaletteMigration.AppearanceTokens(style).ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        tokens[GraphicsPalette.Surface] = tokens[GraphicsPalette.Primary];
        return tokens;
    }

    /// <summary>Fix round 1, I2 (coordinator ruling): a row's style counts as its look (step c) only when it is valid and differs from the
    /// style a new row gets (<c>new LowerThirdAppearance()</c>, which is what every row without one deserializes to). A default style
    /// leaves the show's own palette in charge (per-show palette ruling, 2026-11-27).</summary>
    public static bool IsCustomStyle(LowerThirdAppearance style) => style.IsValid && style != DefaultStyle;
    private static readonly LowerThirdAppearance DefaultStyle = new();

    /// <summary>The least opaque a plate colour may be: 25 % (0x40), the pack lint's band rule.</summary>
    public const int MinimumPlateAlpha = 0x40;

    /// <summary>The palette a Tile names plate carries (row override -> show palette, with its saved style's colours when that is its look),
    /// with every plate colour (not the on-colours, which are text) raised to at least 25 % opaque (fix round 1, I1, coordinator ruling: a
    /// plate's band is never less than 25 % opaque, whatever the style or palette). The colour is kept; only its alpha is raised. Tokens the
    /// palette leaves out fall to the pack default in the core, which the pack lint holds to the same 25 %.</summary>
    public static IReadOnlyDictionary<string, string> PlatePalette(GraphicsPalette effective, GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<GraphicsPlaylistRow> show) =>
        ClampPlate(effective.Resolve(Overrides(row, catalog, show)));

    /// <summary>Raises every plate colour of a resolved palette below <see cref="MinimumPlateAlpha"/> to it; on-colours are left alone.</summary>
    public static IReadOnlyDictionary<string, string> ClampPlate(IReadOnlyDictionary<string, string> resolved)
    {
        var clamped = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var (token, value) in resolved)
            clamped[token] = !GraphicsPalette.OnColourPlates.ContainsKey(token) && GraphicsPalette.IsColor(value) &&
                int.Parse(value.AsSpan(7, 2), System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture) < MinimumPlateAlpha
                ? value[..7].ToUpperInvariant() + MinimumPlateAlpha.ToString("X2", System.Globalization.CultureInfo.InvariantCulture) : value;
        return clamped;
    }

    /// <summary>What the Tile name style picker says while the row has not chosen a look (Task 8.1): which look its plates use and why.</summary>
    public static string LookText(string look, string packName) => look switch
    {
        LookShow => $"Following the show's look: {packName}",
        LookStyle => $"Your saved colours on {packName}",
        LookFallback => $"{packName} (no look chosen)",
        _ => GraphicsOperateWords.ChooseTileNameStyle,
    };

    private static NativeGraphicsTemplate? Template(string templateId, int version, IReadOnlyList<NativeGraphicsTemplate> catalog) =>
        templateId.Length == 0 ? null : catalog.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) ?? catalog.FirstOrDefault(t => t.TemplateId == templateId);

    private static NativeGraphicsTemplate? PairTemplate(string packId, string kind, IReadOnlyList<NativeGraphicsTemplate> catalog) =>
        catalog.Where(t => t.TileName == kind && t.Pack?.Id == packId && t.TemplateId.StartsWith(packId + "-tile-name", StringComparison.Ordinal))
            .OrderByDescending(t => t.TemplateVersion).FirstOrDefault();

    private static bool HasPair(string packId, IReadOnlyList<NativeGraphicsTemplate> catalog) =>
        PairTemplate(packId, "full", catalog) is not null && PairTemplate(packId, "compact", catalog) is not null;

    public static GraphicsPlaylistEntry Entry(GraphicsPlaylistRow row, GraphicsTileNamePlate plate) =>
        new(row.Id, plate.SourceId, plate.Name, plate.Title) { SlotNumber = plate.SlotNumber };
}
