using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.ViewModels.Transport;

/// <summary>
/// Owns the transport ORCHESTRATION extracted from the StudioViewModel god object (PR2 of the
/// strangler refactor): the async command bodies for Engine on/off, Take, Record, and Stream,
/// their in-flight guards (<see cref="RecordingToggleInFlight"/> / <see cref="StreamToggleInFlight"/>),
/// and the failed-start rollback / backpressure-retry / sender-proof helpers. Move-only,
/// behavior-parity: the method bodies are the originals, with cross-cluster calls routed through
/// <see cref="ITransportHost"/> instead of <c>this</c> and UI-thread marshalling through
/// <see cref="ITransportDispatcher"/> (the transport commands <c>ConfigureAwait(false)</c> then
/// marshal every bound-property write back to the UI thread — the 0xc000027b rule, preserved
/// exactly). Pure status/rollback/validation logic still lives in the static
/// <see cref="TransportStatusFormatter"/> (PR1). StudioViewModel keeps the generated
/// <c>[RelayCommand]</c> objects and forwards their bodies here, so XAML x:Bind and the external
/// <c>NotifyCanExecuteChanged</c> pokes are unchanged.
///
/// This type is independently constructible (via a fake <see cref="IMediaCoreBridge"/> + fake
/// <see cref="ITransportHost"/> + inline <see cref="ITransportDispatcher"/>), which is what
/// carries the first-ever characterization tests of transport orchestration.
/// </summary>
public sealed partial class TransportCoordinator
{
    private readonly IMediaCoreBridge _bridge;
    private readonly ITransportHost _host;
    private readonly ITransportDispatcher _dispatcher;
    private readonly int _recordingSyncRetryAttempts;
    private readonly int _recordingSyncRetryDelayMs;

    private bool _recordingToggleInFlight;
    private bool _streamToggleInFlight;
    private bool _takeInFlight;
    internal bool TakeInFlight => _takeInFlight;
    private string? _recordingPreviousSessionId;

    // Native observations can retain the previous take's terminal result while
    // a new Start is being admitted. It must not cancel the new operator intent.
    internal bool IsSupersededRecordingSession(string? sessionId) =>
        !string.IsNullOrEmpty(_recordingPreviousSessionId) &&
        string.Equals(sessionId, _recordingPreviousSessionId, StringComparison.Ordinal);

    public TransportCoordinator(
        IMediaCoreBridge bridge,
        ITransportHost host,
        ITransportDispatcher dispatcher,
        int recordingSyncRetryAttempts = 120,
        int recordingSyncRetryDelayMs = 250)
    {
        _bridge = bridge;
        _host = host;
        _dispatcher = dispatcher;
        _recordingSyncRetryAttempts = Math.Max(1, recordingSyncRetryAttempts);
        _recordingSyncRetryDelayMs = Math.Max(1, recordingSyncRetryDelayMs);
    }

    /// <summary>In-flight guard for the Record toggle. StudioViewModel's
    /// <c>CanToggleRecording</c> predicate reads it (was the private <c>_recordingToggleInFlight</c>).</summary>
    public bool RecordingToggleInFlight => _recordingToggleInFlight;

    /// <summary>In-flight guard for the Stream toggle (was the private <c>_streamToggleInFlight</c>).</summary>
    public bool StreamToggleInFlight => _streamToggleInFlight;

