using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using CoreVideoPro.MediaCore.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed class MediaCoreSupervisorOptions
{
    public EngineHostClientOptions? EngineHost { get; init; }
    public bool PublishHostResources { get; init; }
    public string? Command { get; init; }
    public IReadOnlyList<string>? Args { get; init; }
    public string? WorkingDirectory { get; init; }
    public IReadOnlyDictionary<string, string>? Environment { get; init; }
    public int RequestTimeoutMs { get; init; } = 4000;
    public int HandshakeRequestTimeoutMs { get; init; } = 15000;
    public int ZoomJoinRequestTimeoutMs { get; init; } = 60000;
    public int ZoomRecoveryMaxAttempts { get; init; } = 3;
    public int ZoomRecoveryRetryDelayMs { get; init; } = 2500;
    public int MaxRestarts { get; init; } = 5;
    // Phase 2 / Increment 1: the "frame drain" ping is a pure liveness heartbeat —
    // video/preview/texture frames pump autonomously on the core's own threads
    // (render thread, zoom pump), so this timer never moves a frame. At the old
    // 16ms cadence it fired ~62/s, and every ping still acquired the core's command
    // mutex (serialized behind real syncs and contending the render thread). Slowed
    // to 1s: ~62/s of pure lock contention removed, a heartbeat retained for liveness.
    public int FrameDrainIntervalMs { get; init; } = 1000;
    /// <summary>Platform phase 2 (contract P2): launch this core with the trial output watermark. Every handshake
    /// carries <c>"outputWatermark":"trial"</c> until <see cref="MediaCoreSupervisor.ClearOutputWatermarkAsync"/>;
    /// after that every respawn handshakes without it. Default false: nothing is sent (L2: no launch path sets it).</summary>
    public bool OutputWatermark { get; init; }
}

public sealed partial class MediaCoreSupervisor : IAsyncDisposable
{
    internal static Encoding ChildProcessEncoding { get; } =
        new UTF8Encoding(encoderShouldEmitUTF8Identifier: false);

    private readonly object _gate = new();
    private readonly SemaphoreSlim _stdinGate = new(1, 1);
    private readonly MediaCoreSupervisorOptions _options;
    private readonly ProgramBufferStartupSettings _programBufferStartup = new();
    private Process? _process;
    // Process.HasExited can pump STA messages even for a live process. Never
    // query it while holding _gate: reentered UI bindings can need bridge locks.
    private bool _processAlive;
    private int? _lastExitCode;
    private StreamWriter? _stdin;
    // T1.8: a core retired by StopForAppExit whose stdout is still drained (and discarded)
    // until it exits, so its writer thread never blocks on a full pipe during the exit grace.
    private Process? _drainOnlyProcess;
    // T1.8 fix round 2 (N4): a retiring core that a concurrent plain Stop() killed. The grace thread
    // checks it so a kill is never logged as "exited on its own".
    private Process? _retiringKilledByStop;
    private readonly Dictionary<string, TaskCompletionSource<JsonDocument>> _pending = new();
    private Timer? _frameDrainTimer;
    private readonly SingleFlightTimerWork _frameDrainWork = new();
    // Frame/preview/texture handlers run here (off the stdout read loop) so their
    // UI-thread marshaling can never stall reading — which would back up stdout and
    // time out every command response. Drop-oldest: preview is latest-wins.
    private Channel<Action>? _frameDispatch;
    private long _zoomFrameCounter;

    private static void PerfLog(string message) => DiagnosticLog.Write("perf.log", message);
    private int _nextId;
    private int _restarts;
    private const int MaxCrashEvents = 20;
    private readonly LinkedList<MediaCoreCrashEvent> _crashEvents = new();
    private bool _stopped = true;
    private bool _recovering;
    private int _syncInFlight;
    private int _syncFrameNumber;
    private NativeMediaCoreProfile? _profile;
    private string? _handshakeFailure;
    // Platform phase 2 (contract P2), all under _gate. Cleared is sticky for this supervisor: once the shell clears the
    // trial watermark, no later handshake (respawn) asks for it. _outputWatermarkProcess is the core whose handshake
    // carried "trial"; _outputWatermarkClearClaimed is the core a clear was sent to (or is being sent to), so a second
    // clear sends nothing.
    private bool _outputWatermarkCleared;
    private Process? _outputWatermarkProcess;
    private Process? _outputWatermarkClearClaimed;
    private Dictionary<string, object?>? _zoomJoinRecoveryPayload;
    // Promote a pending join to crash-recovery intent only after SDK admission.
    private Dictionary<string, object?>? _waitingJoinPayload;
    private long _zoomJoinAttempt;
    private bool _zoomRawCapturePaused;
    // A crash was observed and its recovery (respawn if still needed, then the Zoom rejoin)
    // has not started yet. Cleared by a deliberate Stop. See OnChildExited.
    private bool _crashRecoveryOwed;

    private readonly CoreGenerationCounter _coreGeneration = new();

    /// <summary>The generation of the current core (see <see cref="CoreGenerationCounter"/>); a hosted core is seen through its pid.</summary>
    public int CoreGeneration => _hostClient is { } host ? _coreGeneration.ObservePid(host.CorePid) : _coreGeneration.Current;

    public MediaCoreSupervisor(MediaCoreSupervisorOptions? options = null)
    {
        _options = options ?? new MediaCoreSupervisorOptions();
        // The engine host handshakes the core itself and has no watermark field: a trial through it would start
        // clean. Refuse loudly; EngineHostBootstrap uses the direct core for a trial launch.
        if (_options.EngineHost is not null && _options.OutputWatermark)
            throw new InvalidOperationException("The engine host does not carry the trial output watermark; launch the core directly.");
        if (_options.EngineHost is { } hostOptions)
        {
            _hostClient = new EngineHostClient(hostOptions);
            _hostClient.Resource += PublishHostedResource;
        }
    }

    public event Action<MediaCoreHealth>? HealthChanged;
    public event Action<string>? StatusChanged;
    public event Action<NativeMediaCoreProfile>? ProfileChanged;
    public event Action<RawCaptureSnapshot>? ZoomRecovered;
    /// <summary>#732: the crash recovery finished, and how. Raised once per recovery, after
    /// <see cref="ZoomRecovered"/> when Zoom was rejoined.</summary>
    public event Action<MediaCoreRecoveryOutcome>? RecoveryCompleted;
    public event Action<RawCaptureSnapshot>? ZoomRosterFactReceived;
    /// <summary>The core's program-tally-fact (#1426); feed it to <see cref="ProgramTallyInput"/>.</summary>
    public event Action<ProgramTallyFact>? ProgramTallyFactReceived;
    public event Action<ZoomVideoFrame>? ZoomVideoFrameReceived;
    public event Action<ZoomSourceFormatFact>? ZoomSourceFormatReceived;
    /// <summary>Comms (Zoom talkback): the core's latest-wins comms report (State null = dropped).</summary>
    public event Action<ZoomCommsUpdate>? ZoomCommsStateReceived;
    /// <summary>The core's fast meters frame (<c>audio-meters</c>, ~26 Hz; remote A1). Raised on the stdout reader:
    /// subscribers must be a cheap publish (see <see cref="AudioMeterFeed"/>).</summary>
    public event Action<CoreAudioMetersEvent>? AudioMetersReceived;
    public event Action<ProgramFramePreview>? ProgramFramePreviewReceived;
    public event Action<ProgramSharedTexture>? ProgramSharedTextureReceived;
    public event Action<ProgramSharedTexture>? PreviewSharedTextureReceived;
    public event Action<ParticipantSharedTexture>? ParticipantSharedTextureReceived;
    public event Action<GradePreviewObservation>? GradePreviewReceived;
    public event Action<MultiviewSharedTexture>? MultiviewSharedTextureReceived;
    public event Action<GraphicsKeyPreviewSharedTexture>? GraphicsKeyPreviewSharedTextureReceived;

    public MediaCoreHealth Health
    {
        get
        {
            lock (_gate)
            {
                return new MediaCoreHealth
                {
                    RestartCount = _restarts,
                    Recovering = _recovering,
                    Stopped = _stopped,
                    CrashEvents = _crashEvents.ToArray()
                };
            }
        }
    }

    public bool Running
    {
        get
        {
            if (_hostClient is not null) return _hostClient.Running;
            lock (_gate)
            {
                return !_stopped && _process is not null && _processAlive;
            }
        }
    }

    public NativeMediaCoreProfile? Profile
    {
        get
        {
            lock (_gate)
            {
                return _profile;
            }
        }
    }

    public string ProfileSummary => Profile?.Name ?? "Engine off";

    public async Task<NativeMediaCoreProfile?> StartAsync(CancellationToken cancellationToken = default)
    {
        if (_hostClient is not null)
        {
            await _hostClient.StartAsync(_hostBufferFrames, cancellationToken).ConfigureAwait(false);
            var first = _profile is null;
            _profile = _hostClient.Profile;
            _stopped = false;
            if (first && _profile is not null) ProfileChanged?.Invoke(_profile);
            RaiseHealth();
            StatusChanged?.Invoke(_hostClient.ReadOnly ? "Attached to running show — read-only" : "Engine host connected");
            return _profile;
        }
        lock (_gate)
        {
            if (_handshakeFailure is not null) throw new InvalidOperationException(_handshakeFailure);
            if (!_stopped && _process is not null && _processAlive)
            {
                if (_profile is not null) return _profile;
            }
            else
            {
                _stopped = false;
                SpawnChild();
            }
        }

        var profile = await EnsureHandshakeProfileAsync(cancellationToken).ConfigureAwait(false);
        StartFrameDrain();
        RaiseHealth();
        StatusChanged?.Invoke("Engine on");
        return profile;
    }

    public void ConfigureProgramBufferFrames(int frames)
    {
        _hostBufferFrames = frames;
        lock (_gate) _programBufferStartup.Configure(frames);
    }

    /// <summary>How long the kill-tree fallback waits for the tree to die. Part of the app-exit
    /// budget (the shell's <c>ShutdownBudget</c> checks grace + this fits its shutdown timeout).</summary>
    public const int KillWaitMilliseconds = 1500;

    /// <summary>Stops the core immediately: close stdin, then kill the process tree. Used by
    /// leave-meeting, respawn and every other non-exit stop.</summary>
    public void Stop()
    {
        if (_hostClient is not null)
        {
            _hostClient.ControlAsync("shutdown", CancellationToken.None).GetAwaiter().GetResult();
            _stopped = true;
            return;
        }
        StopChild(TimeSpan.Zero);
    }

