using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Why a person is (or is not) on the hands wall. The panel turns each into its own text.</summary>
public enum MukanaWallReason
{
    Pinned, Added, HandQueued, HandActive, HandCalled, HandRaised, AnsweredEarlier,
    NotInMeeting, Ambiguous, NoVideo, SpeakerDirectorExcluded, Excluded, RemovedThisQuestion, OverTileLimit
}

/// <summary>
/// One person the hands wall considered in its last build. <paramref name="Key"/> is "name:&lt;normalised&gt;" for pinned
/// and added people and the session key ("pin:N" or "name:...") for seen people. <paramref name="Label"/> is the pinned
/// label (Host, Reader, free text), null when there is none. <paramref name="SourceId"/> is the tile the person resolved to,
/// null when they did not resolve (not in the meeting, ambiguous). <paramref name="Seated"/> is true only when the person is
/// on the wall that build returned.
/// </summary>
public sealed record MukanaWallPerson(string Key, string Name, string? Label, MukanaWallReason Reason, string? SourceId, bool Seated);

/// <summary>A seen person's sticky tile and whether it was won through a panelist link (then it lasts only while the link does).</summary>
public readonly record struct MukanaSeenSeat(string SourceId, bool ViaLink);

/// <summary>Pure rules for a hands-driven wall: who it considers, in which order, and why each person is or is not seated.</summary>
public static class MukanaHandsMembership
{
    public static IReadOnlyList<string> Resolve(
        MukanaHands? hands,
        bool handsKnown,
        IReadOnlyList<string> lastMembers,
        IReadOnlyDictionary<int, string> links,
        IReadOnlyList<MukanaHandCandidate> candidates,
        IReadOnlySet<string> excluded)
    {
        // Unknown data reuses the last list, but never seats someone who is excluded now (host, self, reserved).
        if (hands is null || !handsKnown) return lastMembers.Where(id => !excluded.Contains(id)).ToList();
        return MukanaHandsMatcher.Members(MukanaHandsMatcher.Match(hands.Panelists, links, candidates, excluded));
    }

    private static readonly IReadOnlySet<string> None = new HashSet<string>(StringComparer.Ordinal);

