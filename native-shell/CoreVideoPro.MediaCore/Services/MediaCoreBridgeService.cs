using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed class MediaCoreBridgeService : IMediaCoreBridge, IGradePreviewTransport, ISourcePreviewTransport, IGraphicsKeyPreviewTransport, IZoomCommsTransport
{
    private readonly MediaCoreSupervisor _supervisor;
    private readonly MediaCoreSyncScheduler _syncScheduler = new();
    private readonly GraphicsTemplateCatalogCache _templateCatalog;
    private readonly AudioMonitorControlCoordinator _audioMonitorControl;
    private readonly AudioRouteControlCoordinator _audioRouteControl;
    private readonly ControlSnapshotRecoveryTracker _controlRecovery = new();
    private readonly LatestRosterFactMailbox _rosterFacts;
    private bool _rosterRecoveryInFlight;
    private long _rosterRecoveryGeneration;
    private readonly object _gate = new();
    private Timer? _pollTimer;
    private long _pollTimerGeneration;
    // Leaf lock: guards only the poll timer + its generation. Never taken with _gate held.
    private readonly object _pollTimerGate = new();
    private Timer? _spineSyncTimer;
    private readonly SingleFlightTimerWork _pollWork = new();
    private readonly ProgramCutSnapshotTrigger _programCutTrigger = new();
    private int _snapshotPollRequested;
    private readonly SingleFlightTimerWork _spineWork = new();
    private readonly TimeProvider _time;
    private long? _sessionStartedAt;
    private NativeMediaCoreStateSnapshot? _lastSnapshot;
    private IReadOnlyDictionary<string, (string SessionId, string State)> _lastIsoOutputStates =
        new Dictionary<string, (string, string)>();
    private long _isoOutputRevision;
    private Func<CancellationToken, Task<Dictionary<string, object?>>>? _spinePayloadFactory;
    private bool _spineSyncInFlight;
    private long _spineFactoryVersion;
    private CancellationTokenSource? _spineFactoryCancellation;

    public MediaCoreBridgeService(MediaCoreSupervisor? supervisor = null, TimeProvider? timeProvider = null)
    {
        _time = timeProvider ?? TimeProvider.System;
        _supervisor = supervisor ?? new MediaCoreSupervisor();
        _rosterFacts = new LatestRosterFactMailbox(PublishRosterFact);
        _templateCatalog = new GraphicsTemplateCatalogCache((keys, cancellation) => _supervisor.FetchGraphicsTemplateCatalogAsync(keys, cancellation),
            () => _syncScheduler.CommandActive, log: message => DiagnosticLog.Write("media-core.log", message));
        _templateCatalog.CatalogArrived += () => _ = RefreshAfterTemplateCatalogAsync();
        _audioMonitorControl = new AudioMonitorControlCoordinator(
            commands => SyncAsync(commands), () => PollSnapshotAsync());
        _audioRouteControl = new AudioRouteControlCoordinator(
            commands => SyncAsync(commands), () => PollSnapshotAsync());
        _supervisor.HealthChanged += health =>
        {
            if (health.Recovering)
            {
                // Do not let the periodic desired-state payload start a new recording
                // generation against color bars before Zoom has rejoined.
                StopSpineSync();
            }

            HealthChanged?.Invoke(health);
        };
        _supervisor.StatusChanged += status => StatusChanged?.Invoke(status);
        _supervisor.ProfileChanged += profile =>
        {
            // A new core has no talkback report yet: never let the old one keep a key lit.
            ZoomCommsStateReceived?.Invoke(new ZoomCommsUpdate(null));
            // Nor any meter frame from the old core.
            AudioMeters.Clear();
            ReleaseRosterBarrierForRespawnedCore();
            ProfileChanged?.Invoke(profile);
        };
        _supervisor.ZoomRecovered += PublishCaptureSnapshot;
        _supervisor.RecoveryCompleted += outcome => RecoveryCompleted?.Invoke(outcome);
        _supervisor.ZoomRosterFactReceived += QueueRosterFact;
        _supervisor.ZoomVideoFrameReceived += frame => ZoomVideoFrameReceived?.Invoke(frame);
        _supervisor.ZoomSourceFormatReceived += fact => ZoomSourceFormatReceived?.Invoke(fact);
        _supervisor.ProgramTallyFactReceived += fact =>
        {
            ProgramTallyFactReceived?.Invoke(fact);
            // #1415: Program now shows another scene (for a cold Take, the hold just released). The
            // "Taking…" label and the rail's Program tally come from the snapshot: poll it now
            // instead of waiting up to 250 ms for the timer.
            if (_programCutTrigger.Observe(fact)) RequestSnapshotPoll();
        };
        _supervisor.ZoomCommsStateReceived += update => ZoomCommsStateReceived?.Invoke(update);
        _supervisor.AudioMetersReceived += AudioMeters.Publish;
        _supervisor.ProgramFramePreviewReceived += preview => ProgramFramePreviewReceived?.Invoke(preview);
        _supervisor.ProgramSharedTextureReceived += texture => ProgramSharedTextureReceived?.Invoke(texture);
        _supervisor.PreviewSharedTextureReceived += texture => PreviewSharedTextureReceived?.Invoke(texture);
        _supervisor.ParticipantSharedTextureReceived += texture => ParticipantSharedTextureReceived?.Invoke(texture);
        _supervisor.GradePreviewReceived += observation => GradePreviewReceived?.Invoke(observation);
        _supervisor.MultiviewSharedTextureReceived += texture => MultiviewSharedTextureReceived?.Invoke(texture);
        _supervisor.GraphicsKeyPreviewSharedTextureReceived += texture => GraphicsKeyPreviewSharedTextureReceived?.Invoke(texture);
    }

    public event Action<MediaCoreHealth>? HealthChanged;
    /// <summary>#732: the supervisor's crash recovery finished. Raised after the rejoin's
    /// roster has been published, so a subscriber sees the meeting it is about to act on.</summary>
    public event Action<MediaCoreRecoveryOutcome>? RecoveryCompleted;
    public event Action<string>? StatusChanged;
    public event Action<NativeMediaCoreProfile>? ProfileChanged;
    public event Action<NativeMediaCoreStateSnapshot>? SnapshotChanged;
    public event Action<IsoOutputLifecycleFact>? OutputLifecycleChanged;
    public event Action<ZoomVideoFrame>? ZoomVideoFrameReceived;
    public event Action<ZoomSourceFormatFact>? ZoomSourceFormatReceived;
    public event Action<ProgramTallyFact>? ProgramTallyFactReceived;
    public event Action<ZoomCommsUpdate>? ZoomCommsStateReceived;
    public Task<ZoomCommsCommandResult> SendCommsAsync(string verb, IReadOnlyDictionary<string, object?> payload,
        CancellationToken cancellationToken = default) => _supervisor.SendCommsAsync(verb, payload, cancellationToken);
    /// <summary>The core's fast meter frames (remote A1 <c>/ws/meters</c>). Frames from a stopped core go stale on their
    /// own (<see cref="AudioMeterFeed.StaleAfter"/>).</summary>
    public AudioMeterFeed AudioMeters { get; } = new();
    public event Action<ProgramFramePreview>? ProgramFramePreviewReceived;
    public event Action<ProgramSharedTexture>? ProgramSharedTextureReceived;
    public event Action<ProgramSharedTexture>? PreviewSharedTextureReceived;
    public event Action<ParticipantSharedTexture>? ParticipantSharedTextureReceived;
    public event Action<GradePreviewObservation>? GradePreviewReceived;
    public Task SetSourcePreviewActiveAsync(bool enabled, CancellationToken cancellationToken = default) =>
        _supervisor.SetSourcePreviewActiveAsync(enabled, cancellationToken);
    public int CoreGeneration => _supervisor.CoreGeneration;
    public Task<RemoteVideoOutputAck> SetRemoteVideoOutputAsync(bool enabled, string? whipUrl, string? bearerToken,
        int fps, int videoKbps, IReadOnlyList<string> tracks, CancellationToken cancellationToken = default) =>
        _supervisor.SetRemoteVideoOutputAsync(enabled, whipUrl, bearerToken, fps, videoKbps, tracks, cancellationToken);
    public Task SetGraphicsKeyPreviewDemandAsync(int leaseMs, CancellationToken cancellationToken = default) =>
        _supervisor.SetGraphicsKeyPreviewDemandAsync(leaseMs, cancellationToken);
    public Task SetGradePreviewAsync(string instanceId, string sourceId, long revision, bool enabled,
        MediaCoreColorGradeWire grade, CancellationToken cancellationToken = default) =>
        _supervisor.SetGradePreviewAsync(instanceId, sourceId, revision, enabled, grade, cancellationToken);
    public Task RenewGradePreviewAsync(string instanceId, string sourceId, long revision, MediaCoreColorGradeWire grade,
        CancellationToken cancellationToken = default) => _supervisor.RenewGradePreviewAsync(instanceId,sourceId,revision,cancellationToken);
    public Task<SourceGradeApplyOutcome> ApplySourceGradeAsync(string sourceId,ulong sourceEpoch,long expectedRevision,MediaCoreColorGradeWire grade,
        CancellationToken cancellationToken = default) => _supervisor.ApplySourceGradeAsync(sourceId,sourceEpoch,expectedRevision,grade,cancellationToken);
    public event Action<MultiviewSharedTexture>? MultiviewSharedTextureReceived;
    public event Action<GraphicsKeyPreviewSharedTexture>? GraphicsKeyPreviewSharedTextureReceived;

    public MediaCoreHealth Health => _supervisor.Health;

    public NativeMediaCoreProfile? Profile => _supervisor.Profile;

    public string ProfileSummary => _supervisor.ProfileSummary;

    public bool Running => _supervisor.Running;

    public NativeMediaCoreStateSnapshot? LastSnapshot
    {
        get
        {
            lock (_gate)
            {
                return _lastSnapshot;
            }
        }
    }

    public ControlSnapshotRecoveryTelemetry ControlRecovery
    {
        get { lock (_gate) return _controlRecovery.Snapshot(_syncScheduler,
            _rosterFacts.Coalesced, _rosterFacts.DiscardedOlder); }
    }

    public void ConfigureProgramBufferFrames(int frames) => _supervisor.ConfigureProgramBufferFrames(frames);

    public async Task<NativeMediaCoreProfile?> StartAsync(CancellationToken cancellationToken = default)
    {
        var profile = await _supervisor.StartAsync(cancellationToken).ConfigureAwait(false);
        lock (_gate) { _sessionStartedAt ??= _time.GetTimestamp(); }
        if (_supervisor.Hosted) await PollSnapshotAsync(cancellationToken).ConfigureAwait(false);
        StartPolling();
        return profile;
    }

    public void Stop() => StopCore(() => _supervisor.Stop());

    /// <summary>App-exit stop only (T1.8, #461): close the core's stdin, give it
    /// <paramref name="exitGrace"/> to exit on its own, then kill the tree. See
    /// <see cref="MediaCoreSupervisor.StopForAppExit"/>. Leave-meeting and respawn use <see cref="Stop"/>.</summary>
    public MediaCoreExitOutcome StopForAppExit(TimeSpan exitGrace)
    {
        var outcome = MediaCoreExitOutcome.NotRunning;
        StopCore(() => outcome = _supervisor.StopForAppExit(exitGrace));
        return outcome;
    }

    private void StopCore(Action stopSupervisor)
    {
        StopPolling();
        ConfigureZoomSpineSync(null);
        stopSupervisor();
        List<IsoOutputLifecycleFact> isoStopped;
        lock (_gate)
        {
            isoStopped = _lastIsoOutputStates.Select(item =>
                new IsoOutputLifecycleFact(item.Key, item.Value.SessionId, "off", ++_isoOutputRevision)).ToList();
            _lastIsoOutputStates = new Dictionary<string, (string, string)>();
            _lastSnapshot = null;
            _audioMonitorControl.Reset();
            _audioRouteControl.Reset();
            _controlRecovery.ResetProcess();
            _rosterRecoveryGeneration++;
            _rosterRecoveryInFlight = false;
            _rosterFacts.Reset();
            _sessionStartedAt = null;
            _templateCatalog.Reset();
            _spinePayloadFactory = null;
            _spineFactoryVersion++;
        }
        foreach (var change in isoStopped) OutputLifecycleChanged?.Invoke(change);
    }

    private int _rosterBarrierRestartCount;

    /// <summary>
    /// #725: a core the supervisor respawned is a new roster authority. Its epoch restarts at the
    /// dead core's process and meeting numbers (only the diagnostic token differs), so
    /// <see cref="ZoomRosterSnapshotPolicy"/> cannot order it after the installed barrier and
    /// rejected its roster for the rest of the session. That policy relies on a core restart
    /// clearing the barrier; <see cref="StopCore"/> did, the supervisor's own respawn did not.
    /// Runs at the new core's handshake, before it has reported any roster. The participants are
    /// kept until the rejoin replaces them, so slots are not freed during the gap.
    /// </summary>
    private void ReleaseRosterBarrierForRespawnedCore()
    {
        var restarts = _supervisor.Health.RestartCount;
        lock (_gate)
        {
            if (restarts == _rosterBarrierRestartCount) return;
            _rosterBarrierRestartCount = restarts;
            if (_lastSnapshot is not null)
                _lastSnapshot = _lastSnapshot with { RosterEpoch = null, RosterRevision = 0, RawMediaActive = null, SpeakerControl = null };
            _controlRecovery.ResetProcess();
            _rosterRecoveryGeneration++;
            _rosterRecoveryInFlight = false;
            _rosterFacts.Reset();
        }
    }

    public void ConfigureZoomSpineSync(Func<CancellationToken, Task<Dictionary<string, object?>>>? payloadFactory)
    {
        lock (_gate) { _spinePayloadFactory = payloadFactory; _spineFactoryVersion++; }
        StopSpineSync();
        if (payloadFactory is not null && Running) StartSpineSync();
    }

    public MediaCoreSupervisor Supervisor => _supervisor;

    /// <summary>Platform phase 2 (contract P2): takes the trial output watermark off this core for the rest of its
    /// life and off every later respawn. Asynchronous; never blocks render, outputs or the UI thread. See
    /// <see cref="MediaCoreSupervisor.ClearOutputWatermarkAsync"/>.</summary>
    public Task ClearOutputWatermarkAsync(CancellationToken cancellationToken) =>
        _supervisor.ClearOutputWatermarkAsync(cancellationToken);

    public Task<bool> PingAsync(CancellationToken cancellationToken = default) =>
        _supervisor.PingAsync(cancellationToken);

    public Task OpenVstEditorAsync(string selection, CancellationToken cancellationToken = default) =>
        _supervisor.OpenVstEditorAsync(selection, cancellationToken);

    // A2: generic VST param bridge + state persistence passthroughs.
    public Task SetVstParamAsync(string selection, long paramId, double normalized,
        CancellationToken cancellationToken = default) =>
        _supervisor.SetVstParamAsync(selection, paramId, normalized, cancellationToken);

    public Task SetVstStateAsync(string selection, string stateBase64,
        CancellationToken cancellationToken = default) =>
        _supervisor.SetVstStateAsync(selection, stateBase64, cancellationToken);

    public Task<string?> GetVstStateAsync(string selection, CancellationToken cancellationToken = default) =>
        _supervisor.GetVstStateAsync(selection, cancellationToken);

    public Task SetCaptureAudioSyncOffsetAsync(
        string deviceId,
        int offsetMs,
        CancellationToken cancellationToken = default) =>
        _supervisor.SetCaptureAudioSyncOffsetAsync(deviceId, offsetMs, cancellationToken);

    public Task<NativeGraphicsThumbnailFetchResult> FetchGraphicsThumbnailsAsync(IReadOnlyList<string> keys,
        CancellationToken cancellationToken = default) => _supervisor.FetchGraphicsThumbnailsAsync(keys, cancellationToken);

    public Task<NativeZoomGuestAvSyncAck> SetZoomGuestAvSyncOffsetAsync(
        string participantId, int offsetMs, CancellationToken cancellationToken = default) =>
        _supervisor.SetZoomGuestAvSyncOffsetAsync(participantId, offsetMs, cancellationToken);

    public Task RegisterCaptureShmAsync(
        string deviceId,
        string shmName,
        int width,
        int height,
        CancellationToken cancellationToken = default) =>
        _supervisor.RegisterCaptureShmAsync(deviceId, shmName, width, height, cancellationToken);

    public Task UnregisterCaptureShmAsync(string deviceId, CancellationToken cancellationToken = default) =>
        _supervisor.UnregisterCaptureShmAsync(deviceId, cancellationToken);

    /// <summary>
    /// Asks the core to open a capture device with its native (Media Foundation
    /// UVC) adapter. Returns the core's device states after the attempt; the
    /// caller decides success via NativeUvcCapturePolicy.FindConnectedDevice and
    /// falls back to the WinUI MediaCapture shared-memory bridge otherwise.
    /// </summary>
    public Task<IReadOnlyList<NativeCaptureDeviceStatus>> ConnectNativeCaptureDeviceAsync(
        string deviceId,
        CancellationToken cancellationToken = default,
        string? outputSourceId = null) =>
        _supervisor.ConnectCaptureDeviceAsync(deviceId, cancellationToken, outputSourceId);

    public Task<IReadOnlyList<NativeCaptureDeviceStatus>> ListNativeCaptureDevicesAsync(
        CancellationToken cancellationToken = default) =>
        _supervisor.ListCaptureDevicesAsync(cancellationToken);

    // Browser sources (BR-1): core-side browser host processes; the sources show up
    // in ListNativeCaptureDevicesAsync as kind "browser" ids ("browser:<n>").
    public Task AddBrowserSourceAsync(
        string url, int width, int height, int fps, CancellationToken cancellationToken = default) =>
        _supervisor.AddBrowserSourceAsync(url, width, height, fps, cancellationToken);

    public Task RemoveBrowserSourceAsync(string browserId, CancellationToken cancellationToken = default) =>
        _supervisor.RemoveBrowserSourceAsync(browserId, cancellationToken);

    public Task ReloadBrowserSourceAsync(string browserId, CancellationToken cancellationToken = default) =>
        _supervisor.ReloadBrowserSourceAsync(browserId, cancellationToken);

    // Lifecycle L2: core-side session teardown for a capture device.
    public Task<IReadOnlyList<NativeCaptureDeviceStatus>> DisconnectNativeCaptureDeviceAsync(
        string deviceId,
        CancellationToken cancellationToken = default) =>
        _supervisor.DisconnectCaptureDeviceAsync(deviceId, cancellationToken);

    public async Task<RawCaptureSnapshot> JoinZoomAsync(
        string meetingUrl,
        string displayName,
        bool webinar,
        string? sdkJwt = null,
        string? userZak = null,
        CancellationToken cancellationToken = default,
        // #475: this join only. See MediaCoreSupervisor.JoinZoomAsync.
        bool endOtherMeeting = false,
        int cameraMaxResolution = 2,
        int cameraMaxFps = 60)
    {
        if (!Running)
        {
            throw new InvalidOperationException("Media core is not running.");
        }

        var capture = await _supervisor.JoinZoomAsync(
                meetingUrl,
                displayName,
                webinar,
                sdkJwt,
                userZak,
                cancellationToken,
                endOtherMeeting,
                cameraMaxResolution,
                cameraMaxFps)
            .ConfigureAwait(false);
        PublishCaptureSnapshot(capture);
        return capture;
    }

    /// <summary>The Zoom feed join (#1538 phase 2): see <see cref="MediaCoreSupervisor.ZoomFeedJoinAsync"/>.</summary>
    public Task<ZoomFeedCommandResult> ZoomFeedJoinAsync(IReadOnlyDictionary<string, object?> payload,
        CancellationToken cancellationToken = default)
    {
        if (!Running) throw new InvalidOperationException("Media core is not running.");
        return _supervisor.ZoomFeedJoinAsync(payload, cancellationToken);
    }

    /// <summary>The Zoom feed leave (#1538 phase 2): see <see cref="MediaCoreSupervisor.ZoomFeedLeaveAsync"/>.</summary>
    public Task<ZoomFeedCommandResult> ZoomFeedLeaveAsync(CancellationToken cancellationToken = default)
    {
        if (!Running) throw new InvalidOperationException("Media core is not running.");
        return _supervisor.ZoomFeedLeaveAsync(cancellationToken);
    }

    public async Task<RawCaptureSnapshot> LeaveZoomAsync(CancellationToken cancellationToken = default)
    {
        if (!Running)
        {
            throw new InvalidOperationException("Media core is not running.");
        }

        var capture = await _supervisor.LeaveZoomAsync(cancellationToken).ConfigureAwait(false);
        PublishCaptureSnapshot(capture);
        return capture;
    }

    /// <summary>
    /// Capture-off: stop Zoom raw media in the engine while staying in the
    /// meeting (see <see cref="MediaCoreSupervisor.StopZoomCaptureAsync"/>).
    /// Publishing the snapshot keeps the merged meeting state fresh; the spine
    /// sync stays stopped because the payload factory is already null.
    /// </summary>
    public async Task<RawCaptureSnapshot> StopZoomCaptureAsync(CancellationToken cancellationToken = default)
    {
        if (!Running)
        {
            throw new InvalidOperationException("Media core is not running.");
        }

        var capture = await _supervisor.StopZoomCaptureAsync(cancellationToken).ConfigureAwait(false);
        PublishCaptureSnapshot(capture);
        return capture;
    }

    public static string SummarizeJoinLeaveMessage(RawCaptureSnapshot snapshot, string verb) =>
        SummarizeCaptureSnapshot(snapshot, verb);

    public async Task<RawCaptureSnapshot> GetZoomSnapshotAsync(CancellationToken cancellationToken = default)
    {
        long generation;
        lock (_gate) generation = _rosterRecoveryGeneration;
        var capture = await _supervisor.GetZoomSnapshotAsync(cancellationToken).ConfigureAwait(false);
        PublishCaptureSnapshot(capture, directFact: false, expectedGeneration: generation);
        return capture;
    }

    public Task<NativeMediaCoreStateSnapshot> SyncAsync(
        IReadOnlyList<NativeMediaCoreCommand> commands,
        double? elapsedMs = null,
        CancellationToken cancellationToken = default) =>
        SyncWithStopIntentAsync(commands, false, elapsedMs, cancellationToken);

    public Task<NativeMediaCoreStateSnapshot> SyncWithStopIntentAsync(
        IReadOnlyList<NativeMediaCoreCommand> commands,
        bool stopIntent,
        double? elapsedMs = null,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(commands);
        // A queued one-shot must retain exactly the command the caller submitted.
        var submittedCommands = commands.ToArray();
        var hostedUrgent = _supervisor.Hosted && submittedCommands.Length > 0 &&
            submittedCommands.All(command => EngineHostWire.IsUrgentType(command.Type));
        return _syncScheduler.RunCommandAsync(
            () => SyncCoreAsync(submittedCommands, elapsedMs, cancellationToken),
            cancellationToken, stopCommand: stopIntent || hostedUrgent, independentStopLane: hostedUrgent);
    }

    public Task<AudioMonitorControlOutcome> SetAudioMonitorControlAsync(
        MediaCoreAudioMonitorWire draft, string? expectedEpoch = null, long? expectedRevision = null,
        string? operationId = null, CancellationToken cancellationToken = default) =>
        _audioMonitorControl.SubmitAsync(draft, expectedEpoch, expectedRevision, operationId, cancellationToken);

    public Task<AudioRouteControlOutcome> SetAudioRouteControlAsync(
        MediaCoreAudioRouteWire draft, string? expectedEpoch = null, long? expectedRevision = null,
        string? operationId = null, CancellationToken cancellationToken = default) =>
        _audioRouteControl.SubmitAsync(draft, expectedEpoch, expectedRevision, operationId, cancellationToken);

    private async Task<NativeMediaCoreStateSnapshot> SyncCoreAsync(
        IReadOnlyList<NativeMediaCoreCommand> commands,
        double? elapsedMs,
        CancellationToken cancellationToken)
    {
        var snapshot = await _supervisor.SyncMediaCoreAsync(
            commands,
            elapsedMs ?? GetElapsedMs(),
            cancellationToken).ConfigureAwait(false);
        // F.0: the core sends a catalog summary; every consumer (and this caller) sees the full rows from the cache.
        if (snapshot.Graphics is { TemplatesByFetch: true } graphics)
            snapshot = snapshot with { Graphics = _templateCatalog.Apply(graphics) };
        PublishSnapshot(snapshot);
        return snapshot;
    }

    // Fetched catalog rows arrived: publish them now rather than at the next timer poll. A busy sync slot is fine: the next
    // poll or command applies them anyway.
    private async Task RefreshAfterTemplateCatalogAsync()
    {
        try { if (Running) await PollSnapshotAsync().ConfigureAwait(false); }
        catch (Exception) { }
    }

    public async Task<NativeMediaCoreStateSnapshot> PollSnapshotAsync(
        CancellationToken cancellationToken = default)
    {
        return await _syncScheduler.TryPollAsync(async () =>
        {
            return await SyncCoreAsync([], null, cancellationToken).ConfigureAwait(false);
        }, cancellationToken).ConfigureAwait(false);
    }

    private Task<NativeMediaCoreStateSnapshot> RequestedPollSnapshotAsync() =>
        _syncScheduler.RequestedPollAsync(() => SyncCoreAsync([], null, CancellationToken.None),
            TimeSpan.FromSeconds(5), CancellationToken.None);

    public async Task<ZoomMediaSpineNativeSnapshot> SyncZoomMediaSpineAsync(
        Dictionary<string, object?> spinePayload,
        double? elapsedMs = null,
        CancellationToken cancellationToken = default)
    {
        if (!Running)
        {
            throw new InvalidOperationException("Media core is not running.");
        }

        var spine = await _supervisor.SyncZoomMediaSpineAsync(
                spinePayload,
                elapsedMs ?? GetElapsedMs(),
                cancellationToken)
            .ConfigureAwait(false);
        PublishSpineSnapshot(spine);
        return spine;
    }

    public static string SummarizeCaptureSnapshot(RawCaptureSnapshot snapshot, string verb)
    {
        if (!snapshot.MeetingState.Equals("in_meeting", StringComparison.OrdinalIgnoreCase))
        {
            var warning = snapshot.Warnings?.FirstOrDefault(static item => !string.IsNullOrWhiteSpace(item));
            if (!string.IsNullOrWhiteSpace(warning))
            {
                return $"{verb} failed — {warning}";
            }

            return $"{verb} — meeting {snapshot.MeetingState}.";
        }

        return $"{verb} — {snapshot.Participants.Count} participants in meeting.";
    }

    public static string SummarizeOutputs(NativeMediaCoreStateSnapshot snapshot)
    {
        if (snapshot.Recording?.Lifecycle is not null)
        {
            return SummarizeLifecycleOutputs(snapshot);
        }
        var failedOutput = snapshot.OutputHealth
            .FirstOrDefault(item =>
                item.Status is "failed" or "warning" &&
                !item.Destination.Equals("recording", StringComparison.OrdinalIgnoreCase) &&
                !string.IsNullOrWhiteSpace(item.Message));
        if (failedOutput is not null)
        {
            return $"{failedOutput.Destination.ToUpperInvariant()} output {failedOutput.Status}: {NormalizeOutputFailureMessage(failedOutput.Message)}";
        }

        var liveOutputs = snapshot.OutputHealth
            .Where(item =>
                item.Status is "live" &&
                !item.Destination.Equals("recording", StringComparison.OrdinalIgnoreCase))
            .Select(item => item.Destination.ToUpperInvariant())
            .Distinct()
            .ToList();

        if (liveOutputs.Count > 0)
        {
            var live = $"Live: {string.Join(", ", liveOutputs)}";
            return snapshot.Recording?.Active == true ? $"Recording + {live}" : live;
        }

        var senderWarning = snapshot.OutputSenderSession.Warnings
            .FirstOrDefault(static item => !string.IsNullOrWhiteSpace(item));
        if (!string.IsNullOrWhiteSpace(senderWarning))
        {
            return $"Output warning: {NormalizeOutputFailureMessage(senderWarning)}";
        }

        var failedSender = snapshot.OutputSenderSession.Senders
            .FirstOrDefault(static sender =>
                sender.Status is "failed" or "warning" &&
                (!string.IsNullOrWhiteSpace(sender.Warning) ||
                 !string.IsNullOrWhiteSpace(sender.LastError)));
        if (failedSender is not null)
        {
            var destination = string.IsNullOrWhiteSpace(failedSender.Destination)
                ? "output"
                : failedSender.Destination.ToUpperInvariant();
            return $"{destination} output {failedSender.Status}: {NormalizeOutputFailureMessage(failedSender.Warning ?? failedSender.LastError)}";
        }

        if (snapshot.Recording?.Active == true)
        {
            return $"Recording {snapshot.Recording.ProgramPath}";
        }

        var starting = snapshot.OutputSenderSession.Senders
            .Where(sender => sender.Status == "starting")
            .Select(sender => sender.Destination.ToUpperInvariant()).ToList();
        return starting.Count > 0 ? $"Starting: {string.Join(", ", starting)}" : "Outputs idle";
    }

    internal static string SummarizeLifecycleOutputs(NativeMediaCoreStateSnapshot snapshot)
    {
        // Recording lifecycle is always present in the new core, including when
        // only streaming. Compose independent outputs instead of letting idle
        // recording or one failed destination hide the remaining live output.
        var observations = snapshot.OutputHealth
            .Where(item => !item.Destination.Equals("recording", StringComparison.OrdinalIgnoreCase))
            .Select(item => (Destination: item.Destination, Status: item.Status, Detail: (string?)item.Message))
            .Concat(snapshot.OutputSenderSession.Senders.Select(sender =>
                (Destination: sender.Destination, Status: sender.Status, Detail: sender.Warning ?? sender.LastError)))
            .GroupBy(item => item.Destination, StringComparer.OrdinalIgnoreCase);
        var parts = new List<string>();
        var live = new List<string>();
        var starting = new List<string>();
        foreach (var destination in observations)
        {
            var failure = destination.FirstOrDefault(item => item.Status == "failed");
            if (failure == default) failure = destination.FirstOrDefault(item => item.Status == "warning");
            if (failure != default)
            {
                var detail = string.IsNullOrWhiteSpace(failure.Detail)
                    ? destination.Select(item => item.Detail).FirstOrDefault(item => !string.IsNullOrWhiteSpace(item))
                    : failure.Detail;
                parts.Add($"{destination.Key.ToUpperInvariant()} output {failure.Status}" +
                    (string.IsNullOrWhiteSpace(detail) ? string.Empty : $": {NormalizeOutputFailureMessage(detail)}"));
            }
            else if (destination.Any(item => item.Status == "live")) live.Add(destination.Key.ToUpperInvariant());
            else if (destination.Any(item => item.Status == "starting")) starting.Add(destination.Key.ToUpperInvariant());
        }
        if (snapshot.Recording?.Lifecycle?.State != "idle")
            parts.Add(OutputLifecycleReadModel.RecordingStatus(snapshot.Recording));
        if (live.Count > 0) parts.Add($"Live: {string.Join(", ", live)}");
        if (starting.Count > 0) parts.Add($"Starting: {string.Join(", ", starting)}");
        var warning = snapshot.OutputSenderSession.Warnings.FirstOrDefault(item => !string.IsNullOrWhiteSpace(item));
        if (parts.Count == 0 && warning is not null) parts.Add($"Output warning: {NormalizeOutputFailureMessage(warning)}");
        return parts.Count > 0 ? string.Join(" · ", parts) : "Outputs idle";
    }

    private static string NormalizeOutputFailureMessage(string? message)
    {
        var detail = string.IsNullOrWhiteSpace(message)
            ? "No native output detail was returned."
            : message.Trim();

        string[] noisyPrefixes =
        [
            "media-core sync failed:",
            "native-media-core-sync failed:",
            "media-core request failed:",
            "start-program-output failed:",
            "start-program-output failed.",
            "program-output failed:",
            "program-output failed.",
            "output sender failed during sync:",
            "output sender failed:",
            "rtmp output sender failed:",
            "rtmp sender failed:"
        ];

        var changed = true;
        while (changed)
        {
            changed = false;
            foreach (var prefix in noisyPrefixes)
            {
                if (!detail.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                detail = detail[prefix.Length..].Trim();
                changed = true;
            }
        }

        return detail.Equals("missing:ffmpeg executable", StringComparison.OrdinalIgnoreCase)
            ? "FFmpeg executable was not found in the configured bin folder, app folder, or PATH."
            : detail;
    }

    // Start and stop are ATOMIC (one lock) so the installed timer always carries the runner's
    // current generation. Several startup edits reach StartAsync -> StartPolling at once
    // (EnsureMediaCoreRunningAsync is built to be called concurrently), and the unlocked version
    // interleaved: a stop reset the generation and disposed the newest timer, then an older start
    // still in flight installed ITS timer. That timer's generation was stale, so every tick was a
    // silent no-op and the shell's copy of core state froze for the whole session (meters, output
    // health, /snapshot) — seen live 2026-09-10 on beta-2026-09-10-5a24225 (dump: timer gen 17,
    // runner gen 20). A disposed timer's already-queued callback is harmless: its generation is stale.
    internal void StartPolling()
    {
        lock (_pollTimerGate)
        {
            _pollTimer?.Dispose();
            var generation = _pollWork.Reset();
            _pollTimerGeneration = generation;
            _pollTimer = new Timer(
                _ => _ = RunPollWorkAsync(generation),
                null,
                PollInterval,
                PollInterval);
        }

        StartSpineSync();
    }

    internal void StopPolling()
    {
        lock (_pollTimerGate)
        {
            _pollWork.Reset();
            _pollTimer?.Dispose();
            _pollTimer = null;
        }
    }

    private void StartSpineSync()
    {
        CancellationTokenSource? retired;
        lock (_gate)
        {
            if (_spineSyncTimer is not null && _spineFactoryCancellation is not null) return;
            _spineSyncTimer?.Dispose();
            _spineSyncTimer = null;
            retired = _spineFactoryCancellation;
            _spineFactoryCancellation = null;
            _spineFactoryVersion++;
            // Keep the desired factory through recovery, but create a fresh epoch
            // only while running. Timer creation and Stop share this same gate.
            if (_spinePayloadFactory is not null && Running)
            {
                _spineFactoryCancellation = new CancellationTokenSource();
                var generation = _spineWork.Reset();
                _spineSyncTimer = new Timer(_ => _ = _spineWork.RunAsync(generation, SpineSyncLoopAsync), null,
                    TimeSpan.FromMilliseconds(500), TimeSpan.FromMilliseconds(500));
            }
        }
        retired?.Cancel();
        retired?.Dispose();
    }

    private void StopSpineSync()
    {
        CancellationTokenSource? retired;
        lock (_gate)
        {
            // Retire the generation INSIDE the same lock StartSpineSync installs under, so stop is
            // one atomic step (the poll timer's start/stop race, #471). Outside it, a concurrent
            // start could take the "already running" path against a timer whose generation had
            // just gone stale.
            _spineWork.Reset();
            _spineSyncTimer?.Dispose();
            _spineSyncTimer = null;
            retired = _spineFactoryCancellation;
            _spineFactoryCancellation = null;
            _spineFactoryVersion++;
        }
        retired?.Cancel();
        retired?.Dispose();
    }

    /// <summary>Test probe: the installed poll timer was armed with the runner's CURRENT generation.
    /// When false, every tick is a silent no-op and the shell's copy of core state freezes.</summary>
    /// <summary>Test probe: stopped (no timer), or armed with the current generation — never a stale timer.</summary>
    internal bool PollTimerStateIsConsistent
    {
        get
        {
            lock (_pollTimerGate)
            {
                return _pollTimer is null || _pollTimerGeneration == _pollWork.CurrentGeneration;
            }
        }
    }

    internal bool PollTimerIsCurrent
    {
        get
        {
            lock (_pollTimerGate)
            {
                return _pollTimer is not null && _pollTimerGeneration == _pollWork.CurrentGeneration;
            }
        }
    }

    /// <summary>#1415: poll the core snapshot now (off the timer). The timer and this request share the
    /// single-flight admission; a request that lands while a poll is in flight marks it to run once
    /// more, so the snapshot read always starts after the event that asked for it.</summary>
    internal void RequestSnapshotPoll()
    {
        Interlocked.Exchange(ref _snapshotPollRequested, 1);
        _ = RunPollWorkAsync(_pollWork.CurrentGeneration);
    }

    /// <summary>The snapshot poll cadence (250 ms). Tests set <see cref="Timeout.InfiniteTimeSpan"/> so every poll they see was
    /// requested (#1616: a scene-change fact's poll is proved by cause, not by a wall-clock gap a loaded runner can stretch).</summary>
    internal TimeSpan PollInterval { get; init; } = TimeSpan.FromMilliseconds(250);

    // #1616: a request can land after PollLoopAsync's last flag check but before the single-flight slot is released; its
    // own admission is then turned away. The owner re-checks the flag after release (RunAsync fences it), so the request
    // runs now instead of waiting up to a timer period.
    private async Task RunPollWorkAsync(long generation)
    {
        while (await _pollWork.RunAsync(generation, PollLoopAsync).ConfigureAwait(false))
        {
            if (Volatile.Read(ref _snapshotPollRequested) == 0 || !Running) return;
        }
    }

    private async Task PollLoopAsync()
    {
        do
        {
            var requested = Interlocked.Exchange(ref _snapshotPollRequested, 0) == 1;
            await PollOnceAsync(requested).ConfigureAwait(false);
        }
        while (Volatile.Read(ref _snapshotPollRequested) == 1 && Running);
    }

    private async Task PollOnceAsync(bool requested)
    {
        if (!Running)
        {
            return;
        }

        // T1.5 (#432): the core is polled on EVERY tick, Engine on or off. The capture-off
        // branch used to poll only the roster, which froze the shell's copy of core state
        // (/snapshot aged, frame counts stopped) until Engine On. See MediaCorePollPolicy.
        MediaCorePollPlan plan;
        lock (_gate)
        {
            plan = MediaCorePollPolicy.Plan(_spinePayloadFactory is not null, _lastSnapshot?.MeetingState);
        }

        // Core first, roster second: the roster merge keeps the fresh core fields it lands on,
        // so the state a tick leaves behind carries both. Each half is best-effort on its own,
        // so a poll skipped for backpressure never costs the roster refresh.
        if (plan.PollCoreSnapshot)
        {
            try
            {
                // #1616: a requested poll (a scene-change fact) waits for a sync in flight rather than coalescing into it:
                // that sync may have been answered before the cut. A timer tick still coalesces.
                if (requested) await RequestedPollSnapshotAsync().ConfigureAwait(false);
                else await PollSnapshotAsync().ConfigureAwait(false);
            }
            catch
            {
                // Polling is best-effort; supervisor health events surface hard failures.
            }
        }

        if (plan.RefreshZoomRoster)
        {
            try
            {
                await GetZoomSnapshotAsync().ConfigureAwait(false);
            }
            catch
            {
                // Same: the next tick retries.
            }
        }
    }

    private async Task SpineSyncLoopAsync()
    {
        Func<CancellationToken, Task<Dictionary<string, object?>>>? factory;
        long version;
        CancellationToken cancellationToken;
        lock (_gate)
        {
            if (_spineSyncInFlight || _spinePayloadFactory is null || _spineFactoryCancellation is null ||
                _lastSnapshot?.MeetingState != "in_meeting" || !Running) return;
            factory = _spinePayloadFactory;
            version = _spineFactoryVersion;
            cancellationToken = _spineFactoryCancellation!.Token;
            _spineSyncInFlight = true;
        }
        try
        {
            var payload = await factory(cancellationToken).WaitAsync(cancellationToken).ConfigureAwait(false);
            Task<ZoomMediaSpineNativeSnapshot> response;
            lock (_gate)
            {
                // Validate and submit as one ordered operation relative to Stop or
                // reconfiguration. No UI work or snapshot callbacks run under this lock.
                if (version != _spineFactoryVersion || !Running) return;
                response = _supervisor.SyncZoomMediaSpineAsync(payload, GetElapsedMs(), cancellationToken);
            }
            var spine = await response.ConfigureAwait(false);
            lock (_gate) { if (version != _spineFactoryVersion) return; }
            PublishSpineSnapshot(spine);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { }
        catch (Exception error)
        {
            DiagnosticLog.WriteException("media-core.log", "spine sync failed", error);
        }
        finally
        {
            lock (_gate) { _spineSyncInFlight = false; }
        }
    }

    private void PublishSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        List<IsoOutputLifecycleFact> isoChanges;
        lock (_gate)
        {
            if (!CoreSnapshotRevisionPolicy.Accept(_lastSnapshot, snapshot)) return;
            // #766: a snapshot without a roster fact (idle engine, or revision 0 before the
            // first roster of an epoch) is not a roster observation: neither a barrier nor
            // stale. CarrySubscriptions below keeps the installed roster for it.
            if (ZoomRosterSnapshotPolicy.HasRosterFact(snapshot.RosterEpoch, snapshot.RosterRevision))
                _controlRecovery.ObserveRoster(snapshot.RosterEpoch, snapshot.RosterRevision,
                    ZoomRosterSnapshotPolicy.Accept(_lastSnapshot, snapshot.RosterEpoch, snapshot.RosterRevision));
            _controlRecovery.ObserveMonitor(snapshot.AudioMixSession.MonitorControl?.AuthorityEpoch,
                snapshot.AudioMixSession.MonitorControl?.Revision ?? 0);
            _controlRecovery.ObserveAudioRoute(snapshot.AudioRoutingMatrix.Control?.AuthorityEpoch,
                snapshot.AudioRoutingMatrix.Control?.Revision ?? 0);
            // The sync snapshot carries no per-subscription evidence; keep what the spine
            // sync merged in, or the Sources page reads "not-requested" between spine ticks.
            snapshot = ZoomMediaSpineSnapshotMerger.CarrySubscriptions(_lastSnapshot, snapshot);
            if (_controlRecovery.RosterReconciling && _lastSnapshot is { } priorRoster)
                snapshot = snapshot with
                {
                    MeetingState = priorRoster.MeetingState,
                    RosterEpoch = priorRoster.RosterEpoch,
                    RosterRevision = priorRoster.RosterRevision,
                    RawMediaActive = priorRoster.RawMediaActive,
                    ActiveSpeakerId = priorRoster.ActiveSpeakerId,
                    SpeakerControl = priorRoster.SpeakerControl,
                    Participants = priorRoster.Participants,
                    ZoomSubscriptions = priorRoster.ZoomSubscriptions
                };
            snapshot = ControlMonitorSnapshotMerger.CarryNewer(_lastSnapshot, snapshot);
            snapshot = ControlAudioRouteSnapshotMerger.CarryNewer(_lastSnapshot, snapshot);
            _lastSnapshot = snapshot;
            _audioMonitorControl.Observe(snapshot);
            _audioRouteControl.Observe(snapshot);
            var next = IsoOutputLifecyclePolicy.Observe(snapshot.Recording);
            isoChanges = [];
            foreach (var sourceId in _lastIsoOutputStates.Keys.Union(next.Keys, StringComparer.Ordinal))
            {
                var previous = _lastIsoOutputStates.GetValueOrDefault(sourceId);
                var current = next.GetValueOrDefault(sourceId);
                if (previous == current) continue;
                isoChanges.Add(new IsoOutputLifecycleFact(sourceId, current.SessionId ?? previous.SessionId ?? "",
                    current.State ?? "off", ++_isoOutputRevision));
            }
            _lastIsoOutputStates = next;
        }

        SnapshotChanged?.Invoke(snapshot);
        foreach (var change in isoChanges) OutputLifecycleChanged?.Invoke(change);
    }

    private void PublishCaptureSnapshot(RawCaptureSnapshot capture)
        => PublishCaptureSnapshot(capture, directFact: false);

    private void QueueRosterFact(RawCaptureSnapshot capture)
    {
        long generation;
        lock (_gate) generation = _rosterRecoveryGeneration;
        _rosterFacts.Post(capture, generation);
    }

    private void PublishRosterFact(RawCaptureSnapshot capture, long generation)
        => PublishCaptureSnapshot(capture, directFact: true, expectedGeneration: generation);

    private void PublishCaptureSnapshot(RawCaptureSnapshot capture, bool directFact,
        long? expectedGeneration = null)
    {
        NativeMediaCoreStateSnapshot merged;
        var requestRecovery = false;
        long recoveryGeneration = 0;
        lock (_gate)
        {
            if (expectedGeneration is not null && expectedGeneration != _rosterRecoveryGeneration) return;
            if (directFact)
            {
                var admission = _controlRecovery.ObserveRosterFact(capture.RosterEpoch,
                    capture.RosterRevision, ZoomRosterSnapshotPolicy.AcceptFact(
                        _lastSnapshot, capture.RosterEpoch, capture.RosterRevision));
                if (admission == RosterFactAdmission.Ignore) return;
                if (admission == RosterFactAdmission.Recover)
                {
                    if (!_rosterRecoveryInFlight)
                    {
                        _rosterRecoveryInFlight = true;
                        recoveryGeneration = _rosterRecoveryGeneration;
                        requestRecovery = true;
                    }
                }
            }
            else
                _controlRecovery.ObserveRoster(capture.RosterEpoch, capture.RosterRevision,
                    ZoomRosterSnapshotPolicy.Accept(_lastSnapshot, capture.RosterEpoch, capture.RosterRevision));
            if ((directFact || !string.IsNullOrWhiteSpace(capture.RosterEpoch)) &&
                _controlRecovery.RosterReconciling)
            {
                merged = null!;
            }
            else
            {
                merged = ZoomCaptureSnapshotMerger.Merge(_lastSnapshot, capture);
                _lastSnapshot = merged;
            }
        }

        if (requestRecovery) _ = Task.Run(() => RecoverRosterAsync(recoveryGeneration));
        if (merged is null) return;

        SnapshotChanged?.Invoke(merged);
        if (merged.MeetingState?.Equals("in_meeting", StringComparison.Ordinal) == true)
        {
            StartSpineSync();
        }
        else
        {
            StopSpineSync();
        }
    }

    private async Task RecoverRosterAsync(long generation)
    {
        try
        {
            for (var attempt = 0; attempt < 5; attempt++)
            {
                lock (_gate) { if (generation != _rosterRecoveryGeneration) return; }
                try
                {
                    var barrier = await _supervisor.GetZoomSnapshotAsync().ConfigureAwait(false);
                    PublishCaptureSnapshot(barrier, directFact: false, expectedGeneration: generation);
                    lock (_gate)
                    {
                        if (generation != _rosterRecoveryGeneration || !_controlRecovery.RosterReconciling)
                            return;
                    }
                }
                catch (Exception error)
                {
                    if (attempt == 4)
                        DiagnosticLog.WriteException("media-core.log", "roster recovery failed", error);
                }
                await Task.Delay(100 * (attempt + 1)).ConfigureAwait(false);
            }
        }
        finally
        {
            lock (_gate)
            {
                if (generation == _rosterRecoveryGeneration) _rosterRecoveryInFlight = false;
            }
        }
    }

    private void PublishSpineSnapshot(ZoomMediaSpineNativeSnapshot spine)
    {
        NativeMediaCoreStateSnapshot merged;
        lock (_gate)
        {
            _controlRecovery.ObserveRoster(spine.RosterEpoch, spine.RosterRevision,
                ZoomRosterSnapshotPolicy.Accept(_lastSnapshot, spine.RosterEpoch, spine.RosterRevision));
            if (_controlRecovery.RosterReconciling) return;
            merged = ZoomMediaSpineSnapshotMerger.Merge(_lastSnapshot, spine);
            _lastSnapshot = merged;
        }

        SnapshotChanged?.Invoke(merged);
    }

    private double GetElapsedMs()
    {
        lock (_gate)
        {
            return _sessionStartedAt is { } started ? _time.GetElapsedTime(started).TotalMilliseconds : 0;
        }
    }

    public async ValueTask DisposeAsync()
    {
        StopPolling();
        ConfigureZoomSpineSync(null);
        await _supervisor.DisposeAsync().ConfigureAwait(false);
    }
}