    /// <summary>
    /// App-exit stop ONLY (T1.8, #461). Closes the core's stdin, which is its quit signal: the
    /// JsonRpcServer reader hits EOF, the command loop breaks, every worker thread is joined, and
    /// <c>main</c> returns, so MediaCore's destructors run (AsyncEncoderSink finalizes, the Zoom
    /// engine / RTMP / SRT children are terminated or die with their kill-on-close jobs). Waits up
    /// to <paramref name="exitGrace"/> for that, keeps draining the core's stdout meanwhile (a
    /// blocked stdout pipe would wedge the core's writer join), and only then falls back to the
    /// existing kill-tree. Leave-meeting and respawn keep <see cref="Stop"/>.
    /// </summary>
    public MediaCoreExitOutcome StopForAppExit(TimeSpan exitGrace)
    {
        if (_hostClient is null) return StopChild(exitGrace);
        _hostClient.DisposeAsync().AsTask().GetAwaiter().GetResult();
        return MediaCoreExitOutcome.Detached;
    }

    private MediaCoreExitOutcome StopChild(TimeSpan exitGrace)
    {
        Process? process;
        StreamWriter? stdin;
        Process? retiring = null;
        lock (_gate)
        {
            _stopped = true;
            _recovering = false;
            _crashRecoveryOwed = false;
            ++_zoomJoinAttempt;
            _waitingJoinPayload = null;
            _zoomJoinRecoveryPayload = null;
            _zoomRawCapturePaused = false;
            StopFrameDrain();
            RejectAll(new InvalidOperationException("Supervisor stopped."));
            process = _process;
            stdin = _stdin;
            _process = null;
            _processAlive = false;
            _stdin = null;
            _profile = null;
            _handshakeFailure = null;
            if (exitGrace > TimeSpan.Zero)
            {
                // Set in the same critical section that retires the child, so the stdout handler can
                // never see "not the current process" without also seeing "keep draining it".
                _drainOnlyProcess = process;
            }
            else if (process is null)
            {
                // A plain Stop while another stop is still inside its app-exit grace (the shell's
                // shutdown-timeout fallback): the retiring core must not outlive the app.
                retiring = _drainOnlyProcess;
                // Marked BEFORE the kill, so the grace thread cannot wake on the exit and miss it.
                if (retiring is not null) _retiringKilledByStop = retiring;
            }
        }

        if (retiring is not null && !KillRetiringChild(retiring))
        {
            lock (_gate)
            {
                // It had already exited on its own: not our kill.
                if (ReferenceEquals(_retiringKilledByStop, retiring)) _retiringKilledByStop = null;
            }
        }

        if (process is not null) process.Exited -= OnChildExited;
        MediaCoreExitOutcome outcome;
        var killedConcurrently = false;
        try
        {
            outcome = DisposeChild(process, stdin, exitGrace, KilledByConcurrentStop);
        }
        finally
        {
            lock (_gate)
            {
                if (process is not null && ReferenceEquals(_drainOnlyProcess, process)) _drainOnlyProcess = null;
                if (process is not null && ReferenceEquals(_retiringKilledByStop, process))
                {
                    killedConcurrently = true;
                    _retiringKilledByStop = null;
                }
            }
        }

        if (killedConcurrently)
        {
            outcome = MediaCoreExitOutcome.Killed;
        }

        if (exitGrace > TimeSpan.Zero && process is not null)
        {
            WriteCoreLog(killedConcurrently
                ? "[bridge] app exit: media core was killed by a concurrent stop during its exit grace"
                : outcome == MediaCoreExitOutcome.Killed
                    ? $"[bridge] app exit: media core did not exit within {exitGrace.TotalMilliseconds:0}ms of stdin closing; killed the process tree"
                    : "[bridge] app exit: media core exited on its own after stdin closed");
        }

        RaiseHealth();
        StatusChanged?.Invoke("Engine off — Zoom ingest paused");
        return outcome;
    }

    private bool KilledByConcurrentStop(Process process)
    {
        lock (_gate)
        {
            return ReferenceEquals(_retiringKilledByStop, process);
        }
    }

    /// <summary>Returns false when the retiring core had already exited (nothing was killed).</summary>
    private static bool KillRetiringChild(Process retiring)
    {
        try
        {
            if (retiring.HasExited) return false;
            retiring.Kill(entireProcessTree: true);
            WriteCoreLog("[bridge] stop: killed a retiring media core that was still inside its app-exit grace");
            return true;
        }
        catch
        {
            // Best effort: the grace thread may have seen it exit and disposed it.
            return false;
        }
    }