    // The top-right toggle controls the Zoom CAPTURE SUBSCRIPTION, not the media core.
    // The media core / compositor is always on (started on join, stopped on leave) so
    // the program/preview surfaces always show the live compositor output. Toggling here
    // only subscribes/unsubscribes the raw Zoom ingest spine sync.
    public async Task ToggleEngineAsync()
    {
        try
        {
            if (_host.ZoomCaptureSubscribed)
            {
                _host.UnsubscribeZoomCapture("Engine off");
            }
            else
            {
                // The media core should already be running from launch. If it died, bring it back up rather than dead-ending.
                // ConfigureAwait(true): this is a UI [RelayCommand]; the whole
                // continuation below sets x:Bound properties (EngineStatus,
                // ZoomCaptureSubscribed) + RefreshSurfaceBindings, so it MUST resume on
                // the UI thread or it fail-fasts (CoreMessagingXP 0xc000027b). This was
                // the recurring Engine-On crash.
                await _host.EnsureMediaCoreRunningAsync("Restarting media core...").ConfigureAwait(true);

                if (!_bridge.Running)
                {
                    _host.EngineStatus = "Media core is unavailable — rejoin the meeting.";
                    return;
                }

                // #762: a core whose GPU compositor did not construct reports live frames
                // from a no-op compositor. Nothing used to read that. Refuse, and say why.
                if (MediaCoreOnAirPolicy.EngineBlockReason(_bridge.Profile) is { } engineBlock)
                {
                    LaunchLog.Write($"engine: on BLOCKED by core profile — {engineBlock}");
                    _host.EngineStatus = engineBlock;
                    return;
                }

                _host.EngineStatus = "Engine requesting Zoom media access…";
                _bridge.ConfigureZoomSpineSync(_host.BuildSpinePayloadAsync);
                _host.ZoomCaptureSubscribed = true;
                _host.NotifySurfacesCaptureSubscribed(true, _bridge.Profile?.Renderer);
                _host.NotifySurfacesPreviewParticipant(_host.SelectedParticipantId);
                _host.EngineStatus = $"Engine on — {_bridge.ProfileSummary}";
                _host.RefreshSdkReadiness();
                try
                {
                    await _host.SyncActiveSceneAsync().ConfigureAwait(true);
                }
                catch (MediaCoreSyncInFlightException)
                {
                    // Transient backpressure: another sync was already running when
                    // the operator flipped Engine On. This is NOT a toggle failure, so
                    // keep capture on. But the skipped sync was not delivered, and the
                    // spine carries only the PREVIEW scene, so re-arm the production
                    // sync explicitly (T1.5 review: nothing else repeats it).
                    _host.EngineStatus = $"Engine on — {_bridge.ProfileSummary}";
                    _host.QueueProductionSyncRetry("engine-on");
                }
                _host.RefreshSurfaceBindings();
                _host.RefreshTransportState();
                _host.NotifyRecordingCommandCanExecuteChanged();
            }
        }
        catch (MediaCoreSyncInFlightException)
        {
            // Backpressure during toggle — non-fatal; leave capture enabled, and re-arm
            // the skipped sync (it was not delivered).
            _host.EngineStatus = "Engine starting…";
            _host.QueueProductionSyncRetry("engine-toggle");
            _host.RefreshTransportState();
            _host.NotifyRecordingCommandCanExecuteChanged();
        }
        catch (Exception ex)
        {
            _host.ZoomCaptureSubscribed = false;
            _host.NotifySurfacesCaptureSubscribed(false, null);
            _host.EngineStatus = ex.Message;
            _host.RefreshSdkReadiness();
            _host.RefreshSurfaceBindings();
            _host.RefreshTransportState();
            _host.NotifyRecordingCommandCanExecuteChanged();
        }
    }

    /// <summary>Preview to Program. <paramref name="transitionOverride"/> (remote transport.cut) replaces the selected
    /// transition for this Take only; a guarded Shot Layout Take keeps its own.</summary>
    public Task<TakeResult> TakeAsync() => TakeAsync(transitionOverride: null);

