using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One routed source the resolver may give a plate. <see cref="NeedsSourcesName"/> is true for every person kind but a Zoom
/// participant (a camera's device name is never a person's name).</summary>
public sealed record GraphicsTileNameCandidate(string SourceId, int SlotNumber, bool IsPerson, bool NeedsSourcesName, string? SourcesName, string SourcesTitle, string? ZoomName);

/// <summary><paramref name="Origin"/> is "sources" or "zoom". A person with no title (<see cref="HasTitle"/> false) gets the pack's compact
/// template as their full plate too, so the plate has no empty band.</summary>
public sealed record GraphicsTileNamePlate(string SourceId, int SlotNumber, string Name, string Title, string Origin, IReadOnlyList<string> Flags)
{
    public bool HasTitle => Title.Length > 0;
}

/// <summary><paramref name="Reason"/> is "no-name", "hidden" or "over-limit".</summary>
public sealed record GraphicsTileNameSkip(string SourceId, string Reason);

/// <summary>P4 smart tile names: who gets a plate and what it says. Pure; the shell feeds it the routed people.</summary>
public static class GraphicsTileNames
{
    public const int MaxPlates = 16;
    public const string DeviceName = "device-name", GenericName = "generic-name", EmojiOnly = "emoji-only", Email = "email", TooLong = "too-long";
    public const string FallbackPack = "minimal-line";

    private static readonly Regex Device = new(@"\b(iphone|ipad|android|galaxy|pixel|samsung|macbook|laptop)\b", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex Desktop = new(@"^DESKTOP-[A-Z0-9]+$", RegexOptions.CultureInvariant);
    private static readonly Regex Generic = new(@"^(zoom user|guest|user|unknown|participant)( \d+)?$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex EmailPattern = new(@"[^@\s]+@[^@\s]+\.[A-Za-z]{2,}", RegexOptions.CultureInvariant);

    public static (IReadOnlyList<GraphicsTileNamePlate> Plates, IReadOnlyList<GraphicsTileNameSkip> Skipped) Resolve(
        IEnumerable<GraphicsTileNameCandidate> candidates, IReadOnlyCollection<string> hiddenSourceIds)
    {
        var plates = new List<GraphicsTileNamePlate>(); var skipped = new List<GraphicsTileNameSkip>();
        var hidden = new HashSet<string>(hiddenSourceIds ?? [], StringComparer.Ordinal);
        foreach (var c in candidates.Where(c => c.IsPerson).OrderBy(c => c.SlotNumber).ThenBy(c => c.SourceId, StringComparer.Ordinal))
        {
            var sources = c.SourcesName?.Trim() ?? ""; var zoom = c.ZoomName?.Trim() ?? "";
            string name, title, origin;
            if (sources.Length > 0) (name, title, origin) = (sources, c.SourcesTitle?.Trim() ?? "", "sources");
            else if (!c.NeedsSourcesName && zoom.Length > 0) (name, title, origin) = (zoom, "", "zoom"); // ruling 7: Zoom role labels never become titles
            else { skipped.Add(new(c.SourceId, "no-name")); continue; }
            if (hidden.Contains(c.SourceId)) { skipped.Add(new(c.SourceId, "hidden")); continue; }
            if (plates.Count >= MaxPlates) { skipped.Add(new(c.SourceId, "over-limit")); continue; }
            plates.Add(new(c.SourceId, c.SlotNumber, name, title, origin, JunkFlags(name)));
        }
        return (plates, skipped);
    }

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
