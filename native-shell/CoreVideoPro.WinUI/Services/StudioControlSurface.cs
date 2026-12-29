using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.ViewModels.Transport;
using Microsoft.UI.Dispatching;
using System.ComponentModel;
using System.Text.Json;
using GraphicsPlaylistEntry = CoreVideoPro.MediaCore.Models.GraphicsPlaylistEntry;
using GraphicsPlaylistRow = CoreVideoPro.MediaCore.Models.GraphicsPlaylistRow;
using GraphicsSlots = CoreVideoPro.MediaCore.Models.GraphicsSlots;
using GraphicsSceneTie = CoreVideoPro.MediaCore.Models.GraphicsSceneTie;
using GraphicsSceneTies = CoreVideoPro.MediaCore.Models.GraphicsSceneTies;
using GraphicsSlotSettings = CoreVideoPro.MediaCore.Models.GraphicsSlotSettings;
using NativeGraphicsOperationResult = CoreVideoPro.MediaCore.Models.NativeGraphicsOperationResult;
using ShotLayout = CoreVideoPro.MediaCore.Models.ShotLayout;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Adapts the transport-agnostic <see cref="IControlSurface"/> onto the operator
/// <see cref="StudioViewModel"/>. Every remote invocation is marshaled onto the UI thread (the
/// captured <see cref="DispatcherQueue"/>) before touching a command or bound property — otherwise
/// it would trip the documented CoreMessagingXP 0xc000027b fail-fast. Feedback is pushed (debounced)
/// on relevant <see cref="INotifyPropertyChanged"/> changes. This is the only place the control
/// layer meets WinUI; the OSC/HTTP transports never see the ViewModel.</summary>
public sealed class StudioControlSurface : IControlClientAwareSurface, IControlStateReader, IControlFeedObserver, INativeSnapshotObserver, IControlMeterSource, IControlLeaseTargets, IDisposable
{
    private static readonly TimeSpan FeedbackDebounce = TimeSpan.FromMilliseconds(150);

    // VM properties whose change should push fresh feedback. Deliberately curated so high-rate
    // properties (surfaces, fps, meters) do not spam the transport.
    private static readonly HashSet<string> FeedbackProps = new(StringComparer.Ordinal)
    {
        nameof(StudioViewModel.Recording), nameof(StudioViewModel.Streaming),
        nameof(StudioViewModel.NativeLowerThirdStatus),
        nameof(StudioViewModel.ZoomCaptureSubscribed), nameof(StudioViewModel.EngineStatus),
        nameof(StudioViewModel.ZoomStatus), nameof(StudioViewModel.CommandStatus),
        nameof(StudioViewModel.ActiveSceneId), nameof(StudioViewModel.PreviewSceneId),
        nameof(StudioViewModel.CanTake), nameof(StudioViewModel.ViewMode),
        nameof(StudioViewModel.MultiviewLayoutMode), nameof(StudioViewModel.MultiviewTileCount),
        nameof(StudioViewModel.MultiviewShowLabels), nameof(StudioViewModel.MultiviewShowTally),
        nameof(StudioViewModel.MultiviewShowMeters), nameof(StudioViewModel.MultiviewShowClock),
        nameof(StudioViewModel.AutomationAutoTakeEnabled), nameof(StudioViewModel.AutomationAutoAssignInputsEnabled),
        nameof(StudioViewModel.AutomationLowerThirdsEnabled), nameof(StudioViewModel.AutomationCaptionsEnabled),
        nameof(StudioViewModel.AudioMonitoringEnabled), nameof(StudioViewModel.AudioMonitorVolume),
        nameof(StudioViewModel.AudioMonitorPflSourceId), nameof(StudioViewModel.RemoteMonitorSelection),
        nameof(StudioViewModel.RemoteMonitorPflLive),
        nameof(StudioViewModel.MasterLimiterEnabled), nameof(StudioViewModel.MasteringEnabled),
        nameof(StudioViewModel.MasteringTargetIndex), nameof(StudioViewModel.VirtualCameraEnabled),
        nameof(StudioViewModel.NdiOutputEnabled), nameof(StudioViewModel.NdiOutputStatusLabel),
        nameof(StudioViewModel.StreamNdiGraphicsKeyEnabled), nameof(StudioViewModel.StreamNdiGraphicsName),
        nameof(StudioViewModel.VstPluginHostSummary),
        nameof(StudioViewModel.ProgramLowerThirdKey),
        nameof(StudioViewModel.ProgramLowerThirdEnabled), nameof(StudioViewModel.ShowInputSummary),
        nameof(StudioViewModel.ProductionMode),
        nameof(StudioViewModel.ProgramBufferFrames), nameof(StudioViewModel.ProgramBufferRestartRequired),
        // Graphics playout (#1076): strip truth, guest entries and playlist edits light buttons.
        nameof(StudioViewModel.GraphicsStrip), nameof(StudioViewModel.GuestEntries), nameof(StudioViewModel.GraphicsPlayoutStatus),
        // Panelist tally (#1426): the toggle and the measured link state (not the 1 s age text).
        nameof(StudioViewModel.PanelistTallyEnabled), nameof(StudioViewModel.PanelistTallyStatusKey),
        // Remote protocol v0: the Take transition and its times, the A1 strips (AudioStripsRevision moves on strip edits, not meters), Q&A
        // (GraphicsPlayoutStatus above, plus the playout Changed hook in the constructor).
        nameof(StudioViewModel.TakeTransitionMode), nameof(StudioViewModel.SmartMoveDurationMs), nameof(StudioViewModel.TransitionDurationMs),
        nameof(StudioViewModel.AudioStripsRevision),
    };

    /// <summary>transport.ndi.set / toggle: <see cref="StudioViewModel.SetNdiOutput"/> returns the
    /// refusal reason (NDI left as it was) or null when applied.</summary>
    public static ControlInvokeResult NdiSetResult(string? refusal) =>
        refusal is null ? ControlInvokeResult.Success : ControlInvokeResult.Fail(refusal);

    /// <summary>Every action id this adapter maps onto the ViewModel. A test asserts this covers
    /// <see cref="ControlActionRegistry"/> so a new registry action can't silently be unhandled.</summary>
    public static IReadOnlySet<string> SupportedActionIds { get; } = new HashSet<string>(StringComparer.Ordinal)
    {
        "zoom.join", "zoom.leave", "zoom.speaker.status", "zoom.speaker.hold", "zoom.speaker.exclude", "zoom.speaker.include", "zoom.speaker.follow", "zoom.speaker.timing", "zoom.share.cue",
        "transport.take", "transport.cut", "transport.auto", "transport.transition.set", "transport.ftb.toggle", "transport.ftb.set",
        "transport.record.toggle", "transport.record.set",
        "transport.stream.toggle", "transport.stream.set",
        "transport.stream.rtmp.configure", "transport.stream.srt.configure",
        "transport.ndi.set", "transport.ndi.toggle", "transport.ndi.graphicsKey.set",
        "transport.engine.toggle", "transport.engine.set",
        "transport.virtualcam.toggle", "transport.virtualcam.set", "transport.virtualcam.mirror.set",
        "transport.virtualcam.name.set", "output.canvas.set",
        "scene.select", "scene.cueWithRoutes", "scene.route.set", "scene.list", "scene.restoreStarters", "scene.dynamicGallery.create", "view.setMode", "ui.edit.open", "ui.edit.back", GraphicsPlayoutActions.TileNamesDesign,
        "source.capture.online.set", "input.assign", "input.unassign", "input.name", "input.inShow.set", "source.dropout.set",
        "input.preview", "input.program", "scene.route.framing.set",
        "qa.list", "qa.approve", "qa.in", "qa.next", "qa.out",
        "audio.strip.set", "audio.monitor.source.set",
        "media.rundown.load", "media.rundown.preview", "media.rundown.take",
        "graphics.lowerThird.toggle", "graphics.lowerThird.set", "graphics.caption.set", "graphics.graphic.toggle",
        "graphics.instance.create", "graphics.instance.update", "graphics.instance.cue",
        "graphics.clock.control", "graphics.instance.trigger", "graphics.instance.remove", "graphics.program.clear",
        "graphics.template.select", "graphics.cue.create", "graphics.studio.assign", "graphics.image.import", "graphics.logo.import", "graphics.cue.select", "graphics.cue.action", "graphics.cue.save", "graphics.saved.restore",
        "graphics.template.install", "graphics.template.list", "graphics.template.remove", "graphics.authority.set", "graphics.slots.configure", "graphics.cut.ties", "graphics.group.trigger", "graphics.automation.configure", "graphics.automation.control",
        // Graphics playout (#1076): the ids the Graphics tab, the F-key router and Companion share.
        "graphics.playlist.list", "graphics.playlist.clock", "graphics.playlist.clock.sync", "graphics.scoreboard.set", "graphics.playlist.row.set", "graphics.playlist.row.remove", "graphics.playlist.hotkey.set", "graphics.playlist.slot.set", "graphics.playlist.ties.set", "graphics.slots.settings.set", "graphics.show.export", "graphics.show.import", "graphics.playlist.default",
        "graphics.playIn", "graphics.toPreview", "graphics.playOut", "graphics.preview.remove", "graphics.playOutAll", "graphics.preview.clear", "graphics.strip",
        "graphics.layout.list", "graphics.layout.set", "graphics.layout.remove", "graphics.layout.cue", "graphics.layout.take",
        "graphics.row.toggle", "graphics.row.update", "graphics.show.next", "graphics.palette.updateOnAir", "graphics.layout.cancel", "graphics.data.publish",
        "graphics.tileNames.fixName", "graphics.tileNames.person.set",
        "ohg.gfx.question.in", "ohg.gfx.question.out", "ohg.gfx.headline.in", "ohg.gfx.headline.out",
        "audio.zoomMode.set", "audio.monitor.set", "audio.monitor.volume", "audio.route.set", "audio.masterLimiter.set",
        "audio.mastering.set", "audio.mastering.target", "audio.vst.scan",
        "multiview.layout.set", "multiview.tileCount.set",
        "multiview.showLabels.set", "multiview.showTally.set", "multiview.showMeters.set", "multiview.showClock.set",
        "automation.autoAssignInputs.set",
        "automation.lowerThirds.set", "automation.captions.set",
        "browser.add", "browser.remove", "browser.reload",
        "settings.programBuffer.set",
        "scene.tiles.autofill.set", "scene.tiles.slot.assign", "scene.tiles.exclusion.set",
        "scene.tiles.background.set", "scene.tiles.override.set", "scene.tiles.override.clear", "scene.tiles.crop.set",
        "scene.tiles.names.set",
        "tiles.hands.pin", "tiles.hands.unpin", "tiles.hands.move", "tiles.hands.add", "tiles.hands.remove", "tiles.hands.state",
        "mukana.names.set", "mukana.names.state",
        "tally.enabled.set",
        "account.renew",
    };

    private readonly StudioViewModel _vm;
    private readonly DispatcherQueue _dispatcher;
    private readonly DispatcherQueueTimer _feedbackTimer;
    // state.multiview: checked on a slow timer and pushed only when the rounded geometry changes by value (or the
    // multiview appears / stops). Never from the frame-rate surface updates, which would starve the debounce.
    private readonly DispatcherQueueTimer _multiviewTimer;
    private readonly MultiviewGeometryGate _multiviewGate = new();
    private IReadOnlyList<ControlSceneSummary>? _lastPlacement;

    private bool PlacementChanged()
    {
        var scenes = _vm.SceneSummaries();
        if (RemoteControlRules.SamePlacement(_lastPlacement, scenes)) return false;
        _lastPlacement = scenes;
        return true;
    }
    private static readonly TimeSpan MultiviewCheckInterval = TimeSpan.FromMilliseconds(500);
    private bool _disposed;

    public StudioControlSurface(StudioViewModel viewModel, DispatcherQueue dispatcher)
    {
        _vm = viewModel;
        _dispatcher = dispatcher;
        _feedbackTimer = _dispatcher.CreateTimer();
        _feedbackTimer.IsRepeating = false;
        _feedbackTimer.Interval = FeedbackDebounce;
        _feedbackTimer.Tick += (_, _) => StateChanged?.Invoke(this, GetState());
        _multiviewTimer = _dispatcher.CreateTimer();
        _multiviewTimer.IsRepeating = true;
        _multiviewTimer.Interval = MultiviewCheckInterval;
        _multiviewTimer.Tick += (_, _) => OnMultiviewCheck();
        // Create the playout service here, on the UI thread, so GetState (which transports may
        // call from their own threads) only ever reads an existing strip and never lazily builds it.
        // Build the playout service AFTER the feedback timer exists and BEFORE we
        // subscribe: its first Observe raises property changes that the handler
        // debounces through _feedbackTimer (2026-10-31 startup NullReference fail-fast).
        _ = _vm.GraphicsPlayout;
        _vm.PropertyChanged += OnViewModelPropertyChanged;
        // Remote protocol v0: scene-list and playlist / Q&A structure changes push state too.
        _vm.SceneListChanged.CollectionChanged += OnStructureChanged;
        _vm.GraphicsPlayout.Changed += OnStructureChanged;
        _vm.AudioRoutingMatrix.BusOutputsChanged += OnMonitorListenChanged;
        _vm.AudioRoutingMatrix.ReturnsChanged += OnMonitorListenChanged;
        _vm.ZoomFeedChanged += OnMonitorListenChanged;
        _vm.OperatorAlertsChanged += OnMonitorListenChanged;
        _vm.PerformanceLevelsChanged += OnMonitorListenChanged;
        // Platform account (contract P3): a licence change pushes state. Account raises on the UI thread (UiDispatch).
        _account = _vm.Account;
        _account.PropertyChanged += OnAccountPropertyChanged;
        _multiviewTimer.Start();
    }

    private ControlMultiviewState? CurrentMultiview()
    {
        var source = _vm.MultiviewGeometrySource;
        return RemoteControlRules.MultiviewGeometry(source.Width, source.Height, source.Tiles, source.Live);
    }

    private void OnMultiviewCheck()
    {
        if (_disposed) return;
        // Placement (state.scenes[].placed) rides the same slow check: the core redraws it every frame, so it is pushed only
        // when a box moved by value, never per frame.
        var multiviewChanged = _multiviewGate.Changed(CurrentMultiview());
        var placementChanged = PlacementChanged();
        if (!multiviewChanged && !placementChanged) return;
        _feedbackTimer.Stop();
        _feedbackTimer.Start();
    }

    private readonly AccountViewModel _account;

    private void OnAccountPropertyChanged(object? sender, PropertyChangedEventArgs e) => OnStructureChanged(sender, EventArgs.Empty);

    private void OnMonitorListenChanged() => OnStructureChanged(this, EventArgs.Empty);

