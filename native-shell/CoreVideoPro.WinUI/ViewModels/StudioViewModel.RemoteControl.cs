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
            .Select(mix => RemoteControlRules.Strip(mix, name(mix.ParticipantId)))
            .ToArray();

    /// <summary>The objects the meters are read from (each replaced, never mutated, when new measurements arrive).</summary>
    internal (object? Snapshot, object Channels) MeterSources => (_bridge.LastSnapshot, _audioMixChannels);

    /// <summary>Per-strip meters for <c>/ws/meters</c>: a read of the published channel list (safe off the UI thread).</summary>
    internal IReadOnlyList<ControlStripMeter> StripMeters() =>
        _audioMixChannels.Where(mix => !string.IsNullOrWhiteSpace(mix.ParticipantId))
            .Select(RemoteControlRules.StripMeter).ToArray();

    /// <summary>Per-bus meters for <c>/ws/meters</c> from the last core snapshot (immutable; safe off the UI thread): each
    /// bus tap's peak and RMS, and the master bus's BS.1770 loudness and true peak. -120 = meter not primed = null.</summary>
    internal IReadOnlyList<ControlBusMeter> BusMeters()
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

    /// <summary>audio.monitor.source.set: null busId = Program (normal monitor mix), else listen to that bus (exclusive).</summary>
    internal void SetMonitorListenBus(string? busId)
    {
        if (busId is null)
        {
            if (AudioRoutingMatrix.BusHeaders.FirstOrDefault(bus => bus.IsListening) is { } listening)
                AudioRoutingMatrix.SetListening(listening, false);
            return;
        }
        if (AudioRoutingMatrix.BusHeaders.FirstOrDefault(bus => bus.Id == busId) is { } target && !target.IsListening)
            AudioRoutingMatrix.SetListening(target, true);
    }

    internal IReadOnlyCollection<string> MonitorBusIds => AudioRoutingMatrix.BusHeaders.Select(bus => bus.Id).ToArray();

    /// <summary><c>state.audioMonitor</c>: what the monitor carries and its volume in dB.</summary>
    internal ControlAudioMonitorState AudioMonitorControlState =>
        new(RemoteControlRules.MonitorSource(AudioRoutingMatrix.MonitorListenBusId), RemoteControlRules.VolumeDb(AudioMonitorVolume));

    // ---- framing -----------------------------------------------------------------------------------

    /// <summary>Glides waiting to ride the next scene graph, keyed scene|route. Kept for the glide plus 2 s so every sync
    /// that carries the change (Program and Preview can sync separately) eases it; then dropped, so a later local
    /// canvas edit of the same route is not eased.</summary>
    private readonly Dictionary<string, (int Ms, long UntilTick)> _framingGlides = new(StringComparer.Ordinal);

    /// <summary><c>state.scenes[]</c> with each scene's stored routes (what Program shows for the scene on Program).</summary>
    internal IReadOnlyList<ControlSceneSummary> SceneSummaries()
    {
        string? SlotSource(int slot) => ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot) is { IsAssigned: true } editor ? editor.SourceId : null;
        return Scenes.Where(scene => !SceneCatalogPolicy.IsInternalScene(scene.Id))
            .Select(scene => new ControlSceneSummary(scene.Id, scene.Name, scene.Layout,
                StoredRoutesForRead(scene.Id).Select((route, index) => RemoteControlRules.RouteState(index, route,
                    RemoteControlRules.RouteSourceId(route, SlotSource), FramingGlideFor(scene.Id, route.Id))).ToArray()))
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
