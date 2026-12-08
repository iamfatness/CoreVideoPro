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
        IReadOnlySet<string> excluded)
    {
        var normalized = candidates.Select(c => NormalizeName(c.Name)).ToArray();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var rows = new List<MukanaHandMatch>();
        foreach (var hand in hands)
        {
            if (hand.Status != MukanaHandStatus.Raised && hand.Status != MukanaHandStatus.Queued) continue;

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
                    var rx = new Regex($@"(?<!\d){pin}(?!\d)", RegexOptions.CultureInvariant);
                    var byNumber = candidates.Where(c => rx.IsMatch(c.Name)).Take(2).ToList();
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
                        if (normalized[i] == n) byName.Add(candidates[i]);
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
