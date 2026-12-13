using System.Globalization;
using System.Text;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

public enum NameOrigin { Typed, Mukana, Zoom }

/// <summary>
/// The default on-air names and secondary lines for the current inputs (#1425): the Mukana registered name, else the
/// cleaned Zoom name. Operator-typed text layers over it and is never written into it.
/// </summary>
public sealed record OnAirNameBook(
    IReadOnlyDictionary<string, string> DefaultNames,
    IReadOnlyDictionary<string, string> DefaultLines,
    IReadOnlyDictionary<string, MukanaNameMatch> Matches,
    IReadOnlyDictionary<string, IReadOnlyList<int>> Ambiguous,
    string Signature)
{
    public static OnAirNameBook Empty { get; } = new(
        new Dictionary<string, string>(), new Dictionary<string, string>(), new Dictionary<string, MukanaNameMatch>(),
        new Dictionary<string, IReadOnlyList<int>>(), "");

    public string DefaultName(string? sourceId, string raw) =>
        sourceId is not null && DefaultNames.TryGetValue(sourceId, out var n) ? n : raw;

    public string DefaultLine(string? sourceId, string derived) =>
        sourceId is not null && DefaultLines.TryGetValue(sourceId, out var l) ? l : derived;

    public NameOrigin Origin(string? sourceId, IReadOnlyDictionary<string, string> typed)
    {
        if (sourceId is null) return NameOrigin.Zoom;
        if (typed.TryGetValue(sourceId, out var t) && !string.IsNullOrWhiteSpace(t)) return NameOrigin.Typed;
        return Matches.TryGetValue(sourceId, out var m) && !string.IsNullOrWhiteSpace(m.Name)
            ? NameOrigin.Mukana : NameOrigin.Zoom;
    }

    public IReadOnlyDictionary<string, string> Effective(IReadOnlyDictionary<string, string> typed)
    {
        var map = new Dictionary<string, string>(DefaultNames, StringComparer.Ordinal);
        foreach (var kv in typed)
            if (!string.IsNullOrWhiteSpace(kv.Value)) map[kv.Key] = kv.Value;
        return map;
    }
}

public static class OnAirNames
{
    public static OnAirNameBook Build(IReadOnlyList<MukanaNameCandidate> candidates, MukanaNameResult mukana, bool enabled)
    {
        var names = new Dictionary<string, string>(StringComparer.Ordinal);
        var lines = new Dictionary<string, string>(StringComparer.Ordinal);
        var matches = new Dictionary<string, MukanaNameMatch>(StringComparer.Ordinal);

        foreach (var c in candidates)
        {
            MukanaNameMatch? m = null;
            if (enabled && mukana.Matches.TryGetValue(c.SourceId, out var found)) { m = found; matches[c.SourceId] = found; }
            bool hasName = m is not null && !string.IsNullOrWhiteSpace(m.Name);

            if (c.IsZoom)
            {
                var name = hasName ? m!.Name : GraphicsTileNames.NameOnly(GraphicsTileNames.Clean(c.RawName));
                if (!string.IsNullOrEmpty(name) && !string.Equals(name, c.RawName, StringComparison.Ordinal))
                    names[c.SourceId] = name;
            }
            else if (hasName)
            {
                names[c.SourceId] = m!.Name;
            }
            if (m is not null && !string.IsNullOrWhiteSpace(m.Location)) lines[c.SourceId] = m.Location;
        }

        var ambiguous = new Dictionary<string, IReadOnlyList<int>>(StringComparer.Ordinal);
        if (enabled)
            foreach (var kv in mukana.Ambiguous) ambiguous[kv.Key] = kv.Value.ToList();

        var sb = new StringBuilder();
        foreach (var kv in names.OrderBy(k => k.Key, StringComparer.Ordinal)) sb.Append("n|").Append(kv.Key).Append('|').Append(kv.Value).Append('\n');
        foreach (var kv in lines.OrderBy(k => k.Key, StringComparer.Ordinal)) sb.Append("l|").Append(kv.Key).Append('|').Append(kv.Value).Append('\n');
        foreach (var kv in matches.OrderBy(k => k.Key, StringComparer.Ordinal))
            sb.Append("m|").Append(kv.Key).Append('|').Append(kv.Value.Pin.ToString(CultureInfo.InvariantCulture)).Append('|').Append(kv.Value.How).Append('\n');
        foreach (var kv in ambiguous.OrderBy(k => k.Key, StringComparer.Ordinal))
            sb.Append("a|").Append(kv.Key).Append('|').Append(PinList(kv.Value)).Append('\n');
        return new OnAirNameBook(names, lines, matches, ambiguous, sb.ToString());
    }

