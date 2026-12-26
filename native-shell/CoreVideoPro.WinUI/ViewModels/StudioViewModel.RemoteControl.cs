using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels.Transport;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Remote protocol v0 (CVP Remote: remote TD / A1 surfaces): the view-model side of transport.cut, input.preview /
/// program, audio.strip.set, audio.monitor.source.set and scene.route.framing.set. Every method runs on the UI
/// thread (the control surface marshals). Parsing and ranges live in <see cref="RemoteControlRules"/>.
/// </summary>
public sealed partial class StudioViewModel
{
    /// <summary>transport.cut: cut Preview to Program whatever transition is selected; the selection is unchanged. The
    /// one-shot transition rides the Take as a parameter (TransportCoordinator.TakeAsync -> SyncActiveSceneAsync), never
    /// shared state another sync could read.</summary>
    internal Task<TakeResult> TakeCutForControlAsync() => _transportCoordinator.TakeAsync(transitionOverride: "cut");

    /// <summary>The scene rail's change notifications (remote protocol v0: a scene-list change pushes state).</summary>
    internal System.Collections.Specialized.INotifyCollectionChanged SceneListChanged => _scenes;

    /// <summary><c>state.transition</c>.</summary>
    internal ControlTransitionState TransitionControlState => TakeTransitionChoice.State(this);

    // ---- inputs ------------------------------------------------------------------------------------