    private void OnStructureChanged(object? sender, EventArgs e)
    {
        if (_disposed) return;
        // Playout Changed can come from a background continuation; the debounce timer lives on the UI thread.
        UiDispatch.Run(_dispatcher, () =>
        {
            if (_disposed) return;
            _feedbackTimer.Stop();
            _feedbackTimer.Start();
        }, "control-surface.structure-changed");
    }

    public event EventHandler<ControlState>? StateChanged;

    /// <summary><c>graphics.playOut</c> takes the instance id either as the registry's third
    /// parameter or, the way the playlist/strip chips and OSC send it, as the only argument.
    /// Returns "" when the call names a playlist row instead (rowId [+ sourceId]).</summary>
    public static string PlayOutInstanceId(IReadOnlyList<object?> args)
    {
        var third = Str(args, 2);
        if (third.Length > 0) return third;
        var first = Str(args, 0);
        return first.StartsWith(GraphicsPlayoutService.InstancePrefix, StringComparison.Ordinal) ? first : string.Empty;
    }

    public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
        InvokeAsync(actionId, args, client: null, cancellationToken);

    /// <summary>True for a request that carried a remote <c>client</c> (the gateway, a remote page). The local operator
    /// (no client, or <see cref="ControlClient.Local"/>: loopback, token LAN, trusted OSC) drives the local monitor; any other
    /// client (the gateway's crew, an unauthenticated network caller) drives the remote monitor bus. Same rule as
    /// <see cref="ControlSession.LocalMonitorRefusal"/>.</summary>
    internal static bool IsRemoteClient(ControlClient? client) => client is not null && !client.IsLocal;