    public async Task<TakeResult> TakeAsync(string? transitionOverride)
    {
        if (_takeInFlight) return TakeResult.Failed("A Take is already in progress.");
        _takeInFlight = true;
        try
        {
            if (_guardedTake is { } pending)
                return await ResolveGuardedTakeAsync(pending);
            if (_host.PreparingShotLayout)
                return TakeResult.Failed("Wait for all Shot Layout graphics to prepare.");
            var prepared = _host.PreparedShotLayout;
            var guarded = prepared is null ? null : _host.CreateGuardedTake(prepared);
            if (prepared is not null && guarded is null)
                return TakeResult.Failed("The Shot Layout cue changed. Cancel and cue it again.");
            if (guarded is not null && !_bridge.Running)
                return TakeResult.Failed("The core is offline. Cue the Shot Layout again after it reconnects.");
            var previousProgramSceneId = _host.ActiveSceneId;
            var takenSceneId = guarded?.Guard.KeepProgramScene == true ? previousProgramSceneId : _host.PreviewSceneId;
            if (!_host.IsSceneAvailable(previousProgramSceneId) || !_host.IsSceneAvailable(takenSceneId))
            {
                const string unavailable = "Take unavailable - select an available Preview scene.";
                _host.CommandStatus = unavailable;
                return TakeResult.Failed(unavailable);
            }

            var sealRollback = _host.CaptureTakeRollback();
            // T1.3 (#430): the Take can move the media selection too (Promote / the left-Program
            // refresh), so a rollback needs the selection from before AND after the mutations.
            var selectionBeforeTake = _host.CaptureMediaSelection();
            // Captured before the swap/copy: the go-live policy compares before vs after.
            var previousProgramRoutes = _host.GetResolvedProgramRoutes();
            if (guarded?.Guard.KeepProgramScene != true)
            {
                _host.BeginTakeMutation();
                try
                {
                    if (previousProgramSceneId == takenSceneId && _host.HasPendingPreviewChanges(takenSceneId))
                        _host.CopyPreviewRoutesToScene(takenSceneId);
                    else
                    {
                        _host.ActiveSceneId = takenSceneId;
                        _host.PreviewSceneId = previousProgramSceneId;
                    }
                    var wentLive = _host.AssetsEnteringProgram(previousProgramRoutes);
                    // Go-live is the only event a source reacts to: promote only what entered Program.
                    var promoted = wentLive.Count > 0 && _host.PromoteProgramMediaRouteToPlayback(wentLive);
                    // T1.2 task 3 (controller ruling, folded in): a clip that LEFT Program on this
                    // Take also needs its bin row refreshed (and the SELECTED asset's local playing
                    // flag cleared if it is the one that left) — but only when the Program media SET
                    // actually changed, and only when Promote did NOT already rebuild the bin. This
                    // is what keeps an automated Magic Scene Take between two non-media scenes from
                    // rebuilding MediaBinGroups on every cut, and avoids a double rebuild the Take a
                    // clip DOES go live on.
                    if (!promoted && !string.Equals(
                            StudioViewModel.BuildProgramMediaRouteSignature(previousProgramRoutes),
                            StudioViewModel.BuildProgramMediaRouteSignature(_host.GetResolvedProgramRoutes()),
                            StringComparison.Ordinal))
                    {
                        _host.RefreshMediaBinPlaybackIndicators(previousProgramRoutes);
                    }
                    _host.RefreshPreviewRoutingState();
                }
                finally { _host.EndTakeMutation(); }
            }
            var rollbackScenes = sealRollback();
            var selectionAfterTake = _host.CaptureMediaSelection();
            // A copy: the host may hand back a list the scene rollback later refills in place.
            var attemptedProgramRoutes = _host.GetResolvedProgramRoutes().ToList();
            bool rollback() => RollBackTake(rollbackScenes, selectionBeforeTake, selectionAfterTake, attemptedProgramRoutes);

            if (guarded is not null)
            {
                _guardedTake = new(guarded, previousProgramSceneId, rollback);
                _host.NotifyGuardedTakeChanged();
                return await ResolveGuardedTakeAsync(_guardedTake);
            }
            if (!_bridge.Running)
            {
                const string offline = "Program selected locally; Take was not sent because the media core is offline.";
                _host.OutputStatus = offline;
                return TakeResult.Failed(offline);
            }
            // Swap once. Backpressure retries the resulting state, never the toggle.
            for (var attempt = 0; attempt < _recordingSyncRetryAttempts; attempt++)
            {
                try
                {
                    await _host.SyncTakeAsync(transitionOverride).ConfigureAwait(true);
                    _host.OutputStatus = "Program updated";
                    return TakeResult.Success;
                }
                catch (MediaCoreSyncInFlightException)
                {
                    _host.CommandStatus = "Take waiting for media core...";
                    if (attempt + 1 < _recordingSyncRetryAttempts)
                        await Task.Delay(_recordingSyncRetryDelayMs).ConfigureAwait(true);
                }
                catch (Exception ex)
                {
                    var restored = rollback();
                    var failure = restored
                        ? $"Take was not confirmed; previous local Program restored. Verify live output before retrying. {ex.Message}"
                        : $"Take was not confirmed; newer local edits preserved. Verify live output. {ex.Message}";
                    _host.CommandStatus = failure;
                    return TakeResult.Failed(failure);
                }
            }
            var rolledBack = rollback();
            var exhausted = rolledBack
                ? "Take could not reach the busy media core. Previous local Program restored; retry Take."
                : "Take could not reach the busy media core; newer local edits preserved.";
            _host.CommandStatus = exhausted;
            return TakeResult.Failed(exhausted);
        }
        finally { _takeInFlight = false; }
    }

    // The #286 rollback, whole: scenes first (refused when newer edits landed during the pending
    // sync), then the media selection the Take moved (T1.3, #430), then reconciliation. The
    // selection restore also rebuilds the media bin once, so every row reads its restored on-air
    // state. The core's own media transport state is deliberately left alone.
    private bool RollBackTake(
        Func<bool> rollbackScenes,
        MediaSelectionState selectionBeforeTake,
        MediaSelectionState selectionAfterTake,
        IReadOnlyList<SourceRoute> attemptedProgramRoutes)
    {
        if (!rollbackScenes())
        {
            return false;
        }

        // Reconciliation first: the restored scenes must reach the core even if the
        // selection restore below throws.
        _host.RequestTakeReconciliation();
        // The restored clip's playing flag comes from the LATEST snapshot's media rows, which
        // may still describe the ATTEMPTED Program until the next 250 ms poll lands: the Take's
        // sync failed, but a sync that got far enough to change the core would already have been
        // echoed. A stale row can therefore make a just-restored clip read playing (or not) for
        // up to one poll; the next snapshot apply corrects it. Accepted over blocking the
        // rollback on a round trip to a core that just failed to answer.
        _host.RestoreMediaSelectionAfterRollback(TakeMediaSelectionRollback.Resolve(
            selectionBeforeTake,
            selectionAfterTake,
            _host.CaptureMediaSelection(),
            attemptedProgramRoutes,
            _host.GetResolvedProgramRoutes(),
            _host.MediaSources));
        return true;
    }

    public Task ToggleRecordingAsync() => SetRecordingAsync(!_host.Recording);

