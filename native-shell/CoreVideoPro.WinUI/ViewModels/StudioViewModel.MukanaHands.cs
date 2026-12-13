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
    /// <summary>Per-show memory of the current question's hands, adds and removes. UI thread only: it is fed by
    /// <see cref="ObserveMukanaHands"/> and edited by the hands panel; reach it through <see cref="HandsFeed"/>, which wires
    /// its Changed event to the deferred resync.</summary>
    private readonly MukanaHandsSession _handsSession = new();
    private MukanaHandsSessionFeed? _handsFeed;
    private readonly MukanaHandsMembershipLog _handsLog = new();
    private DispatcherQueueTimer? _mukanaHandsTick;
    private MukanaPanelistLinks? _panelistLinks;

    private MukanaHandsSessionFeed HandsFeed
    {
        get
        {
            if (_handsFeed is null)
            {
                _handsFeed = new MukanaHandsSessionFeed(_handsSession);
                // An add or remove arrives inside a panel button's Click: never rebuild the repeaters there (0xc000027b, #889).
                _handsSession.Changed += DeferMukanaHandsChanged;
            }
            return _handsFeed;
        }
    }

    /// <summary>
    /// Feeds the Mukana source's current hands into the session, whatever is on Preview (the session is per show). Called on
    /// the UI thread for every hands update and by the 1 s hands tick while a Mukana source is connected, because the 5 s
    /// null-question rule is only evaluated on an observe. A new server or Zoom meeting resets the session.
    /// </summary>
    private void ObserveMukanaHands()
    {
        var source = _mukanaQuestions;
        if (source is null) return;
        try
        {
            HandsFeed.Observe(source.Endpoint, CurrentTilesMeetingId(), source.Hands, source.HandsLive);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: session observe failed", ex); }
        UpdateMukanaHandsTick(source.Endpoint is not null);
    }

    /// <summary>The 1 s re-observe, a UI-thread DispatcherQueueTimer (no new thread), running only while a source is connected.</summary>
    private void UpdateMukanaHandsTick(bool connected)
    {
        if (!connected) { StopMukanaHandsTick(); return; }
        if (_mukanaHandsTick is not null || _shutdownPrepared) return;
        _mukanaHandsTick = _dispatcher.CreateTimer();
        _mukanaHandsTick.Interval = TimeSpan.FromSeconds(1);
        _mukanaHandsTick.IsRepeating = true;
        _mukanaHandsTick.Tick += OnMukanaHandsTick;
        _mukanaHandsTick.Start();
    }

    // Guarded: a throwing DispatcherQueueTimer callback fail-fasts the process with no managed log.
    private void OnMukanaHandsTick(DispatcherQueueTimer sender, object args) =>
        UiDispatch.Run(_dispatcher, () => { if (!_shutdownPrepared) ObserveMukanaHands(); }, "mukana-hands-tick");

    /// <summary>Stops the hands tick (source disconnected, or shutdown). Idempotent; UI thread only.</summary>
    internal void StopMukanaHandsTick()
    {
        if (_mukanaHandsTick is null) return;
        _mukanaHandsTick.Stop();
        _mukanaHandsTick.Tick -= OnMukanaHandsTick;
        _mukanaHandsTick = null;
    }

    /// <summary>Per-meeting panelist links (pin to live input), loaded from the same folder as the Mukana source.</summary>
    internal MukanaPanelistLinks PanelistLinks
    {
        get
        {
            if (_panelistLinks is null)
            {
                _panelistLinks = new MukanaPanelistLinks();
                _panelistLinks.Changed += DeferMukanaHandsChanged;
                _panelistLinks.Changed += DeferMukanaNamesChanged; // #1425: links also feed on-air names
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

    /// <summary>Hands-wall candidates. <c>Excluded</c> is self (nobody bypasses it). <c>HostIds</c> (Zoom host) and <c>Reserved</c>
    /// (Show Inputs marked Exclude from speaker director, the owner's host marking, #1387) keep seen people off the wall; pinned
    /// and added people bypass both.</summary>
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
            if (participant.IsMe) excluded.Add(id);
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
    private IReadOnlyList<string>? MukanaHandMembersFor(Scene scene, bool log = true)
    {
        if (scene.DynamicGallery is not { } settings || !UsesMukanaHands(scene))
        {
            _handsWall.Leave(scene.Id);
            _handsLog.Forget(scene.Id);
            return null;
        }
        var (candidates, excluded, hostIds, reserved) = MukanaHandCandidates();
        var source = MukanaQuestions;
        var session = HandsFeed.Session;
        var input = new MukanaHandsWallInput(source.Endpoint, source.Hands, source.HandsLive, MukanaHandLinks(), candidates, excluded,
            TilesIdentityRoster(), CurrentTilesMeetingId(), settings.PinnedPeople, session, hostIds, reserved);
        var members = _handsWall.Members(scene.Id, settings, scene.Id == ActiveSceneId, input);
        if (!log) return members;
        try
        {
            var names = CandidateNames(candidates);
            foreach (var line in _handsLog.Observe(scene.Id, scene.Name, session.QuestionId, members, _handsWall.People(scene.Id), names))
                LaunchLog.Write(line);
        }
        catch (Exception ex) { LaunchLog.WriteException("mukana-hands: membership log failed", ex); }
        return members;
    }

    private static Func<string, string?> CandidateNames(IReadOnlyList<MukanaHandCandidate> candidates)
    {
        var names = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var c in candidates) names.TryAdd(c.SourceId, c.Name);
        return id => names.GetValueOrDefault(id);
    }

    /// <summary>One row per raised or queued hand with how it matched, for the UI.</summary>
    internal IReadOnlyList<MukanaHandMatch> MukanaHandRows
    {
        get
        {
            if (_mukanaQuestions?.Hands is not { } hands) return [];
            var (candidates, excluded, hostIds, reserved) = MukanaHandCandidates();
            // The hands table keeps today's view: a host's (or speaker-director-excluded) hand reads as excluded.
            excluded.UnionWith(hostIds);
            excluded.UnionWith(reserved);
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