    /// <summary>input.preview: the slot's source full-frame on Preview (the multiviewer tile click). Null = cued, else the refusal.</summary>
    internal string? PreviewInputSlot(int slot)
    {
        var editor = ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot);
        if (editor is null || !editor.IsAssigned || string.IsNullOrEmpty(editor.SourceId)) return $"Input {slot} has no source.";
        var tile = MultiviewSurfaceTiles.ForSource(editor.SourceId, editor.OverviewName, slot - 1);
        if (tile.IsEmpty) return $"Input {slot} has no source.";
        PreviewMultiviewTileCommand.Execute(tile);
        return null;
    }

    /// <summary>Per-input presence and tally for <c>state.inputs[]</c>.</summary>
    internal (bool Online, string Tally) InputPresence(int slot, string? sourceId)
    {
        var editor = ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot);
        var online = editor is { IsAssigned: true, IsSourceMissing: false } && !string.IsNullOrEmpty(sourceId);
        var (program, preview) = _tallyInput.Current;
        return (online, RemoteControlRules.InputTally(sourceId, program, preview));
    }

    // ---- A1 strips ---------------------------------------------------------------------------------

    /// <summary>audio.strip.set: one partial update, one core sync. Never moves the local operator's selection.</summary>
    internal string? ApplyAudioStripChange(AudioStripChange change)
    {
        var mix = _audioMixChannels.FirstOrDefault(item => string.Equals(item.ParticipantId, change.SourceId, StringComparison.Ordinal));
        if (mix is null) return $"No mixer strip for '{change.SourceId}'.";
        if (RemoteControlRules.IsLockedAudio(mix.ParticipantId) && (change.Mute == true || change.FaderDb is not null))
            return "Screen-share audio is always in the mix.";

        var changed = false;
        if (change.FaderDb is { } fader && Math.Abs(mix.ManualGainDb - NormalizeMixerGain(fader)) >= 0.05)
        {
            mix.ManualGainDb = NormalizeMixerGain(fader);
            changed = true;
        }
        if (change.Pan is { } pan && Math.Abs(mix.Pan - NormalizeMixerPan(pan)) >= 0.005)
        {
            mix.Pan = NormalizeMixerPan(pan);
            changed = true;
        }
        var processing = false;
        if (change.Mute is { } mute && mix.Muted != mute) { mix.Muted = mute; changed = processing = true; }
        if (change.Solo is { } solo && mix.Solo != solo) { mix.Solo = solo; changed = processing = true; }
        if (!changed) return null;

        RefreshMixerValueBindings(mix.ParticipantId);
        if (processing)
        {
            RefreshAudioProcessingTargets();
            OnPropertyChanged(nameof(SelectedMuteButtonLabel));
            OnPropertyChanged(nameof(SelectedInsertChainLabel));
        }
        _ = TrySyncMediaCoreAsync();
        return null;
    }

    private int _audioStripsRevision;

    /// <summary>Moves on every mixer strip edit (local or remote), never on meter updates, so the control surface
    /// pushes <c>state.audioStrips</c> without a push per snapshot.</summary>
    public int AudioStripsRevision
    {
        get => _audioStripsRevision;
        private set { _audioStripsRevision = value; OnPropertyChanged(); }
    }

    /// <summary><c>state.audioStrips[]</c>, named like <c>state.audioSources[]</c>.</summary>
    internal IReadOnlyList<ControlAudioStripState> AudioStripStates(Func<string, string> name) =>
        _audioMixChannels.Where(mix => !string.IsNullOrWhiteSpace(mix.ParticipantId))
            .OrderBy(mix => mix.ParticipantId, StringComparer.Ordinal)
            .Select(mix => RemoteControlRules.Strip(mix, name(mix.ParticipantId),
                MediaAudioStripStatus.ForStrip(mix.ParticipantId, LatestMediaSources)))
            .ToArray();

    /// <summary>How far back a meters read merges the core's fast frames: one /ws/meters period (40 ms) plus arrival
    /// jitter, so a reader never skips a frame (and its peak) when the core's clock and the reader's beat.</summary>
    internal static readonly TimeSpan MeterReadWindow = TimeSpan.FromMilliseconds(60);

    /// <summary>The objects the meters are read from (each replaced, never mutated, when new measurements arrive) and the
    /// fast meter feed's revision, which moves on every core meter frame (and on Clear). Any change = a new meter frame.</summary>
    internal (object? Snapshot, object Channels, long FeedRevision) MeterSources =>
        (_bridge.LastSnapshot, _audioMixChannels, _bridge.AudioMeters.Revision);

    /// <summary>One <c>/ws/meters</c> reading (review item 6: the fast feed is read ONCE and both lists project the same
    /// frame). Strips: the core's fast frames (~26 Hz: POST-fader peak, RMS, LUFS-M/S, true peak, plus the pre-fader input*
    /// levels) while they flow; otherwise (a hosted or older core) the last snapshot's post-fader peak and RMS. Buses: every
    /// bus's peak and RMS, the master's BS.1770 M/S/I and true peak too, else the snapshot. A read of published data only:
    /// safe off the UI thread.</summary>
    internal ControlMeterReading MeterReading()
    {
        var strips = _audioMixChannels.Where(mix => !string.IsNullOrWhiteSpace(mix.ParticipantId)).ToArray();
        if (_bridge.AudioMeters.Read(MeterReadWindow) is not { } fast)
            return new(strips.Select(RemoteControlRules.StripMeter).ToArray(), SnapshotBusMeters());
        var byId = new Dictionary<string, CoreAudioMeterReading>(StringComparer.Ordinal);
        foreach (var strip in fast.Strips) byId[strip.Id] = strip;
        return new(
            strips.Select(mix => RemoteControlRules.StripMeter(mix.ParticipantId, byId.GetValueOrDefault(mix.ParticipantId))).ToArray(),
            fast.Buses.Select(RemoteControlRules.BusMeter).ToArray());
    }

    /// <summary>Per-bus meters from the last core snapshot (immutable; safe off the UI thread): each bus tap's peak and
    /// RMS, and the master bus's BS.1770 loudness and true peak. -120 = meter not primed = null.</summary>
    private IReadOnlyList<ControlBusMeter> SnapshotBusMeters()
    {
        var snapshot = _bridge.LastSnapshot;
        if (snapshot is null) return [];
        static double? Primed(double value) => RemoteControlRules.PrimedDbfs(value);
        // A tap measured nothing when it carried no frames (its fields are then the wire defaults, 0 dBFS).
        static double? TapValue(NativeMediaCoreAudioBusTap tap, double value) => tap.Frames > 0 ? RemoteControlRules.PrimedDbfs(value) : null;
        var taps = snapshot.AudioRoutingMatrix.BusTaps;
        var master = snapshot.AudioMixSession.MasterMeter;
        var buses = taps.Select(tap => tap.BusId == "master" && master is not null
            ? new ControlBusMeter(tap.BusId, TapValue(tap, tap.PeakDbfs), TapValue(tap, tap.RmsDbfs), Primed(master.MomentaryLufs), Primed(master.ShortTermLufs), Primed(master.IntegratedLufs), Primed(master.TruePeakDbfs))
            : new ControlBusMeter(tap.BusId, TapValue(tap, tap.PeakDbfs), TapValue(tap, tap.RmsDbfs), null, null, null, null)).ToList();
        if (master is not null && buses.All(bus => bus.BusId != "master"))
            buses.Add(new ControlBusMeter("master", null, null, Primed(master.MomentaryLufs), Primed(master.ShortTermLufs), Primed(master.IntegratedLufs), Primed(master.TruePeakDbfs)));
        return buses;
    }

    // ---- A1 monitor --------------------------------------------------------------------------------

    private string? _audioMonitorPflSourceId;

    /// <summary>Pre-fader listen (remote A1): the one strip the monitor output plays pre-fader, or null. The engine taps it
    /// for the monitor output only; Program, stream, record, ISO, aux and every other bus are untouched, and Solo is never
    /// used. Exactly one at a time: setting another replaces it.</summary>
    public string? AudioMonitorPflSourceId
    {
        get => _audioMonitorPflSourceId;
        private set
        {
            if (string.Equals(_audioMonitorPflSourceId, value, StringComparison.Ordinal)) return;
            _audioMonitorPflSourceId = value;
            OnPropertyChanged();
            OnPropertyChanged(nameof(IsLocalPflActive));
            OnPropertyChanged(nameof(LocalPflLabel));
        }
    }

    /// <summary>audio.monitor.source.set. PFL keeps the listened bus, so clearing PFL returns the monitor to it; Program or
    /// a bus clears PFL. One core sync carries both (sync-audio-routing-matrix).</summary>
    internal void SetMonitorSource(MonitorSourceChoice choice)
    {
        if (choice.PflSourceId is { } pfl)
        {
            if (AudioMonitorPflSourceId == pfl) return;
            AudioMonitorPflSourceId = pfl;
            _ = TrySyncMediaCoreAsync();
            return;
        }
        var pflWasSet = AudioMonitorPflSourceId is not null;
        AudioMonitorPflSourceId = null;
        var listenChanged = SetMonitorListenBus(choice.BusId);
        // A listen change syncs through the matrix; a PFL-only change needs its own sync.
        if (pflWasSet && !listenChanged) _ = TrySyncMediaCoreAsync();
    }

    /// <summary>Null busId = Program (normal monitor mix), else listen to that bus (exclusive). Returns whether it changed.</summary>
    internal bool SetMonitorListenBus(string? busId)
    {
        if (busId is null)
        {
            if (AudioRoutingMatrix.BusHeaders.FirstOrDefault(bus => bus.IsListening) is { } listening)
            {
                AudioRoutingMatrix.SetListening(listening, false);
                return true;
            }
            return false;
        }
        if (AudioRoutingMatrix.BusHeaders.FirstOrDefault(bus => bus.Id == busId) is { } target && !target.IsListening)
        {
            AudioRoutingMatrix.SetListening(target, true);
            return true;
        }
        return false;
    }

    internal IReadOnlyCollection<string> MonitorBusIds => AudioRoutingMatrix.BusHeaders.Select(bus => bus.Id).ToArray();

    /// <summary>The mixer strips a PFL may name.</summary>
    internal IReadOnlyCollection<string> AudioStripIds =>
        _audioMixChannels.Select(mix => mix.ParticipantId).Where(id => !string.IsNullOrWhiteSpace(id)).ToHashSet(StringComparer.Ordinal);

    /// <summary><c>state.audioMonitor</c>: what the LOCAL monitor carries (a local pfl:&lt;id&gt; outranks the listened bus)
    /// and its volume in dB.</summary>
    internal ControlAudioMonitorState AudioMonitorControlState =>
        new(RemoteControlRules.MonitorSource(AudioRoutingMatrix.MonitorListenBusId, AudioMonitorPflSourceId),
            RemoteControlRules.VolumeDb(AudioMonitorVolume));

    // ---- remote monitor bus (rmon) ----------------------------------------------------------------

    private MonitorSourceChoice _remoteMonitor = MonitorSourceChoice.Program;

    /// <summary>The remote monitor bus <c>rmon</c>'s selection (owner ruling 2026-12-19): driven only by remote clients'
    /// audio.monitor.source.set, never by the local operator, and it never moves the local monitor. Changes push state.</summary>
    public MonitorSourceChoice RemoteMonitorSelection
    {
        get => _remoteMonitor;
        private set
        {
            if (_remoteMonitor == value) return;
            _remoteMonitor = value;
            OnPropertyChanged();
        }
    }

    /// <summary>A remote audio.monitor.source.set: pgm / a bus / pfl:&lt;id&gt; on rmon. PFL keeps rmon's bus, so a later
    /// pgm or bus request replaces both. One core sync (sync-audio-routing-matrix).</summary>
    internal void SetRemoteMonitorSource(MonitorSourceChoice choice)
    {
        var next = choice.PflSourceId is { } pfl ? _remoteMonitor with { PflSourceId = pfl } : choice;
        if (next == _remoteMonitor) return;
        RemoteMonitorSelection = next;
        _ = TrySyncMediaCoreAsync();
    }

    /// <summary><c>state.remoteMonitor</c>: rmon's source (pfl:&lt;id&gt; outranks its bus) and the engine's pflLive report
    /// (debounced, pushed when it settles: <see cref="RemoteMonitorPflLive"/>).</summary>
    internal ControlRemoteMonitorState RemoteMonitorControlState
    {
        get
        {
            var selection = _remoteMonitor;
            var pfl = selection.PflSourceId;
            var fresh = pfl is not null && _bridge.AudioMeters.Read(MeterReadWindow) is not null;
            return new(ControlRemoteMonitorState.RemoteMonitorBusId, RemoteControlRules.MonitorSource(selection.BusId, pfl), pfl,
                _remotePflLive.ForState(pfl, fresh));
        }
    }

    // ---- PFL upkeep from the meter frames (review items 1 and 5) ----------------------------------

    private readonly RemotePflLiveTracker _remotePflLive = new();
    // Verification item 2: frames that STOP without a core restart are noticed here (every 250 ms), so the remote A1
    // never keeps pflLive:true and frozen meters after the core hangs.
    private System.Threading.Timer? _meterStalenessTimer;
    private readonly PflPresenceGuard _localPflPresence = new();
    private readonly PflPresenceGuard _remotePflPresence = new();
    private bool? _remoteMonitorPflLive;

    /// <summary>The engine's settled report that rmon's PFL source is delivering audio. A change pushes state (the
    /// surface watches this property), so a remote A1 sees "no signal" without polling.</summary>
    public bool? RemoteMonitorPflLive
    {
        get => _remoteMonitorPflLive;
        private set
        {
            if (_remoteMonitorPflLive == value) return;
            _remoteMonitorPflLive = value;
            OnPropertyChanged();
        }
    }

    private void InitializeMonitorPflUpkeep()
    {
        _bridge.AudioMeters.Published += OnAudioMetersPublished;
        _bridge.AudioMeters.Cleared += OnAudioMetersCleared;
        _bridge.AudioMeters.WentStale += OnAudioMetersCleared;
        _meterStalenessTimer = new System.Threading.Timer(_ => _bridge.AudioMeters.CheckStale(), null, 250, 250);
        // A local Listen choice on the Audio page is the operator's monitor decision: it ends a local PFL that an OSC /
        // Companion request set (which the Audio page does not show), instead of being silently overridden by it.
        AudioRoutingMatrix.ListeningChanged += OnLocalListenChanged;
    }

    private void DisposeMonitorPflUpkeep()
    {
        _bridge.AudioMeters.Published -= OnAudioMetersPublished;
        _bridge.AudioMeters.Cleared -= OnAudioMetersCleared;
        _bridge.AudioMeters.WentStale -= OnAudioMetersCleared;
        _meterStalenessTimer?.Dispose();
        _meterStalenessTimer = null;
        AudioRoutingMatrix.ListeningChanged -= OnLocalListenChanged;
    }

    /// <summary>A new core, or frames that stopped: pflLive becomes unknown (the contract says null while no frame flows),
    /// and the property change pushes state.</summary>
    private void OnAudioMetersCleared()
    {
        ClearAudioReturnMeters();
        if (_remotePflLive.Reset()) RunOnUiThread(() => RemoteMonitorPflLive = null);
    }

    // ---- local PFL on the Audio page (verification item 6) ------------------------------------------

    /// <summary>True while a local PFL (set by OSC / Companion, LAN Companion included) overrides the monitor: the Audio
    /// page shows it with a Clear button.</summary>
    public bool IsLocalPflActive => AudioMonitorPflSourceId is not null;

    /// <summary>The Audio page's PFL indicator text.</summary>
    public string LocalPflLabel => AudioMonitorPflSourceId is { } pfl ? $"PFL: {pfl}" : string.Empty;

    /// <summary>The Audio page's Clear on the PFL indicator: the monitor returns to its selected bus.</summary>
    public void ClearLocalPfl()
    {
        if (AudioMonitorPflSourceId is not { } pfl) return;
        LaunchLog.Write($"audio: local PFL on '{pfl}' cleared from the Audio page (monitor back to the selected bus)");
        AudioMonitorPflSourceId = null;
        _ = TrySyncMediaCoreAsync();
    }

    private void OnLocalListenChanged()
    {
        if (AudioMonitorPflSourceId is not { } pfl) return;
        LaunchLog.Write($"audio: local Listen changed; local PFL on '{pfl}' cleared (monitor back to the selected bus)");
        AudioMonitorPflSourceId = null;
        _ = TrySyncMediaCoreAsync();
    }

    /// <summary>Runs on the core's stdout reader at the meter rate: cheap checks only, UI work marshalled.</summary>
    private void OnAudioMetersPublished(CoreAudioMetersEvent frame)
    {
        PublishAudioReturnMeters(frame);
        var now = Environment.TickCount64;
        var remotePfl = _remoteMonitor.PflSourceId;
        bool? live = remotePfl is null ? null : frame.PflSourceId == remotePfl && frame.PflLive;
        if (_remotePflLive.OnFrame(remotePfl, live, now))
        {
            var reported = _remotePflLive.Current.Reported;
            RunOnUiThread(() => RemoteMonitorPflLive = reported);
        }

        var localPfl = AudioMonitorPflSourceId;
        if (localPfl is null && remotePfl is null) return;
        IReadOnlyCollection<string> stripIds;
        try { stripIds = AudioStripIds; }
        catch (InvalidOperationException) { return; } // rebuilt on the UI thread mid-read: the next frame checks again
        var localStale = _localPflPresence.IsStale(localPfl, stripIds, now);
        var remoteStale = _remotePflPresence.IsStale(remotePfl, stripIds, now);
        if (localStale || remoteStale) RunOnUiThread(() => ClearStalePfl(localStale ? localPfl : null, remoteStale ? remotePfl : null));
    }

    /// <summary>A PFL whose strip has gone for <see cref="PflPresenceGuard.GraceMs"/>: cleared, so that monitor falls back to
    /// its selected bus, and logged loudly (never a silent change of what someone hears).</summary>
    private void ClearStalePfl(string? localPfl, string? remotePfl)
    {
        var changed = false;
        if (localPfl is not null && AudioMonitorPflSourceId == localPfl)
        {
            LaunchLog.Write($"audio: WARNING local PFL source '{localPfl}' left the mixer; PFL cleared, local monitor back to its selected bus");
            AudioMonitorPflSourceId = null;
            changed = true;
        }
        if (remotePfl is not null && _remoteMonitor.PflSourceId == remotePfl)
        {
            LaunchLog.Write($"audio: WARNING remote monitor PFL source '{remotePfl}' left the mixer; PFL cleared, rmon back to its selected bus");
            RemoteMonitorSelection = _remoteMonitor with { PflSourceId = null };
            changed = true;
        }
        if (changed) _ = TrySyncMediaCoreAsync();
    }

    // ---- framing -----------------------------------------------------------------------------------

    /// <summary>Glides waiting to ride the next scene graph, keyed scene|route. Kept for the glide plus 2 s so every sync
    /// that carries the change (Program and Preview can sync separately) eases it; then dropped, so a later local
    /// canvas edit of the same route is not eased.</summary>
    private readonly Dictionary<string, (int Ms, long UntilTick)> _framingGlides = new(StringComparer.Ordinal);

    /// <summary><c>state.scenes[]</c> with each scene's stored routes (what Program shows for the scene on Program), and the boxes the core drew
    /// for the scene on Preview or Program (placed).</summary>
    internal IReadOnlyList<ControlSceneSummary> SceneSummaries()
    {
        string? SlotSource(int slot) => ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot) is { IsAssigned: true } editor ? editor.SourceId : null;
        var snapshot = NativeControlSnapshot;
        var hotkeys = _sceneHotkeys;
        return Scenes.Where(scene => !SceneCatalogPolicy.IsInternalScene(scene.Id))
            .Select(scene =>
            {
                var routes = StoredRoutesForRead(scene.Id);
                return new ControlSceneSummary(scene.Id, scene.Name, scene.Layout,
                    routes.Select((route, index) => RemoteControlRules.RouteState(index, route,
                        RemoteControlRules.RouteSourceId(route, SlotSource), FramingGlideFor(scene.Id, route.Id))).ToArray(),
                    RemoteControlRules.Placed(scene.Id, snapshot?.PreviewPlacement, snapshot?.ProgramPlacement, routes),
                    hotkeys.TryGetValue(scene.Id, out var key) ? key : "");
            })
            .ToArray();
    }

    /// <summary>A scene's stored routes WITHOUT creating starter routes (GetMutableRoutes does, and GetState may run off the
    /// UI thread). A scene never opened yet reports no routes until it is.</summary>
    private SourceRoute[] StoredRoutesForRead(string sceneId)
    {
        try { return _sceneRoutes.TryGetValue(sceneId, out var routes) ? routes.ToArray() : []; }
        catch (InvalidOperationException) { return []; } // edited on the UI thread mid-read: the next push carries it
    }

    private int? FramingGlideFor(string sceneId, string routeId)
    {
        lock (_framingGlides)
        {
            var key = sceneId + "|" + routeId;
            if (!_framingGlides.TryGetValue(key, out var glide)) return null;
            if (Environment.TickCount64 <= glide.UntilTick) return glide.Ms;
            _framingGlides.Remove(key);
            return null;
        }
    }

    /// <summary>scene.route.framing.set. A scene on Program changes on air now (easing over glideMs); a scene on
    /// Preview changes in Preview (its working draft when it is also on Program and no glide was asked); any other
    /// scene changes in its stored routes. Scope source frames every route that shows the same source in every scene.
    /// Null = applied, else the refusal (nothing changed).</summary>
    internal string? ApplyRouteFraming(RouteFramingRequest request)
    {
        if (!Scenes.Any(scene => scene.Id == request.SceneId) || SceneCatalogPolicy.IsInternalScene(request.SceneId))
            return $"Scene '{request.SceneId}' does not exist.";
        // Only scenes that already have stored routes (the ones state.scenes lists): never create starter routes here.
        if (!_sceneRoutes.TryGetValue(request.SceneId, out var anchorRoutes)) return "That route is not in the scene.";
        var anchor = RemoteControlRules.FindRoute(anchorRoutes, request);
        if (anchor is null) return "That route is not in the scene.";

        var targets = new List<(string SceneId, string RouteId)>();
        if (request.SourceScope && RemoteControlRules.RouteSourceKey(anchor) is { } key)
        {
            foreach (var (sceneId, route) in RemoteControlRules.SameSourceRoutes(
                         Scenes.Select(scene => scene.Id).Where(id => _sceneRoutes.ContainsKey(id)).ToDictionary(id => id, id => (IReadOnlyList<SourceRoute>)_sceneRoutes[id]),
                         key))
                targets.Add((sceneId, route.Id));
        }
        else
        {
            targets.Add((request.SceneId, anchor.Id));
        }

        var onAir = false;
        var inPreview = false;
        foreach (var (sceneId, routeId) in targets)
        {
            var isProgram = sceneId == ActiveSceneId;
            var isPreview = sceneId == PreviewSceneId;
            var programEdit = isProgram && (!isPreview || request.GlideMs is > 0);
            var changed = false;
            if (programEdit || !isPreview)
            {
                if (GetMutableRoutes(sceneId).FirstOrDefault(r => r.Id == routeId) is { } stored)
                    changed |= RemoteControlRules.ApplyFraming(stored, request.Scale, request.OffsetX, request.OffsetY);
            }
            if (isPreview)
            {
                // Also the Preview working copy, so an on-air edit does not show as a pending Take.
                if (GetPreviewEditableRoutes().FirstOrDefault(r => r.Id == routeId) is { } working)
                    changed |= RemoteControlRules.ApplyFraming(working, request.Scale, request.OffsetX, request.OffsetY);
            }
            if (!changed) continue;
            if (programEdit && request.GlideMs is int glideMs && glideMs > 0)
            {
                lock (_framingGlides)
                    _framingGlides[sceneId + "|" + routeId] = (glideMs, Environment.TickCount64 + glideMs + 2000);
            }
            onAir |= programEdit;
            inPreview |= isPreview;
        }

        if (inPreview)
        {
            var routes = GetPreviewEditableRoutes();
            SyncPreviewCanvasLayers(routes);
            PublishPreviewCompositionState(PreviewScene, routes.Select(ResolveRouteFromShowInput).ToList());
            SchedulePreviewRoutingRefresh();
            SyncLiveSceneEditIfNeeded(PreviewSceneId);
        }
        if (onAir) SyncLiveSceneEditIfNeeded(ActiveSceneId);
        OnPropertyChanged(nameof(CanTake));
        return null;
    }
}