    public async Task SetRecordingAsync(bool starting)
    {
        if (_recordingToggleInFlight)
        {
            return;
        }

        _recordingToggleInFlight = true;
        if (starting)
            _recordingPreviousSessionId = _bridge.LastSnapshot?.Recording?.Lifecycle?.SessionId;
        _host.NotifyRecordingCommandCanExecuteChanged();
        var previousRecording = _host.Recording;
        var previousLifecycle = _bridge.LastSnapshot?.Recording?.Lifecycle;
        var needsFailedTakeStop = starting && previousLifecycle?.DesiredActive == true &&
            previousLifecycle.State is "failed" or "interrupted";
        LaunchLog.Write(
            $"recording: toggle requested action={(starting ? "start" : "stop")} " +
            $"format={_host.RecordingLogFormat} " +
            $"bitrate={_host.RecordingLogBitrateMbps:0.0}Mbps " +
            $"codec={_host.RecordingVideoCodec}");

        // ISO-4 (spec §6): disk pre-flight BEFORE arming, not a mid-show surprise.
        // Genuinely-insufficient space hard-blocks the start; low space warns loudly (a
        // persistent RecordingDiskWarning that survives the "start requested" status) but
        // proceeds; an unmeasurable volume never blocks (warn-not-silent). The `finally`
        // resets _recordingToggleInFlight on the early return.
        if (starting)
        {
            // #1009: Record no longer waits for a Zoom meeting, which used to imply a running
            // core. Bring the core up BEFORE arming, so the profile asked below is the core
            // that will record (not absent, not the dead core's), and so no production sync
            // can carry the Record intent to a core that is then refused. ConfigureAwait(true):
            // everything after this writes bound transport state, so it must resume on the UI
            // thread (the 0xc000027b rule).
            try
            {
                await _host.EnsureMediaCoreRunningAsync("Starting media core for recording...").ConfigureAwait(true);
            }
            catch (Exception ex)
            {
                // Nothing is armed yet, so there is nothing to roll back in the core.
                var startFailure = TransportStatusFormatter.FormatRecordingFailureStatus("start", ex);
                LaunchLog.Write($"recording: start failed before arming {ex.GetType().Name}: {ex.Message}");
                _recordingToggleInFlight = false;
                _host.NotifyRecordingCommandCanExecuteChanged();
                _host.OutputStatus = startFailure;
                _host.OutputSessionStatus = _host.OutputStatus;
                _host.RefreshOutputStatus();
                return;
            }

            // #762: a real build whose encoder adapter did not start keeps the counting
            // stub encoder, which reports a recording and writes no file. The core
            // refuses the session too; this is the shell's reason to the operator.
            if (MediaCoreOnAirPolicy.RecordBlockReason(_bridge.Profile) is { } recordBlock)
            {
                LaunchLog.Write($"recording: start BLOCKED by core profile — {recordBlock}");
                _recordingToggleInFlight = false;
                _host.NotifyRecordingCommandCanExecuteChanged();
                _host.OutputStatus = recordBlock;
                _host.OutputSessionStatus = _host.OutputStatus;
                return;
            }

            _host.RecordingDiskWarning = null;
            if (_host.TryEvaluateRecordingDiskPreflight(out var preflight))
            {
                if (preflight.ShouldBlock)
                {
                    LaunchLog.Write($"recording: start BLOCKED by disk pre-flight — {preflight.Message}");
                    _recordingToggleInFlight = false;
                    _host.NotifyRecordingCommandCanExecuteChanged();
                    _host.OutputStatus = preflight.Message;
                    _host.OutputSessionStatus = _host.OutputStatus;
                    _host.RefreshOutputStatus();
                    return;
                }

                if (preflight.ShouldWarn)
                {
                    LaunchLog.Write($"recording: disk pre-flight WARNING — {preflight.Message}");
                    _host.RecordingDiskWarning = preflight.Message;
                }
            }
        }
        else
        {
            _host.RecordingDiskWarning = null;
        }

        _host.Recording = starting;
        _host.RefreshOutputStatus();

        try
        {
            await _host.EnsureMediaCoreRunningAsync(starting ? "Starting media core for recording..." : "Updating media core...").ConfigureAwait(false);
            if (needsFailedTakeStop)
            {
                // The core deduplicates the repeated session request even after its
                // writer fails. Admit Stop before reasserting Start, rather than
                // leaving the old failed request armed forever.
                _dispatcher.RunOnUiThread(() => _host.Recording = false);
                await SyncFailedTakeStopBeforeRetryAsync().ConfigureAwait(false);
                _dispatcher.RunOnUiThread(() => _host.Recording = true);
            }
            var snapshot = await _host.SyncActiveSceneAsync(starting ? "record-start" : "record-stop").ConfigureAwait(false);
            if (starting && !IsSupersededRecordingSession(snapshot.Recording?.Lifecycle?.SessionId) &&
                TransportStatusFormatter.TryFormatRecordingStartHealthFailure(snapshot, out var healthFailureStatus))
            {
                _dispatcher.RunOnUiThread(() =>
                {
                    _host.Recording = previousRecording;
                    _host.RefreshOutputStatus();
                    _host.OutputStatus = healthFailureStatus;
                    _host.OutputSessionStatus = _host.OutputStatus;
                });
                _ = SyncFailedRecordingStartRollbackAsync(healthFailureStatus);
                return;
            }

            _dispatcher.RunOnUiThread(() =>
            {
                _host.OutputStatus = starting ? "Recording start requested." : "Recording stop requested — finalizing.";
                _host.OutputSessionStatus = _host.OutputStatus;
            });
        }
        catch (MediaCoreSyncInFlightException)
        {
            _dispatcher.RunOnUiThread(() =>
            {
                _host.OutputStatus = starting ? "Recording starting - applying..." : "Recording stopping - applying...";
                _host.OutputSessionStatus = _host.OutputStatus;
            });
            LaunchLog.Write($"recording: {(starting ? "start" : "stop")} deferred because media core sync is in flight");
            // A multi-ISO start can legitimately hold the core sync for several seconds
            // while its writers come up. Await the retry so the Record command stays
            // guarded; fire-and-forget let a second operator click invert the requested
            // state before the first stop had reached the core.
            await RetryRecordingSyncAsync(starting).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            var action = starting ? "start" : "stop";
            var failureStatus = TransportStatusFormatter.FormatRecordingFailureStatus(action, ex);
            LaunchLog.Write($"recording: {action} failed {ex.GetType().Name}: {ex.Message}");
            _dispatcher.RunOnUiThread(() =>
            {
                // Starting may safely roll back. Stopping is a safety intent: never
                // restore Recording=true merely because the core was momentarily busy.
                // The periodic production sync will continue carrying Recording=false.
                _host.Recording = starting ? previousRecording : false;
                _host.RefreshOutputStatus();
                _host.OutputStatus = failureStatus;
                _host.OutputSessionStatus = _host.OutputStatus;
            });

            if (starting && !previousRecording)
            {
                _ = SyncFailedRecordingStartRollbackAsync(failureStatus);
            }
        }
        finally
        {
            _dispatcher.RunOnUiThread(() =>
            {
                _recordingToggleInFlight = false;
                _host.NotifyRecordingCommandCanExecuteChanged();
            });
        }
    }

