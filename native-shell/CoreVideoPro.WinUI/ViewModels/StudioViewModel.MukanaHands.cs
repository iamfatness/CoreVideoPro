using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Mukana raised-hands Tiles walls (strangler partial): resolves hands to wall members, holds the wall on Program,
/// and resyncs Preview when the hands change. Everything here is a no-op unless a scene uses the mukana-hands mode.</summary>
public sealed partial class StudioViewModel
{
    private readonly TilesHandsFreeze _handsFreeze = new();
    private readonly Dictionary<string, IReadOnlyList<string>> _handsLastLive = new(StringComparer.Ordinal);
    private readonly MukanaHandsSendTracker _handsSent = new();
    private MukanaPanelistLinks? _panelistLinks;

    /// <summary>Per-meeting panelist links (pin to live input), loaded from the same folder as the Mukana source.</summary>
    internal MukanaPanelistLinks PanelistLinks
    {
        get
        {
            if (_panelistLinks is null)
            {
                _panelistLinks = new MukanaPanelistLinks();
                _panelistLinks.Changed += () => RunOnUiThread(OnMukanaHandsChanged);
            }
            return _panelistLinks;
        }
    }

    /// <summary>Loads the panelist links next to the Mukana preferences; a bad file never blocks startup.</summary>
    internal void LoadMukanaPanelistLinks(string folder)
    {
        try { PanelistLinks.Load(folder); }
        catch (Exception ex) { LaunchLog.Write("mukana-hands: panelist links load failed: " + ex.Message); }
    }

    private static bool UsesMukanaHands(Scene scene) =>
        scene.DynamicGallery is { } wall && TilesMembershipPolicy.NormalizeMode(wall.MembershipMode) == "mukana-hands";

    private (List<MukanaHandCandidate> Candidates, HashSet<string> Excluded) MukanaHandCandidates()
    {
        var candidates = new List<MukanaHandCandidate>();
        var excluded = new HashSet<string>(StringComparer.Ordinal);
        var reserved = ReservedSpeakerParticipants().ToHashSet(StringComparer.Ordinal);
        foreach (var participant in RoomParticipantsForInputs)
        {
            var id = ShowInputRosterService.ZoomSourceId(participant.Id);
            candidates.Add(new MukanaHandCandidate(id, participant.Name, participant.Health != FeedHealth.VideoOff));
            if (participant.Role == ParticipantRole.Host || participant.IsMe || reserved.Contains(participant.Id)) excluded.Add(id);
        }
        foreach (var local in TilesLocalVideoSources())
            candidates.Add(new MukanaHandCandidate(local.Id, local.Name, true));
        return (candidates, excluded);
    }

    private IReadOnlyDictionary<int, string> MukanaHandLinks() =>
        PanelistLinks.Resolve(TilesIdentityRoster(), CurrentTilesMeetingId());

    /// <summary>The wall members for a hands-mode scene (frozen on Program); null for any other scene.</summary>
    private IReadOnlyList<string>? MukanaHandMembersFor(Scene scene)
    {
        if (!UsesMukanaHands(scene))
        {
            // Left (or never in) hands mode: drop the hold and remembered lists so a stale hold cannot return later.
            _handsFreeze.Members(scene.Id, false, [], []);
            _handsLastLive.Remove(scene.Id);
            _handsSent.Forget(scene.Id);
            return null;
        }
        var (candidates, excluded) = MukanaHandCandidates();
        var source = MukanaQuestions;
        var last = _handsLastLive.GetValueOrDefault(scene.Id) ?? [];
        var live = MukanaHandsMembership.Resolve(source.Hands, source.HandsLive, last, MukanaHandLinks(), candidates, excluded);
        _handsLastLive[scene.Id] = live;
        // Roster presence (video on), not frame freshness: a frame gap must never drop a frozen member.
        var present = candidates.Where(c => c.HasVideo).Select(c => c.SourceId).ToHashSet(StringComparer.Ordinal);
        return _handsFreeze.Members(scene.Id, scene.Id == ActiveSceneId, live, present);
    }

    /// <summary>One row per raised or queued hand with how it matched, for the UI.</summary>
    internal IReadOnlyList<MukanaHandMatch> MukanaHandRows
    {
        get
        {
            if (_mukanaQuestions?.Hands is not { } hands) return [];
            var (candidates, excluded) = MukanaHandCandidates();
            return MukanaHandsMatcher.Match(hands.Panelists, MukanaHandLinks(), candidates, excluded);
        }
    }

    /// <summary>Workspace member state input: the Preview wall's resolved members, or null outside hands mode.</summary>
    private IReadOnlyCollection<string>? MukanaHandResolvedForWorkspace() => MukanaHandMembersFor(PreviewScene);

    /// <summary>Called where a sync builds its wire: records the Preview hands members as sent.</summary>
    private void RecordSentMukanaHands(Scene preview)
    {
        if (MukanaHandMembersFor(preview) is { } members) _handsSent.MarkSent(preview.Id, members);
    }

    private void OnMukanaHandsChanged()
    {
        OnPropertyChanged(nameof(MukanaHandRows));
        RefreshMukanaHandsPanel();
        var preview = PreviewScene;
        if (!UsesMukanaHands(preview) || preview.Id == ActiveSceneId) return;
        var current = MukanaHandMembersFor(preview) ?? [];
        // Compared with what was last SENT, so a skipped sync (another in flight) is retried, never lost.
        _ = _handsSent.ResyncIfNeededAsync(preview.Id, current,
            () => SyncActiveSceneAsync("mukana-hands"),
            onSkipped: () => QueueProductionSyncRetry("mukana-hands"),
            onFailed: ex => LaunchLog.WriteException("mukana-hands sync failed", ex));
    }
}