    public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, ControlClient? client,
        CancellationToken cancellationToken = default)
    {
        var run = InvokeOnUiAsync(actionId, args, client, cancellationToken);
        // The Studio Remote flyout's LAST REMOTE ACTIONS: what a named remote client (the gateway's crew) ran. Reads, refusals
        // and the local operator are not recorded.
        if (!IsRemoteClient(client) || client!.IsAnonymous || ControlLease.IsReadOnlyAction(actionId)) return run;
        return RecordRemoteActionAsync(run, actionId, args, client);
    }

    private async Task<ControlInvokeResult> RecordRemoteActionAsync(Task<ControlInvokeResult> run, string actionId,
        IReadOnlyList<object?> args, ControlClient client)
    {
        var result = await run.ConfigureAwait(false);
        if (!result.Ok) return result;
        void Record()
        {
            if (_disposed) return;
            try
            {
                var title = ControlCatalog.StaticOnly.TryGet(actionId, out var action) ? action.Title : null;
                var label = RemoteActionLabels.For(actionId, args, title, SceneNameOf, SceneNameOf(_vm.ActiveSceneId));
                _vm.RemoteActions.Record(client, actionId, label, DateTimeOffset.UtcNow);
            }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                LaunchLog.Write("control: remote action record failed: " + ex.Message);
            }
        }
        if (_dispatcher.HasThreadAccess) Record();
        else _dispatcher.TryEnqueue(Record);
        return result;
    }

    // UI thread.
    private string? SceneNameOf(string? sceneId) =>
        string.IsNullOrEmpty(sceneId) ? null : _vm.Scenes.FirstOrDefault(s => string.Equals(s.Id, sceneId, StringComparison.Ordinal))?.Name;

    private Task<ControlInvokeResult> InvokeOnUiAsync(string actionId, IReadOnlyList<object?> args, ControlClient? client,
        CancellationToken cancellationToken)
    {
        // The Q&A / Headline in/out ids (ohg.gfx.*; the persisted names are kept) are explicit operator actions. They run
        // against the rows' real state on the UI thread (idempotent; a refusal is reported and the next press retries).
        if (GraphicsPlayoutService.FeedAction(actionId) is not null)
        {
            return RunFeedActionAsync(actionId, cancellationToken);
        }

        var tcs = new TaskCompletionSource<ControlInvokeResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        // #1705 (measurement only): when the invoke arrived, before it waits for the UI thread.
        var invokeArrivedTicks = System.Diagnostics.Stopwatch.GetTimestamp();
        var invokeArrivedUtc = DateTime.UtcNow;

        async void RunOnUi()
        {
            var latencyTrace = GraphicsOperatorLog.IsPress(actionId)
                ? ShellLatencyTrace.Begin(actionId, invokeArrivedTicks, invokeArrivedUtc) : null;
            try
            {
                // A command may have queued before Dispose closed the surface.
                // Check on the UI thread, where disposal sets the gate, before
                // touching any VM command or property during teardown.
                if (_disposed)
                {
                    tcs.TrySetResult(ControlInvokeResult.Fail("Control surface is shutting down."));
                    return;
                }
                var result = await DispatchAsync(actionId, args, client).ConfigureAwait(true);
                latencyTrace?.Mark("uiResumed");
                LogGraphicsPress(actionId, args, result);
                if (latencyTrace is not null) { latencyTrace.Mark("logged"); LaunchLog.Write(latencyTrace.Format()); }
                tcs.TrySetResult(result);
            }
            catch (Exception ex)
            {
                var failed = ControlInvokeResult.Fail(ex.Message);
                LogGraphicsPress(actionId, args, failed);
                tcs.TrySetResult(failed);
            }
            finally
            {
                latencyTrace?.End();
            }
        }

        if (_dispatcher.HasThreadAccess)
        {
            RunOnUi();
        }
        else if (!_dispatcher.TryEnqueue(RunOnUi))
        {
            tcs.TrySetResult(ControlInvokeResult.Fail("Could not marshal onto the UI thread."));
        }

        return tcs.Task;
    }

    /// <summary>Owner defect 2026-12-02 (ruling 3): one launch.log line per graphics show / hide / step press, whatever sent it (rail, F-key,
    /// Companion, HTTP): the row and its kind, the scene on Program, and the result or the refusal. Runs on the UI thread after the press.</summary>
    private void LogGraphicsPress(string actionId, IReadOnlyList<object?> args, ControlInvokeResult result)
    {
        if (!GraphicsOperatorLog.IsPress(actionId)) return;
        try
        {
            var instanceId = actionId == "graphics.playOut" ? PlayOutInstanceId(args) : "";
            var rowId = instanceId.Length > 0 ? _vm.GraphicsPlayout.RowOf(instanceId)?.Id ?? instanceId : actionId == "graphics.playOutAll" || actionId == GraphicsPlayoutActions.ShowNext ? "" : Str(args, 0);
            if (GraphicsOperatorLog.Press(actionId, args, rowId, rowId.Length > 0 ? _vm.GraphicsPlayout.Row(rowId)?.Kind : null, _vm.ActiveSceneId, result) is { } line) LaunchLog.Write(line);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { LaunchLog.Write("graphics: press log failed: " + ex.Message); }
    }

    // Runs ON the UI thread. Maps a stable action id onto the concrete VM command/property.
    private async Task<ControlInvokeResult> DispatchAsync(string actionId, IReadOnlyList<object?> args, ControlClient? client = null)
    {
        switch (RouteActionId(actionId))
        {
            case "settings.programBuffer.set":
                return ApplyProgramBufferRequest(args.Count > 0 ? args[0] : null, _vm.SaveProgramBufferFrames);
            // ---- Zoom session -------------------------------------------------------
            case "zoom.join":
                _vm.Settings.JoinMeetingUrl = Str(args, 0);
                if (args.Count > 1 && args[1] is string displayName && !string.IsNullOrWhiteSpace(displayName))
                {
                    _vm.Settings.DisplayName = displayName;
                }
                _vm.Settings.IsWebinar = args.Count > 2 && args[2] is bool webinar && webinar;
                if (!_vm.Settings.JoinZoomCommand.CanExecute(null))
                {
                    return ControlInvokeResult.Fail("Zoom join is unavailable in the current state.");
                }
                await _vm.Settings.JoinZoomCommand.ExecuteAsync(null).ConfigureAwait(true);
                if (_vm.Settings.IsWaitingForAdmission)
                    return new ControlInvokeResult(true, Data: "{\"meetingState\":\"waiting_room\"}");
                return _vm.Settings.IsInMeeting
                    ? ControlInvokeResult.Success
                    : ControlInvokeResult.Fail(_vm.Settings.JoinStatus);
            case "zoom.speaker.status":
                return _vm.SpeakerSnapshot?.SpeakerControl is { } speakerState
                    ? new ControlInvokeResult(true, Data: JsonSerializer.Serialize(speakerState))
                    : ControlInvokeResult.Fail("Speaker director status is unavailable.");
            case "zoom.speaker.exclude":
            case "zoom.speaker.include":
            case "zoom.speaker.hold":
            case "zoom.speaker.follow":
            case "zoom.speaker.timing":
                return await SetZoomSpeakerAsync(actionId, args);
            case "zoom.share.cue":
                if (!_vm.CanCueZoomShare) return ControlInvokeResult.Fail("No live Zoom share and matching scene.");
                _vm.CueZoomShareCommand.Execute(null);
                return new ControlInvokeResult(true, PreviewSceneId: _vm.PreviewSceneId);
            case "zoom.leave":
                if (!_vm.Settings.LeaveZoomCommand.CanExecute(null))
                {
                    return ControlInvokeResult.Fail("Zoom leave is unavailable in the current state.");
                }
                await _vm.Settings.LeaveZoomCommand.ExecuteAsync(null).ConfigureAwait(true);
                return !_vm.Settings.IsInMeeting
                    ? ControlInvokeResult.Success
                    : ControlInvokeResult.Fail(_vm.Settings.JoinStatus);

            // ---- Transport ----------------------------------------------------------
            case "transport.ftb.toggle":
                return await _vm.SetProgramBlackoutAsync(null);
            case "transport.ftb.set":
                return await _vm.SetProgramBlackoutAsync(Bool(args, 0));
            case "transport.take":
                return await RunTake(_vm.TakeCommand.CanExecute(null), _vm.TakeForControlAsync).ConfigureAwait(true);
            case "transport.transition.set":
                return _vm.ApplyTakeTransitionControl(args);
            case "transport.auto":
                return await RunTake(_vm.TakeCommand.CanExecute(null), _vm.TakeForControlAsync).ConfigureAwait(true);
            case "transport.cut":
                return await RunTake(_vm.TakeCommand.CanExecute(null), _vm.TakeCutForControlAsync).ConfigureAwait(true);
            case "transport.record.toggle":
                return await RunTransportToggle(_vm.ToggleRecordingCommand, "recording").ConfigureAwait(true);
            case "transport.record.set":
                return await RunOutputSet(_vm.RecordingRequested, _vm.Recording, Bool(args, 0), _vm.CanSetRecording, _vm.SetRecordingAsync, "recording").ConfigureAwait(true);
            case "transport.stream.toggle":
                return await RunTransportToggle(_vm.ToggleStreamingCommand, "streaming").ConfigureAwait(true);
            case "transport.stream.rtmp.configure":
                return _vm.ConfigureStreamDestination(false, args);
            case "transport.stream.srt.configure":
                return _vm.ConfigureStreamDestination(true, args);
            // ---- NDI output (independent of streaming) -------------------------------
            case "transport.ndi.set":
                return NdiSetResult(_vm.SetNdiOutput(Bool(args, 0)));
            case "transport.ndi.toggle":
                return NdiSetResult(_vm.SetNdiOutput(!_vm.NdiOutputEnabled));
            case "transport.ndi.graphicsKey.set":
                // Validated first (NDI on, core capability, name), then applied as one edit with one
                // sync; the core adds or drops only the key sender.
                return _vm.SetNdiGraphicsKey(Bool(args, 0), args.Count > 1 ? args[1] as string : null);
            case "transport.stream.set":
                return await RunOutputSet(_vm.StreamingRequested, _vm.Streaming, Bool(args, 0), _vm.CanSetStreaming, _vm.SetStreamingAsync, "streaming").ConfigureAwait(true);
            case "transport.engine.toggle":
                return await RunTransportToggle(_vm.ToggleEngineCommand, "capture engine").ConfigureAwait(true);
            case "transport.engine.set":
                return await RunTransportSet(_vm.ZoomCaptureSubscribed, Bool(args, 0), _vm.ToggleEngineCommand, "capture engine").ConfigureAwait(true);
            case "transport.virtualcam.toggle":
                _vm.VirtualCameraEnabled = !_vm.VirtualCameraEnabled;
                return ControlInvokeResult.Success;
            case "transport.virtualcam.set":
                _vm.VirtualCameraEnabled = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "transport.virtualcam.mirror.set":
                _vm.VirtualCameraMirror = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "output.canvas.set":
                return _vm.SetCanvasFromControl(Str(args, 0)) is { } canvasRefusal
                    ? ControlInvokeResult.Fail(canvasRefusal)
                    : ControlInvokeResult.Success;
            case "transport.virtualcam.name.set":
                _vm.VirtualCameraDeviceName = Str(args, 0);
                return ControlInvokeResult.Success;

            // ---- Scenes / view ------------------------------------------------------
            case "scene.select":
            {
                // #1070 review: an unknown id used to answer ok while the shell only wrote a
                // status line. Refuse-closed like cueWithRoutes, and report what was queued.
                var selectSceneId = Str(args, 0);
                if (SceneSelectArgs.Refuse(selectSceneId, _vm.Scenes.Select(scene => scene.Id).ToList()) is { } selectError)
                {
                    return ControlInvokeResult.Fail(selectError);
                }
                _vm.SelectSceneCommand.Execute(selectSceneId);
                return string.Equals(_vm.PreviewSceneId, selectSceneId, StringComparison.Ordinal)
                    ? ControlInvokeResult.AppliedPreview(_vm.PreviewSceneId)
                    : ControlInvokeResult.Fail($"Scene '{selectSceneId}' was not queued on Preview.");
            }
            case "scene.cueWithRoutes":
                if (!SceneCueWithRoutesArgs.TryParseRoutes(Str(args, 1), out var parsedRoutes, out var parseError))
                {
                    return ControlInvokeResult.Fail(parseError ?? "routes is not valid JSON.");
                }
                return CuePreviewWithRoutes(Str(args, 0), parsedRoutes);
            case "scene.route.set":
                return CuePreviewWithRoutes(Str(args, 0),
                    new Dictionary<string, int?>(StringComparer.Ordinal) { [Str(args, 1)] = Int(args, 2) });
            case "scene.list":
                return ControlInvokeResult.WithData(ScenesJson());
            case "scene.restoreStarters":
                _vm.RestoreStarterScenesCommand.Execute(null);
                return ControlInvokeResult.Success;
            case "scene.dynamicGallery.create":
                _vm.NewDynamicGalleryCommand.Execute(null);
                return ControlInvokeResult.Success;
            case "scene.tiles.autofill.set":
                _vm.SetTilesAutoFill(Bool(args, 0));
                return ControlInvokeResult.Success;
            case "scene.tiles.slot.assign":
                return ApplyTilesSlotRequest(Double(args, 0), Str(args, 1), _vm.AssignTilesSlot);
            case "scene.tiles.exclusion.set":
                _vm.SetTilesExclusion(Str(args, 0), Bool(args, 1));
                return ControlInvokeResult.Success;
            case "scene.tiles.background.set":
                _vm.SetTilesBackground(Str(args, 0), Str(args, 1));
                return ControlInvokeResult.Success;
            case "scene.tiles.override.set":
                _vm.SetTilesOverride(Str(args, 0), Double(args, 1), Double(args, 2), Double(args, 3), Double(args, 4), Double(args, 5), Double(args, 6), Double(args, 7));
                return ControlInvokeResult.Success;
            case "scene.tiles.override.clear":
                _vm.ClearTilesOverride(Str(args, 0));
                return ControlInvokeResult.Success;
            case "scene.tiles.crop.set":
            {
                if (RemoteControlRules.ParseTilesCrop(args, out var cropError) is not { } crop) return ControlInvokeResult.Fail(cropError!);
                return _vm.ApplyTilesCrop(crop) is { } cropRefusal ? ControlInvokeResult.Fail(cropRefusal) : ControlInvokeResult.Success;
            }
            case "scene.tiles.names.set":
                await _vm.SetTilesNames(Bool(args, 0)).ConfigureAwait(true);
                return ControlInvokeResult.Success;
            case "tiles.hands.pin":
            case "tiles.hands.unpin":
            case "tiles.hands.move":
            case "tiles.hands.add":
            case "tiles.hands.remove":
            case "tiles.hands.state":
                return MukanaHandsControl.Invoke(_vm, RouteActionId(actionId), args);
            case "mukana.names.set":
            case "mukana.names.state":
                return MukanaNamesControl.Invoke(_vm, actionId, args);
            case "view.setMode":
                if (!ViewModeContract.TryNormalize(Str(args, 0), out var viewMode))
                {
                    return ControlInvokeResult.Fail($"Unsupported view mode. Use {ViewModeContract.SupportedModes}.");
                }
                _vm.SetViewModeCommand.Execute(viewMode);
                return ControlInvokeResult.Success;

            case "ui.edit.open":
                return EditLink.TryParse(Str(args, 0), out var link, out var linkError)
                    ? await _vm.EditNavigation.OpenAsync(link!).ConfigureAwait(true)
                    : ControlInvokeResult.Fail(linkError!);
            case "ui.edit.back":
                return _vm.EditNavigation.Back();
            case GraphicsPlayoutActions.TileNamesDesign:
                return await GraphicsPlayoutActions.OpenTileNamesDesignAsync(_vm, Str(args, 0)).ConfigureAwait(true);

            case "media.rundown.load":
                return _vm.LoadVoltRundownClip(Str(args, 0));
            case "media.rundown.preview":
                return _vm.PreviewVoltRundownClip(Str(args, 0), Str(args, 1), Str(args, 2));
            case "media.rundown.take":
                var previewError = _vm.CheckVoltRundownPreview(Str(args, 0), Str(args, 1), Str(args, 2));
                return previewError is null
                    ? await RunTake(_vm.TakeCommand.CanExecute(null), _vm.TakeForControlAsync).ConfigureAwait(true)
                    : ControlInvokeResult.Fail(previewError);

            // ---- Show inputs --------------------------------------------------------
            case "input.assign":
                return AssignInput(Int(args, 0), Str(args, 1));
            case "source.capture.online.set":
            {
                var sourceId = Str(args,0);
                if (!sourceId.StartsWith("capture:",StringComparison.Ordinal)) return ControlInvokeResult.Fail("Choose a capture source ID.");
                var id = sourceId["capture:".Length..];
                if (!_vm.CaptureDevices.Any(d => d.Id == id)) return ControlInvokeResult.Fail("The capture device is unavailable.");
                var online = Bool(args,1);
                if (online) await _vm.ConnectCaptureDeviceCommand.ExecuteAsync(id);
                else await _vm.TakeCaptureDeviceOfflineCommand.ExecuteAsync(id);
                var device = _vm.CaptureDevices.FirstOrDefault(d => d.Id == id);
                return device is not null && (device.ConnectionState == CaptureConnectionState.Connected) == online
                    ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.CommandStatus);
            }
            case "input.unassign":
            {
                if (!TryGetEditor(Int(args,0),out var editor)) return ControlInvokeResult.Fail("Show input slot is out of range.");
                using var write = ShowInputWriteScope.Enter("control-api.unassign");
                _vm.UnassignShowInputCommand.Execute(editor); return ControlInvokeResult.Success;
            }
            case "input.name":
                return NameInput(Int(args, 0), args.Count > 1 ? args[1] as string : null);
            case "input.preview":
            case "input.program":
            {
                if (RemoteControlRules.ParseSlot(args, out var slotError) is not { } slot) return ControlInvokeResult.Fail(slotError!);
                if (_vm.PreviewInputSlot(slot) is { } previewRefusal) return ControlInvokeResult.Fail(previewRefusal);
                if (actionId == "input.preview") return ControlInvokeResult.AppliedPreview(_vm.PreviewSceneId);
                // Straight to Program: the one-up just cued, then a cut (whatever transition is selected).
                return await RunTake(_vm.TakeCommand.CanExecute(null), _vm.TakeCutForControlAsync).ConfigureAwait(true);
            }
            case "scene.route.framing.set":
            {
                if (RemoteControlRules.ParseFraming(args, out var framingError) is not { } framing) return ControlInvokeResult.Fail(framingError!);
                return _vm.ApplyRouteFraming(framing) is { } framingRefusal ? ControlInvokeResult.Fail(framingRefusal) : ControlInvokeResult.Success;
            }
            case "qa.list":
                return ControlInvokeResult.WithData(JsonSerializer.Serialize(QaState(), ControlJson.Options));
            case "qa.approve":
            case "qa.in":
            case "qa.next":
            case "qa.out":
                return await RunQaAsync(actionId, args).ConfigureAwait(true);
            case "control.lease.acquire":
            case "control.lease.release":
            case "control.lease.takeover":
                return ControlInvokeResult.Fail("The switcher lease is answered by the control session (HTTP /invoke, OSC or the gateway).");
            case "input.inShow.set":
                return SetInputInShow(Int(args, 0), Bool(args, 1));
            case "source.dropout.set":
            {
                var sourceId = Str(args, 0);
                if (ValidateDropoutSourceId(sourceId) is { } refusal)
                {
                    return refusal;
                }
                _vm.SetSourceDropoutPolicy(sourceId, Str(args, 1));
                return ControlInvokeResult.Success;
            }

            // ---- Graphics -----------------------------------------------------------
            case "graphics.template.select":
            {
                var workspace = _vm.GraphicsWorkspace;
                if (workspace.Busy) return ControlInvokeResult.Fail("Graphics is busy; private selection was kept.");
                var template = workspace.State?.Templates.FirstOrDefault(t => t.TemplateId == Str(args,0) && t.TemplateVersion == Int(args,1));
                if (template is null) return ControlInvokeResult.Fail("The requested template version is unavailable.");
                workspace.Browse(template); return ControlInvokeResult.Success;
            }
            case "graphics.cue.create":
            {
                var workspace = _vm.GraphicsWorkspace;
                var template = workspace.State?.Templates.FirstOrDefault(t => t.TemplateId == Str(args,0) && t.TemplateVersion == Int(args,1));
                if (template is null) return ControlInvokeResult.Fail("The requested template version is unavailable.");
                var scope = Str(args,2); var sceneId = Str(args,3);
                if (scope is not ("global" or "scene") || (scope == "scene" && !_vm.Scenes.Any(s => s.Id == sceneId)))
                    return ControlInvokeResult.Fail("Choose a global scope or an existing scene.");
                return await workspace.CreateAsync(template,scope,scope == "global" ? "" : sceneId)
                    ? ControlInvokeResult.Success : ControlInvokeResult.Fail(workspace.Status);
            }
            case "graphics.studio.assign":
                // P1 Task 10: a Studio look no longer does anything on air, so the id stays but never reports success.
                return ControlInvokeResult.Fail(StudioLookAssignmentRetired);
            case "graphics.cue.select":
                if (_vm.GraphicsWorkspace.Busy || _vm.GraphicsWorkspace.State?.Instances.Any(i=>i.InstanceId==Str(args,0)) != true)
                    return ControlInvokeResult.Fail("The cue is unavailable or busy.");
                _vm.GraphicsWorkspace.Select(Str(args,0)); return ControlInvokeResult.Success;
            case "graphics.cue.action":
            {
                var workspace=_vm.GraphicsWorkspace;
                var accepted=Str(args,0) switch {
                    "cue" => await workspace.CueAsync(), "show" => await workspace.ShowAsync(),
                    "hide" => await workspace.HideAsync(), "update" => await workspace.UpdateProgramAsync(), _ => false
                };
                return accepted ? ControlInvokeResult.Success : ControlInvokeResult.Fail(workspace.Status);
            }
            case "graphics.cue.save":
                return await _vm.GraphicsLibrary.SaveCueAsync(Str(args,0)) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
            case "graphics.saved.restore":
            {
                await _vm.GraphicsLibrary.LoadAsync();
                var saved=_vm.GraphicsLibrary.Document.Cues.FirstOrDefault(c=>c.Id==Str(args,0));
                return saved is not null && await _vm.GraphicsLibrary.RestoreAsync(saved)
                    ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
            }
            case "graphics.logo.import":
                return await _vm.GraphicsWorkspace.ImportLogoAsync(Str(args,0))
                    ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsWorkspace.ImportStatus);
            case "graphics.image.import":
            {
                var workspace = _vm.GraphicsWorkspace;
                var selected = workspace.SelectedId; var draft = workspace.Draft;
                var image = await workspace.ImportImageAsync(Str(args,0),fullCanvas:true);
                var template = image is null ? null : workspace.State?.Templates.FirstOrDefault(t => t.TemplateId == image.TemplateId && t.TemplateVersion == image.TemplateVersion);
                if (template is null) return ControlInvokeResult.Fail(workspace.ImportStatus);
                if (workspace.SelectedId != selected || workspace.Draft != draft) return ControlInvokeResult.Fail("Graphic imported; a newer private selection or edit was preserved.");
                workspace.Browse(template); return ControlInvokeResult.Success;
            }
            case "graphics.instance.create":
            case "graphics.instance.update":
            case "graphics.instance.cue":
            case "graphics.instance.trigger":
            case "graphics.clock.control":
            case "graphics.instance.remove":
            case "graphics.program.clear":
            case "graphics.template.install":
            case "graphics.template.remove":
            case "graphics.automation.configure":
            case "graphics.automation.control":
            case "graphics.authority.set":
            case "graphics.slots.configure":
            case "graphics.cut.ties":
            case "graphics.group.trigger":
            case "graphics.template.list":
            {
                // Programme final review M1: a Tile names row's group goes through the row (hidden people, the legacy name line), never raw.
                if (actionId == "graphics.group.trigger" && TileNamesGroupIntent(Str(args, 0), _vm.GraphicsPlayout.Playlist) is { } tileIntent)
                {
                    var (tileRowId, tileShow) = tileIntent;
                    return GraphicsResult(await (tileShow ? _vm.GraphicsPlayout.ShowTileNamesAsync(tileRowId) : _vm.GraphicsPlayout.HideTileNamesAsync(tileRowId)).ConfigureAwait(true));
                }
                var result = await _vm.InvokeGraphicsActionAsync(actionId, Str(args, 0)).ConfigureAwait(true);
                return result.Accepted ? ControlInvokeResult.Success : ControlInvokeResult.Fail(result.Reason);
            }
            case "graphics.lowerThird.toggle":
            case "graphics.lowerThird.set":
            {
                // Always the Guest row: Play In / Play Out of the Program subject's entry. The legacy
                // keyer was retired in 1.3 (P1 Task 10, #1166); there is no other path.
                var visible = _vm.LowerThirdIntentVisible;
                var result = await _vm.ApplyStudioLowerThirdIntentAsync(actionId.EndsWith("toggle", StringComparison.Ordinal) ? !visible : Bool(args,0)).ConfigureAwait(true);
                return result.Accepted ? ControlInvokeResult.Success : ControlInvokeResult.Fail(result.Reason);
            }

            // ---- Graphics playout (#1076) ------------------------------------------
            case "graphics.playlist.list":
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                return ControlInvokeResult.WithData(PlaylistJson());
            case "graphics.playlist.clock.sync":
                return GraphicsResult(await _vm.GraphicsPlayout.SyncGameClockAsync(Str(args, 0), Int(args, 1), Bool(args, 2)).ConfigureAwait(true));
            case "graphics.scoreboard.set":
                return GraphicsResult(await _vm.GraphicsPlayout.SetScoreAsync(Str(args, 0), Int(args, 1), Int(args, 2), Str(args, 3)).ConfigureAwait(true));
            case "graphics.playlist.clock":
            {
                if (_vm.GraphicsPlayout.Row(Str(args, 0)) is not { } clockRow) return ControlInvokeResult.Fail("That playlist row does not exist.");
                return GraphicsResult(await _vm.GraphicsPlayout.ClockAsync(GraphicsPlayoutService.EntryFor(clockRow), Str(args, 1)).ConfigureAwait(true));
            }
            case "graphics.playlist.row.set":
            {
                GraphicsPlaylistRow? row;
                try { row = JsonSerializer.Deserialize<GraphicsPlaylistRow>(Str(args, 0), PlayoutJson); }
                catch (JsonException ex) { return ControlInvokeResult.Fail($"rowJson is not a playlist row: {ex.Message}"); }
                if (row is null || !row.IsValid) return ControlInvokeResult.Fail("rowJson is not a valid playlist row (id a-z0-9-, kind guest|title|logo|liveBug|sponsor, name, hotkey F1..F12 or blank, playOutAfterMs 0|8000|15000).");
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                var rows = _vm.GraphicsPlayout.Playlist.ToList();
                var index = rows.FindIndex(r => r.Id == row.Id);
                if (index < 0) rows.Add(row); else rows[index] = row;
                return await SavePlaylist(rows).ConfigureAwait(true);
            }
            case "graphics.playlist.row.remove":
            {
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                var rows = _vm.GraphicsPlayout.Playlist.ToList();
                if (rows.RemoveAll(r => r.Id == Str(args, 0)) == 0) return ControlInvokeResult.Fail("That playlist row does not exist.");
                return await SavePlaylist(rows).ConfigureAwait(true);
            }
            case "graphics.playlist.hotkey.set":
            {
                var rowId = Str(args, 0); var key = Str(args, 1).Trim().ToUpperInvariant();
                if (!GraphicsPlaylistRow.ValidHotkey(key)) return ControlInvokeResult.Fail("key must be F1..F12 or blank.");
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                var rows = _vm.GraphicsPlayout.Playlist;
                if (rows.All(r => r.Id != rowId)) return ControlInvokeResult.Fail("That playlist row does not exist.");
                // One key, one row: a key already assigned elsewhere moves here.
                return await SavePlaylist(rows.Select(r => r.Id == rowId ? r with { Hotkey = key } : key.Length > 0 && r.Hotkey == key ? r with { Hotkey = "" } : r).ToList()).ConfigureAwait(true);
            }
            case "graphics.playlist.slot.set":
            {
                var rowId = Str(args, 0); var slot = Str(args, 1).Trim(); var stack = args.Count > 2 && args[2] is bool stacked && stacked;
                if (SlotSetRefusal(slot) is { } badSlot) return badSlot;
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                if (_vm.GraphicsPlayout.Row(rowId) is not { } slotRow) return ControlInvokeResult.Fail("That playlist row does not exist.");
                if (slotRow.Kind == TileNamesKind) return ControlInvokeResult.Fail("Tile names rows always use the Tile names slot.");
                return await _vm.GraphicsLibrary.SaveRowSlotAsync(rowId, slot.Length == 0 ? null : slot, stack).ConfigureAwait(true)
                    ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
            }
            case "graphics.playlist.ties.set":
            {
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                var names = _vm.GraphicsTieSceneNames;
                var rowId = Str(args, 0); var mode = Str(args, 1).Trim().ToLowerInvariant();
                var row = _vm.GraphicsPlayout.Row(rowId);
                if (TiesSetRefusal(row, mode, Str(args, 2), names, out var ties) is { } badTies) return badTies;
                var tileBefore = _vm.GraphicsPlayout.Playlist.FirstOrDefault(r => r.Kind == TileNamesKind);
                if (!await _vm.GraphicsLibrary.SaveRowTiesAsync(rowId, ties).ConfigureAwait(true)) return ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
                // Owner defect 2026-12-02: a Tile names tie change for the scene on Program takes effect at once (and is logged).
                if (row?.Kind == TileNamesKind && await _vm.AfterTileNamesTiesEditAsync(tileBefore, "graphics.playlist.ties.set").ConfigureAwait(true) is { Accepted: false } live)
                    return ControlInvokeResult.Fail(live.Reason);
                // Arm the core with the saved ties. Program is unchanged; the ties apply from the next cut.
                var armed = await _vm.GraphicsPlayout.ArmTiedRowsAsync().ConfigureAwait(true);
                return TiesArmReply(armed, rowId, _vm.GraphicsPlayout.NotArmedRowIds().Select(id => (id, _vm.GraphicsPlayout.Row(id)?.Name ?? id)).ToArray(),
                    _vm.GraphicsPlayout.SavedRowArmFailure(rowId));
            }
            case "graphics.slots.settings.set":
            {
                var settings = new GraphicsSlotSettings { ReplaceTiming = Str(args, 0).Trim(), LowerThirdSuspendsTileNames = args.Count > 1 && args[1] is bool suspends && suspends };
                if (!settings.IsValid) return ControlInvokeResult.Fail("replaceTiming must be overlap or wait.");
                if (!await _vm.GraphicsLibrary.SaveSlotSettingsAsync(settings).ConfigureAwait(true)) return ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
                return GraphicsResult(await _vm.GraphicsPlayout.ConfigureSlotsAsync(settings).ConfigureAwait(true));
            }
            // Graphics operate P5: show graphics file. Neither action changes Program; the paths come from remote clients and are validated first.
            case "graphics.show.export":
                return await (_showControl ??= new GraphicsShowControl(_vm.GraphicsShowFile)).ExportAsync(Str(args, 0), Str(args, 1), Str(args, 2), Bool(args, 3)).ConfigureAwait(true);
            case "graphics.show.import":
                return await (_showControl ??= new GraphicsShowControl(_vm.GraphicsShowFile)).ImportAsync(Str(args, 0), Bool(args, 1), Str(args, 2), Str(args, 3)).ConfigureAwait(true);
            // P4 Task 8: Tile names controls. Unauthenticated API: ids are validated strictly, no client-supplied paths; they persist only the existing Sources name or row HiddenSourceIds. Program is untouched.
            case "graphics.tileNames.fixName":
                return GraphicsPlayoutService.FixNameRefusal(Str(args, 0), Str(args, 1), KnownTileSource) is { } badName ? ControlInvokeResult.Fail(badName) : FixTileName(Str(args, 0), Str(args, 1));
            case "graphics.tileNames.person.set":
                return await SetTilePersonAsync(Str(args, 0), Str(args, 1), args.Count > 2 ? args[2] : null).ConfigureAwait(true);
            case "graphics.playlist.default":
            {
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                // W6 D1: only operator-made rows block the starter; the automatic Tile names row ("Name people on screen") stays beside it.
                if (GraphicsWorkspaceLibrary.HasOperatorRows(_vm.GraphicsPlayout.Playlist)) return ControlInvokeResult.Fail("A graphics playlist already exists; edit its rows instead.");
                var starterId = Str(args, 0);
                var starter = starterId.Length == 0 ? GraphicsShowStarters.All[0] : GraphicsShowStarters.All.FirstOrDefault(s => s.Id == starterId);
                if (starter is null) return ControlInvokeResult.Fail($"Unknown show starter '{starterId}'. Use one of: {string.Join(", ", GraphicsShowStarters.All.Select(s => s.Id))}.");
                if (_vm.GraphicsWorkspace.State is not { CoreEpoch.Length: > 0 } graphicsState)
                {
                    // Say which link is missing: the core publishes graphics, so a refusal here is a shell-side gap.
                    var last = _vm.LastCoreSnapshotForDiagnostics;
                    var detail = last is null ? "no core snapshot observed yet"
                        : last.Graphics is null ? "the typed snapshot carries no graphics section (raw has it: " + (last.RawJson?.Contains("\"coreEpoch\"", StringComparison.Ordinal) == true) + ")"
                        : last.Graphics.CoreEpoch.Length == 0 ? "graphics section has an empty coreEpoch"
                        : "graphics workspace session not yet observed (State " + (_vm.GraphicsWorkspace.State is null ? "null" : "present") + ")";
                    return ControlInvokeResult.Fail("Native Graphics is unavailable: " + detail + ".");
                }
                // The preset shot layouts (Open, Two-up, Panel, Clean) install with the default rows;
                // layouts the operator already saved are kept.
                var presetLayouts = _vm.GraphicsPlayout.Layouts.Count == 0 ? GraphicsWorkspaceLibrary.DefaultShotLayouts() : null;
                try
                {
                    var rows = GraphicsWorkspaceLibrary.WithStarterRows(GraphicsWorkspaceLibrary.DefaultPlaylistFor(starter, graphicsState), _vm.GraphicsPlayout.Playlist);
                    return await _vm.GraphicsLibrary.SavePlaylistAsync(rows, presetLayouts).ConfigureAwait(true) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
                }
                catch (InvalidOperationException ex) { return ControlInvokeResult.Fail(ex.Message); }
            }
            case "graphics.playIn":
            case "graphics.toPreview":
            {
                if (ResolvePlaylistEntry(Str(args, 0), Str(args, 1), out var entry) is { } refusal) return refusal;
                var result = actionId == "graphics.playIn" ? await _vm.GraphicsPlayout.PlayInAsync(entry!).ConfigureAwait(true) : await _vm.GraphicsPlayout.ToPreviewAsync(entry!).ConfigureAwait(true);
                return GraphicsResult(result);
            }
            case "graphics.playOut":
            {
                // The playlist/strip chips (and OSC) pass the instance id as the only argument; the
                // registry's named form puts it third. Either spelling hides that one instance.
                var instanceId = PlayOutInstanceId(args);
                if (instanceId.Length > 0) return GraphicsResult(await _vm.GraphicsPlayout.PlayOutAsync(instanceId).ConfigureAwait(true));
                var rowId = Str(args, 0); var sourceId = Str(args, 1);
                if (rowId.Length == 0) return ControlInvokeResult.Fail("graphics.playOut needs rowId (plus sourceId for a guest entry) or instanceId.");
                if (_vm.GraphicsPlayout.Row(rowId) is not { } row) return ControlInvokeResult.Fail("That playlist row does not exist.");
                if ((row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants) && sourceId.Length == 0)
                {
                    // "Hide guest" / "Hide names list" with no source: every entry of that row on Program goes out.
                    var onAir = _vm.GraphicsPlayout.HideOrder(_vm.GraphicsStrip.OnProgram.Concat(_vm.GraphicsStrip.Held).Where(i => i.RowId == rowId).Select(i => i.InstanceId)).ToArray();
                    if (onAir.Length == 0) return ControlInvokeResult.Fail($"{row.Name} is not on Program.");
                    NativeGraphicsOperationResult last = new() { Accepted = true };
                    foreach (var id in onAir) { last = await _vm.GraphicsPlayout.PlayOutAsync(id).ConfigureAwait(true); if (!last.Accepted) break; }
                    return GraphicsResult(last);
                }
                return GraphicsResult(await _vm.GraphicsPlayout.PlayOutAsync(GraphicsPlayoutService.InstanceIdFor(rowId, row.Kind == GraphicsPlaylistRow.Guest ? sourceId : "")).ConfigureAwait(true));
            }
            case "graphics.preview.remove":
                return GraphicsResult(await _vm.GraphicsPlayout.RemoveFromPreviewAsync(Str(args, 0)).ConfigureAwait(true));
            case "graphics.playOutAll":
                return GraphicsResult(await _vm.GraphicsPlayout.PlayOutAllAsync().ConfigureAwait(true));
            case "graphics.preview.clear":
                return GraphicsResult(await _vm.GraphicsPlayout.ClearPreviewAsync().ConfigureAwait(true));
            case "graphics.strip":
                return ControlInvokeResult.WithData(JsonSerializer.Serialize(ControlStrip(), PlayoutJson));

            // ---- Shot layouts (#1076 slice 2) ---------------------------------------
            case "graphics.layout.list":
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                return ControlInvokeResult.WithData(LayoutsJson());
            case "graphics.layout.set":
            {
                ShotLayout? layout;
                try { layout = JsonSerializer.Deserialize<ShotLayout>(Str(args, 0), PlayoutJson); }
                catch (JsonException ex) { return ControlInvokeResult.Fail($"layoutJson is not a shot layout: {ex.Message}"); }
                if (layout is null || !layout.IsValid) return ControlInvokeResult.Fail("layoutJson is not a valid shot layout (id a-z0-9-, name, sceneId or blank, rowIds, hotkey Shift+F1..Shift+F11 or blank, playOutOthers).");
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                if (layout.SceneId.Length > 0 && _vm.Scenes.All(scene => scene.Id != layout.SceneId))
                    return ControlInvokeResult.Fail($"Scene '{layout.SceneId}' is not in this show. Use one of: {string.Join(", ", _vm.Scenes.Select(scene => scene.Id))}.");
                var missing = layout.RowIds.Where(id => _vm.GraphicsPlayout.Row(id) is null).ToArray();
                if (missing.Length > 0) return ControlInvokeResult.Fail($"Playlist rows do not exist: {string.Join(", ", missing)}.");
                var layouts = _vm.GraphicsPlayout.Layouts.ToList();
                // One key, one layout: a key already assigned elsewhere moves here.
                if (layout.Hotkey.Length > 0) layouts = layouts.Select(l => l.Id != layout.Id && l.Hotkey == layout.Hotkey ? l with { Hotkey = "" } : l).ToList();
                var index = layouts.FindIndex(l => l.Id == layout.Id);
                if (index < 0) layouts.Add(layout); else layouts[index] = layout;
                return await SaveLayouts(layouts).ConfigureAwait(true);
            }
            case "graphics.layout.remove":
            {
                await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
                var layouts = _vm.GraphicsPlayout.Layouts.ToList();
                if (layouts.RemoveAll(l => l.Id == Str(args, 0)) == 0) return ControlInvokeResult.Fail("That shot layout does not exist.");
                return await SaveLayouts(layouts).ConfigureAwait(true);
            }
            case "graphics.layout.cue":
                return GraphicsResult(await _vm.CueLayoutAsync(Str(args, 0)).ConfigureAwait(true));
            case "graphics.layout.take":
                return GraphicsResult(await _vm.CueAndTakeLayoutAsync(Str(args, 0)).ConfigureAwait(true));
            // ---- Studio graphics rail (P1). Never confirms: confirmation is UI-only. ------------
            case "graphics.row.toggle":
            {
                var rowId = Str(args, 0); var sourceId = Str(args, 1);
                if (RowToggleRefusal(_vm.GraphicsPlayout.Row, rowId) is { } missing) return missing;
                var row = _vm.GraphicsPlayout.Row(rowId)!;
                // P4: Tile names is one group Show or Hide (armed counts as up); the service owns the whole decision.
                if (row.Kind == GraphicsPlaylistRow.TileNames)
                    return GraphicsResult(await _vm.GraphicsPlayout.ToggleTileNamesAsync(rowId, args.Count > 2 ? Str(args, 2) : null).ConfigureAwait(true));
                // P1 final review I2: a toggle while this row's Show is still pending means Hide once it settles, never a
                // second Show (the strip has not caught up yet). A named source toggles only its own instance.
                var pendingShows = _vm.GraphicsPlayout.ShowsPending(rowId);
                if (GraphicsRowToggle.UsesSource(row) && sourceId.Length > 0)
                    pendingShows = pendingShows.Where(id => id == GraphicsPlayoutService.InstanceIdFor(rowId, sourceId)).ToArray();
                if (pendingShows.Count > 0)
                {
                    if (args.Count > 2 && Str(args, 2) == GraphicsRowToggle.DirectionShow) return ControlInvokeResult.Success; // a stale Show item never hides
                    return GraphicsResult(await _vm.GraphicsPlayout.HideAfterShowAsync(rowId, pendingShows).ConfigureAwait(true));
                }
                // P2: a held row (suspended under a Full screen, or waiting for a slot) toggles off: Hide cancels it, never a replay.
                var onAir = _vm.GraphicsPlayout.RowUp(rowId).ToArray();
                if (row.HasVariants && onAir.Select(i => i.SourceId).LastOrDefault(s => s.Length > 0) is { } visible) _lastShownVariant[rowId] = visible;
                _lastShownVariant.TryGetValue(rowId, out var last);
                var plan = GraphicsRowToggle.Plan(row, onAir.Select(i => i.SourceId).ToArray(), sourceId, last);
                if (args.Count > 2 && GraphicsRowToggle.Contradicts(plan, Str(args, 2))) return ControlInvokeResult.Success; // a stale menu item never inverts
                if (plan.Hide)
                {
                    var hide = plan.HideSourceId.Length > 0 ? onAir.Where(i => i.SourceId == plan.HideSourceId) : onAir;
                    NativeGraphicsOperationResult hidden = new() { Accepted = true };
                    // P2: held graphics before their suspenders, so none replays its entrance on the way out.
                    foreach (var instanceId in _vm.GraphicsPlayout.HideOrder(hide.Select(i => i.InstanceId))) { hidden = await _vm.GraphicsPlayout.PlayOutAsync(instanceId).ConfigureAwait(true); if (!hidden.Accepted) break; }
                    return GraphicsResult(hidden);
                }
                // Task 8.3: Q&A without OHG loads its first waiting question inside PlayInAsync (the playout's one Show / Cue funnel).
                if (ResolvePlaylistEntry(rowId, plan.ShowSourceId.Length > 0 ? plan.ShowSourceId : sourceId, out var entry) is { } refusal) return refusal;
                var shown = await _vm.GraphicsPlayout.PlayInAsync(entry!).ConfigureAwait(true);
                if (shown.Accepted && row.HasVariants) _lastShownVariant[rowId] = entry!.SourceId;
                return GraphicsResult(shown);
            }
            case GraphicsPlayoutActions.ShowNext:
                // W4 step key: each step runs this surface's own row toggle (never confirms, like every API call).
                return await _vm.StepGraphicsShowAsync((id, a) => InvokeAsync(id, a, CancellationToken.None)).ConfigureAwait(true);
            case "graphics.row.update":
                if (_vm.GraphicsPlayout.Row(Str(args, 0)) is null) return RowNotFound(Str(args, 0));
                return GraphicsResult(await _vm.GraphicsPlayout.UpdateRowOnAirAsync(Str(args, 0)).ConfigureAwait(true));
            case "graphics.palette.updateOnAir":
                return GraphicsResult(await _vm.GraphicsPlayout.UpdateOnAirAsync().ConfigureAwait(true));
            case "graphics.layout.cancel":
                return GraphicsResult(await _vm.GraphicsPlayout.CancelLayoutAsync().ConfigureAwait(true));
            case "graphics.data.publish":
                if (_vm.GraphicsPlayout.Row(Str(args, 0)) is null) return RowNotFound(Str(args, 0));
                return GraphicsResult(await _vm.GraphicsPlayout.PublishDataAsync(Str(args, 0)).ConfigureAwait(true));
            case "graphics.caption.set":
                // P1 Task 11: sets the Caption row's text (and speaker); when that row is on air it updates at once.
                return GraphicsResult(await _vm.GraphicsPlayout.SetCaptionAsync(Str(args, 0), args.Count > 1 && args[1] is string speaker ? speaker : null).ConfigureAwait(true));

            // ---- Audio --------------------------------------------------------------
            case "audio.zoomMode.set":
            {
                var mode = Str(args, 0).Trim();
                if (string.Equals(mode, ZoomAudioModePreference.PerGuestIsoValue, StringComparison.OrdinalIgnoreCase))
                {
                    _vm.SetZoomAudioMode(perGuestIso: true);
                    return ControlInvokeResult.Success;
                }
                if (string.Equals(mode, ZoomAudioModePreference.ProgramMixValue, StringComparison.OrdinalIgnoreCase))
                {
                    _vm.SetZoomAudioMode(perGuestIso: false);
                    return ControlInvokeResult.Success;
                }
                return ControlInvokeResult.Fail("mode must be 'perGuestIso' or 'programMix'.");
            }
            case "audio.monitor.set":
                return await ApplyAudioMonitorControlAsync(args, enabled: Bool(args, 0));
            case "audio.monitor.volume":
                return await ApplyAudioMonitorControlAsync(args, volume: Math.Clamp(Double(args, 0), 0.0, 1.0));
            case "audio.route.set":
                return await ApplyAudioRouteControlAsync(args);
            case "audio.strip.set":
            {
                if (RemoteControlRules.ParseStrip(args, out var stripError) is not { } strip) return ControlInvokeResult.Fail(stripError!);
                return _vm.ApplyAudioStripChange(strip) is { } stripRefusal ? ControlInvokeResult.Fail(stripRefusal) : ControlInvokeResult.Success;
            }
            case "audio.monitor.source.set":
            {
                // pfl:<id> is the engine's monitor-only pre-fader listen. It never touches Solo: Solo restricts the
                // whole mix, Program included, and a remote A1 must never change what the audience hears.
                if (RemoteControlRules.ParseMonitorSourceChoice(args, _vm.MonitorBusIds, _vm.AudioStripIds, out var monitorError) is not { } choice)
                    return ControlInvokeResult.Fail(monitorError!);
                // Owner ruling 2026-12-19: a remote client's request drives the remote monitor bus (rmon) only; the
                // local operator's monitor (mon, local listen, local Solo) is never changed by a remote action.
                if (IsRemoteClient(client)) _vm.SetRemoteMonitorSource(choice);
                else _vm.SetMonitorSource(choice);
                return ControlInvokeResult.Success;
            }
            case "audio.masterLimiter.set":
                _vm.MasterLimiterEnabled = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "audio.mastering.set":
                _vm.MasteringEnabled = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "audio.mastering.target":
                _vm.MasteringTargetIndex = Math.Clamp(Int(args, 0), 0, 2);
                return ControlInvokeResult.Success;
            case "audio.vst.scan":
                _vm.RequestVstPluginScan();
                return ControlInvokeResult.Success;

            // ---- Multiview ----------------------------------------------------------
            case "multiview.layout.set":
                _vm.MultiviewLayoutMode = StudioViewModel.NormalizeMultiviewLayoutMode(Str(args, 0));
                return ControlInvokeResult.Success;
            case "multiview.tileCount.set":
                _vm.MultiviewTileCount = StudioViewModel.ClampMultiviewTileCount(Int(args, 0));
                return ControlInvokeResult.Success;
            case "multiview.showLabels.set":
                _vm.MultiviewShowLabels = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "multiview.showTally.set":
                _vm.MultiviewShowTally = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "multiview.showMeters.set":
                _vm.MultiviewShowMeters = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "multiview.showClock.set":
                _vm.MultiviewShowClock = Bool(args, 0);
                return ControlInvokeResult.Success;

            // ---- Panelist tally (#1426) ---------------------------------------------
            case "tally.enabled.set":
                _vm.PanelistTallyEnabled = Bool(args, 0); // persists, then configures or stops off the UI thread
                return ControlInvokeResult.Success;

            // ---- Account (platform phase 2, contract P3) ----------------------------
            case "account.renew":
                return AccountControlNode.Renew(_vm.Account); // returns at once; the renewal runs on the thread pool

            // ---- Automation ---------------------------------------------------------
            case "automation.magic":
            case "automation.toggle":
            case "automation.autoTake.set":
                return ControlInvokeResult.Fail(CoreVideoPro.WinUI.ViewModels.MagicScene.MagicSceneCoordinator.SceneAutomationUnavailable);
            case "automation.autoAssignInputs.set":
                _vm.AutomationAutoAssignInputsEnabled = Bool(args, 0);
                return ControlInvokeResult.Success;
            case "automation.lowerThirds.set":
            {
                // Lower thirds are native instances only (P1 Task 10, #1166): arm the native rules, never the
                // retired legacy MagicScene key.
                var result=await _vm.ApplyManagedGraphicsAutomationAsync(Bool(args,0));
                return result.Accepted?ControlInvokeResult.Success:ControlInvokeResult.Fail(result.Reason);
            }
            case "automation.captions.set":
                return Bool(args, 0)
                    ? ControlInvokeResult.Fail(CoreVideoPro.WinUI.ViewModels.MagicScene.MagicSceneCoordinator.AutomaticCaptionsUnavailable)
                    : ControlInvokeResult.Success;

            // ---- Browser sources (BR-1) ----------------------------------------------
            case "browser.add":
            {
                var url = Str(args, 0);
                if (url.Length == 0)
                {
                    return ControlInvokeResult.Fail("browser.add requires a url argument.");
                }
                _vm.NewBrowserSourceUrl = url;
                // Optional width/height pick one of the offered sizes (3840x2160 down to 960x540,
                // within the GPU tier like the canvas picker; BR-2 grows a custom-size dialog).
                // A size above the tier is refused; any other size falls back to 1920x1080.
                if (args.Count > 2 && args[1] is int w && args[2] is int h && w > 0 && h > 0)
                {
                    if (!_vm.SelectBrowserSourceSize(w, h))
                    {
                        if (CoreVideoPro.WinUI.Services.GpuTierPolicy.BrowserSourceSizes.Contains((w, h)))
                        {
                            return ControlInvokeResult.Fail($"browser.add: {w}x{h} is above this GPU's canvas ceiling ({_vm.GpuTierPolicy.CanvasCeiling}).");
                        }
                        _vm.SelectBrowserSourceSize(1920, 1080);
                    }
                }
                await _vm.AddBrowserSourceCommand.ExecuteAsync(null).ConfigureAwait(true);
                return ControlInvokeResult.Success;
            }
            case "browser.remove":
                try
                {
                    await _vm.RemoveBrowserSourceAsync(Str(args, 0)).ConfigureAwait(true);
                    return ControlInvokeResult.Success;
                }
                catch (Exception ex)
                {
                    return ControlInvokeResult.Fail(ex.Message);
                }
            case "browser.reload":
                try
                {
                    await _vm.ReloadBrowserSourceAsync(Str(args, 0)).ConfigureAwait(true);
                    return ControlInvokeResult.Success;
                }
                catch (Exception ex)
                {
                    return ControlInvokeResult.Fail(ex.Message);
                }

            default:
                return ControlInvokeResult.Fail($"Action '{actionId}' is not implemented by the WinUI surface.");
        }
    }

    // ---- Graphics playout helpers (#1076) ---------------------------------------------------
    private static readonly JsonSerializerOptions PlayoutJson = new(JsonSerializerDefaults.Web);

    /// <summary>The control reply for a graphics operation. An accepted Show that replaced or suspended other graphics
    /// (graphics operate P2) answers with their instance ids as data, so a surface can say what left Program.</summary>
    internal static ControlInvokeResult GraphicsResult(NativeGraphicsOperationResult result) =>
        !result.Accepted ? ControlInvokeResult.Fail(result.Reason)
        : result.ReplacedInstanceIds.Count > 0 || result.SuspendedInstanceIds.Count > 0
            ? ControlInvokeResult.WithData(JsonSerializer.Serialize(new { replaced = result.ReplacedInstanceIds, suspended = result.SuspendedInstanceIds }))
            : ControlInvokeResult.Success;

    private async Task<ControlInvokeResult> SavePlaylist(IReadOnlyList<GraphicsPlaylistRow> rows) =>
        await _vm.GraphicsLibrary.SavePlaylistAsync(rows).ConfigureAwait(true) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
    private async Task<ControlInvokeResult> SaveLayouts(IReadOnlyList<ShotLayout> layouts) =>
        await _vm.GraphicsLibrary.SaveShotLayoutsAsync(layouts).ConfigureAwait(true) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);

    private IReadOnlyList<ControlGraphicsLayout> ControlLayouts() =>
        _vm.GraphicsPlayout.Layouts.Select(l => new ControlGraphicsLayout(l.Id, l.Name, l.SceneId, l.Hotkey)).ToArray();

    /// <summary>#1070: the scene rail as data, so a drill can verify a catalog id still exists
    /// before cueing it (the outputs drill cues `intro` / `speaker-slides` by id). The hidden
    /// multiview-solo scenes are filtered (SceneCatalogPolicy.SceneListJson).</summary>
    private string ScenesJson() => SceneCatalogPolicy.SceneListJson(_vm.Scenes, _vm.PreviewSceneId, _vm.ActiveSceneId, _vm.SceneHotkeys);

    private string LayoutsJson() => JsonSerializer.Serialize(new
    {
        layouts = _vm.GraphicsPlayout.Layouts.Select(l => new
        {
            id = l.Id, name = l.Name, sceneId = l.SceneId, rowIds = l.RowIds, hotkey = l.Hotkey, playOutOthers = l.PlayOutOthers,
            sceneExists = l.SceneId.Length == 0 || _vm.Scenes.Any(scene => scene.Id == l.SceneId),
        }),
        scenes = _vm.Scenes.Select(scene => new { id = scene.Id, name = scene.Name }),
        previewSceneId = _vm.PreviewSceneId, activeSceneId = _vm.ActiveSceneId,
    }, PlayoutJson);

    private GraphicsShowControl? _showControl;

    /// <summary>Parses the import's <c>choicesJson</c>; null with <paramref name="error"/> set when it is not valid.</summary>
    internal static GraphicsShowImportChoices? ParseImportChoices(string json, out string? error) => GraphicsShowControl.ParseChoices(json, out error);

    /// <summary>The Tile names playlist kind (P2 Task 8 adds it to the model; until then no row has it).</summary>
    private const string TileNamesKind = "tileNames";
    /// <summary>graphics.playlist.slot.set: blank (automatic) or any slot but Tile names, which only Tile names rows use.</summary>
    internal static ControlInvokeResult? SlotSetRefusal(string slot) =>
        slot.Length == 0 || (GraphicsSlots.All.Contains(slot, StringComparer.Ordinal) && slot != GraphicsSlots.TileNames) ? null
            : ControlInvokeResult.Fail("slot must be blank or one of: " + string.Join(", ", GraphicsSlots.All.Where(s => s != GraphicsSlots.TileNames)) + ".");
    /// <summary>The words a successful graphics.playlist.ties.set carries (the control surface's reply text is the operator-facing note).</summary>
    public const string TiesSavedNote = "Saved. Program is unchanged; the ties apply from the next cut.";
    /// <summary>The reply to a saved tie set. The note when the core took the saved row's ties; "Saved, but not armed (name)" with the core's
    /// reason when it refused that row; another row's refusal is never blamed on the saved row (it is listed as data on a success). When the
    /// saved row itself failed to arm for any other reason (<paramref name="savedRowFailure"/>, from
    /// <see cref="GraphicsPlayoutService.ArmFailure"/>), the reply is "Saved, but not ready: name: reason" even while another row is
    /// capacity-unarmed (final review T6).</summary>
    internal static ControlInvokeResult TiesArmReply(NativeGraphicsOperationResult armed, string savedRowId, IReadOnlyList<(string Id, string Name)> notArmed,
        (string Name, string Reason)? savedRowFailure = null)
    {
        if (savedRowFailure is { } failure && notArmed.All(r => r.Id != savedRowId))
            return ControlInvokeResult.Fail($"Saved, but not ready: {failure.Name}: {failure.Reason}");
        if (notArmed.Any(r => r.Id == savedRowId))
            return ControlInvokeResult.Fail($"Saved, but not armed ({string.Join(", ", notArmed.Select(r => r.Name))}): " + armed.Reason);
        if (!armed.Accepted && notArmed.Count == 0) return ControlInvokeResult.Fail("Saved, but not armed: " + armed.Reason);
        var others = notArmed.Select(r => r.Name).ToArray();
        return ControlInvokeResult.WithData(others.Length == 0 ? JsonSerializer.Serialize(new { note = TiesSavedNote })
            : JsonSerializer.Serialize(new { note = TiesSavedNote, notArmed = others }));
    }
    /// <summary>graphics.playlist.ties.set validation, in the documented order: mode, row, scenes in this show, at most 16, "Only in" needs one,
    /// then the row rules. Null when valid; <paramref name="ties"/> is null for an untie (blank mode) and the names come from the live scenes.</summary>
    internal static ControlInvokeResult? TiesSetRefusal(GraphicsPlaylistRow? row, string mode, string sceneIdsText, IReadOnlyDictionary<string, string> sceneNames, out GraphicsSceneTies? ties)
    {
        ties = null;
        if (mode.Length > 0 && mode is not (GraphicsSceneTies.Only or GraphicsSceneTies.Except)) return ControlInvokeResult.Fail("mode must be blank, only or except.");
        if (row is null) return ControlInvokeResult.Fail("That playlist row does not exist.");
        if (mode.Length == 0) return null;
        var ids = sceneIdsText.Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries).Distinct(StringComparer.Ordinal).ToArray();
        foreach (var id in ids)
            if (!sceneNames.ContainsKey(id)) return ControlInvokeResult.Fail($"scene '{id}' is not in this show.");
        if (ids.Length > GraphicsSceneTies.MaxScenes) return ControlInvokeResult.Fail($"Choose at most {GraphicsSceneTies.MaxScenes} scenes.");
        if (ids.Length == 0) return ControlInvokeResult.Fail(mode == GraphicsSceneTies.Only ? "Only in needs at least one scene." : "All except needs at least one scene.");
        if (GraphicsSceneTieRules.Refusal(row, mode) is { } refusal) return ControlInvokeResult.Fail(refusal);
        ties = new GraphicsSceneTies { Mode = mode, Scenes = ids.Select(id => new GraphicsSceneTie(id, sceneNames[id])).ToArray() };
        return null;
    }
    /// <summary>The refusal every graphics row action gives for an unknown rowId (the graphics.playIn text).</summary>
    /// <summary>P1 Task 10 review: graphics.graphic.toggle keeps its id and parameter but is graphics.row.toggle (its id
    /// argument is a playlist row id). The retired overlay list is no longer reachable from the control API.</summary>
    /// <summary>graphics.studio.assign keeps its id but refuses: a Studio look no longer reaches air (P1 Task 10).</summary>
    public const string StudioLookAssignmentRetired = "Studio look assignment was retired in 1.3. Add the design to Show graphics instead.";
    /// <summary>The Tile names row and direction a raw <c>graphics.group.trigger</c> request names (its <c>slotGroup</c> is that row's id and
    /// its action is show or hide), or null for any other group or a malformed request (sent raw; the core validates it).</summary>
    internal static (string RowId, bool Show)? TileNamesGroupIntent(string request, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        try
        {
            using var document = System.Text.Json.JsonDocument.Parse(request);
            var root = document.RootElement;
            if (root.ValueKind != System.Text.Json.JsonValueKind.Object || !root.TryGetProperty("slotGroup", out var group) || group.ValueKind != System.Text.Json.JsonValueKind.String ||
                !root.TryGetProperty("action", out var action) || action.ValueKind != System.Text.Json.JsonValueKind.String) return null;
            var show = action.GetString() switch { "show" => true, "hide" => false, _ => (bool?)null };
            var rowId = group.GetString()!;
            return show is { } direction && rows.Any(r => r.Id == rowId && r.Kind == GraphicsPlaylistRow.TileNames) ? (rowId, direction) : null;
        }
        catch (System.Text.Json.JsonException) { return null; }
    }

    internal static string RouteActionId(string actionId) => actionId == "graphics.graphic.toggle" ? "graphics.row.toggle" : actionId;
    /// <summary>The row toggle's refusal for a row id that is not in the playlist: the same text graphics.playIn gives.</summary>
    internal static ControlInvokeResult? RowToggleRefusal(Func<string, GraphicsPlaylistRow?> row, string rowId) => row(rowId) is null ? RowNotFound(rowId) : null;
    private static ControlInvokeResult RowNotFound(string rowId) => ControlInvokeResult.Fail(rowId.Length == 0 ? "rowId is required." : $"Playlist row '{rowId}' does not exist.");

    /// <summary>The names-list line graphics.row.toggle last showed per row, so the toggle after a Hide shows the next line.</summary>
    private readonly Dictionary<string, string> _lastShownVariant = new(StringComparer.Ordinal);

    /// <summary>rowId (+ optional sourceId) -> playable entry. Guest rows need a bound source: the
    /// given one, else the current Program subject. Other rows ignore sourceId.</summary>
    private ControlInvokeResult? ResolvePlaylistEntry(string rowId, string sourceId, out GraphicsPlaylistEntry? entry)
    {
        entry = null;
        if (_vm.GraphicsPlayout.Row(rowId) is not { } row) return RowNotFound(rowId);
        if (row.HasVariants)
        {
            // Names list: a named variant, else the next one after whatever is on Program.
            entry = sourceId.Length > 0 ? GraphicsPlayoutService.VariantEntries(row).FirstOrDefault(e => e.SourceId == sourceId) : GraphicsPlayoutService.NextVariant(row, _vm.GraphicsStrip.OnProgram.Where(i => i.RowId == rowId).Select(i => i.SourceId));
            return entry is null ? ControlInvokeResult.Fail($"'{sourceId}' is not a line of {row.Name}'s names list.") : null;
        }
        if (row.Kind != GraphicsPlaylistRow.Guest) { entry = GraphicsPlayoutService.EntryFor(row); return null; }
        if (sourceId.Length > 0)
        {
            entry = _vm.GuestEntries.FirstOrDefault(e => e.RowId == rowId && e.SourceId == sourceId);
            return entry is null ? ControlInvokeResult.Fail($"'{sourceId}' is not bound to a Show Input, so it has no guest entry.") : null;
        }
        var subject = _vm.ProgramSubjectGuestEntry?.SourceId;
        entry = _vm.GuestEntries.FirstOrDefault(e => e.RowId == rowId && e.SourceId == subject);
        return entry is null ? ControlInvokeResult.Fail("No Program subject is bound to a Show Input. Pass sourceId to choose a guest.") : null;
    }

    private ControlGraphicsStrip ControlStrip()
    {
        var strip = _vm.GraphicsStrip;
        static ControlGraphicsStripItem Chip(GraphicsStripItem item) => new(item.InstanceId, item.RowId, item.SourceId, item.Label, item.Owner, item.Visibility);
        return new ControlGraphicsStrip
        {
            OnProgram = strip.OnProgram.Select(Chip).ToArray(),
            OnPreview = strip.OnPreview.Select(Chip).ToArray(),
            Auto = strip.Auto.Select(Chip).ToArray(),
            AutomationMode = strip.AutomationMode,
            AutomationArmed = strip.AutomationArmed,
        };
    }

    private bool KnownTileSource(string sourceId) => _vm.TileNameCandidates().Any(c => c.SourceId == sourceId);

    private ControlInvokeResult FixTileName(string sourceId, string name) { _vm.SetSourceDisplayName(sourceId, name); return ControlInvokeResult.Success; }

    /// <summary>graphics.tileNames.person.set: save the row's hidden people, then let the plates follow. Hiding needs a person who is on the
    /// show; showing again only removes the id from the list.</summary>
    private async Task<ControlInvokeResult> SetTilePersonAsync(string rowId, string sourceId, object? shownArg)
    {
        if (shownArg is not bool shown) return ControlInvokeResult.Fail("shown must be true or false.");
        await _vm.GraphicsLibrary.LoadAsync().ConfigureAwait(true);
        var (rows, refusal) = GraphicsPlayoutService.WithPersonShown(_vm.GraphicsPlayout.Playlist, rowId, sourceId, shown);
        if (refusal is not null) return ControlInvokeResult.Fail(refusal);
        if (!shown && !KnownTileSource(sourceId)) return ControlInvokeResult.Fail($"No source {sourceId} on this show.");
        if (!await _vm.GraphicsLibrary.SavePlaylistAsync(rows!).ConfigureAwait(true)) return ControlInvokeResult.Fail(_vm.GraphicsLibrary.Status);
        await _vm.GraphicsPlayout.SyncTileNamesAsync().ConfigureAwait(true);
        return ControlInvokeResult.Success;
    }

    private IReadOnlyList<ControlGraphicsPlaylistRow> ControlPlaylist() =>
        _vm.GraphicsPlayout.Playlist.Select(r => new ControlGraphicsPlaylistRow(r.Id, r.Kind, r.Name, r.Hotkey, r.PlayOutAfterMs,
            _vm.GraphicsStrip.OnProgram.Any(i => i.RowId == r.Id), _vm.GraphicsStrip.OnPreview.Any(i => i.RowId == r.Id), _vm.GraphicsPlayout.RowDirtyOnAir(r.Id),
            _vm.GraphicsPlayout.EffectiveSlot(r), _vm.GraphicsStrip.Held.Any(i => i.RowId == r.Id),
            r.SceneTies?.Mode ?? "", r.SceneTies?.Scenes.Select(t => t.SceneId).ToArray(), GraphicsPlayoutService.RowArmed(_vm.GraphicsStrip, r.Id))).ToArray();

    private string PlaylistJson() => JsonSerializer.Serialize(new
    {
        rows = _vm.GraphicsPlayout.Playlist.Select(r => new
        {
            id = r.Id, kind = r.Kind, name = r.Name, hotkey = r.Hotkey, playOutAfterMs = r.PlayOutAfterMs,
            templateId = r.TemplateId, templateVersion = r.TemplateVersion, followSources = r.FollowSources, showClock = r.ShowClock,
            hasImage = r.Image is not null, instanceId = r.Kind == GraphicsPlaylistRow.Guest ? null : GraphicsPlayoutService.InstanceIdFor(r.Id, ""),
        }),
        guests = _vm.GuestEntries.Select(e => new { rowId = e.RowId, sourceId = e.SourceId, label = e.Label, title = e.Title, instanceId = GraphicsPlayoutService.InstanceIdFor(e) }),
        programSubjectSourceId = _vm.ProgramLowerThirdSubjectSourceId,
    }, PlayoutJson);

    private ControlInvokeResult CuePreviewWithRoutes(string sceneId, IReadOnlyDictionary<string, int?> routes)
    {
        if (!_vm.TryGetSceneRouteIds(sceneId, out var routeIds))
        {
            return ControlInvokeResult.Fail($"Unknown scene '{sceneId}'.");
        }

        var knownScenes = _vm.Scenes.Select(scene => scene.Id).ToList();
        var slots = _vm.ShowInputs.Select(input => input.SlotNumber).ToList();
        var error = SceneCueWithRoutesArgs.Refuse(sceneId, knownScenes, routeIds, slots, routes);
        if (error is not null)
        {
            return ControlInvokeResult.Fail(error);
        }

        _vm.SelectSceneCommand.Execute(sceneId);
        if (!string.Equals(_vm.PreviewSceneId, sceneId, StringComparison.Ordinal))
        {
            return ControlInvokeResult.Fail($"Scene '{sceneId}' was not queued on Preview.");
        }

        var missing = _vm.SetPreviewRouteSlots(routes);
        if (missing.Count > 0)
        {
            return ControlInvokeResult.Fail($"Unknown route '{missing[0]}' on scene '{sceneId}'.");
        }

        return ControlInvokeResult.AppliedPreview(_vm.PreviewSceneId);
    }

    private ControlInvokeResult AssignInput(int slot, string sourceId)
    {
        if (!TryGetEditor(slot, out var editor))
        {
            return ControlInvokeResult.Fail($"Show Input slot {slot} is out of range (1-{_vm.ShowInputEditors.Count}).");
        }

        // Operator-equivalent path (Companion/control API) — named so slot-write logs
        // distinguish it from an in-app picker action.
        using var _ = ShowInputWriteScope.Enter("control-api.assign");

        if (sourceId.StartsWith("zoom:", StringComparison.Ordinal))
        {
            editor.Kind = ShowInputKind.ZoomParticipant;
            editor.ParticipantId = sourceId["zoom:".Length..];
        }
        else if (sourceId.StartsWith("media:", StringComparison.Ordinal))
        {
            editor.Kind = ShowInputKind.Media;
            editor.ParticipantId = sourceId;  // Media stores the full "media:<id>" in ParticipantId.
        }
        else if (sourceId.StartsWith("capture:", StringComparison.Ordinal))
        {
            var deviceId = sourceId["capture:".Length..];
            editor.Kind = ResolveCaptureKind(deviceId);
            editor.CaptureDeviceId = deviceId;
        }
        else
        {
            return ControlInvokeResult.Fail($"Unrecognized source id '{sourceId}' (expected zoom:/capture:/media:).");
        }

        editor.InShow = true;
        return ControlInvokeResult.Success;
    }

    private ShowInputKind ResolveCaptureKind(string deviceId)
    {
        var device = _vm.CaptureDevices.FirstOrDefault(d => string.Equals(d.Id, deviceId, StringComparison.Ordinal));
        return device is null ? ShowInputKind.UvcWebcam : ShowInputRosterService.InferCaptureDeviceKind(device);
    }

    private ControlInvokeResult NameInput(int slot, string? name)
    {
        if (!TryGetEditor(slot, out var editor))
        {
            return ControlInvokeResult.Fail($"Show Input slot {slot} is out of range.");
        }

        editor.DisplayName = name ?? string.Empty;  // blank resets to the derived name
        return ControlInvokeResult.Success;
    }

    private ControlInvokeResult SetInputInShow(int slot, bool inShow)
    {
        if (!TryGetEditor(slot, out var editor))
        {
            return ControlInvokeResult.Fail($"Show Input slot {slot} is out of range.");
        }

        editor.InShow = inShow;
        return ControlInvokeResult.Success;
    }

    private bool TryGetEditor(int slot, out ShowInputSlotViewModel editor)
    {
        // Slots are 1-based on the wire.
        var index = slot - 1;
        if (index >= 0 && index < _vm.ShowInputEditors.Count)
        {
            editor = _vm.ShowInputEditors[index];
            return true;
        }

        editor = null!;
        return false;
    }

    public ControlState GetState()
    {
        var inputs = _vm.ShowInputEditors
            .Select(editor =>
            {
                var (online, tally) = _vm.InputPresence(editor.SlotNumber, editor.SourceId);
                return new ControlInputState(
                    editor.SlotNumber,
                    editor.InShow,
                    editor.Kind.ToString(),
                    editor.SourceId,
                    editor.DisplayName,
                    online,
                    tally);
            })
            .ToList();
        var inputNames = inputs
            .Where(input => !string.IsNullOrWhiteSpace(input.SourceId))
            .GroupBy(input => input.SourceId!, StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.First().Name, StringComparer.Ordinal);
        var audioMix = _vm.AudioMix;
        var appliedMonitor = _vm.AppliedAudioMonitorSession;
        var audioSources = audioMix.Participants
            .Where(source => !string.IsNullOrWhiteSpace(source.ParticipantId))
            .OrderBy(source => source.ParticipantId, StringComparer.Ordinal)
            .Select(source => new ControlAudioSourceState(
                source.ParticipantId,
                AudioName(inputNames, source.ParticipantId),
                source.OutputLevel,
                // #1469: the core's measured sample peak and RMS (dBFS), null until measured. Never LUFS.
                source.MeasuredPeakDbfs,
                source.MeasuredRmsDbfs,
                source.Muted || source.SourceMuted,
                source.Status))
            .ToList();

        var state = NativeControlEvidence.Apply(new ControlState
        {
            ProgramBufferRequestedFrames = _vm.ProgramBufferFrames,
            ProgramBufferSessionRequestedFrames = _vm.ProgramBufferSessionRequestedFrames,
            ProgramBufferRestartRequired = _vm.ProgramBufferRestartRequired,
            Recording = _vm.Recording,
            Streaming = _vm.Streaming,
            EngineOn = _vm.ZoomCaptureSubscribed,
            CanTake = _vm.CanTake,
            ProgramBlackout = _vm.ProgramBlackout,
            // The strip's lower-third chip is the only evidence (#1076 C2, P1 Task 10): the legacy key was retired.
            // NativeLowerThirdVisible below stays the core's own observation of key:lower-third.
            LowerThirdOnAir = _vm.GraphicsLowerThirdOnAir,
            ZoomStatus = _vm.ZoomStatus,
            EngineStatus = _vm.EngineStatus,
            CommandStatus = _vm.CommandStatus,
            ActiveSceneId = _vm.ActiveSceneId,
            PreviewSceneId = _vm.PreviewSceneId,
            PreviewTilesNamesOn = _vm.PreviewNamesOn,
            ViewMode = _vm.ViewMode.ToString(),
            MultiviewLayoutMode = _vm.MultiviewLayoutMode,
            MultiviewTileCount = _vm.MultiviewTileCount,
            Multiview = CurrentMultiview(),
            AutomationOn = _vm.ProductionMode != ProductionMode.Manual,
            AutoTake = _vm.AutomationAutoTakeEnabled,
            AutoAssignInputs = _vm.AutomationAutoAssignInputsEnabled,
            AutoLowerThirds = _vm.AutomationLowerThirdsEnabled,
            AutoCaptions = _vm.AutomationCaptionsEnabled,
            AutomationDiagnostic = _vm.MagicScene.Diagnostic,
            AudioMonitorOn = appliedMonitor?.MonitorEnabled ?? false,
            AudioMonitorVolume = appliedMonitor?.MonitorVolume ?? 0,
            AudioMonitorAuthorityEpoch = appliedMonitor?.MonitorControl?.AuthorityEpoch ?? string.Empty,
            AudioMonitorRevision = appliedMonitor?.MonitorControl?.Revision ?? 0,
            AudioMonitorLastResult = appliedMonitor?.MonitorControl?.LastResult?.Status ?? string.Empty,
            AudioRouteAuthorityEpoch = _vm.NativeControlSnapshot?.AudioRoutingMatrix.Control?.AuthorityEpoch ?? string.Empty,
            AudioRouteRevision = _vm.NativeControlSnapshot?.AudioRoutingMatrix.Control?.Revision ?? 0,
            AudioRouteLastResult = _vm.NativeControlSnapshot?.AudioRoutingMatrix.Control?.LastResult?.Status ?? string.Empty,
            AudioRoutes = _vm.NativeControlSnapshot?.AudioRoutingMatrix.Sends
                .Select(send => new ControlAudioRouteState(send.SourceId, send.BusId, send.GainDb)).ToArray() ?? [],
            ControlRecoverySummary = _vm.ControlRecoverySummary,
            ZoomRosterEpoch = _vm.NativeControlSnapshot?.RosterEpoch ?? string.Empty,
            ZoomRosterRevision = _vm.NativeControlSnapshot?.RosterRevision ?? 0,
            ZoomParticipantIds = _vm.RoomParticipantsForInputs.Select(participant => participant.Id).ToArray(),
            ZoomAudioMode = ZoomAudioModePreference.Format(_vm.ZoomAudioMode),
            MasterLimiterOn = _vm.MasterLimiterEnabled,
            MasteringOn = _vm.MasteringEnabled,
            MasteringTarget = _vm.MasteringTargetIndex,
            AudioSourceCount = audioSources.Count,
            ProgramTruePeakDbfs = _vm.MasteringMeterTruePeakDbfs,
            ProgramLoudnessLufs = audioMix.LoudnessLufs,
            AudioValidationSummary = _vm.AudioValidationSummary,
            VstHostStatus = _vm.VstHostStatus,
            VstPluginCount = _vm.VstPlugins.Count,
            VstHostSummary = _vm.VstPluginHostSummary,
            NdiOutputOn = _vm.NdiOutputEnabled,
            NdiOutputStatus = _vm.NdiOutputStatusLabel,
            NdiGraphicsKeyOn = _vm.StreamNdiGraphicsKeyEnabled,
            NdiGraphicsKeyName = StudioStreamOutputValidation.ResolveNdiGraphicsKeyName(_vm.StreamNdiProgramName, _vm.StreamNdiGraphicsName),
            VirtualCameraOn = _vm.VirtualCameraEnabled,
            VirtualCameraStatus = _vm.VirtualCameraStatusLabel,
            VirtualCameraRawStatus = _vm.VirtualCameraRawStatus,
            Inputs = inputs,
            AudioSources = audioSources,
            GraphicsStrip = ControlStrip(),
            GraphicsPlaylist = ControlPlaylist(),
            GraphicsLayouts = ControlLayouts(),
            Tally = _vm.PanelistTallyControlState(),
            Alerts = _vm.OperatorAlertsForControl(),
            Performance = _vm.PerformanceForControl(),
            Account = _account.ControlNode(),
            // Remote protocol v0 (section 2). state.lease is overlaid by the ControlSession.
            Transition = _vm.TransitionControlState,
            AudioStrips = _vm.AudioStripStates(id => AudioName(inputNames, id)),
            AudioMonitor = _vm.AudioMonitorControlState,
            RemoteMonitor = _vm.RemoteMonitorControlState,
            AudioReturns = _vm.AudioReturnsForControl(),
            ZoomFeed = _vm.ZoomFeedForControl(),
            Qa = QaState(),
            Scenes = _vm.SceneSummaries(),
        }, _vm.NativeControlSnapshot);

        return state;
    }

    private static string AudioName(IReadOnlyDictionary<string, string> inputNames, string sourceId) =>
        inputNames.GetValueOrDefault(sourceId) ?? inputNames.GetValueOrDefault($"zoom:{sourceId}") ?? sourceId;

    /// <summary><c>/ws/meters</c> (remote protocol v0 section 3): strips from the published mixer channels, buses from the
    /// last core snapshot. Both are plain reads of already published data (no UI hop, no core round-trip). The shell
    /// receives them at the snapshot cadence (about 4 Hz), so consecutive 25 Hz frames repeat values; LUFS-M/S and true
    /// peak per strip are not measured by the core and are null.</summary>
    public ControlMeterReading ReadMeters()
    {
        lock (_meterGate)
        {
            // The revision moves only when the shell received new measurements (a new core snapshot or mixer channel list),
            // so /ws/meters and the gateway send a frame only on change.
            // The core's fast meter frames move the feed revision ~26 times a second; without them (a hosted core) the
            // snapshot and channel list still do. One read of the feed projects both lists (MeterReading).
            var (snapshot, channels, feedRevision) = _vm.MeterSources;
            if (!ReferenceEquals(snapshot, _meterSnapshot) || !ReferenceEquals(channels, _meterChannels) || feedRevision != _meterFeedRevision)
            {
                _meterSnapshot = snapshot;
                _meterChannels = channels;
                _meterFeedRevision = feedRevision;
                _meterRevision++;
            }
            return _vm.MeterReading() with { Revision = _meterRevision };
        }
    }

    private readonly RemoteControlRules.FeedFailureLogGate _feedLog = new();

    /// <summary>No silent failure: a stalled state feed (every remote command stays pending) is written to launch.log on
    /// the first failure and then at most every 10 s while it lasts, and once when it recovers.</summary>
    public void OnStateFeedReadFailed(Exception error, ControlFeedHealth health)
    {
        if (_feedLog.ShouldLog(DateTimeOffset.UtcNow))
            LaunchLog.Write($"control: STATE FEED STALLED (remote commands stay pending): attempt {health.ConsecutiveFailures} for frame {health.PendingSeq} " +
                $"failed since {health.StalledSince:HH:mm:ss.fff}: {error.Message}");
    }

    public void OnStateFeedRecovered(ControlFeedHealth stalled)
    {
        _feedLog.Reset();
        LaunchLog.Write($"control: state feed recovered after {stalled.ConsecutiveFailures} failed read(s) since {stalled.StalledSince:HH:mm:ss.fff}.");
    }

    private readonly object _meterGate = new();
    private object? _meterSnapshot;
    private object? _meterChannels;
    private long _meterRevision;
    private long _meterFeedRevision = -1;

    /// <summary>Fourth review of #1500: an exempt graphics call on a Tile names, scene-tied or slot-group target is a switcher call. The
    /// playlist and strip are UI-owned, so this resolves on the UI thread like the state read.</summary>
    public Task<bool> TargetDrivesSwitcherAsync(string actionId, IReadOnlyList<object?> boundArgs, CancellationToken cancellationToken)
    {
        var routed = RouteActionId(actionId);
        bool Resolve()
        {
            try
            {
                return routed == GraphicsPlayoutActions.ShowNext
                    ? GraphicsLeaseTargets.AnyDrivesSwitcher(_vm.GraphicsShowStepper.RowsTouchedByNextStep(_vm.GraphicsPlayout.Playlist), _vm.GraphicsPlayout.Playlist)
                    : _vm.GraphicsPlayout.CallDrivesSwitcher(routed, boundArgs);
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException($"control: lease target of {actionId} could not be resolved (refused as target-unknown)", ex);
                throw;
            }
        }
        if (_dispatcher.HasThreadAccess) return Task.FromResult(Resolve());
        var tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        if (!_dispatcher.TryEnqueue(() =>
            {
                try { tcs.TrySetResult(Resolve()); }
                catch (Exception ex) { tcs.TrySetException(ex); }
            }))
            tcs.TrySetException(new InvalidOperationException("Could not marshal the lease target check onto the UI thread."));
        return cancellationToken.CanBeCanceled ? tcs.Task.WaitAsync(cancellationToken) : tcs.Task;
    }

    /// <summary>PR #1471 review: the state reads UI-owned collections (scenes, routes, Show Inputs), so the numbered feed
    /// reads it on the UI thread, like the debounced push always did. Faults propagate (the feed retries the same seq).</summary>
    public Task<ControlState> ReadStateAsync(CancellationToken cancellationToken = default)
    {
        if (_dispatcher.HasThreadAccess) return Task.FromResult(GetState());
        var tcs = new TaskCompletionSource<ControlState>(TaskCreationOptions.RunContinuationsAsynchronously);
        if (!_dispatcher.TryEnqueue(() =>
            {
                try { tcs.TrySetResult(GetState()); }
                catch (Exception ex) { tcs.TrySetException(ex); }
            }))
            tcs.TrySetException(new InvalidOperationException("Could not marshal the state read onto the UI thread."));
        return cancellationToken.CanBeCanceled ? tcs.Task.WaitAsync(cancellationToken) : tcs.Task;
    }

    /// <summary><c>state.qa</c> from the Q&amp;A row: the local queue, or (Mukana connected) the row's question plus the one waiting for approval.</summary>
    private ControlQaState QaState()
    {
        var playout = _vm.GraphicsPlayout;
        return RemoteControlRules.Qa(playout.FeedRow(GraphicsPlaylistRow.QuestionFeed), _vm.UsesQuestionFeed, playout.NextQuestion);
    }

    /// <summary>qa.approve / qa.in / qa.next / qa.out over the Q&amp;A row (runs on the UI thread). Show and Hide go through the
    /// same feed actions as <c>ohg.gfx.question.in/out</c>, so the row's real state decides and nothing is shadowed.</summary>
    private async Task<ControlInvokeResult> RunQaAsync(string actionId, IReadOnlyList<object?> args)
    {
        var playout = _vm.GraphicsPlayout;
        var usesFeed = _vm.UsesQuestionFeed;
        switch (actionId)
        {
            case "qa.approve":
            {
                var id = RemoteControlRules.ParseQuestionId(args, required: true, out var idError);
                if (idError is not null) return ControlInvokeResult.Fail(idError);
                if (!usesFeed)
                {
                    // Typed questions are the operator's own: already approved.
                    var queue = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)?.Questions;
                    return queue?.Items.Any(q => q.Id == id) == true ? ControlInvokeResult.Success : ControlInvokeResult.Fail("That question does not exist.");
                }
                if (id == RemoteControlRules.RowQuestionId) return ControlInvokeResult.Success;
                if (id != RemoteControlRules.MukanaQuestionId || playout.NextQuestion is null) return ControlInvokeResult.Fail("No question is waiting for approval.");
                return GraphicsResult(await playout.ApproveQuestionAsync().ConfigureAwait(true));
            }
            case "qa.in":
            {
                var id = RemoteControlRules.ParseQuestionId(args, required: false, out var idError);
                if (idError is not null) return ControlInvokeResult.Fail(idError);
                if (id.Length > 0)
                {
                    if (usesFeed)
                    {
                        if (id == RemoteControlRules.MukanaQuestionId) return ControlInvokeResult.Fail("Approve the question first (qa.approve).");
                        if (id != RemoteControlRules.RowQuestionId) return ControlInvokeResult.Fail("That question does not exist.");
                    }
                    else if (await playout.LoadQuestionByIdAsync(id).ConfigureAwait(true) is { Accepted: false } loaded)
                    {
                        return ControlInvokeResult.Fail(loaded.Reason);
                    }
                }
                // PR #1471 review: a Show of a row already on Program is a no-op, so a question just loaded (or approved) onto
                // an on-air row would never reach viewers while state named it. On air, Update carries the row's text (no
                // entrance replay; an up-to-date row is a no-op success); off air, Show.
                return RemoteControlRules.QaShowStep(playout.FeedOnAir(GraphicsPlaylistRow.QuestionFeed)) == QaShowStep.UpdateOnAir
                    ? GraphicsResult(await playout.UpdateRowOnAirAsync(playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Id).ConfigureAwait(true))
                    : await RunFeedActionAsync("ohg.gfx.question.in", CancellationToken.None).ConfigureAwait(true);
            }
            case "qa.next":
            {
                if (usesFeed) return ControlInvokeResult.Fail("No approved question is waiting: approve the waiting question (qa.approve), then qa.in.");
                var onAir = playout.FeedOnAir(GraphicsPlaylistRow.QuestionFeed);
                var next = await playout.NextQuestionAsync().ConfigureAwait(true);
                if (!next.Accepted) return ControlInvokeResult.Fail(next.Reason);
                // On air the next question replaces the current one through Update (no entrance replay, the owner's Next rule);
                // off air it is shown.
                if (!onAir) return await RunFeedActionAsync("ohg.gfx.question.in", CancellationToken.None).ConfigureAwait(true);
                var row = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
                return GraphicsResult(await playout.UpdateRowOnAirAsync(row.Id).ConfigureAwait(true));
            }
            default:
                return await RunFeedActionAsync("ohg.gfx.question.out", CancellationToken.None).ConfigureAwait(true);
        }
    }

    /// <summary>Serves the media core's own snapshot to read-only transports (GET /snapshot).
    ///
    /// This is a plain read of the reference the bridge already publishes on its existing sync
    /// cadence — no core round-trip, no UI-thread marshal, no lock the render path takes. The
    /// snapshot record is immutable, so handing out the reference cannot race a publication: a
    /// concurrent publish swaps in a new record and this caller keeps the one it read.
    ///
    /// Redaction is not optional here — <see cref="CoreSnapshotObserver.Observe"/> is the only
    /// way the raw text reaches the control layer.</summary>
    public NativeSnapshotObservation GetNativeSnapshot()
    {
        var observation = CoreSnapshotObserver.Observe(_vm.NativeControlSnapshot);
        return new NativeSnapshotObservation(
            observation.Json,
            observation.ReceivedUtc,
            observation.UnavailableReason);
    }

    /// <summary><c>ohg.gfx.question.in/out</c> and <c>ohg.gfx.headline.in/out</c>: Show / Hide the row on the UI thread through
    /// <see cref="GraphicsPlayoutService.FeedActionAsync"/>, which reads the row's real state. A missing Q&amp;A or Headline row is added
    /// first (by an "in" press only, <see cref="PrepareFeedActionAsync"/>). A refusal goes to the command status line and (from playout) the rail row.</summary>
    private Task<ControlInvokeResult> RunFeedActionAsync(string actionId, CancellationToken cancellationToken)
    {
        var tcs = new TaskCompletionSource<ControlInvokeResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        async void RunOnUi()
        {
            try
            {
                if (_disposed) { tcs.TrySetResult(ControlInvokeResult.Fail("Control surface is shutting down.")); return; }
                if (await PrepareFeedActionAsync(_vm.GraphicsPlayout, actionId).ConfigureAwait(true) is { } missing)
                {
                    ReportFeedRefusal(missing);
                    tcs.TrySetResult(ControlInvokeResult.Fail(missing));
                    return;
                }

                var result = await _vm.GraphicsPlayout.FeedActionAsync(actionId, cancellationToken).ConfigureAwait(true);
                if (!result.Accepted) ReportFeedRefusal(result.Reason);
                tcs.TrySetResult(result.Accepted ? ControlInvokeResult.Success : ControlInvokeResult.Fail(result.Reason));
            }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                LaunchLog.Write($"graphics: {actionId} failed :: {ex}");
                tcs.TrySetResult(ControlInvokeResult.Fail(ex.Message));
            }
        }

        UiDispatch.Run(_dispatcher, RunOnUi, "control-surface.feed-row");
        return tcs.Task;
    }

    private void ReportFeedRefusal(string reason) => _vm.CommandStatus = reason;

    /// <summary>Before a feed action: an "in" press adds its own row when it is missing (never the other feed's); an "out" press adds
    /// nothing, so a feed row deleted in Manage stays deleted. Null = go ahead, else the refusal.</summary>
    internal static async Task<string?> PrepareFeedActionAsync(GraphicsPlayoutService playout, string actionId) =>
        GraphicsPlayoutService.FeedAction(actionId) is { Show: true } route
            ? await playout.EnsureFeedRowsAsync(route.Feed).ConfigureAwait(true)
            : null;

    private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_disposed || _feedbackTimer is null || e.PropertyName is null || !FeedbackProps.Contains(e.PropertyName))
        {
            return;
        }

        // Debounce on the UI thread — coalesce a burst of property changes into one push.
        _feedbackTimer.Stop();
        _feedbackTimer.Start();
    }

    // Transport toggle/set that reports HONESTLY: when the underlying command is
    // gated off (e.g. record needs a meeting), it returns Fail with the reason
    // instead of the old false ok:true (the "record.set says ok but recording
    // stays false" bug). A set whose target already matches is a Success no-op.
    private static async Task<ControlInvokeResult> RunTransportToggle(
        CommunityToolkit.Mvvm.Input.IAsyncRelayCommand command, string what)
    {
        if (!command.CanExecute(null))
        {
            return ControlInvokeResult.Fail($"Cannot toggle {what} right now (the control is unavailable in the current state).");
        }
        await command.ExecuteAsync(null).ConfigureAwait(true);
        return ControlInvokeResult.Success;
    }

    internal static async Task<ControlInvokeResult> RunTake(bool canTake, Func<Task<TakeResult>> take)
    {
        if (!canTake)
            return ControlInvokeResult.Fail("Take is unavailable. Queue a valid Preview scene or a changed draft and wait for any current Take to finish.");
        try
        {
            var result = await take().ConfigureAwait(true);
            return result.Succeeded ? ControlInvokeResult.Success
                : ControlInvokeResult.Fail(result.Error ?? "Take was not confirmed by the media core.");
        }
        catch (Exception ex)
        {
            return ControlInvokeResult.Fail($"Take failed: {ex.Message}");
        }
    }

    internal static async Task<ControlInvokeResult> RunOutputSet(
        bool requested, bool observedLive, bool target, Func<bool, bool> canSet,
        Func<bool, Task> set, string what)
    {
        // A disarmed intent is not proof that a previous Stop reached the core.
        // Retry the explicit target while media is still live; never invert intent here.
        if (requested == target && (target || !observedLive))
        {
            return ControlInvokeResult.Success;
        }
        if (!canSet(target))
        {
            return ControlInvokeResult.Fail($"Cannot set {what} right now (the control is unavailable in the current state).");
        }
        await set(target).ConfigureAwait(true);
        return ControlInvokeResult.Success;
    }

    private static async Task<ControlInvokeResult> RunTransportSet(
        bool current, bool target, CommunityToolkit.Mvvm.Input.IAsyncRelayCommand command, string what)
    {
        if (current == target)
        {
            return ControlInvokeResult.Success;  // already in the requested state
        }
        if (!command.CanExecute(null))
        {
            return ControlInvokeResult.Fail(
                $"Cannot {(target ? "start" : "stop")} {what} right now (the control is unavailable in the current state).");
        }
        await command.ExecuteAsync(null).ConfigureAwait(true);
        return ControlInvokeResult.Success;
    }

    // Validate the same canonical source kinds as the persisted preference and native wire.
    internal static ControlInvokeResult? ValidateDropoutSourceId(string? sourceId) =>
        !ProductionStateHelper.SupportsDropoutPolicy(sourceId)
            ? ControlInvokeResult.Fail(
                $"source.dropout.set: only zoom:<pid> and capture:<id> sources take a dropout policy ({sourceId})")
            : null;

    // Success confirms accepted intent, not completed animation/native pixels.
    // The VM can reject a toggle (e.g. no eligible program source); propagate
    // that outcome instead of making API clients wait for an impossible key.
    internal static ControlInvokeResult ApplyLowerThirdIntent(bool requested, bool forceToggle,
        Func<bool> readIntent, Action toggle, Func<string> readStatus)
    {
        if (forceToggle || readIntent() != requested) toggle();
        if (readIntent() == requested) return ControlInvokeResult.Success;
        var reason = readStatus();
        return ControlInvokeResult.Fail(string.IsNullOrWhiteSpace(reason)
            ? "Lower third request was not accepted." : reason);
    }

    private async Task<ControlInvokeResult> SetZoomSpeakerAsync(string actionId, IReadOnlyList<object?> args)
    {
        var action = actionId["zoom.speaker.".Length..];
        var choices = action == "hold" ? _vm.SpeakerGuests(_vm.SpeakerSnapshot) : StudioViewModel.ExclusionGuests(_vm.SpeakerSnapshot);
        var guest = choices.FirstOrDefault(p => p.Id == Str(args, 0));
        if (action == "include" && _vm.ReservedSpeakerParticipants().Contains(guest?.Id))
            return ControlInvokeResult.Fail("The input roster reserves this host input.");
        var sensitivity = Int(args, 0);
        var hold = Int(args, 1);
        if (action == "timing" && (sensitivity is < 0 or > 10000 || hold is < 0 or > 30000))
            return ControlInvokeResult.Fail("Speech stability must be 0–10000 ms and minimum shot 0–30000 ms.");
        var serial = _vm.RequestSpeakerControl(action, guest, sensitivity, hold);
        if (serial == 0) return ControlInvokeResult.Fail("Meeting or show guest unavailable.");
        var deadline = Environment.TickCount64 + 10000;
        while (Environment.TickCount64 < deadline)
        {
            if (_vm.SpeakerSnapshot?.SpeakerControl is { } state && state.Serial >= serial)
                return state.Serial != serial ? ControlInvokeResult.Fail("A newer speaker request took precedence.") :
                    string.IsNullOrEmpty(state.Error) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(state.Error);
            await Task.Delay(100);
        }
        return ControlInvokeResult.Fail("The director did not acknowledge the request. Check zoom.speaker.status.");
    }

    private static string Str(IReadOnlyList<object?> args, int index) => args.Count > index && args[index] is string s ? s : string.Empty;

    private static bool Bool(IReadOnlyList<object?> args, int index) => args.Count > index && args[index] is bool b && b;

    public static ControlInvokeResult ApplyProgramBufferRequest(object? requested, Action<int> save)
    {
        // Use the Double wire schema: the registry's Int coercion rounds fractions.
        // Validate again here so direct callers cannot bypass the exact 2|3 contract.
        double? frames = requested switch { int i => i, long l => l, double d => d, float f => f, _ => null };
        if (frames is not (2 or 3)) return ControlInvokeResult.Fail("Program buffer frames must be exactly 2 or 3. Changes require an app restart.");
        try
        {
            save((int)frames.Value);
            return ControlInvokeResult.Success;
        }
        catch (Exception ex) { return ControlInvokeResult.Fail("Program buffer setting was not saved: " + ex.Message); }
    }

    public static ControlInvokeResult ApplyTilesSlotRequest(double slot, string sourceId, Action<int, string> assign)
    {
        if (!double.IsFinite(slot) || slot != Math.Truncate(slot) || slot is < 1 or > 64)
            return ControlInvokeResult.Fail("Tiles slot must be an integer from 1 to 64.");
        try { assign((int)slot, sourceId); return ControlInvokeResult.Success; }
        catch (Exception ex) { return ControlInvokeResult.Fail(ex.Message); }
    }

    private static int Int(IReadOnlyList<object?> args, int index) => args.Count > index && args[index] is int i ? i : 0;

    private static double Double(IReadOnlyList<object?> args, int index) => args.Count > index && args[index] is double d ? d : 0.0;

    private async Task<ControlInvokeResult> ApplyAudioMonitorControlAsync(
        IReadOnlyList<object?> args, bool? enabled = null, double? volume = null)
    {
        var epoch = Str(args, 1);
        var revision = args.Count > 2 && args[2] is double value && double.IsFinite(value) &&
                       value >= 0 && value <= 9007199254740991d && value == Math.Truncate(value)
            ? (long?)value : null;
        if (args.Count > 2 && args[2] is not null && revision is null)
            return ControlInvokeResult.Fail("expectedRevision must be a nonnegative safe integer.");
        var operationId = Str(args, 3);
        var result = await _vm.RequestAudioMonitorControlAsync(
            enabled, volume, string.IsNullOrWhiteSpace(epoch) ? null : epoch,
            revision, string.IsNullOrWhiteSpace(operationId) ? null : operationId).ConfigureAwait(true);
        return result.Kind == AudioMonitorControlOutcomeKind.Applied
            ? ControlInvokeResult.Success
            : ControlInvokeResult.Fail(result.Kind == AudioMonitorControlOutcomeKind.Conflict
                ? $"Monitor control conflict at revision {result.Control?.Revision}; read state and retry with the current epoch and revision."
                : $"Monitor control {result.Kind.ToString().ToLowerInvariant()}; application is unconfirmed.");
    }

    private async Task<ControlInvokeResult> ApplyAudioRouteControlAsync(IReadOnlyList<object?> args)
    {
        var sourceId = Str(args, 0).Trim();
        var busId = Str(args, 1).Trim();
        var gainDb = Double(args, 3);
        var epoch = Str(args, 4).Trim();
        var operationId = Str(args, 6).Trim();
        if (sourceId.Length == 0 || busId.Length == 0 || epoch.Length == 0 || operationId.Length == 0)
            return ControlInvokeResult.Fail("sourceId, busId, authorityEpoch and operationId are required.");
        if (gainDb < -60 || gainDb > 10 || !double.IsFinite(gainDb))
            return ControlInvokeResult.Fail("gainDb must be between -60 and +10.");
        if (args[5] is not double revision || !double.IsFinite(revision) || revision < 0 ||
            revision > 9007199254740991d || revision != Math.Truncate(revision))
            return ControlInvokeResult.Fail("expectedRevision must be a nonnegative safe integer.");
        var draft = new CoreVideoPro.MediaCore.Models.MediaCoreAudioRouteWire(
            sourceId, busId, Bool(args, 2), gainDb);
        var result = await _vm.RequestAudioRouteControlAsync(
            draft, epoch, (long)revision, operationId).ConfigureAwait(true);
        return result.Kind == AudioRouteControlOutcomeKind.Applied
            ? ControlInvokeResult.Success
            : ControlInvokeResult.Fail(result.Kind == AudioRouteControlOutcomeKind.Conflict
                ? $"Audio route conflict at revision {result.Control?.Revision}; read state and retry."
                : $"Audio route {result.Kind.ToString().ToLowerInvariant()}; application is unconfirmed.");
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        _vm.PropertyChanged -= OnViewModelPropertyChanged;
        _vm.SceneListChanged.CollectionChanged -= OnStructureChanged;
        _vm.GraphicsPlayout.Changed -= OnStructureChanged;
        _vm.AudioRoutingMatrix.BusOutputsChanged -= OnMonitorListenChanged;
        _vm.AudioRoutingMatrix.ReturnsChanged -= OnMonitorListenChanged;
        _vm.ZoomFeedChanged -= OnMonitorListenChanged;
        _vm.OperatorAlertsChanged -= OnMonitorListenChanged;
        _vm.PerformanceLevelsChanged -= OnMonitorListenChanged;
        _account.PropertyChanged -= OnAccountPropertyChanged;

        _feedbackTimer.Stop();
        _multiviewTimer.Stop();
    }
}