    private async Task SyncFailedTakeStopBeforeRetryAsync()
    {
        for (var attempt = 0; attempt < _recordingSyncRetryAttempts; attempt++)
        {
            try
            {
                await _host.SyncActiveSceneAsync("record-retry-cleanup").ConfigureAwait(false);
                return;
            }
            catch (MediaCoreSyncInFlightException)
            {
                await Task.Delay(_recordingSyncRetryDelayMs).ConfigureAwait(false);
            }
        }
        throw new InvalidOperationException("Previous failed recording cleanup could not reach the media core. Retry recording.");
    }

    private async Task SyncFailedRecordingStartRollbackAsync(string failureStatus)
    {
        for (var attempt = 0; attempt < 4; attempt++)
        {
            await Task.Delay(150).ConfigureAwait(false);
            try
            {
                await _host.SyncActiveSceneAsync().ConfigureAwait(false);
                return;
            }
            catch (MediaCoreSyncInFlightException)
            {
                // Still busy; retry shortly.
            }
            catch (Exception ex)
            {
                var rollbackFailure = TransportStatusFormatter.NormalizeStreamingFailureDetail(ex.Message);
                _dispatcher.RunOnUiThread(() =>
                {
                    _host.OutputStatus = $"{failureStatus} Recording cleanup also failed: {rollbackFailure}";
                    _host.OutputSessionStatus = _host.OutputStatus;
                });
                return;
            }
        }

        _dispatcher.RunOnUiThread(() =>
        {
            _host.OutputStatus = $"{failureStatus} Recording cleanup is still waiting for media core.";
            _host.OutputSessionStatus = _host.OutputStatus;
        });
    }

