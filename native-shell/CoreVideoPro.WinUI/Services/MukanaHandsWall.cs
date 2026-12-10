using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Everything one hands-wall build reads, captured on the UI thread.
/// <see cref="Excluded"/> is self (CoreVideo's own Zoom user), which nobody may bypass; <see cref="HostIds"/> is the Zoom-host
/// exclusion and <see cref="ReservedIds"/> the Show Inputs marked "Exclude from speaker director" (how the owner marks the host,
/// #1387). Pinned and added people bypass both; seen people do not.</summary>
public sealed record MukanaHandsWallInput(
    Uri? Endpoint,
    MukanaHands? Hands,
    bool HandsLive,
    IReadOnlyDictionary<int, string> Links,
    IReadOnlyList<MukanaHandCandidate> Candidates,
    IReadOnlySet<string> Excluded,
    IReadOnlyList<TilesIdentityPolicy.Person> Roster,
    string? MeetingId,
    IReadOnlyList<PinnedPerson> Pinned,
    MukanaHandsSession Session,
    IReadOnlySet<string> HostIds,
    IReadOnlySet<string>? ReservedIds = null);

/// <summary>
/// The state of the Mukana raised-hands Tiles walls across builds: the Program hold, what Preview was last sent and each
/// scene's last per-person view. Pure apart from that state, so the build sequence is testable without StudioViewModel.
/// <list type="bullet">
/// <item>Membership is pinned people (saved order), then added people (add order), then the people seen for the current
/// question (first-seen order, from <see cref="MukanaHandsSession"/>), see <see cref="MukanaHandsMembership.Consider"/>.
/// Nobody already seated moves when someone new arrives.</item>
/// <item>No Mukana source connected (<c>Endpoint</c> null) resolves to an empty wall. Connected but not live builds from the
/// session as it stands (it only changes on live data), so the wall keeps its people; the last live hands of the same
/// endpoint supply the status reasons. A new endpoint forgets those hands (the view model resets the session).</item>
/// <item>The list returned is POST-POLICY: scene exclusions resolved through the roster, deduplicated and capped at
/// <c>MaxTiles</c>, exactly as the payload builder applies them, so what is compared, sent and frozen is what the wall seats.</item>
/// <item>The Program hold is taken from what Preview was last sent for the scene when there is a record, else from the
/// post-policy live list. On Program the held list is only filtered by presence: a leaver drops and nobody is added.
/// The payload builder's own exclusion and cap may still remove a member (a drop) but can never add one.</item>
/// </list>
/// UI-thread only, except <see cref="Sent"/>, which is thread-safe.
/// </summary>
public sealed class MukanaHandsWall
{
    private readonly TilesHandsFreeze _freeze = new();
    private readonly Dictionary<string, IReadOnlyList<MukanaWallPerson>> _people = new(StringComparer.Ordinal);
    // Per scene: each tile's person key from the build that last considered it, so a Program-held member keeps its key.
    private readonly Dictionary<string, Dictionary<string, string>> _keys = new(StringComparer.Ordinal);
    private MukanaHands? _lastHands;
    // Sticky seen resolution (session key to seat), shared by every scene because the session is per show.
    private readonly Dictionary<string, MukanaSeenSeat> _seenTiles = new(StringComparer.Ordinal);
    private string? _seenQuestion;
    private Uri? _endpoint;

    public MukanaHandsSendTracker Sent { get; } = new();

    /// <summary>The scene left (or was never in) hands mode: drop its hold and remembered state so a stale one cannot return.</summary>
    public void Leave(string sceneId)
    {
        _freeze.Members(sceneId, false, [], []);
        _people.Remove(sceneId);
        _keys.Remove(sceneId);
        Sent.Forget(sceneId);
    }

    /// <summary>The last build's per-person view of the scene's wall, for the panel; empty before the first build.</summary>
    public IReadOnlyList<MukanaWallPerson> People(string sceneId) => _people.GetValueOrDefault(sceneId) ?? [];

    /// <summary>The person key last seen for a tile of the scene (pinned/added "name:...", seen "pin:N"/"name:..."), or null.
    /// Covers Program-held members the current build no longer considers.</summary>
    public string? KeyFor(string sceneId, string sourceId)
        => _keys.TryGetValue(sceneId, out var map) && map.TryGetValue(sourceId, out var key) ? key : null;