    public async Task<bool> PingAsync(CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "ping"
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            return response.RootElement.TryGetProperty("ok", out var okElement) && okElement.GetBoolean();
        }
    }

    public async Task OpenVstEditorAsync(string selection, CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "open-vst-editor",
                ["selection"] = selection
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            // A1 regression guard: this response used to be discarded unread,
            // which made a core-side rejection (e.g. the pre-fix protocol-error
            // for a top-level open-vst-editor request) a SILENT no-op — the
            // owner-reported "Open controls never shows a plugin UI" defect.
            // Any ok:false must surface to the operator as status text.
            if (response.RootElement.TryGetProperty("ok", out var okElement) &&
                okElement.ValueKind == JsonValueKind.False)
            {
                var message =
                    response.RootElement.TryGetProperty("error", out var errorElement) &&
                    errorElement.ValueKind == JsonValueKind.Object &&
                    errorElement.TryGetProperty("message", out var messageElement)
                        ? messageElement.GetString()
                        : null;
                throw new InvalidOperationException(
                    message ?? "the native media core rejected the open-vst-editor command");
            }
        }
    }

    // A2: generic VST param slider -> core -> isolated host. Fire-and-forget
    // semantics with a loud failure: an ok:false response surfaces as an
    // exception the view model turns into status text.
    public async Task SetVstParamAsync(string selection, long paramId, double normalized,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "set-vst-param",
                ["selection"] = selection,
                ["paramId"] = paramId,
                ["normalized"] = normalized
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            ThrowIfRejected(response, "set-vst-param");
        }
    }

    // A2: push a saved component-state blob (base64). The core caches it per
    // selection and injects it into every isolated-host generation — including
    // after a respawn — so plugin state survives restarts and host crashes.
    public async Task SetVstStateAsync(string selection, string stateBase64,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "set-vst-state",
                ["selection"] = selection,
                ["stateBase64"] = stateBase64
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            ThrowIfRejected(response, "set-vst-state");
        }
    }

    // A2: pull the plugin's CURRENT component state (base64) from the isolated
    // host. Returns null when the core reports a loud error (host down, no
    // selection) — the caller keeps the previously persisted state.
    public async Task<string?> GetVstStateAsync(string selection, CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "get-vst-state",
                ["selection"] = selection
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            if (response.RootElement.TryGetProperty("ok", out var okElement) &&
                okElement.ValueKind == JsonValueKind.False)
            {
                return null;
            }

            return response.RootElement.TryGetProperty("state", out var stateElement) &&
                   stateElement.ValueKind == JsonValueKind.Object &&
                   stateElement.TryGetProperty("stateBase64", out var blobElement)
                ? blobElement.GetString()
                : null;
        }
    }

    private static void ThrowIfRejected(JsonDocument response, string commandName)
    {
        if (response.RootElement.TryGetProperty("ok", out var okElement) &&
            okElement.ValueKind == JsonValueKind.False)
        {
            var message =
                response.RootElement.TryGetProperty("error", out var errorElement) &&
                errorElement.ValueKind == JsonValueKind.Object &&
                errorElement.TryGetProperty("message", out var messageElement)
                    ? messageElement.GetString()
                    : null;
            throw new InvalidOperationException(
                message ?? $"the native media core rejected the {commandName} command");
        }
    }

    public async Task SetSourcePreviewActiveAsync(bool enabled, CancellationToken cancellationToken = default)
    {
        using var response = await SendAsync(new Dictionary<string, object?> {
            ["id"] = NextId(), ["type"] = "set-source-preview-demand", ["enabled"] = enabled
        }, cancellationToken).ConfigureAwait(false);
        ThrowIfRejected(response, "set-source-preview-demand");
    }

    /// <summary>Turns the CVP Remote WHIP publisher on or off. Returns the core's refusal instead of
    /// throwing. The request (it carries the publish token) is never logged.</summary>
    public async Task<RemoteVideoOutputAck> SetRemoteVideoOutputAsync(bool enabled, string? whipUrl, string? bearerToken,
        int fps, int videoKbps, IReadOnlyList<string> tracks, CancellationToken cancellationToken = default)
    {
        var request = MediaCoreCommandBuilder.BuildRemoteVideoOutputRequest(NextId(), enabled, whipUrl, bearerToken, fps, videoKbps, tracks);
        using var response = await SendAsync(request, cancellationToken).ConfigureAwait(false);
        return ParseRemoteVideoOutputAck(response.RootElement);
    }

    public static RemoteVideoOutputAck ParseRemoteVideoOutputAck(JsonElement root)
    {
        if (root.TryGetProperty("ok", out var okElement) && okElement.ValueKind == JsonValueKind.False)
        {
            string? code = null, message = null;
            if (root.TryGetProperty("error", out var error) && error.ValueKind == JsonValueKind.Object)
            {
                code = error.TryGetProperty("code", out var c) && c.ValueKind == JsonValueKind.String ? c.GetString() : null;
                message = error.TryGetProperty("message", out var m) && m.ValueKind == JsonValueKind.String ? m.GetString() : null;
            }

            return new RemoteVideoOutputAck(false, code ?? "core-refused", message, null);
        }

        NativeRemoteVideoOutputState? status = null;
        var body = root.TryGetProperty("result", out var result) && result.ValueKind == JsonValueKind.Object ? result : root;
        if (body.TryGetProperty("remoteVideoOutput", out var node) && node.ValueKind == JsonValueKind.Object)
        {
            try
            {
                status = node.Deserialize<NativeRemoteVideoOutputState>(MediaCoreJson.Options);
            }
            catch (JsonException)
            {
                status = null;
            }
        }

        long? revision = body.TryGetProperty("requestRevision", out var rev) && rev.ValueKind == JsonValueKind.Number && rev.TryGetInt64(out var r) ? r : null;
        return new RemoteVideoOutputAck(true, null, null, status, revision);
    }

    public async Task SetGraphicsKeyPreviewDemandAsync(int leaseMs, CancellationToken cancellationToken = default)
    {
        using var response = await SendAsync(new Dictionary<string, object?> {
            ["id"] = NextId(), ["type"] = "set-graphics-key-preview-demand", ["leaseMs"] = leaseMs
        }, cancellationToken).ConfigureAwait(false);
        ThrowIfRejected(response, "set-graphics-key-preview-demand");
    }

    public async Task RenewGradePreviewAsync(string instanceId, string sourceId, long revision, CancellationToken cancellationToken = default)
    {
        using var response = await SendAsync(new Dictionary<string, object?> {
            ["id"] = NextId(), ["type"] = "set-grade-preview", ["instanceId"] = instanceId,
            ["sourceId"] = sourceId, ["revision"] = revision, ["renewOnly"] = true
        },cancellationToken).ConfigureAwait(false);
        ThrowIfRejected(response,"set-grade-preview");
    }
    public async Task SetGradePreviewAsync(string instanceId, string sourceId, long revision,
        bool enabled, MediaCoreColorGradeWire grade, CancellationToken cancellationToken = default)
    {
        var advanced = enabled && grade.Advanced is not null ? await RegisterGradeDocumentAsync(grade.Advanced,cancellationToken).ConfigureAwait(false) : null;
        using var response = await SendAsync(new Dictionary<string, object?> {
            ["id"] = NextId(), ["type"] = "set-grade-preview", ["instanceId"] = instanceId,
            ["sourceId"] = sourceId, ["revision"] = revision, ["enabled"] = enabled,
            ["scopesEnabled"] = grade.ScopesEnabled, ["scopesOriginal"] = grade.ScopesOriginal,
            ["histogramMode"] = grade.HistogramMode, ["waveformMode"] = grade.WaveformMode, ["scopeView"] = grade.ScopeView,
            ["compareOriginal"] = grade.CompareOriginal,
            ["scopeRoi"] = grade.ScopeRoi ?? new GradeScopeRoi(),
            ["lowerThirdPreview"] = grade.LowerThirdPreview,
            ["grade"] = new { lut = grade.Lut, exposure = grade.Exposure, contrast = grade.Contrast,
                saturation = grade.Saturation, temperature = grade.Temperature, advanced }
        }, cancellationToken).ConfigureAwait(false);
        ThrowIfRejected(response, "set-grade-preview");
    }

    /// <summary>Raised on <see cref="StatusChanged"/> when a clear delivered after an in-flight trial handshake failed:
    /// the core stays watermarked until <see cref="ClearOutputWatermarkAsync"/> is called again (it retries).</summary>
    public const string OutputWatermarkClearFailedStatus =
        "The trial watermark could not be cleared on the running core; it stays on until the next clear.";

    /// <summary>The handshake a trial sends at launch: a licensed core is never sent one (it adopts the bootstrap
    /// line), so this carries nothing beyond the request itself and <c>outputWatermark</c> (added by the caller).</summary>
    internal static Dictionary<string, object?> BuildTrialLaunchHandshake(string id) =>
        new() { ["id"] = id, ["type"] = "handshake" };

    /// <summary>True while this supervisor's handshakes carry the trial watermark. Call under <c>_gate</c>.</summary>
    private bool OutputWatermarkWanted => _options.OutputWatermark && !_outputWatermarkCleared;

    /// <summary>Platform phase 2 (contract P2): takes the trial output watermark off for good. Every later handshake
    /// (each respawn) omits it, and the running core, if its handshake carried it, gets one
    /// <c>set-output-watermark {"enabled":false}</c>; a second call sends nothing. A core whose handshake is still in
    /// flight is cleared as soon as that handshake completes; that delivery happens after this call returns, and a
    /// failure there raises <see cref="OutputWatermarkClearFailedStatus"/> on <see cref="StatusChanged"/> (call again to
    /// retry). Asynchronous and off every render, output and UI path:
    /// it only writes one command to the core's stdin. A licensed supervisor (<see
    /// cref="MediaCoreSupervisorOptions.OutputWatermark"/> false) does nothing. Throws if the core refuses or times out;
    /// the next call then tries again.</summary>
    public async Task ClearOutputWatermarkAsync(CancellationToken cancellationToken)
    {
        if (!_options.OutputWatermark) return;
        Process? target = null;
        lock (_gate)
        {
            _outputWatermarkCleared = true;
            if (_outputWatermarkProcess is { } marked && ReferenceEquals(marked, _process) && _processAlive &&
                _profile is not null && !ReferenceEquals(_outputWatermarkClearClaimed, marked))
            {
                _outputWatermarkClearClaimed = marked;
                target = marked;
            }
        }
        if (target is null) return;
        await SendOutputWatermarkClearAsync(target, cancellationToken).ConfigureAwait(false);
    }

    private async Task SendOutputWatermarkClearAsync(Process process, CancellationToken cancellationToken)
    {
        try
        {
            using var response = await SendAsync(new Dictionary<string, object?>
            {
                ["id"] = NextId(), ["type"] = "set-output-watermark", ["enabled"] = false
            }, cancellationToken, expectedProcess: process).ConfigureAwait(false);
            ThrowIfRejected(response, "set-output-watermark");
            WriteCoreLog("[output-watermark] cleared on the running core; later respawns start without it");
        }
        catch
        {
            lock (_gate)
            {
                if (ReferenceEquals(_outputWatermarkClearClaimed, process)) _outputWatermarkClearClaimed = null;
            }
            throw;
        }
    }

    public Task<NativeMediaCoreProfile?> HandshakeAsync(CancellationToken cancellationToken = default) =>
        HandshakeAsync(trialLaunchHandshake: false, cancellationToken);

    /// <param name="trialLaunchHandshake">Fix round 1 (I1, spec 8.6): the immediate handshake a trial sends instead of
    /// adopting the core's bootstrap line. A licensed core adopts that line and is never sent a handshake, so it never
    /// receives the F.0 catalog opt-in; the trial's handshake therefore carries only what that bootstrap path amounts to
    /// (nothing) plus <c>outputWatermark</c>, so a trial core runs exactly as a licensed one does, watermark aside. Its
    /// reply budget is the licensed path's (bootstrap wait plus the explicit handshake), not half of it.</param>
    private async Task<NativeMediaCoreProfile?> HandshakeAsync(bool trialLaunchHandshake, CancellationToken cancellationToken)
    {
        Process handshakeProcess;
        bool trial;
        lock (_gate)
        {
            if (_handshakeFailure is not null) throw new InvalidOperationException(_handshakeFailure);
            if (_profile is not null) return _profile;
            handshakeProcess = _process ?? throw new InvalidOperationException("Media core is not running.");
            trial = OutputWatermarkWanted;
        }

        var request = trialLaunchHandshake && trial
            ? BuildTrialLaunchHandshake(NextId())
            : new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "handshake",
                // Finish task F.0: this shell fetches the graphics template catalog by revision
                // (GraphicsTemplateCatalogCache), so the core leaves the full catalog out of every snapshot.
                ["graphicsCatalog"] = "fetch",
                ["graphicsCatalogDefaultVersion"] = NativeGraphicsTemplateCatalogConverter.CatalogDefaultVersion
            };
        // Contract P2: the core decides at its first handshake. Absent = off, so a licensed handshake is unchanged.
        if (trial) request["outputWatermark"] = "trial";
        var timeoutMs = trialLaunchHandshake
            ? _options.HandshakeRequestTimeoutMs * 2  // the licensed path's bootstrap wait plus its explicit handshake
            : _options.HandshakeRequestTimeoutMs;
        using var response = await SendAsync(
            request,
            cancellationToken,
            timeoutMs,
            handshakeProcess).ConfigureAwait(false);

        NativeMediaCoreProfile? profile;
        try { profile = CoreProtocolParser.TryParseHandshakeProfile(response); }
        catch (InvalidOperationException ex)
        {
            RejectHandshake(handshakeProcess, ex);
            throw;
        }
        var clearNow = false;
        lock (_gate)
        {
            if (!ReferenceEquals(_process, handshakeProcess))
                throw new InvalidOperationException("Media core changed before handshake completed.");
            if (_handshakeFailure is not null) throw new InvalidOperationException(_handshakeFailure);
            if (profile is not null)
            {
                _profile = profile;
                _recovering = false;
                if (trial)
                {
                    _outputWatermarkProcess = handshakeProcess;
                    // Cleared while this handshake was in flight: take it off this core now.
                    if (_outputWatermarkCleared && !ReferenceEquals(_outputWatermarkClearClaimed, handshakeProcess))
                    {
                        _outputWatermarkClearClaimed = handshakeProcess;
                        clearNow = true;
                    }
                }
            }
        }
        if (trial && profile is not null)
        {
            var echo = response.RootElement.TryGetProperty("outputWatermark", out var value) && value.ValueKind == JsonValueKind.String
                ? value.GetString() : "absent";
            WriteCoreLog($"[output-watermark] handshake asked for trial; core answered {echo}");
        }
        if (profile is not null) ProfileChanged?.Invoke(profile);
        if (clearNow)
        {
            try { await SendOutputWatermarkClearAsync(handshakeProcess, CancellationToken.None).ConfigureAwait(false); }
            catch (Exception ex) when (ex is InvalidOperationException or TimeoutException or OperationCanceledException)
            {
                // The caller's ClearOutputWatermarkAsync already returned. The claim is released, so the next call
                // retries; say so where the shell (L3) can see it. Fail direction: marked, never clean.
                DiagnosticLog.WriteException("media-core.log", "[output-watermark] clear after handshake failed", ex);
                StatusChanged?.Invoke(OutputWatermarkClearFailedStatus);
            }
        }
        return profile;
    }

    public async Task<RawCaptureSnapshot> JoinZoomAsync(
        string meetingUrl,
        string displayName,
        bool webinar,
        string? sdkJwt = null,
        string? userZak = null,
        CancellationToken cancellationToken = default,
        // #475. The operator's answer to a same-account collision, for THIS
        // join only. Defaulted off and never stored: ending their other Zoom
        // session evicts their own client from the meeting, so it may only
        // ever happen because they just asked for it.
        bool endOtherMeeting = false,
        int cameraMaxResolution = 2,
        int cameraMaxFps = 60)
    {
        var joinDetails = ZoomMeetingUrlParser.Parse(meetingUrl);
        var payload = new Dictionary<string, object?>
        {
            ["meetingUrl"] = joinDetails.MeetingUrl,
            ["displayName"] = displayName,
            ["webinar"] = webinar
        };
        payload["cameraMaxResolution"] = Math.Clamp(cameraMaxResolution, 0, 2);
        payload["cameraMaxFps"] = cameraMaxFps is 15 or 24 or 25 or 30 ? cameraMaxFps : 60;
        if (endOtherMeeting)
        {
            payload["endOtherMeeting"] = true;
        }
        if (!string.IsNullOrWhiteSpace(joinDetails.Passcode))
        {
            payload["passcode"] = joinDetails.Passcode;
        }

        if (!string.IsNullOrWhiteSpace(joinDetails.MeetingNumber))
        {
            payload["meetingNumber"] = joinDetails.MeetingNumber;
        }

        if (!string.IsNullOrWhiteSpace(sdkJwt))
        {
            payload["sdkJwt"] = sdkJwt;
        }

        if (!string.IsNullOrWhiteSpace(userZak))
        {
            payload["userZak"] = userZak;
        }

        long attempt;
        lock (_gate)
        {
            attempt = ++_zoomJoinAttempt;
            _waitingJoinPayload = null;
        }
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "zoom-join",
                ["payload"] = payload
            },
            cancellationToken,
            _options.ZoomJoinRequestTimeoutMs).ConfigureAwait(false);

        using (response)
        {
            var snapshot = CoreProtocolParser.TryParseCaptureSnapshot(response, "zoom-join");
            if (snapshot is not null)
            {
                lock (_gate)
                {
                    if (attempt == _zoomJoinAttempt && snapshot.MeetingState == ZoomMeetingAdmission.WaitingRoom)
                    {
                        _waitingJoinPayload = payload;
                        _zoomJoinRecoveryPayload = null;
                    }
                    else if (attempt == _zoomJoinAttempt &&
                             ZoomMediaSpineSnapshotMerger.NormalizeMeetingState(snapshot.MeetingState) == "in_meeting")
                    {
                        _zoomJoinRecoveryPayload = payload;
                        _zoomRawCapturePaused = false;
                    }
                }
                return snapshot;
            }

            throw new InvalidOperationException(
                CoreProtocolParser.DescribeUnexpectedCaptureResponse(response, "zoom-join"));
        }
    }

    public async Task<RawCaptureSnapshot> LeaveZoomAsync(CancellationToken cancellationToken = default)
    {
        // Clear the recovery intent before sending the leave. If the core dies during
        // this request, the operator's explicit leave must win over auto-rejoin.
        lock (_gate)
        {
            ++_zoomJoinAttempt;
            _waitingJoinPayload = null;
            _zoomJoinRecoveryPayload = null;
            _zoomRawCapturePaused = false;
        }

        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "zoom-leave"
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            var snapshot = CoreProtocolParser.TryParseCaptureSnapshot(response, "zoom-leave");
            if (snapshot is not null)
            {
                return snapshot;
            }

            throw new InvalidOperationException(
                CoreProtocolParser.DescribeUnexpectedCaptureResponse(response, "zoom-leave"));
        }
    }

    /// <summary>
    /// Capture-off: asks the core to stop Zoom raw media (zoom-stop-capture →
    /// engine stop_raw_media: StopRawRecording clears the participant-facing
    /// recording indicator + unsubscribe_all stops frames) while STAYING in the
    /// meeting. The returned snapshot carries the engine-reported
    /// <see cref="RawCaptureSnapshot.RawMediaActive"/>.
    /// </summary>
    /// <summary>
    /// Comms (Zoom talkback): one comms-* request. The core answers it without
    /// coreMutex (the engine runtime validates and queues the engine line), so a
    /// talk key never waits on a production sync. A refusal carries operator text.
    /// </summary>
    public async Task<ZoomCommsCommandResult> SendCommsAsync(string verb, IReadOnlyDictionary<string, object?> payload,
        CancellationToken cancellationToken = default)
    {
        if (!ZoomCommsProtocol.Verbs.Contains(verb))
            throw new ArgumentException($"Not a Comms verb: {verb}", nameof(verb));
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = verb,
                ["payload"] = new Dictionary<string, object?>(payload)
            },
            cancellationToken, timeoutMs: 5000).ConfigureAwait(false);
        using (response) return ZoomCommsProtocol.ParseReply(response);
    }

    /// <summary>
    /// The Zoom feed (#1538 phase 2, docs/reference/zoom-feed.md): <c>zoom-feed-join</c> with
    /// <c>{meetingUrl, passcode?, displayName, returnBusId, sdkJwt?, userZak?}</c>. The core validates and answers at once
    /// (status <c>joining</c>); the join runs on the feed's own worker and progress arrives in the snapshot.
    /// </summary>
    public Task<ZoomFeedCommandResult> ZoomFeedJoinAsync(IReadOnlyDictionary<string, object?> payload,
        CancellationToken cancellationToken = default) =>
        SendZoomFeedAsync(ZoomFeedProtocol.JoinVerb, payload, cancellationToken);

    /// <summary><c>zoom-feed-leave {}</c>: leaves meeting B, or cancels a join in progress. Idempotent.</summary>
    public Task<ZoomFeedCommandResult> ZoomFeedLeaveAsync(CancellationToken cancellationToken = default) =>
        SendZoomFeedAsync(ZoomFeedProtocol.LeaveVerb, new Dictionary<string, object?>(), cancellationToken);

    private async Task<ZoomFeedCommandResult> SendZoomFeedAsync(string verb, IReadOnlyDictionary<string, object?> payload,
        CancellationToken cancellationToken)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = verb,
                ["payload"] = new Dictionary<string, object?>(payload)
            },
            cancellationToken, timeoutMs: 5000).ConfigureAwait(false);
        using (response) return ZoomFeedProtocol.ParseReply(response);
    }

    public async Task<RawCaptureSnapshot> StopZoomCaptureAsync(CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "zoom-stop-capture"
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            var snapshot = CoreProtocolParser.TryParseCaptureSnapshot(response, "zoom-stop-capture");
            if (snapshot is not null)
            {
                lock (_gate)
                {
                    _zoomRawCapturePaused = snapshot.RawMediaActive != true;
                }

                return snapshot;
            }

            throw new InvalidOperationException(
                CoreProtocolParser.DescribeUnexpectedCaptureResponse(response, "zoom-stop-capture"));
        }
    }

    public async Task<ZoomMediaSpineNativeSnapshot> SyncZoomMediaSpineAsync(
        Dictionary<string, object?> spinePayload,
        double elapsedMs,
        CancellationToken cancellationToken = default)
    {
        var command = new Dictionary<string, object?>
        {
            ["id"] = NextId(),
            ["type"] = "zoom-media-spine-sync",
            ["spinePayload"] = spinePayload,
            ["elapsedMs"] = elapsedMs
        };
        if (spinePayload.TryGetValue(EngineHostSpineIntent.CommandKey, out var intent))
        {
            var nativePayload = new Dictionary<string, object?>(spinePayload);
            nativePayload.Remove(EngineHostSpineIntent.CommandKey);
            command["spinePayload"] = nativePayload;
            if (Hosted) command[EngineHostSpineIntent.CommandKey] = intent;
        }
        var response = await SendAsync(command, cancellationToken).ConfigureAwait(false);

        using (response)
        {
            var snapshot = CoreProtocolParser.TryParseZoomMediaSpineSnapshot(response);
            if (snapshot is not null)
            {
                return snapshot;
            }

            throw new InvalidOperationException(
                $"zoom-media-spine-sync failed: {CoreProtocolParser.TryParseErrorMessage(response)}");
        }
    }

    public async Task<RawCaptureSnapshot> GetZoomSnapshotAsync(CancellationToken cancellationToken = default)
    {
        Dictionary<string, object?>? waiting;
        lock (_gate) waiting = _waitingJoinPayload;
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "zoom-snapshot"
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            var snapshot = CoreProtocolParser.TryParseCaptureSnapshot(response, "zoom-snapshot");
            if (snapshot is not null)
            {
                if (waiting is not null && snapshot.MeetingState != ZoomMeetingAdmission.WaitingRoom)
                {
                    lock (_gate)
                    {
                        if (ReferenceEquals(waiting, _waitingJoinPayload))
                        {
                            if (snapshot.MeetingState == "in_meeting")
                            {
                                _zoomJoinRecoveryPayload = waiting;
                                _zoomRawCapturePaused = false;
                            }
                            _waitingJoinPayload = null;
                        }
                    }
                }
                return snapshot;
            }

            throw new InvalidOperationException(
                $"zoom snapshot failed: {CoreProtocolParser.TryParseErrorMessage(response)}");
        }
    }

    public async Task<NativeMediaCoreStateSnapshot> SyncMediaCoreAsync(
        IReadOnlyList<NativeMediaCoreCommand> commands,
        double elapsedMs,
        CancellationToken cancellationToken = default)
    {
        // UI submissions and the polling timer can arrive concurrently. Acquire
        // the slot atomically so both cannot pass a check-then-set boolean gate.
        var hostedUrgent = Hosted && commands.Count > 0 && commands.All(command => EngineHostWire.IsUrgentType(command.Type));
        if (!hostedUrgent && Interlocked.CompareExchange(ref _syncInFlight, 1, 0) != 0)
        {
            throw new MediaCoreSyncInFlightException();
        }

        try
        {
            var preparedCommands = await PrepareGradeDocumentsAsync(commands,cancellationToken).ConfigureAwait(false);
            var response = await SendAsync(
                new Dictionary<string, object?>
                {
                    ["id"] = NextId(),
                    ["type"] = "media-core-sync",
                    ["commands"] = preparedCommands,
                    ["elapsedMs"] = elapsedMs
                },
                cancellationToken).ConfigureAwait(false);

            using (response)
            {
                if (response.RootElement.TryGetProperty("ok", out var okElement) && !okElement.GetBoolean())
                {
                    throw new InvalidOperationException(
                        $"media-core sync failed: {CoreProtocolParser.TryParseErrorMessage(response)}");
                }

                // Real native responses use the wire mapper. Do not first
                // deserialize the same large diagnostic document as a typed
                // stub snapshot and discard it immediately afterward.
                if (!IsWireSnapshotResponse(response))
                {
                    var snapshot = CoreProtocolParser.TryParseSyncSnapshot(response);
                    if (snapshot is not null) return snapshot;
                }

                var wire = CoreProtocolParser.TryParseWireState(response);
                if (wire is not null)
                {
                    var syncFrameNumber = Interlocked.Increment(ref _syncFrameNumber);
                    // The wire path maps onto a neutral base snapshot, so the mapped record
                    // is a projection by construction. Tag it with the core's own JSON so an
                    // observer can still see every node the mapping drops (encoder evidence,
                    // real-time worker evidence, tiles, browser sources, ...). This is the live
                    // path on a real core — the typed branch above is the stub/test one.
                    return NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(
                        elapsedMs,
                        syncFrameNumber,
                        wire) with
                    {
                        RawJson = CoreProtocolParser.TryGetStateJson(response),
                        RawReceivedUtc = DateTimeOffset.UtcNow
                    };
                }

                throw new InvalidOperationException("media-core sync failed: Unexpected response type.");
            }
        }
        finally
        {
            if (!hostedUrgent) Interlocked.Exchange(ref _syncInFlight, 0);
        }
    }

    public async Task SetCaptureAudioSyncOffsetAsync(
        string deviceId,
        int offsetMs,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "set-capture-audio-sync-offset",
                ["payload"] = new Dictionary<string, object?>
                {
                    ["deviceId"] = deviceId,
                    ["offsetMs"] = offsetMs
                }
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            if (response.RootElement.TryGetProperty("ok", out var okElement) && okElement.GetBoolean())
            {
                return;
            }

            throw new InvalidOperationException(
                $"capture audio sync failed: {CoreProtocolParser.TryParseErrorMessage(response)}");
        }
    }

    /// <summary>Graphics operate P2 Task 12: the PNGs of ready row-thumbnail keys. The core answers from its thumbnail cache without
    /// coreMutex or a response-assembly slot; the snapshot carries only thumbnail metadata.</summary>
    public async Task<NativeGraphicsThumbnailFetchResult> FetchGraphicsThumbnailsAsync(IReadOnlyList<string> keys,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "graphics-template-thumbnail-fetch",
                ["keys"] = keys.ToArray()
            }, cancellationToken, timeoutMs: 5000).ConfigureAwait(false);
        using (response) return NativeGraphicsThumbnailFetchResult.Parse(response.RootElement);
    }

    /// <summary>Finish task F.0: up to 8 full graphics template catalog rows by key. The core answers from the template registry's
    /// published catalog without coreMutex or a response-assembly slot; the snapshot carries only a summary row and the revision.</summary>
    public async Task<NativeGraphicsTemplateCatalogFetchResult> FetchGraphicsTemplateCatalogAsync(IReadOnlyList<NativeGraphicsTemplateKey> keys,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "graphics-template-catalog-fetch",
                ["templates"] = keys.Select(key => new Dictionary<string, object?>
                    { ["templateId"] = key.TemplateId, ["templateVersion"] = key.TemplateVersion }).ToArray()
            }, cancellationToken, timeoutMs: 5000).ConfigureAwait(false);
        using (response) return NativeGraphicsTemplateCatalogFetchResult.Parse(response.RootElement, MediaCoreJson.Options);
    }

    public async Task<NativeZoomGuestAvSyncAck> SetZoomGuestAvSyncOffsetAsync(
        string participantId, int offsetMs, CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "set-zoom-guest-av-sync-offset",
                ["payload"] = new Dictionary<string, object?>
                {
                    ["participantId"] = participantId,
                    ["offsetMs"] = offsetMs
                }
            }, cancellationToken).ConfigureAwait(false);
        using (response)
        {
            if (response.RootElement.TryGetProperty("ok", out var ok) && ok.GetBoolean() &&
                response.RootElement.TryGetProperty("setting", out var setting) &&
                setting.TryGetProperty("offsetMs", out var applied) &&
                setting.TryGetProperty("revision", out var revision))
            {
                return new NativeZoomGuestAvSyncAck
                {
                    OffsetMs = applied.GetInt32(),
                    Revision = revision.GetInt64()
                };
            }
            throw new InvalidOperationException(
                $"Zoom guest sync failed: {CoreProtocolParser.TryParseErrorMessage(response)}");
        }
    }

    // Lists the capture devices the core itself enumerates (native UVC via
    // Media Foundation, DeckLink/AJA probes, stub devices). Returns [] when the
    // response is not a capture-devices payload.
    public async Task<IReadOnlyList<NativeCaptureDeviceStatus>> ListCaptureDevicesAsync(
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "list-capture-devices"
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            return CoreProtocolParser.TryParseCaptureDevices(response) ?? [];
        }
    }

    // Asks the core to open a capture device with its own native adapter (the
    // Media Foundation UVC path). The returned list reflects the core's device
    // states after the attempt; callers decide success by finding the device
    // connected (see NativeUvcCapturePolicy.FindConnectedDevice) and fall back
    // to the WinUI MediaCapture bridge otherwise.
    public async Task<IReadOnlyList<NativeCaptureDeviceStatus>> ConnectCaptureDeviceAsync(
        string deviceId,
        CancellationToken cancellationToken = default,
        string? outputSourceId = null)
    {
        var payload = new Dictionary<string, object?>
        {
            ["deviceId"] = deviceId
        };
        // For native UVC cameras the core enumerates a DIFFERENT stable id than the
        // shell (Media Foundation vs WinRT symbolic link). Tell the core which id to
        // key the emitted frames by so they match the shell's `capture:<id>` routing.
        if (!string.IsNullOrEmpty(outputSourceId))
        {
            payload["outputSourceId"] = outputSourceId;
        }

        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "connect-capture-device",
                ["payload"] = payload
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            return CoreProtocolParser.TryParseCaptureDevices(response) ?? [];
        }
    }

    // Lifecycle L2: stop the device session core-side (WGC/SRT teardown).
    public async Task<IReadOnlyList<NativeCaptureDeviceStatus>> DisconnectCaptureDeviceAsync(
        string deviceId,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "disconnect-capture-device",
                ["payload"] = new Dictionary<string, object?>
                {
                    ["deviceId"] = deviceId
                }
            },
            cancellationToken).ConfigureAwait(false);

        using (response)
        {
            return CoreProtocolParser.TryParseCaptureDevices(response) ?? [];
        }
    }

    // Browser sources (BR-1): the core spawns/supervises one corevideo-browser-host
    // process per source (CEF on Windows); frames enter the compositor keyed
    // "capture:browser:<n>". Failures come back as thrown errors — LOUD, never silent.
    public async Task AddBrowserSourceAsync(
        string url,
        int width,
        int height,
        int fps,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "browser-add",
                ["payload"] = new Dictionary<string, object?>
                {
                    ["url"] = url,
                    ["width"] = width,
                    ["height"] = height,
                    ["fps"] = fps
                }
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            ThrowIfNotOk(response, "browser-add");
        }
    }

    public async Task RemoveBrowserSourceAsync(string browserId, CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "browser-remove",
                ["payload"] = new Dictionary<string, object?> { ["browserId"] = browserId }
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            ThrowIfNotOk(response, "browser-remove");
        }
    }

    public async Task ReloadBrowserSourceAsync(string browserId, CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "browser-reload",
                ["payload"] = new Dictionary<string, object?> { ["browserId"] = browserId }
            },
            cancellationToken).ConfigureAwait(false);
        using (response)
        {
            ThrowIfNotOk(response, "browser-reload");
        }
    }

    private static void ThrowIfNotOk(JsonDocument response, string what)
    {
        if (response.RootElement.TryGetProperty("ok", out var ok) && ok.ValueKind == JsonValueKind.True)
        {
            return;
        }

        throw new InvalidOperationException(
            $"{what} failed: {CoreProtocolParser.TryParseErrorMessage(response)}");
    }

    // Announce a WinUI capture-card shared-memory buffer to the core so it ingests
    // the real BGRA frames as a "capture:<deviceId>" source. Best-effort.
    public async Task RegisterCaptureShmAsync(
        string deviceId,
        string shmName,
        int width,
        int height,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "register-capture-shm",
                ["payload"] = new Dictionary<string, object?>
                {
                    ["deviceId"] = deviceId,
                    ["shmName"] = shmName,
                    ["width"] = width,
                    ["height"] = height
                }
            },
            cancellationToken).ConfigureAwait(false);
        response.Dispose();
    }

    // The counterpart of RegisterCaptureShmAsync: tells the core to release its view of a
    // device's bridge buffer. Without it the core keeps re-emitting that buffer's last
    // frame as "capture:<deviceId>", which also overrides a live native frame for the
    // same id (#758). Best-effort.
    public async Task UnregisterCaptureShmAsync(
        string deviceId,
        CancellationToken cancellationToken = default)
    {
        var response = await SendAsync(
            new Dictionary<string, object?>
            {
                ["id"] = NextId(),
                ["type"] = "unregister-capture-shm",
                ["payload"] = new Dictionary<string, object?>
                {
                    ["deviceId"] = deviceId
                }
            },
            cancellationToken).ConfigureAwait(false);
        response.Dispose();
    }

    private static bool IsWireSnapshotResponse(JsonDocument response)
    {
        var root = response.RootElement;
        if (!root.TryGetProperty("snapshot", out var snapshotElement) &&
            !root.TryGetProperty("state", out snapshotElement))
        {
            return false;
        }

        return NativeMediaCoreStateMapper.IsNativeMediaCoreWireState(snapshotElement);
    }

    private void SpawnChild()
    {
        lock (_hostResourcesGate) _hostResources.Clear();
        _processAlive = false;
        // A profile identifies one native-core generation. Keeping the old value
        // makes HandshakeAsync return before the replacement process is ready and
        // lets recovery traffic race its bootstrap handshake.
        _profile = null;
        _handshakeFailure = null;

        string fileName;
        string arguments;
        var env = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var pair in MediaCorePaths.BuildMediaCoreChildEnvironment())
        {
            env[pair.Key] = pair.Value;
        }

        if (_options.Environment is not null)
        {
            foreach (var pair in _options.Environment)
            {
                env[pair.Key] = pair.Value;
            }
        }

        // Apply last so inherited/options environment cannot silently override the
        // saved app setting. Freeze before the child can start its render worker.
        _programBufferStartup.ApplyTo(env);

        if (_options.Command is not null)
        {
            fileName = _options.Command;
            arguments = _options.Args is { Count: > 0 }
                ? string.Join(' ', _options.Args.Select(arg => $"\"{arg}\""))
                : string.Empty;
        }
        else
        {
            var nativeExe = MediaCorePaths.ResolveNativeCoreExecutable();
            if (nativeExe is not null)
            {
                fileName = nativeExe;
                arguments = string.Empty;
            }
            else
            {
                throw new InvalidOperationException(
                    "No native media core binary found. Run npm run test:native-media-core or scripts/build-studio.ps1.");
            }
        }

        var startInfo = new ProcessStartInfo
        {
            FileName = fileName,
            Arguments = arguments,
            WorkingDirectory = _options.WorkingDirectory ?? MediaCorePaths.ResolveMediaCoreWorkingDirectory(),
            UseShellExecute = false,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardInputEncoding = ChildProcessEncoding,
            StandardOutputEncoding = ChildProcessEncoding,
            StandardErrorEncoding = ChildProcessEncoding,
            CreateNoWindow = true
        };

        foreach (var pair in env)
        {
            startInfo.Environment[pair.Key] = pair.Value;
        }

        _process = new Process { StartInfo = startInfo, EnableRaisingEvents = true };
        _process.Exited += OnChildExited;
        if (!_process.Start())
        {
            throw new InvalidOperationException("Failed to start media core process.");
        }
        _processAlive = true;
        _lastExitCode = null;

        var process = _process;
        var generation = _coreGeneration.Next();
        _stdin = process.StandardInput;

        // Bounded, drop-oldest queue so a slow/busy UI handler never throttles the
        // stdout reader (and thus command-response latency).
        var frameDispatch = Channel.CreateBounded<Action>(new BoundedChannelOptions(8)
        {
            FullMode = BoundedChannelFullMode.DropOldest,
            SingleReader = true,
            SingleWriter = true
        });
        _frameDispatch = frameDispatch;
        _ = Task.Run(async () =>
        {
            await foreach (var action in frameDispatch.Reader.ReadAllAsync().ConfigureAwait(false))
            {
                try { action(); } catch { /* a frame handler must never kill the pump */ }
            }
        });

        // #1381: event-based stdout. StandardOutput's StreamReader is not
        // thread-safe; ReadLineAsync AVs in coreclr when the process is torn down.
        process.OutputDataReceived += (sender, e) => OnStdoutLineReceived(process, generation, e.Data);
        process.BeginOutputReadLine();
        _process.ErrorDataReceived += (_, e) =>
        {
            if (!string.IsNullOrWhiteSpace(e.Data))
            {
                Debug.WriteLine($"[media-core] {e.Data}");
                WriteCoreLog(e.Data);
            }
        };
        _process.BeginErrorReadLine();
        WriteCoreLog($"[bridge] media core process started (pid {_process.Id})");
    }

    private void DispatchFrame(Process process, Action action)
    {
        // Non-blocking: if the consumer is behind, the bounded channel drops the
        // oldest frame rather than stalling the stdout reader.
        _frameDispatch?.Writer.TryWrite(() =>
        {
            lock (_gate)
            {
                if (!ReferenceEquals(_process, process)) return;
            }
            action();
        });
    }

    private static void WriteCoreLog(string line) => DiagnosticLog.Write("media-core.log", line);

    // Synchronous OutputDataReceived handler. A null line is EOF.
    // Generation and the T1.8 drain-only check stay under _gate; a replaced
    // core's lines are dropped here instead of on the async stream reader.
    private void OnStdoutLineReceived(Process process, int generation, string? line)
    {
        var lineReceivedTicks = Stopwatch.GetTimestamp();  // #1705
        if (line is null)
        {
            return;
        }

        var receivedWallMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
        var receivedStamp = Stopwatch.GetTimestamp();
        lock (_gate)
        {
            if (!ReferenceEquals(_process, process))
            {
                // T1.8: an app-exit stop keeps reading a retiring core's stdout (and drops
                // the lines) so the core's writer can flush and the process exit cleanly.
                if (ReferenceEquals(_drainOnlyProcess, process)) return;
                return;
            }
        }

        if (line.Trim().Length == 0)
        {
            return;
        }

        // Fast meters first: ~26 lines a second that every parser below (and the hosted resource cache, which never
        // keeps them) would otherwise re-parse.
        if (CoreProtocolParser.TryParseAudioMetersEvent(line) is { } meters)
        {
            try { AudioMetersReceived?.Invoke(meters); } catch { }
            return;
        }

        if (_options.PublishHostResources) CacheHostedResource(line);

        var tallyFact = CoreProtocolParser.TryParseProgramTallyFact(line);
        if (tallyFact is not null)
        {
            try { ProgramTallyFactReceived?.Invoke(tallyFact); } catch { }
            return;
        }

        var rosterFact = CoreProtocolParser.TryParseZoomRosterFact(line);
        if (rosterFact is not null)
        {
            try { ZoomRosterFactReceived?.Invoke(rosterFact); } catch { }
            return;
        }

        if (ZoomCommsProtocol.TryParseStateLine(line, out var commsUpdate))
        {
            try { ZoomCommsStateReceived?.Invoke(commsUpdate); } catch { }
            return;
        }

        var sourceFormat = CoreProtocolParser.TryParseZoomSourceFormatFact(line);
        if (sourceFormat is not null)
        {
            try { ZoomSourceFormatReceived?.Invoke(sourceFormat); } catch { }
            return;
        }

        var frameEvent = CoreProtocolParser.TryParseEvent(line);
        if (frameEvent is not null)
        {
            var frame = frameEvent.Frame;
            // Sample thumbnail transport separately from parsing and the
            // supervisor's background dispatch queue. This handler is not the
            // XAML dispatcher, and these timings do not measure GPU presentation
            // or end-to-end Zoom latency. Local durations use a monotonic clock.
            if ((++_zoomFrameCounter % 30) == 0)
            {
                try
                {
                    using var doc = System.Text.Json.JsonDocument.Parse(line);
                    if (doc.RootElement.TryGetProperty("frame", out var fe) &&
                        fe.TryGetProperty("emitWallMs", out var ew))
                    {
                        var emit = ew.GetDouble();
                        var recvAge = receivedWallMs - emit;
                        var parseMs = Stopwatch.GetElapsedTime(receivedStamp).TotalMilliseconds;
                        // Retain receive evidence even if drop-oldest dispatch
                        // discards this sample or a subscriber later throws.
                        var sample = _zoomFrameCounter;
                        PerfLog($"zoom transport sample={sample} corePid={process.Id} emit->recv={recvAge:F0}ms parse={parseMs:F1}ms chars={line.Length}");
                        var queuedStamp = Stopwatch.GetTimestamp();
                        DispatchFrame(process, () =>
                        {
                            var queueMs = Stopwatch.GetElapsedTime(queuedStamp).TotalMilliseconds;
                            var handlerStamp = Stopwatch.GetTimestamp();
                            try { ZoomVideoFrameReceived?.Invoke(frame); }
                            finally
                            {
                                var handlerMs = Stopwatch.GetElapsedTime(handlerStamp).TotalMilliseconds;
                                PerfLog($"zoom transport sample={sample} corePid={process.Id} dispatchQueue={queueMs:F1}ms subscriber={handlerMs:F1}ms");
                            }
                        });
                        return;
                    }
                }
                catch { }
            }
            DispatchFrame(process, () => ZoomVideoFrameReceived?.Invoke(frame));
            return;
        }

        var previewEvent = CoreProtocolParser.TryParseProgramFramePreviewEvent(line);
        if (previewEvent is not null)
        {
            var preview = previewEvent.Preview;
            DispatchFrame(process, () => ProgramFramePreviewReceived?.Invoke(preview));
            return;
        }

        var sharedTextureEvent = CoreProtocolParser.TryParseProgramSharedTextureEvent(line);
        if (sharedTextureEvent is not null)
        {
            // The shared-texture handle drives the GPU program display. It is
            // low-rate and the handler is light (update handle + notify), so
            // invoke it directly rather than through the bounded drop-oldest
            // frame queue, where it could be discarded behind high-rate frames
            // and the program would never present the GPU surface.
            var texture = sharedTextureEvent.Texture;
            try { ProgramSharedTextureReceived?.Invoke(texture); } catch { }
            return;
        }

        var previewTextureEvent = CoreProtocolParser.TryParsePreviewSharedTextureEvent(line);
        if (previewTextureEvent is not null)
        {
            // The core-composited PREVIEW shared-texture handle — low-rate (emitted
            // on structural change only) and the handler is light (update handle +
            // notify), so invoke directly like the program texture.
            var previewTexture = previewTextureEvent.Texture;
            try { PreviewSharedTextureReceived?.Invoke(previewTexture); } catch { }
            return;
        }

        var gradePreview = GradePreviewProtocol.Parse(line);
        if (gradePreview is not null)
        {
            try { GradePreviewReceived?.Invoke(gradePreview); } catch { }
            return;
        }
        var participantTextureEvent = CoreProtocolParser.TryParseParticipantSharedTextureEvent(line);
        if (participantTextureEvent is not null)
        {
            // Per-participant GPU texture handle for the multiview tiles — same
            // low-rate, light handler as the program texture; invoke directly.
            var participantTexture = participantTextureEvent.Texture;
            try { ParticipantSharedTextureReceived?.Invoke(participantTexture); } catch { }
            return;
        }

        var keyPreviewEvent = CoreProtocolParser.TryParseGraphicsKeyPreviewSharedTextureEvent(line);
        if (keyPreviewEvent is not null)
        {
            // The leased key preview texture: low-rate (structural change only) and the handler is light, so invoke directly. Stamped
            // with this reader's core generation and dropped if this core was replaced while the line was parsed: a late fact from a
            // dead core must never overwrite the new core's picture.
            lock (_gate) { if (!ReferenceEquals(_process, process)) return; }
            var keyPreview = new GraphicsKeyPreviewSharedTexture
            {
                Texture = keyPreviewEvent.KeyPreview.Texture, Epoch = keyPreviewEvent.KeyPreview.Epoch, CoreGeneration = generation
            };
            try { GraphicsKeyPreviewSharedTextureReceived?.Invoke(keyPreview); } catch { }
            return;
        }

        var multiviewTextureEvent = CoreProtocolParser.TryParseMultiviewSharedTextureEvent(line);
        if (multiviewTextureEvent is not null)
        {
            // The single core-composited multiview shared-texture handle — low-rate
            // (emitted on structural change only) and the handler is light (update
            // handle + tile rects + notify), so invoke directly like the program texture.
            var multiviewTexture = multiviewTextureEvent.Multiview;
            try { MultiviewSharedTextureReceived?.Invoke(multiviewTexture); } catch { }
            return;
        }

        JsonDocument? document = null;
        try
        {
            document = JsonDocument.Parse(line);
        }
        catch (JsonException)
        {
            return;
        }
        var replyParsedTicks = Stopwatch.GetTimestamp();  // #1705

        if (!document.RootElement.TryGetProperty("id", out var idElement))
        {
            document.Dispose();
            return;
        }

        var id = idElement.ValueKind switch
        {
            JsonValueKind.String => idElement.GetString(),
            JsonValueKind.Number => idElement.GetRawText(),
            _ => null
        };
        if (id is null)
        {
            document.Dispose();
            return;
        }

        TaskCompletionSource<JsonDocument>? waiter = null;
        lock (_gate)
        {
            if (!ReferenceEquals(_process, process))
            {
                document.Dispose();
                return;
            }

            if (_pending.Remove(id, out waiter))
            {
                ShellLatencyTrace.MarkReply(id, "replyLine", lineReceivedTicks);   // #1705
                ShellLatencyTrace.MarkReply(id, "replyParsed", replyParsedTicks);
                waiter.TrySetResult(document);
                ShellLatencyTrace.MarkReply(id, "replyResolved", Stopwatch.GetTimestamp());
                return;
            }
        }

        bool accepted;
        try { accepted = TryAcceptBootstrapHandshake(document, process); }
        catch (InvalidOperationException ex)
        {
            RejectHandshake(process, ex);
            document.Dispose();
            return;
        }
        if (accepted)
        {
            document.Dispose();
            return;
        }

        document.Dispose();
    }

    private void RejectHandshake(Process process, InvalidOperationException error)
    {
        StreamWriter? rejectedStdin;
        lock (_gate)
        {
            // A completed response from an older child cannot reject its replacement.
            if (!ReferenceEquals(_process, process)) return;
            _handshakeFailure = error.Message;
            _profile = null;
            _stopped = true;
            _recovering = false;
            StopFrameDrain();
            RejectAll(error);
            rejectedStdin = _stdin;
            _stdin = null;
            _process = null;
            _processAlive = false;
        }
        // Exit handlers acquire _gate. Dispose outside it, and never auto-restart
        // a child rejected for protocol incompatibility.
        process.Exited -= OnChildExited;
        DisposeChild(process, rejectedStdin);
        RaiseHealth();
        StatusChanged?.Invoke(error.Message);
    }

    private void OnChildExited(object? sender, EventArgs e)
    {
        int? exitCode = null;
        try { if (sender is Process exited) exitCode = exited.ExitCode; } catch { }
        MediaCoreHealth health;
        bool exhausted;
        lock (_gate)
        {
            if (!ReferenceEquals(_process, sender)) return;
            _processAlive = false;
            _lastExitCode = exitCode;
            RejectAll(new InvalidOperationException("Media core exited."));
            if (_stopped) return;

            _restarts++;
            _recovering = true;
            RecordCrashEvent(exitCode, _restarts);
            health = Health;
            exhausted = _restarts > _options.MaxRestarts;
            if (exhausted) _process = null;
            _crashRecoveryOwed = !exhausted;
        }

        // Bridge health subscribers stop their periodic sync under the bridge
        // gate. That same gate protects generation validation + supervisor
        // submission, so invoking them under _gate reverses the lock order.
        HealthChanged?.Invoke(health);
        lock (_gate)
        {
            if (_stopped || _restarts != health.RestartCount) return;
            if (!exhausted && !ReferenceEquals(_process, sender) && !_crashRecoveryOwed) return;
        }
        StatusChanged?.Invoke($"Media core recovering (restart {health.RestartCount})");
        if (exhausted)
        {
            StatusChanged?.Invoke("Media core failed after repeated restarts.");
            return;
        }

        lock (_gate)
        {
            // A subscriber or operator can Stop/replace the child while events
            // are delivered. Never restart the retired generation afterward.
            if (_stopped || !_crashRecoveryOwed) return;
            _crashRecoveryOwed = false;
            if (ReferenceEquals(_process, sender))
            {
                SpawnChild();
            }
            else if (_process is null || !_processAlive)
            {
                return;
            }
            // Otherwise a StartAsync landed while the events above were delivered (HealthChanged
            // runs with the lock released, and StartAsync spawns when it finds no live process).
            // That child is the replacement, but only this path rejoins Zoom: returning here left
            // the core running with the meeting gone (2 of 6 live core-restart drills,
            // 2026-10-01). A deliberate Stop clears _crashRecoveryOwed, so an operator's
            // stop-then-start is still not "recovered" behind their back.
        }
        _ = RecoverChildAsync();
    }

    private async Task RecoverChildAsync()
    {
        try
        {
            await EnsureHandshakeProfileAsync(CancellationToken.None).ConfigureAwait(false);

            Dictionary<string, object?>? joinPayload;
            long recoveryJoinAttempt;
            bool rawCapturePaused;
            lock (_gate)
            {
                recoveryJoinAttempt = _zoomJoinAttempt;
                joinPayload = _zoomJoinRecoveryPayload is null
                    ? null
                    : new Dictionary<string, object?>(_zoomJoinRecoveryPayload, StringComparer.Ordinal);
                rawCapturePaused = _zoomRawCapturePaused;
            }

            if (joinPayload is null)
            {
                StatusChanged?.Invoke("Media core recovered");
                RecoveryCompleted?.Invoke(MediaCoreRecoveryOutcome.CoreOnly);
                return;
            }

            var maxAttempts = Math.Max(1, _options.ZoomRecoveryMaxAttempts);
            RawCaptureSnapshot? snapshot = null;
            for (var attempt = 1; attempt <= maxAttempts; attempt++)
            {
                if (attempt > 1)
                {
                    var delayMs = Math.Max(0, _options.ZoomRecoveryRetryDelayMs);
                    StatusChanged?.Invoke($"Media core recovered — Zoom rejoin retry {attempt}/{maxAttempts}…");
                    WriteCoreLog($"[bridge] Zoom recovery retry {attempt}/{maxAttempts} after {delayMs}ms SDK teardown cooldown");
                    await Task.Delay(delayMs, CancellationToken.None).ConfigureAwait(false);
                }
                else
                {
                    StatusChanged?.Invoke("Media core recovered — rejoining Zoom…");
                }

                var response = await SendAsync(
                    new Dictionary<string, object?>
                    {
                        ["id"] = NextId(),
                        ["type"] = "zoom-join",
                        ["payload"] = joinPayload
                    },
                    CancellationToken.None,
                    _options.ZoomJoinRequestTimeoutMs).ConfigureAwait(false);

                using (response)
                {
                    snapshot = CoreProtocolParser.TryParseCaptureSnapshot(response, "zoom-join")
                        ?? throw new InvalidOperationException(
                            CoreProtocolParser.DescribeUnexpectedCaptureResponse(response, "zoom-join"));
                }

                if (snapshot.MeetingState == ZoomMeetingAdmission.WaitingRoom)
                {
                    // An accepted lobby join is already running. Retrying would
                    // discard the helper the host is about to admit.
                    ZoomRosterFactReceived?.Invoke(snapshot);
                    StatusChanged?.Invoke(ZoomMeetingAdmission.WaitingForAdmission);
                    bool Superseded()
                    {
                        lock (_gate) return recoveryJoinAttempt != _zoomJoinAttempt;
                    }
                    snapshot = await ZoomMeetingAdmission.ObserveAsync(snapshot, GetZoomSnapshotAsync,
                        CancellationToken.None, superseded: Superseded).ConfigureAwait(false);
                    if (snapshot is null) return;
                    break;
                }

                if (ZoomMediaSpineSnapshotMerger.NormalizeMeetingState(snapshot.MeetingState) == "in_meeting")
                {
                    break;
                }

                WriteCoreLog($"[bridge] Zoom recovery attempt {attempt}/{maxAttempts} returned meeting state '{snapshot.MeetingState}'");
            }

            if (snapshot is null || ZoomMediaSpineSnapshotMerger.NormalizeMeetingState(snapshot.MeetingState) != "in_meeting")
            {
                throw new InvalidOperationException($"Zoom recovery returned meeting state '{snapshot?.MeetingState ?? "unknown"}' after {maxAttempts} attempts.");
            }

            if (rawCapturePaused)
            {
                var stopResponse = await SendAsync(
                    new Dictionary<string, object?>
                    {
                        ["id"] = NextId(),
                        ["type"] = "zoom-stop-capture"
                    },
                    CancellationToken.None).ConfigureAwait(false);
                using (stopResponse)
                {
                    snapshot = CoreProtocolParser.TryParseCaptureSnapshot(stopResponse, "zoom-stop-capture")
                        ?? snapshot;
                }
            }

            ZoomRecovered?.Invoke(snapshot);
            StatusChanged?.Invoke(rawCapturePaused
                ? "Media core and Zoom recovered — capture remains paused"
                : "Media core and Zoom recovered");
            RecoveryCompleted?.Invoke(MediaCoreRecoveryOutcome.ZoomRejoined);
        }
        catch (Exception ex)
        {
            DiagnosticLog.WriteException("media-core.log", "[bridge] recovery failed", ex);
            StatusChanged?.Invoke($"Media core recovered, but Zoom rejoin failed: {ex.Message}");
            RecoveryCompleted?.Invoke(MediaCoreRecoveryOutcome.ZoomRejoinFailed);
        }
    }

    private async Task<NativeMediaCoreProfile?> EnsureHandshakeProfileAsync(CancellationToken cancellationToken)
    {
        var deadline = DateTime.UtcNow.AddMilliseconds(_options.HandshakeRequestTimeoutMs);
        while (DateTime.UtcNow < deadline)
        {
            cancellationToken.ThrowIfCancellationRequested();

            bool handshakeNow;
            lock (_gate)
            {
                if (_profile is not null)
                {
                    return _profile;
                }

                if (_handshakeFailure is not null) throw new InvalidOperationException(_handshakeFailure);

                if (_process is null || !_processAlive)
                {
                    throw new InvalidOperationException(DescribeChildStartupFailure());
                }

                // Contract P2: a trial core must receive the explicit handshake that carries the watermark, so its
                // bootstrap line is not adopted (TryAcceptBootstrapHandshake) and the handshake goes out at once.
                handshakeNow = OutputWatermarkWanted;
            }

            if (handshakeNow) return await HandshakeAsync(trialLaunchHandshake: true, cancellationToken).ConfigureAwait(false);
            await Task.Delay(25, cancellationToken).ConfigureAwait(false);
        }

        return await HandshakeAsync(cancellationToken).ConfigureAwait(false);
    }

    private string DescribeChildStartupFailure()
    {
        var exitCode = _lastExitCode?.ToString() ?? "unavailable";
        return $"Media core exited before handshake completed (exit {exitCode}).";
    }

    private bool TryAcceptBootstrapHandshake(JsonDocument document, Process process)
    {
        if (!MediaCoreHandshakeRules.IsUnsolicitedBootstrapHandshake(document.RootElement))
        {
            return false;
        }

        var profile = CoreProtocolParser.TryParseHandshakeProfile(document);
        if (profile is null)
        {
            return false;
        }

        lock (_gate)
        {
            if (!ReferenceEquals(_process, process) || _handshakeFailure is not null) return false;
            // A trial core is handshaken explicitly (EnsureHandshakeProfileAsync): adopting its bootstrap profile
            // would complete startup without ever asking it for the watermark.
            if (OutputWatermarkWanted) return false;
            _profile = profile;
            _recovering = false;
        }

        ProfileChanged?.Invoke(profile);
        return true;
    }

    private async Task<JsonDocument> SendAsync(
        Dictionary<string, object?> payload,
        CancellationToken cancellationToken,
        int? timeoutMs = null,
        Process? expectedProcess = null)
    {
        if (_hostClient is not null)
            return await _hostClient.SendAsync(payload, cancellationToken).ConfigureAwait(false);
        if (!payload.TryGetValue("id", out var idValue) || idValue is not string id)
        {
            throw new InvalidOperationException("Request id missing.");
        }

        var tcs = new TaskCompletionSource<JsonDocument>(TaskCreationOptions.RunContinuationsAsynchronously);
        var requestType = payload.TryGetValue("type", out var typeValue) ? typeValue as string : null;
        var latencyTrace = ShellLatencyTrace.Current;  // #1705: a traced press's core request
        latencyTrace?.MarkSend(id);
        // A child may only advertise its profile in response to an explicit
        // handshake. Keep ordinary commands gated while allowing that exchange.
        var isHandshake = requestType == "handshake";
        Process requestProcess;
        StreamWriter requestStdin;
        lock (_gate)
        {
            if (_handshakeFailure is not null) throw new InvalidOperationException(_handshakeFailure);
            if (_stdin is null || _process is null || !_processAlive)
            {
                throw new InvalidOperationException("Media core is not running.");
            }
            if (_profile is null && !isHandshake) throw new InvalidOperationException("Media core handshake has not completed.");

            if (expectedProcess is not null && !ReferenceEquals(_process, expectedProcess))
                throw new InvalidOperationException("Media core changed before handshake request was sent.");
            requestProcess = _process;
            requestStdin = _stdin;
            _pending[id] = tcs;
        }

        using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        timeoutCts.CancelAfter(timeoutMs ?? _options.RequestTimeoutMs);
        await using var registration = timeoutCts.Token.Register(() =>
        {
            lock (_gate)
            {
                _pending.Remove(id);
            }

            if (cancellationToken.IsCancellationRequested)
            {
                tcs.TrySetCanceled(cancellationToken);
                return;
            }
            WriteCoreLog($"[bridge] TIMEOUT id={id} type={requestType} after {timeoutMs ?? _options.RequestTimeoutMs}ms");
            tcs.TrySetException(new TimeoutException($"media core request {id} ({requestType}) timed out."));
        });

        var json = JsonSerializer.Serialize(payload, MediaCoreJson.Options);
        // The timeout must cover gate-acquire + write + flush, not just the response
        // wait. If the core stalls reading stdin (e.g. during a long blocking join),
        // the OS pipe buffer fills and the write would otherwise block forever.
        await _stdinGate.WaitAsync(timeoutCts.Token).ConfigureAwait(false);
        latencyTrace?.Mark("gate:" + id);
        try
        {
            try
            {
                lock (_gate)
                {
                    if (_handshakeFailure is not null) throw new InvalidOperationException(_handshakeFailure);
                    if (_profile is null && !isHandshake) throw new InvalidOperationException("Media core handshake has not completed.");
                    if (!ReferenceEquals(_process, requestProcess) || !ReferenceEquals(_stdin, requestStdin))
                        throw new InvalidOperationException("Media core restarted before the queued command was written; reconcile state before retrying.");
                }

                if (requestType == "zoom-join")
                {
                    WriteCoreLog($"[bridge] -> id={id} type=zoom-join bytes={json.Length}");
                }

                // Retain the original writer even after leaving _gate. A restart
                // during an awaited write can fail this pipe, never retarget the
                // old edge-triggered command to a replacement process.
                await requestStdin.WriteLineAsync(json.AsMemory(), timeoutCts.Token).ConfigureAwait(false);
                await requestStdin.FlushAsync(timeoutCts.Token).ConfigureAwait(false);
                latencyTrace?.Mark("written:" + id);

                if (requestType == "zoom-join")
                {
                    WriteCoreLog($"[bridge] sent id={id} type=zoom-join (awaiting core response)");
                }
            }
            catch (Exception ex) when (ex is InvalidOperationException or IOException or ObjectDisposedException or OperationCanceledException)
            {
                lock (_gate)
                {
                    _pending.Remove(id);
                }

                if (requestType == "zoom-join")
                {
                    DiagnosticLog.WriteException("media-core.log", "[bridge] write FAILED type=zoom-join", ex, id);
                }

                tcs.TrySetException(ex);
                throw;
            }
        }
        finally
        {
            _stdinGate.Release();
        }

        return await tcs.Task.ConfigureAwait(false);
    }

    private void StartFrameDrain()
    {
        StopFrameDrain();
        var interval = Math.Max(1, _options.FrameDrainIntervalMs);
        var generation = _frameDrainWork.Reset();
        _frameDrainTimer = new Timer(
            _ => _ = _frameDrainWork.RunAsync(generation, async () =>
            {
                if (!Running)
                {
                    return;
                }

                try { await PingAsync().ConfigureAwait(false); } catch { /* Heartbeat is best effort. */ }
            }),
            null,
            interval,
            interval);
    }

    private void StopFrameDrain()
    {
        _frameDrainWork.Reset();
        _frameDrainTimer?.Dispose();
        _frameDrainTimer = null;
    }

    /// <summary>After a clean app-exit, how long to wait for the core's stderr to reach EOF so its
    /// last lines (finalize / teardown warnings) reach media-core.log before the reader is closed.</summary>
    public const int StderrDrainMilliseconds = 250;

    /// <summary>
    /// #782: a Process that never started (Process.Start threw for a missing executable after the
    /// supervisor had already stored it) or was already disposed has no process to wait for or kill.
    /// <c>HasExited</c> throws InvalidOperationException for both, which used to escape Stop and
    /// DisposeAsync. Treat "no associated process" as "nothing running".
    /// </summary>
    private static bool IsStillRunning(Process process)
    {
        try { return !process.HasExited; }
        catch (InvalidOperationException) { return false; }
        // Process.HasExited can also raise Win32Exception when the OS refuses the handle query
        // (access denied on a process we no longer own). Same meaning here: nothing to wait for
        // or kill, and Stop/Dispose must not throw for it.
        catch (System.ComponentModel.Win32Exception) { return false; }
    }

    private static MediaCoreExitOutcome DisposeChild(
        Process? process,
        StreamWriter? stdin,
        TimeSpan exitGrace = default,
        Func<Process, bool>? killedByConcurrentStop = null)
    {
        // App exit only: remember the core's descendants BEFORE it starts tearing down, so any that
        // survive its clean exit (a child with no kill-on-close job and no stopping destructor) can
        // still be swept. After a clean exit the tree kill cannot reach them — their parent is gone.
        var descendants = exitGrace > TimeSpan.Zero && process is not null
            ? ProcessTreeSnapshot.TryCaptureDescendants(process)
            : [];

        // Closing stdin is the core's quit signal (JsonRpcServer's reader hits EOF).
        try
        {
            stdin?.Close();
        }
        catch
        {
            // Best effort.
        }

        var outcome = process is null ? MediaCoreExitOutcome.NotRunning : MediaCoreExitOutcome.ExitedOnItsOwn;
        if (process is not null && IsStillRunning(process))
        {
            var exitedInGrace = false;
            if (exitGrace > TimeSpan.Zero)
            {
                try
                {
                    exitedInGrace = process.WaitForExit(exitGrace);
                }
                catch
                {
                    // Best effort: fall through to the kill.
                }
            }

            if (exitedInGrace && killedByConcurrentStop?.Invoke(process) == true)
            {
                // It "exited" inside the grace because a concurrent Stop() killed it: say so, and
                // skip the clean-exit stderr drain and descendant sweep (the tree kill did that).
                outcome = MediaCoreExitOutcome.Killed;
            }
            else if (!exitedInGrace)
            {
                outcome = MediaCoreExitOutcome.Killed;
                try
                {
                    process.Kill(entireProcessTree: true);
                }
                catch
                {
                    // Best effort.
                }

                try
                {
                    process.WaitForExit(KillWaitMilliseconds);
                }
                catch
                {
                    // Best effort.
                }
            }
        }

        if (outcome == MediaCoreExitOutcome.ExitedOnItsOwn && exitGrace > TimeSpan.Zero && process is not null)
        {
            // The core's last words: WaitForExit(TimeSpan) does not wait for the async stderr reader,
            // and Dispose below would close it. Bounded, inside the shutdown budget.
            try
            {
                using var drain = new CancellationTokenSource(StderrDrainMilliseconds);
                process.WaitForExitAsync(drain.Token).GetAwaiter().GetResult();
            }
            catch
            {
                // Best effort.
            }

            foreach (var survivor in ProcessTreeSnapshot.KillSurvivors(descendants))
            {
                WriteCoreLog($"[bridge] app exit: killed {survivor}, which outlived the media core's clean exit");
            }
        }

        process?.Dispose();
        return outcome;
    }

    private void RejectAll(Exception error)
    {
        foreach (var pending in _pending.Values)
        {
            pending.TrySetException(error);
        }

        _pending.Clear();
    }

    private string NextId() => $"core-{Interlocked.Increment(ref _nextId)}";

    /// <summary>
    /// Records a child exit into the bounded crash buffer. Caller must hold <see cref="_gate"/>.
    /// </summary>
    private void RecordCrashEvent(int? exitCode, int restartCount)
    {
        _crashEvents.AddLast(new MediaCoreCrashEvent
        {
            At = DateTime.UtcNow.ToString("o", System.Globalization.CultureInfo.InvariantCulture),
            ExitCode = exitCode,
            RestartCount = restartCount
        });

        while (_crashEvents.Count > MaxCrashEvents)
        {
            _crashEvents.RemoveFirst();
        }
    }

    private void RaiseHealth() => HealthChanged?.Invoke(Health);

    public ValueTask DisposeAsync()
    {
        if (_hostClient is not null) return _hostClient.DisposeAsync();
        Stop();
        return ValueTask.CompletedTask;
    }
}
