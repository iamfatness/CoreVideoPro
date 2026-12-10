using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One input that could be a raised-hand person's tile.</summary>
public sealed record MukanaHandCandidate(string SourceId, string Name, bool HasVideo);

public enum MukanaMatchKind { Linked, NumberInName, NameGuess, Unmatched, NoVideo, Excluded }

public sealed record MukanaHandMatch(MukanaHand Hand, MukanaMatchKind Kind, string? SourceId);

/// <summary>Pure matcher: Mukana hands to ordered Tiles member source ids (link, then number in name, then name).</summary>
public static class MukanaHandsMatcher
{
    private static readonly Regex TrailingNumber = new(@"#?\d+\s*$", RegexOptions.Compiled | RegexOptions.CultureInvariant);

    public static IReadOnlyList<MukanaHandMatch> Match(
        IReadOnlyList<MukanaHand> hands,
        IReadOnlyDictionary<int, string> links,
        IReadOnlyList<MukanaHandCandidate> candidates,
        IReadOnlySet<string> excluded,
        bool anyStatus = false)
    {
        var normalized = candidates.Select(c => NormalizeName(c.Name ?? "")).ToArray();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var rows = new List<MukanaHandMatch>();
        foreach (var hand in hands)
        {
            if (!anyStatus && hand.Status != MukanaHandStatus.Raised && hand.Status != MukanaHandStatus.Queued) continue;

            MukanaMatchKind kind = MukanaMatchKind.Unmatched;
            MukanaHandCandidate? hit = null;

            if (hand.Pin is int pin)
            {
                if (links.TryGetValue(pin, out var linked))
                {
                    hit = candidates.FirstOrDefault(c => c.SourceId == linked);
                    if (hit != null) kind = MukanaMatchKind.Linked;
                }
                if (hit == null)
                {
                    var digits = pin.ToString(CultureInfo.InvariantCulture);
                    var byNumber = candidates.Where(c => ContainsWholeNumber(c.Name ?? "", digits)).Take(2).ToList();
                    if (byNumber.Count == 1) { hit = byNumber[0]; kind = MukanaMatchKind.NumberInName; }
                }
            }
            if (hit == null)
            {
                var n = NormalizeName(hand.Name);
                if (n.Length > 0)
                {
                    var byName = new List<MukanaHandCandidate>(2);
                    for (var i = 0; i < candidates.Count && byName.Count < 2; i++)
                        if (normalized[i] == n && !CarriesDifferentNumber(candidates[i].Name ?? "", hand.Pin))
                            byName.Add(candidates[i]);
                    if (byName.Count == 1) { hit = byName[0]; kind = MukanaMatchKind.NameGuess; }
                }
            }

            if (hit == null) { rows.Add(new MukanaHandMatch(hand, MukanaMatchKind.Unmatched, null)); continue; }
            if (!seen.Add(hit.SourceId)) continue;
            if (excluded.Contains(hit.SourceId)) kind = MukanaMatchKind.Excluded;
            else if (!hit.HasVideo) kind = MukanaMatchKind.NoVideo;
            rows.Add(new MukanaHandMatch(hand, kind, hit.SourceId));
        }
        return rows;
    }

    private static bool ContainsWholeNumber(string text, string digits)
    {
        for (var at = text.IndexOf(digits, StringComparison.Ordinal); at >= 0;
             at = text.IndexOf(digits, at + 1, StringComparison.Ordinal))
        {
            var end = at + digits.Length;
            if ((at == 0 || !char.IsAsciiDigit(text[at - 1])) && (end >= text.Length || !char.IsAsciiDigit(text[end])))
                return true;
        }
        return false;
    }

    // A name guess is refused when the input's own trailing panelist number is not this hand's pin.
    private static bool CarriesDifferentNumber(string candidateName, int? pin)
    {
        if (pin is not int p) return false;
        var m = TrailingNumber.Match(candidateName.TrimEnd());
        if (!m.Success) return false;
        var digits = m.Value.TrimStart('#').Trim().TrimStart('0');
        return digits != p.ToString(CultureInfo.InvariantCulture);
    }

    public static IReadOnlyList<string> Members(IReadOnlyList<MukanaHandMatch> matches)
    {
        var result = new List<string>();
        foreach (var m in matches)
        {
            if (m.SourceId == null) continue;
            if (m.Kind is MukanaMatchKind.Linked or MukanaMatchKind.NumberInName or MukanaMatchKind.NameGuess
                && !result.Contains(m.SourceId))
                result.Add(m.SourceId);
        }
        return result;
    }

    public static string NormalizeName(string name)
    {
        if (string.IsNullOrEmpty(name)) return "";
        var sb = new StringBuilder(name.Length);
        foreach (var ch in name.Normalize(NormalizationForm.FormD))
            if (CharUnicodeInfo.GetUnicodeCategory(ch) != UnicodeCategory.NonSpacingMark) sb.Append(ch);
        var s = TrailingNumber.Replace(sb.ToString().ToLowerInvariant().TrimEnd(), "");
        var o = new StringBuilder(s.Length);
        foreach (var ch in s) if (char.IsLetterOrDigit(ch)) o.Append(ch);
        return o.ToString();
    }
}