    private async Task RetryRecordingSyncAsync(bool starting)
    {
        for (var attempt = 0; attempt < _recordingSyncRetryAttempts; attempt++)
        {
            await Task.Delay(_recordingSyncRetryDelayMs).ConfigureAwait(false);
            try
            {
                var snapshot = await _host.SyncActiveSceneAsync().ConfigureAwait(false);
                if (starting && !IsSupersededRecordingSession(snapshot.Recording?.Lifecycle?.SessionId) &&
                    TransportStatusFormatter.TryFormatRecordingStartHealthFailure(snapshot, out var healthFailureStatus))
                {
                    _dispatcher.RunOnUiThread(() =>
                    {
                        _host.Recording = TransportStatusFormatter.ResolveRecordingStateAfterFailedRetry(starting);
                        _host.RefreshOutputStatus();
                        _host.OutputStatus = healthFailureStatus;
                        _host.OutputSessionStatus = _host.OutputStatus;
                    });
                    _ = SyncFailedRecordingStartRollbackAsync(healthFailureStatus);
                    return;
                }

                _dispatcher.RunOnUiThread(() =>
                {
                    _host.OutputStatus = starting ? "Recording start requested." : "Recording stop requested — finalizing.";
                    _host.OutputSessionStatus = _host.OutputStatus;
                    _host.RefreshOutputStatus();
                });
                return;
            }
            catch (MediaCoreSyncInFlightException)
            {
                // Still busy; try again shortly.
            }
            catch (Exception ex)
            {
                var failureStatus = TransportStatusFormatter.FormatRecordingFailureStatus(starting ? "start" : "stop", ex);
                _dispatcher.RunOnUiThread(() =>
                {
                    _host.Recording = starting
                        ? TransportStatusFormatter.ResolveRecordingStateAfterFailedRetry(true)
                        : false;
                    _host.RefreshOutputStatus();
                    _host.OutputStatus = failureStatus;
                    _host.OutputSessionStatus = _host.OutputStatus;
                });

                if (starting)
                {
                    _ = SyncFailedRecordingStartRollbackAsync(failureStatus);
                }
                return;
            }
        }

        var exhaustedStatus = starting
            ? TransportStatusFormatter.FormatRecordingSyncRetryExhaustedStatus(true)
            : "Recording stopping - media core is busy; stop remains armed.";
        _dispatcher.RunOnUiThread(() =>
        {
            _host.Recording = starting
                ? TransportStatusFormatter.ResolveRecordingStateAfterFailedRetry(true)
                : false;
            _host.RefreshOutputStatus();
            _host.OutputStatus = exhaustedStatus;
            _host.OutputSessionStatus = _host.OutputStatus;
        });

        if (starting)
        {
            _ = SyncFailedRecordingStartRollbackAsync(exhaustedStatus);
        }
    }

    public Task ToggleStreamingAsync() => SetStreamingAsync(!_host.Streaming);

