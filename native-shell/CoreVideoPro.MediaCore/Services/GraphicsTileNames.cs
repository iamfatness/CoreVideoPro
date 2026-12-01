using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One routed source the resolver may give a plate. <see cref="NeedsSourcesName"/> is true for every person kind but a Zoom
/// participant (a camera's device name is never a person's name). <see cref="IsSelf"/> is the CoreVideo user's own Zoom video (the SDK's
/// <c>is_me</c>): it never gets a plate, even when the operator routes it (final review M1).</summary>
public sealed record GraphicsTileNameCandidate(string SourceId, int SlotNumber, bool IsPerson, bool NeedsSourcesName, string? SourcesName, string SourcesTitle, string? ZoomName, bool IsSelf = false)
{
    /// <summary>Solo names ruling S15: the person is on Program now (a route of the Program scene shows them, the current active speaker
    /// included). Past the 16-plate cap they always get a plate; the least recently visible others give theirs up.</summary>
    public bool Priority { get; init; }
}

/// <summary><paramref name="Origin"/> is "sources" or "zoom". A person with no title (<see cref="HasTitle"/> false) gets the pack's compact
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
    public string OriginText => Origin switch { "sources" => GraphicsOperateWords.OriginSources, "zoom" => GraphicsOperateWords.OriginZoom, _ => "" };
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

    /// <summary>Sources name and title first, else the Zoom name (no title: ruling 7), else null (no plate). Every name is <see cref="Clean"/>ed
    /// first, so a name of nothing but control characters is no name.</summary>
    private static (string Name, string Title, string Origin)? Pick(GraphicsTileNameCandidate c)
    {
        var sources = Clean(c.SourcesName); var zoom = Clean(c.ZoomName);
        if (sources.Length > 0) return (sources, Clean(c.SourcesTitle), "sources");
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

    /// <summary>Ruling 9: the row stores only the full template; the compact one is the same pack's. A row whose template is not a
    /// tile-name template (<c>Chosen</c> false) uses its pack's pair, or minimal-line's when it has no pack.</summary>
    public static (string Full, int FullVersion, string Compact, int CompactVersion, bool Chosen) Templates(GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        if (row.TileCompact is { } pinned && GraphicsDesignIds.IsDesignTemplateId(row.TemplateId))
            return (row.TemplateId, row.TemplateVersion, pinned.TemplateId, pinned.TemplateVersion, true);
        var current = row.TemplateId.Length == 0 ? null : catalog.FirstOrDefault(t => t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion)
            ?? catalog.FirstOrDefault(t => t.TemplateId == row.TemplateId);
        var chosen = current?.TileName == "full";
        var pack = current?.Pack?.Id is { Length: > 0 } id ? id : FallbackPack;
        NativeGraphicsTemplate? Find(string packId, string kind) => catalog.Where(t => t.TileName == kind && t.Pack?.Id == packId && t.TemplateId.StartsWith(packId + "-tile-name", StringComparison.Ordinal))
            .OrderByDescending(t => t.TemplateVersion).FirstOrDefault();
        (NativeGraphicsTemplate? Full, NativeGraphicsTemplate? Compact) For(string packId) => (Find(packId, "full"), Find(packId, "compact"));
        var (full, compact) = For(pack);
        if (full is null || compact is null) { pack = FallbackPack; (full, compact) = For(pack); }
        var fullId = chosen ? current!.TemplateId : full?.TemplateId ?? pack + "-tile-name";
        var fullVersion = chosen ? current!.TemplateVersion : full?.TemplateVersion ?? 1;
        return (fullId, fullVersion, compact?.TemplateId ?? pack + "-tile-name-compact", compact?.TemplateVersion ?? 1, chosen);
    }

    public static GraphicsPlaylistEntry Entry(GraphicsPlaylistRow row, GraphicsTileNamePlate plate) =>
        new(row.Id, plate.SourceId, plate.Name, plate.Title) { SlotNumber = plate.SlotNumber };
}
