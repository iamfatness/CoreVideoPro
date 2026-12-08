using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Everything one hands-wall build reads, captured on the UI thread.</summary>
public sealed record MukanaHandsWallInput(
    Uri? Endpoint,
    MukanaHands? Hands,
    bool HandsLive,
    IReadOnlyDictionary<int, string> Links,
    IReadOnlyList<MukanaHandCandidate> Candidates,
    IReadOnlySet<string> Excluded,
    IReadOnlyList<TilesIdentityPolicy.Person> Roster,
    string? MeetingId);

/// <summary>
/// The state of the Mukana raised-hands Tiles walls across builds: the last live list per scene, the Program hold and what
/// Preview was last sent. Pure apart from that state, so the build sequence is testable without StudioViewModel.
/// <list type="bullet">
/// <item>No Mukana source connected (<c>Endpoint</c> null) resolves to an empty wall. A new endpoint (another server, or the
/// legacy feed) forgets every remembered list. Connected but not live keeps the last list.</item>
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
    private readonly Dictionary<string, IReadOnlyList<string>> _lastLive = new(StringComparer.Ordinal);
    private Uri? _endpoint;

    public MukanaHandsSendTracker Sent { get; } = new();

    /// <summary>The scene left (or was never in) hands mode: drop its hold and remembered lists so a stale one cannot return.</summary>
    public void Leave(string sceneId)
    {
        _freeze.Members(sceneId, false, [], []);
        _lastLive.Remove(sceneId);
        Sent.Forget(sceneId);
    }

    public IReadOnlyList<string> Members(string sceneId, DynamicGallerySettings settings, bool onProgram, MukanaHandsWallInput input)
    {
        if (!Equals(_endpoint, input.Endpoint))
        {
            // A disconnect or a different server: what the old one said no longer describes anyone's hand.
            _lastLive.Clear();
            _endpoint = input.Endpoint;
        }
        IReadOnlyList<string> hands = input.Endpoint is null
            ? []
            : MukanaHandsMembership.Resolve(input.Hands, input.HandsLive, _lastLive.GetValueOrDefault(sceneId) ?? [],
                input.Links, input.Candidates, input.Excluded);
        _lastLive[sceneId] = hands;
        var live = TilesMembershipPolicy.Resolve(settings, [], null, input.Roster, input.MeetingId, hands);
        // Roster presence (video on), not frame freshness: a frame gap must never drop a frozen member.
        var present = input.Candidates.Where(c => c.HasVideo).Select(c => c.SourceId).ToHashSet(StringComparer.Ordinal);
        return _freeze.Members(sceneId, onProgram, live, present, seed: Sent.LastSent(sceneId));
    }
}