    public async Task SetStreamingAsync(bool starting)
    {
        if (_streamToggleInFlight)
        {
            return;
        }

        _streamToggleInFlight = true;
        _host.NotifyStreamingCommandCanExecuteChanged();
        var requestedDestinations = _host.BuildSelectedStreamDestinations(validatedOnly: true);
        LaunchLog.Write(
            $"stream: toggle requested action={(starting ? "start" : "stop")} " +
            $"rtmp={_host.StreamRtmpEnabled} srt={_host.StreamSrtEnabled} " +
            $"destinations={_host.FormatStreamDestinationTelemetry(requestedDestinations)} " +
            $"bitrate={_host.StreamLogBitrateMbps:0.0}Mbps " +
            $"codec={_host.StreamVideoCodec} encoder={_host.StreamEncoderMode}");
        try
        {
            if (starting && _host.ValidateStreamDestinations() is { Length: > 0 } validationError)
            {
                var failureStatus = TransportStatusFormatter.FormatStreamingFailureStatus("start", new InvalidOperationException(validationError));
                LaunchLog.Write($"stream: start blocked ({validationError})");
                _host.OutputStatus = failureStatus;
                _host.OutputSessionStatus = failureStatus;
                return;
            }

            var previousStreaming = _host.Streaming;
            _host.Streaming = starting;
            _host.RefreshOutputStatus();

            try
            {
                await _host.EnsureMediaCoreRunningAsync(starting ? "Starting media core for stream..." : "Updating media core...").ConfigureAwait(false);
                if (starting && _host.ValidateStreamDestinations() is { Length: > 0 } runtimeValidationError)
                {
                    var failureStatus = TransportStatusFormatter.FormatStreamingFailureStatus("start", new InvalidOperationException(runtimeValidationError));
                    LaunchLog.Write($"stream: start blocked after media-core profile ({runtimeValidationError})");
                    _dispatcher.RunOnUiThread(() =>
                    {
                        _host.Streaming = previousStreaming;
                        _host.RefreshOutputStatus();
                        _host.OutputStatus = failureStatus;
                        _host.OutputSessionStatus = _host.OutputStatus;
                    });
                    return;
                }

                var snapshot = await _host.SyncActiveSceneAsync(starting ? "stream-start" : "stream-stop").ConfigureAwait(false);
                // A destination still producing its first pixels is NOT a failure: fall
                // through to WaitForStreamingStartProofAsync, which waits it out. Bailing
                // here is what rolled back two of the owner's three start attempts on
                // 2026-09-12 with a message about Program while nothing was wrong.
                if (starting &&
                    TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var healthFailureStatus) &&
                    !TransportStatusFormatter.IsStreamingStartStillWarming(healthFailureStatus))
                {
                    LaunchLog.Write($"stream: start failed health proof {healthFailureStatus}");
                    _dispatcher.RunOnUiThread(() =>
                    {
                        _host.Streaming = previousStreaming;
                        _host.RefreshOutputStatus();
                        _host.OutputStatus = healthFailureStatus;
                        _host.OutputSessionStatus = _host.OutputStatus;
                    });
                    _ = SyncFailedStreamStartRollbackAsync(healthFailureStatus);
                    return;
                }

                if (starting)
                {
                    var proof = await WaitForStreamingStartProofAsync(requestedDestinations, snapshot).ConfigureAwait(false);
                    if (!string.IsNullOrWhiteSpace(proof.FailureStatus))
                    {
                        LaunchLog.Write($"stream: start failed sender proof {proof.FailureStatus}");
                        _dispatcher.RunOnUiThread(() =>
                        {
                            _host.Streaming = previousStreaming;
                            _host.RefreshOutputStatus();
                            _host.OutputStatus = proof.FailureStatus;
                            _host.OutputSessionStatus = _host.OutputStatus;
                        });
                        _ = SyncFailedStreamStartRollbackAsync(proof.FailureStatus);
                        return;
                    }
                }

                _dispatcher.RunOnUiThread(() =>
                {
                    _host.OutputStatus = starting ? "Streaming start requested." : "Streaming stopped.";
                    _host.OutputSessionStatus = _host.OutputStatus;
                });
            }
            catch (MediaCoreSyncInFlightException)
            {
                // A background sync was mid-flight, so this toggle's sync was skipped
                // for backpressure. The requested Streaming state is already set, so
                // keep it and let a follow-up sync apply it instead of rolling back and
                // reporting a hard failure (this is the confusing "media-..." error).
                _dispatcher.RunOnUiThread(() =>
                {
                    _host.OutputStatus = starting ? "Streaming starting - applying..." : "Streaming stopping - applying...";
                    _host.OutputSessionStatus = _host.OutputStatus;
                });
                LaunchLog.Write($"stream: {(starting ? "start" : "stop")} deferred because media core sync is in flight");
                _ = RetryStreamSyncAsync(starting);
            }
            catch (Exception ex)
            {
                var action = starting ? "start" : "stop";
                var failureStatus = TransportStatusFormatter.FormatStreamingFailureStatus(action, ex);
                LaunchLog.Write($"stream: {action} failed {ex.GetType().Name}: {ex.Message}");
                _dispatcher.RunOnUiThread(() =>
                {
                    // A failed Stop must not let the next state sync re-arm the sender.
                    _host.Streaming = starting && previousStreaming;
                    _host.RefreshOutputStatus();
                    _host.OutputStatus = failureStatus;
                    _host.OutputSessionStatus = _host.OutputStatus;
                });

                if (starting && !previousStreaming)
                {
                    _ = SyncFailedStreamStartRollbackAsync(failureStatus);
                }
            }
        }
        finally
        {
            _dispatcher.RunOnUiThread(() =>
            {
                _streamToggleInFlight = false;
                _host.NotifyStreamingCommandCanExecuteChanged();
            });
        }
    }

    private async Task SyncFailedStreamStartRollbackAsync(string failureStatus)
    {
        LaunchLog.Write($"stream: rollback after failed start {failureStatus}");
        for (var attempt = 0; attempt < 4; attempt++)
        {
            await Task.Delay(150).ConfigureAwait(false);
            try
            {
                await _host.SyncActiveSceneAsync().ConfigureAwait(false);
                return;
            }
            catch (MediaCoreSyncInFlightException)
            {
                // Wait for the active sync to clear, then retry the explicit stop.
            }
            catch (Exception ex)
            {
                var rollbackFailure = TransportStatusFormatter.NormalizeStreamingFailureDetail(ex.Message);
                _dispatcher.RunOnUiThread(() =>
                {
                    _host.OutputStatus = $"{failureStatus} Stream cleanup also failed: {rollbackFailure}";
                    _host.OutputSessionStatus = _host.OutputStatus;
                });
                return;
            }
        }

        _dispatcher.RunOnUiThread(() =>
        {
            _host.OutputStatus = $"{failureStatus} Stream cleanup is still waiting for media core.";
            _host.OutputSessionStatus = _host.OutputStatus;
        });
    }

    // Re-applies the production sync after a stream toggle was skipped for
    // backpressure, so the requested Streaming state actually reaches the media
    // core once the in-flight sync clears. Retries a few times, then gives up
    // quietly (the periodic sync will still converge).
    private async Task RetryStreamSyncAsync(bool starting)
    {
        for (var attempt = 0; attempt < 5; attempt++)
        {
            await Task.Delay(150).ConfigureAwait(false);
            try
            {
                var snapshot = await _host.SyncActiveSceneAsync().ConfigureAwait(false);
                // Same rule as the primary path: warming is not failing. This is the
                // site the LIVE re-test caught still bailing after the primary path was
                // fixed - a start deferred for sync backpressure comes through here.
                if (starting &&
                    TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var healthFailureStatus) &&
                    !TransportStatusFormatter.IsStreamingStartStillWarming(healthFailureStatus))
                {
                    LaunchLog.Write($"stream: retry start failed health proof {healthFailureStatus}");
                    _dispatcher.RunOnUiThread(() =>
                    {
                        _host.Streaming = TransportStatusFormatter.ResolveStreamingStateAfterFailedRetry(starting);
                        _host.RefreshOutputStatus();
                        _host.OutputStatus = healthFailureStatus;
                        _host.OutputSessionStatus = _host.OutputStatus;
                    });
                    _ = SyncFailedStreamStartRollbackAsync(healthFailureStatus);
                    return;
                }

                if (starting)
                {
                    var requestedDestinations = _host.BuildSelectedStreamDestinations(validatedOnly: true);
                    var proof = await WaitForStreamingStartProofAsync(requestedDestinations, snapshot).ConfigureAwait(false);
                    if (!string.IsNullOrWhiteSpace(proof.FailureStatus))
                    {
                        LaunchLog.Write($"stream: retry start failed sender proof {proof.FailureStatus}");
                        _dispatcher.RunOnUiThread(() =>
                        {
                            _host.Streaming = TransportStatusFormatter.ResolveStreamingStateAfterFailedRetry(starting);
                            _host.RefreshOutputStatus();
                            _host.OutputStatus = proof.FailureStatus;
                            _host.OutputSessionStatus = _host.OutputStatus;
                        });
                        _ = SyncFailedStreamStartRollbackAsync(proof.FailureStatus);
                        return;
                    }
                }

                _dispatcher.RunOnUiThread(() =>
                {
                    _host.OutputStatus = starting ? "Streaming start requested." : "Streaming stopped.";
                    _host.OutputSessionStatus = _host.OutputStatus;
                    _host.RefreshOutputStatus();
                });
                return;
            }
            catch (MediaCoreSyncInFlightException)
            {
                // Still busy; try again shortly.
            }
            catch (Exception ex)
            {
                var failureStatus = TransportStatusFormatter.FormatStreamingFailureStatus(starting ? "start" : "stop", ex);
                _dispatcher.RunOnUiThread(() =>
                {
                    _host.Streaming = TransportStatusFormatter.ResolveStreamingStateAfterFailedRetry(starting);
                    _host.RefreshOutputStatus();
                    _host.OutputStatus = failureStatus;
                    _host.OutputSessionStatus = _host.OutputStatus;
                });

                if (starting)
                {
                    _ = SyncFailedStreamStartRollbackAsync(failureStatus);
                }
                return;
            }
        }

        var exhaustedStatus = TransportStatusFormatter.FormatStreamSyncRetryExhaustedStatus(starting);
        _dispatcher.RunOnUiThread(() =>
        {
            _host.Streaming = TransportStatusFormatter.ResolveStreamingStateAfterFailedRetry(starting);
            _host.RefreshOutputStatus();
            _host.OutputStatus = exhaustedStatus;
            _host.OutputSessionStatus = _host.OutputStatus;
        });

        if (starting)
        {
            _ = SyncFailedStreamStartRollbackAsync(exhaustedStatus);
        }
    }

    private const int StreamStartProofPollMs = 200;
    // ~1.2 s: unchanged for every non-warming case.
    private const int StreamStartProofAttempts = 6;
    // ~5 s, reachable ONLY while Program is still producing its first pixels.
    private const int StreamStartWarmingAttempts = 25;

    private async Task<(NativeMediaCoreStateSnapshot Snapshot, string? FailureStatus)> WaitForStreamingStartProofAsync(
        IReadOnlyList<string> requestedDestinations,
        NativeMediaCoreStateSnapshot initialSnapshot)
    {
        var snapshot = initialSnapshot;
        // A destination that has not produced pixels YET has not failed. A stream
        // start races Program's first composed frame, and answering on the first
        // poll is what made a healthy configuration read as "the encoder will not
        // start" (owner, 2026-09-12: two attempts died on frame-pixels-missing and
        // the third succeeded with nothing changed). Only that case may extend the
        // window - a refusal or a misconfiguration is still answered immediately,
        // because waiting on those only delays an honest answer.
        string? warmingStatus = null;
        for (var attempt = 0; attempt < StreamStartWarmingAttempts; attempt++)
        {
            if (TransportStatusFormatter.TryFormatStreamingStartHealthFailure(snapshot, out var healthFailureStatus))
            {
                if (!TransportStatusFormatter.IsStreamingStartStillWarming(healthFailureStatus))
                {
                    return (snapshot, healthFailureStatus);
                }

                warmingStatus = healthFailureStatus;
            }
            else
            {
                warmingStatus = null;
                if (TransportStatusFormatter.IsStreamingStartProven(snapshot, requestedDestinations))
                {
                    return (snapshot, null);
                }

                // Nothing warming and nothing proven: the original short window stands.
                if (attempt >= StreamStartProofAttempts - 1)
                {
                    break;
                }
            }

            await Task.Delay(StreamStartProofPollMs).ConfigureAwait(false);
            snapshot = await _bridge.PollSnapshotAsync().ConfigureAwait(false);
        }

        // It warmed for the whole budget and never produced a frame. Say exactly
        // that rather than inventing a different cause.
        if (warmingStatus is not null)
        {
            return (snapshot, warmingStatus);
        }

        return TransportStatusFormatter.TryFormatStreamingStartNoSenderFailure(snapshot, requestedDestinations, out var failureStatus)
            ? (snapshot, failureStatus)
            : (snapshot, null);
    }
}