    /// <summary>
    /// Everyone the wall considers, before the scene's own exclusions and the tile cap: pinned people (saved order), then
    /// added people (add order), then the people seen for the current question (first-seen order). A person whose tile is
    /// already taken by someone earlier in that order is not listed again. <c>Seated</c> here means "eligible": resolved to
    /// exactly one tile, not excluded, with video.
    /// <list type="bullet">
    /// <item>Pinned and added people resolve by normalised display name; no match is NotInMeeting, two or more is Ambiguous
    /// (neither is seated). They bypass only <paramref name="hostIds"/>.</item>
    /// <item>Seen people resolve through the matcher with any status (panelist link, then number in name, then name), so a
    /// rejoiner with a new source id resolves again. A Zoom host among them stays excluded. Two inputs with the person's
    /// name and nothing else resolving is Ambiguous.</item>
    /// <item><paramref name="resolved"/> (seen key to seat, owned by the caller) makes a seen person's tile sticky: while
    /// that source is still a candidate the person keeps it, so a later arrival ("Table 7" for PIN 7) cannot swap the tile
    /// mid-question. A panelist link to another present input overrides it, and a seat won through a link is dropped when
    /// that link is removed or repointed (D4). It is updated in place.</item>
    /// <item><paramref name="excluded"/> (self, CoreVideo's own Zoom user) applies to everyone and reports Excluded.</item>
    /// <item><paramref name="reservedIds"/> are Show Inputs marked "Exclude from speaker director", which is how the owner marks
    /// the host (#1387). Like <paramref name="hostIds"/>, pinned and added people bypass it (controller ruling 6); a seen person
    /// in it reports SpeakerDirectorExcluded.</item>
    /// </list>
    /// <paramref name="currentHands"/> only supplies a seen person's current status for the reason; null or no hand means
    /// AnsweredEarlier. An Unknown status reports HandRaised.
    /// </summary>
    public static IReadOnlyList<MukanaWallPerson> Consider(
        IReadOnlyList<PinnedPerson> pinned,
        MukanaHandsSession session,
        MukanaHands? currentHands,
        IReadOnlyDictionary<int, string> links,
        IReadOnlyList<MukanaHandCandidate> candidates,
        IReadOnlySet<string> excluded,
        IReadOnlySet<string> hostIds,
        IReadOnlySet<string>? reservedIds = null,
        IDictionary<string, MukanaSeenSeat>? resolved = null)
    {
        reservedIds ??= None;
        var people = new List<MukanaWallPerson>();
        var tiles = new HashSet<string>(StringComparer.Ordinal);
        var keys = new HashSet<string>(StringComparer.Ordinal);
        var normalized = MukanaHandsMatcher.NormalizeAll(candidates);   // once per build, shared by every resolution below
        var byId = new Dictionary<string, MukanaHandCandidate>(StringComparer.Ordinal);
        foreach (var c in candidates) byId.TryAdd(c.SourceId, c);

        // One row per tile and per key: the earliest reason (pinned, then added, then seen) wins.
        void Record(string key, string name, string? label, MukanaWallReason reason, MukanaHandCandidate? hit, bool hostAllowed)
        {
            if (!keys.Add(key)) return;
            if (hit is null) { people.Add(new MukanaWallPerson(key, name, label, reason, null, false)); return; }
            if (!tiles.Add(hit.SourceId)) return;
            var why = excluded.Contains(hit.SourceId) ? MukanaWallReason.Excluded
                : !hostAllowed && reservedIds.Contains(hit.SourceId) ? MukanaWallReason.SpeakerDirectorExcluded
                : !hostAllowed && hostIds.Contains(hit.SourceId) ? MukanaWallReason.Excluded
                : !hit.HasVideo ? MukanaWallReason.NoVideo
                : reason;
            people.Add(new MukanaWallPerson(key, name, label, why, hit.SourceId, why == reason));
        }

        void ByName(string displayName, string? label, MukanaWallReason reason)
        {
            var n = MukanaHandsMatcher.NormalizeName(displayName ?? "");
            if (n.Length == 0) return;
            var matches = new List<MukanaHandCandidate>(2);
            for (var i = 0; i < candidates.Count; i++)
                if (normalized[i] == n && matches.All(m => m.SourceId != candidates[i].SourceId)) matches.Add(candidates[i]);
            var key = "name:" + n;
            if (matches.Count == 1) Record(key, displayName!, label, reason, matches[0], hostAllowed: true);
            else Record(key, displayName!, label, matches.Count == 0 ? MukanaWallReason.NotInMeeting : MukanaWallReason.Ambiguous,
                null, hostAllowed: true);
        }

        foreach (var p in pinned)
            ByName(p.DisplayName, string.IsNullOrWhiteSpace(p.Label) ? null : p.Label, MukanaWallReason.Pinned);

        foreach (var addedKey in session.Added)
        {
            // The row shows the matched input's name when there is one, else the name the operator added.
            var n = addedKey.StartsWith("name:", StringComparison.Ordinal) ? addedKey["name:".Length..] : addedKey;
            var hit = candidates.Where((_, i) => normalized[i] == n).DistinctBy(c => c.SourceId).Take(2).ToList();
            if (hit.Count == 1) Record(addedKey, hit[0].Name, null, MukanaWallReason.Added, hit[0], hostAllowed: true);
            else Record(addedKey, session.AddedNames.GetValueOrDefault(addedKey) ?? n, null, hit.Count == 0 ? MukanaWallReason.NotInMeeting : MukanaWallReason.Ambiguous,
                null, hostAllowed: true);
        }

        var status = new Dictionary<string, MukanaHandStatus>(StringComparer.Ordinal);
        foreach (var hand in currentHands?.Panelists ?? [])
            status.TryAdd(MukanaHandsSession.KeyFor(hand), hand.Status);

        foreach (var seen in session.Seen)
        {
            var hasHand = status.TryGetValue(seen.Key, out var st);
            MukanaHandCandidate? hit = null;
            var ambiguous = false;
            if (resolved is not null && resolved.TryGetValue(seen.Key, out var seat))
            {
                var linkNow = seen.Pin is int pin && links.TryGetValue(pin, out var linked) ? linked : null;
                // A seat won through a panelist link lasts only while that link still points at it (an Unlink or a relink
                // re-resolves). A seat won by number or name lasts while its input is present, unless a link now names
                // another present input.
                var keep = byId.ContainsKey(seat.SourceId) && (seat.ViaLink
                    ? string.Equals(linkNow, seat.SourceId, StringComparison.Ordinal)
                    : linkNow is null || linkNow == seat.SourceId || !byId.ContainsKey(linkNow));
                if (keep) hit = byId[seat.SourceId];
                else resolved.Remove(seen.Key);
            }
            if (hit is null)
            {
                // One hand at a time (exclusions are applied in Record), so the matcher's own dedupe never hides a row.
                (hit, var kind, ambiguous) = MukanaHandsMatcher.ResolveOne(new MukanaHand(seen.Name, seen.Pin, "", MukanaHandStatus.Unknown),
                    links, candidates, normalized);
                if (hit is not null && resolved is not null) resolved[seen.Key] = new MukanaSeenSeat(hit.SourceId, kind == MukanaMatchKind.Linked);
            }
            var reason = session.IsRemoved(seen.Key) ? MukanaWallReason.RemovedThisQuestion
                : hit is null ? ambiguous ? MukanaWallReason.Ambiguous : MukanaWallReason.NotInMeeting
                : !hasHand ? MukanaWallReason.AnsweredEarlier
                : st switch
                {
                    MukanaHandStatus.Queued => MukanaWallReason.HandQueued,
                    MukanaHandStatus.Active => MukanaWallReason.HandActive,
                    MukanaHandStatus.Called => MukanaWallReason.HandCalled,
                    _ => MukanaWallReason.HandRaised,
                };
            if (reason == MukanaWallReason.RemovedThisQuestion)
            {
                // Listed (so the panel can show it) but never seated, and it does not claim the tile from anyone later.
                if ((hit is null || !tiles.Contains(hit.SourceId)) && keys.Add(seen.Key)) people.Add(new MukanaWallPerson(seen.Key, seen.Name, null, reason, hit?.SourceId, false));
                continue;
            }
            Record(seen.Key, seen.Name, null, reason, hit, hostAllowed: false);
        }
        return people;
    }
}