    public IReadOnlyList<string> Members(string sceneId, DynamicGallerySettings settings, bool onProgram, MukanaHandsWallInput input)
    {
        if (!Equals(_endpoint, input.Endpoint))
        {
            // A disconnect or a different server: what the old one said no longer describes anyone's hand.
            _lastHands = null;
            _endpoint = input.Endpoint;
        }
        if (input.HandsLive && input.Hands is not null) _lastHands = input.Hands;

        PruneSeenTiles(input.Session);
        IReadOnlyList<MukanaWallPerson> considered = input.Endpoint is null
            ? []
            : MukanaHandsMembership.Consider(input.Pinned, input.Session, _lastHands, input.Links, input.Candidates,
                input.Excluded, input.HostIds, input.ReservedIds, _seenTiles);
        var eligible = considered.Where(p => p.Seated).Select(p => p.SourceId!).ToList();
        var live = TilesMembershipPolicy.Resolve(settings, [], null, input.Roster, input.MeetingId, eligible);
        // Roster presence (video on), not frame freshness: a frame gap must never drop a frozen member.
        var present = input.Candidates.Where(c => c.HasVideo).Select(c => c.SourceId).ToHashSet(StringComparer.Ordinal);
        var members = _freeze.Members(sceneId, onProgram, live, present, seed: Sent.LastSent(sceneId));
        var people = Explain(considered, settings, input, live, members);
        _people[sceneId] = people;
        RememberKeys(sceneId, people, members);
        return members;
    }

    private void RememberKeys(string sceneId, IReadOnlyList<MukanaWallPerson> people, IReadOnlyList<string> members)
    {
        var map = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var p in people) if (p.SourceId is { } id) map.TryAdd(id, p.Key);
        if (_keys.TryGetValue(sceneId, out var old))
            foreach (var id in members) if (!map.ContainsKey(id) && old.TryGetValue(id, out var key)) map[id] = key;
        _keys[sceneId] = map;
    }

    /// <summary>A sticky tile lives only as long as its person is seen for the same question: a question change or a session
    /// reset forgets every one, so the next question resolves from scratch.</summary>
    private void PruneSeenTiles(MukanaHandsSession session)
    {
        if (!string.Equals(_seenQuestion, session.QuestionId, StringComparison.Ordinal))
        {
            _seenTiles.Clear();
            _seenQuestion = session.QuestionId;
        }
        if (_seenTiles.Count == 0) return;
        var keys = session.Seen.Select(p => p.Key).ToHashSet(StringComparer.Ordinal);
        foreach (var key in _seenTiles.Keys.Where(k => !keys.Contains(k)).ToList()) _seenTiles.Remove(key);
    }

    /// <summary>Final reasons: an eligible person the policy dropped is the scene's exclusion or over the tile limit. Seated is
    /// what this build returned, so on Program it follows the hold (an edit there applies after the cut).</summary>
    private static IReadOnlyList<MukanaWallPerson> Explain(IReadOnlyList<MukanaWallPerson> considered, DynamicGallerySettings settings,
        MukanaHandsWallInput input, IReadOnlyList<string> live, IReadOnlyList<string> members)
    {
        if (considered.Count == 0) return [];
        var liveSet = live.ToHashSet(StringComparer.Ordinal);
        var memberSet = members.ToHashSet(StringComparer.Ordinal);
        HashSet<string>? allowed = null;
        var result = new List<MukanaWallPerson>(considered.Count);
        foreach (var p in considered)
        {
            var reason = p.Reason;
            if (p.Seated && !liveSet.Contains(p.SourceId!))
            {
                if (allowed is null)
                {
                    var uncapped = settings.Clone();
                    uncapped.MaxTiles = 64;
                    allowed = TilesMembershipPolicy.Resolve(uncapped, [], null, input.Roster, input.MeetingId,
                        considered.Where(c => c.Seated).Select(c => c.SourceId!).ToList()).ToHashSet(StringComparer.Ordinal);
                }
                reason = allowed.Contains(p.SourceId!) ? MukanaWallReason.OverTileLimit : MukanaWallReason.Excluded;
            }
            result.Add(p with { Reason = reason, Seated = p.SourceId is { } id && memberSet.Contains(id) });
        }
        return result;
    }
}
