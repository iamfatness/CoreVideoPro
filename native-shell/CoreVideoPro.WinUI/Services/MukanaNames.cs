using System.Globalization;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One on-screen input considered for a Mukana registered name.</summary>
public sealed record MukanaNameCandidate(string SourceId, string RawName, bool IsZoom);

public enum MukanaNameHow { Linked, PinInName }

/// <summary>A registration matched to an input. Name and Location are cleaned; "Unknown" becomes "".</summary>
public sealed record MukanaNameMatch(string SourceId, int Pin, string Name, string Location, MukanaNameHow How);

public sealed record MukanaNameResult(
    IReadOnlyDictionary<string, MukanaNameMatch> Matches,
    IReadOnlyDictionary<string, IReadOnlyList<int>> Ambiguous);

/// <summary>
/// Pure matcher from inputs to Mukana registrations (#1425). A PIN link wins and a linked PIN belongs only to its
/// linked input. Otherwise a Zoom input matches when its name carries exactly one distinct registered PIN token.
/// Local inputs match by link only.
/// </summary>
public static class MukanaNames
{
    private const int MinDigits = 3;
    private const int MaxDigits = 9; // keeps the value inside int

    /// <summary>Distinct values of standalone ASCII digit runs (3 or more digits, optional leading '#'), in order.</summary>
    public static IReadOnlyList<int> PinTokens(string rawName)
    {
        var found = new List<int>();
        if (string.IsNullOrEmpty(rawName)) return found;
        int i = 0;
        while (i < rawName.Length)
        {
            if (!char.IsAsciiDigit(rawName[i])) { i++; continue; }
            int start = i;
            while (i < rawName.Length && char.IsAsciiDigit(rawName[i])) i++;
            int len = i - start;
            bool touchesDigit = (start > 0 && char.IsDigit(rawName[start - 1])) || (i < rawName.Length && char.IsDigit(rawName[i]));
            if (touchesDigit || len < MinDigits || len > MaxDigits) continue;
            int pin = int.Parse(rawName.AsSpan(start, len), NumberStyles.None, CultureInfo.InvariantCulture);
            if (!found.Contains(pin)) found.Add(pin);
        }
        return found;
    }

    public static MukanaNameResult Resolve(
        IReadOnlyList<MukanaNameCandidate> candidates,
        IReadOnlyDictionary<int, string> links,
        Func<int, MukanaPanelist?> registration)
    {
        var matches = new Dictionary<string, MukanaNameMatch>(StringComparer.Ordinal);
        var ambiguous = new Dictionary<string, IReadOnlyList<int>>(StringComparer.Ordinal);

        foreach (var c in candidates)
        {
            // Link first: the lowest registered linked PIN for this input.
            MukanaPanelist? linked = null;
            foreach (var pin in links.Where(l => l.Value == c.SourceId).Select(l => l.Key).OrderBy(p => p))
            {
                linked = registration(pin);
                if (linked is not null) break;
            }
            if (linked is not null)
            {
                matches[c.SourceId] = Make(c.SourceId, linked, MukanaNameHow.Linked);
                continue;
            }
            if (!c.IsZoom) continue;

            var hits = new List<MukanaPanelist>();
            foreach (var pin in PinTokens(c.RawName))
            {
                if (links.ContainsKey(pin)) continue; // a linked PIN belongs only to its linked input
                var row = registration(pin);
                if (row is not null) hits.Add(row);
            }
            if (hits.Count == 1) matches[c.SourceId] = Make(c.SourceId, hits[0], MukanaNameHow.PinInName);
            else if (hits.Count > 1) ambiguous[c.SourceId] = hits.Select(h => h.Pin).ToList();
        }
        return new MukanaNameResult(matches, ambiguous);
    }

    private static MukanaNameMatch Make(string id, MukanaPanelist row, MukanaNameHow how)
    {
        var name = GraphicsTileNames.Clean(row.Name);
        if (name.Equals("Unknown", StringComparison.OrdinalIgnoreCase)) name = "";
        var loc = GraphicsTileNames.Clean(row.Location);
        if (loc.Equals("Unknown", StringComparison.OrdinalIgnoreCase)) loc = "";
        return new MukanaNameMatch(id, row.Pin, name, loc, how);
    }
}

/// <summary>The inputs considered for Mukana names (#1425): every Zoom participant in the room with its raw Zoom name, then every
/// local video source with its derived device name. Raw names are kept so the matcher, and the hands wall reading the same
/// names, still see the PIN.</summary>
public static class MukanaNameCandidates
{
    public static IReadOnlyList<MukanaNameCandidate> From(IEnumerable<Participant> room, IEnumerable<(string Id, string Name)> locals)
    {
        var list = new List<MukanaNameCandidate>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var participant in room)
        {
            if (string.IsNullOrWhiteSpace(participant.Id)) continue;
            var id = ShowInputRosterService.ZoomSourceId(participant.Id);
            if (seen.Add(id)) list.Add(new MukanaNameCandidate(id, participant.Name ?? "", true));
        }
        foreach (var (id, name) in locals)
            if (!string.IsNullOrWhiteSpace(id) && seen.Add(id)) list.Add(new MukanaNameCandidate(id, name ?? "", false));
        return list;
    }
}