    /// <summary>
    /// The on-air default name for an input: the book's entry, else for a Zoom input the cleaned Zoom name (the book may not have
    /// seen a participant who joined since the last resolve; the result is what the book would hold), else <paramref name="raw"/>.
    /// Idempotent: passing a default back in returns it.
    /// </summary>
    public static string DefaultNameOrCleaned(OnAirNameBook book, string? sourceId, string raw)
    {
        if (sourceId is null) return raw;
        if (book.DefaultNames.TryGetValue(sourceId, out var name)) return name;
        if (!sourceId.StartsWith("zoom:", StringComparison.Ordinal)) return raw;
        var cleaned = GraphicsTileNames.NameOnly(GraphicsTileNames.Clean(raw));
        return cleaned.Length > 0 ? cleaned : raw;
    }

    /// <summary>The source-default title and organisation for an input with no stored secondary line: the Mukana location when the
    /// book has one, else today's title and organisation. A stored line (custom or hidden) is applied by the caller over this.</summary>
    /// <summary>True when <paramref name="text"/> (trimmed) equals any of the given default texts: the operator did not type anything of
    /// their own, so nothing is stored (#1425: a default name or line is never stored as typed text). A null default is skipped.</summary>
    public static bool IsDefaultText(string? text, params string?[] defaults)
    {
        var trimmed = text?.Trim();
        if (string.IsNullOrEmpty(trimmed)) return false;
        foreach (var d in defaults)
            if (d is not null && string.Equals(trimmed, d.Trim(), StringComparison.Ordinal)) return true;
        return false;
    }

    public static (string Title, string Org) DefaultTitleOrg(OnAirNameBook book, string? sourceId, string title, string org) =>
        sourceId is not null && book.DefaultLines.TryGetValue(sourceId, out var line) ? (line, "") : (title, org);

    /// <summary>
    /// Log lines for inputs that gained, changed or lost a match, or became ambiguous (or changed their ambiguous PIN set).
    /// <paramref name="result"/> is kept for compatibility; the books carry everything compared.
    /// </summary>
    public static IReadOnlyList<string> LogLines(OnAirNameBook before, OnAirNameBook after, MukanaNameResult result)
    {
        var lines = new List<string>();
        foreach (var kv in after.Matches.OrderBy(k => k.Key, StringComparer.Ordinal))
        {
            var m = kv.Value;
            if (before.Matches.TryGetValue(kv.Key, out var old) && old == m) continue;
            var how = m.How == MukanaNameHow.Linked ? "linked" : "pin-in-name";
            lines.Add($"mukana-names: {kv.Key} -> PIN {m.Pin.ToString(CultureInfo.InvariantCulture)} ({how}) \"{m.Name}\" / \"{m.Location}\"");
        }
        foreach (var kv in before.Matches.OrderBy(k => k.Key, StringComparer.Ordinal))
            if (!after.Matches.ContainsKey(kv.Key))
                lines.Add($"mukana-names: {kv.Key} lost PIN {kv.Value.Pin.ToString(CultureInfo.InvariantCulture)}");
        foreach (var kv in after.Ambiguous.OrderBy(k => k.Key, StringComparer.Ordinal))
        {
            if (before.Ambiguous.TryGetValue(kv.Key, out var old) && old.SequenceEqual(kv.Value)) continue;
            lines.Add($"mukana-names: {kv.Key} ambiguous PINs {PinList(kv.Value)}");
        }
        return lines;
    }

    private static string PinList(IEnumerable<int> pins) =>
        string.Join(",", pins.Select(p => p.ToString(CultureInfo.InvariantCulture)));
}
