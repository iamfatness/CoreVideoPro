using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Mukana raised-hands Tiles walls (strangler partial): resolves hands to wall members, holds the wall on Program,
/// and resyncs Preview when the hands change. Everything here is a no-op unless a scene uses the mukana-hands mode.</summary>
public sealed partial class StudioViewModel
{
    private readonly MukanaHandsWall _handsWall = new();
    /// <summary>Per-show memory of the current question's hands, adds and removes (wired by the hands panel work).</summary>
    private readonly MukanaHandsSession _handsSession = new();
    private MukanaPanelistLinks? _panelistLinks;

    /// <summary>Per-meeting panelist links (pin to live input), loaded from the same folder as the Mukana source.</summary>
    internal MukanaPanelistLinks PanelistLinks
    {
        get
        {
            if (_panelistLinks is null)
            {
                _panelistLinks = new MukanaPanelistLinks();
                _panelistLinks.Changed += DeferMukanaHandsChanged;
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

    /// <summary>Hands-wall candidates. <c>Excluded</c> is self and the reserved speaker spot (nobody bypasses them);
    /// <c>HostIds</c> is the Zoom-host exclusion, which pinned and added people bypass; <c>Reserved</c> labels the speaker spot.</summary>
    private (List<MukanaHandCandidate> Candidates, HashSet<string> Excluded, HashSet<string> HostIds, HashSet<string> Reserved) MukanaHandCandidates()
    {
        var candidates = new List<MukanaHandCandidate>();
        var excluded = new HashSet<string>(StringComparer.Ordinal);
        var hostIds = new HashSet<string>(StringComparer.Ordinal);
        var reservedIds = new HashSet<string>(StringComparer.Ordinal);
        var reserved = ReservedSpeakerParticipants().ToHashSet(StringComparer.Ordinal);
        foreach (var participant in RoomParticipantsForInputs)
        {
            var id = ShowInputRosterService.ZoomSourceId(participant.Id);
            candidates.Add(new MukanaHandCandidate(id, participant.Name, participant.Health != FeedHealth.VideoOff));
            if (participant.Role == ParticipantRole.Host) hostIds.Add(id);
            if (participant.IsMe || reserved.Contains(participant.Id)) excluded.Add(id);
            if (reserved.Contains(participant.Id)) reservedIds.Add(id);
        }
        foreach (var local in TilesLocalVideoSources())
            candidates.Add(new MukanaHandCandidate(local.Id, local.Name, true));
        return (candidates, excluded, hostIds, reservedIds);
    }

    private IReadOnlyDictionary<int, string> MukanaHandLinks() =>
        PanelistLinks.Resolve(TilesIdentityRoster(), CurrentTilesMeetingId());

    /// <summary>The post-policy wall members for a hands-mode scene (held on Program, see <see cref="MukanaHandsWall"/>);
    /// null for any other scene.</summary>
    private IReadOnlyList<string>? MukanaHandMembersFor(Scene scene)
    {
        if (scene.DynamicGallery is not { } settings || !UsesMukanaHands(scene))
        {
            _handsWall.Leave(scene.Id);
            return null;
        }
        var (candidates, excluded, hostIds, reserved) = MukanaHandCandidates();
        var source = MukanaQuestions;
        var input = new MukanaHandsWallInput(source.Endpoint, source.Hands, source.HandsLive, MukanaHandLinks(), candidates, excluded,
            TilesIdentityRoster(), CurrentTilesMeetingId(), settings.PinnedPeople, _handsSession, hostIds, reserved);
        return _handsWall.Members(scene.Id, settings, scene.Id == ActiveSceneId, input);
    }

    /// <summary>One row per raised or queued hand with how it matched, for the UI.</summary>
    internal IReadOnlyList<MukanaHandMatch> MukanaHandRows
    {
        get
        {
            if (_mukanaQuestions?.Hands is not { } hands) return [];
            var (candidates, excluded, hostIds, _) = MukanaHandCandidates();
            // The hands table keeps today's view: a host's hand reads as excluded.
            excluded.UnionWith(hostIds);
            return MukanaHandsMatcher.Match(hands.Panelists, MukanaHandLinks(), candidates, excluded);
        }
    }

    /// <summary>Workspace member state input: the Preview wall's resolved members, or null outside hands mode.</summary>
    private IReadOnlyCollection<string>? MukanaHandResolvedForWorkspace() => MukanaHandMembersFor(PreviewScene);

    /// <summary>
    /// SyncActiveSceneAsync's hook, after BuildSyncCommands: records the members actually placed in the Preview tiles layer
    /// wire as sent (cleared when Preview is not a hands wall) and forgets them if the send fails. Only this sync records:
    /// the spine and the probe build the same context but never change the compositor's Preview wall (final review I1).
    /// </summary>
    private Task<NativeMediaCoreStateSnapshot> TrackMukanaHandsSend(MediaCoreProductionSyncContext context, Task<NativeMediaCoreStateSnapshot> response)
    {
        var preview = PreviewScene;
        var members = UsesMukanaHands(preview) && string.Equals(preview.Id, context.PreviewSceneId, StringComparison.Ordinal)
            ? context.PreviewTilesLayer?.Members
            : null;
        return _handsWall.Sent.TrackAsync(context.PreviewSceneId, members, response);
    }

    /// <summary>A link change arrives inside the Link/Unlink click; rebuilding the hands repeater there swaps its source while
    /// the sender Button's Click is still on the stack (0xc000027b, #889). Defer it to a low-priority dispatcher turn.</summary>
    private void DeferMukanaHandsChanged()
    {
        if (_dispatcher is null) { RunOnUiThread(OnMukanaHandsChanged); return; }
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () => { if (!_shutdownPrepared) OnMukanaHandsChanged(); }, "mukana-hands-links");
    }

    private void OnMukanaHandsChanged()
    {
        OnPropertyChanged(nameof(MukanaHandRows));
        RefreshMukanaHandsPanel();
        var preview = PreviewScene;
        if (!UsesMukanaHands(preview) || preview.Id == ActiveSceneId) return;
        var current = MukanaHandMembersFor(preview) ?? [];
        // Compared with what was last SENT, so a skipped sync (another in flight) is retried, never lost.
        _ = _handsWall.Sent.ResyncIfNeededAsync(preview.Id, current,
            () => SyncActiveSceneAsync("mukana-hands"),
            onSkipped: () => QueueProductionSyncRetry("mukana-hands"),
            onFailed: ex => LaunchLog.WriteException("mukana-hands sync failed", ex));
    }
}
