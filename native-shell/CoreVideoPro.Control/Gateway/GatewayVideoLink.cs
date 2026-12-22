using System.Text.Json;

namespace CoreVideoPro.Control.Gateway;

/// <summary>The remote-video half of one <see cref="GatewayClient"/>: turns gateway
/// <c>{type:"video"}</c> frames into <c>set-remote-video-output</c> on the core and reports
/// <c>{type:"video-status"}</c> back.
///
/// <list type="bullet">
/// <item><b>Desired state, one worker.</b> Every frame (and every link end) sets the desired state
/// with a new generation. One worker drives the core toward the newest generation, one call at a
/// time. A result is acted on only if its generation is still the newest, so a stale failure never
/// overwrites a newer success.</item>
/// <item><b>Never left publishing.</b> A refused enable leaves the core's previous session running
/// (the core keeps the old request when it refuses a new one), so a refusal is followed by an
/// explicit disable. A failed disable is retried once; the core is then treated as possibly on, so
/// the next link end or dispose tries again.</item>
/// <item><b>Ownership.</b> Every core call names this link as its owner. Once the link is closed the
/// output refuses its calls (<see cref="IRemoteVideoOutput.Release"/>), so a worker that outlives
/// its client can never touch the next client's video.</item>
/// <item><b>Bounded retry.</b> While the gateway still wants video, a start that failed for a reason
/// that can clear is retried after <see cref="RetryDelay"/> (2 s, 5 s, 10 s, then every 30 s; reset by
/// <c>live</c>), as a new generation of the gateway's own request. Who decides "can clear": the core,
/// for a parked failure (<see cref="RemoteVideoStatus.Retryable"/>: the multiview not yet rendering, the
/// encoder busy or slow); the output, for a refusal (<c>core-unavailable</c>: the media engine is not
/// running); and a core that restarted under an accepted request (<c>core-restarted</c>). The WHIP
/// network failures are the core's own (it reconnects them). A failure is trusted only once the core's
/// status describes this link's request (<see cref="RemoteVideoStatus.Revision"/> and
/// <see cref="RemoteVideoStatus.CoreEpoch"/>), never an older one. While retrying, the status stays
/// <c>failed</c> with the reason and the next retry. Any gateway frame, link end or close cancels it.</item>
/// <item><b>Ordered status.</b> The status is computed, numbered and serialized under one lock; the
/// client keeps only the highest-numbered frame, so statuses never go out of order.</item>
/// </list>
/// The publish token lives only on the request objects (memory only; kept while the gateway wants video, for a retry).</summary>
internal sealed class GatewayVideoLink
{
    private static readonly HashSet<string> HealthyStates = new(StringComparer.Ordinal) { "starting", "connecting", "live", "reconnecting" };

    /// <summary>A healthy core status older than this is not trusted to skip an identical enable.</summary>
    public static readonly TimeSpan FreshStatus = TimeSpan.FromSeconds(5);

    private readonly IRemoteVideoOutput _output;
    private readonly Uri _gatewayBase;
    private readonly Action<string> _log;
    private readonly Action<byte[], long> _sendFrame;
    private readonly Func<DateTimeOffset> _now;
    private readonly object _lock = new();
    private readonly CancellationTokenSource _cts = new();

    private RemoteVideoRequest _desired = RemoteVideoRequest.Disable;
    private long _gen;
    private long _attemptedGen;
    private int _retries;
    private bool _coreMaybeOn;
    private string? _onFingerprint;
    private RemoteVideoStatus? _local;
    private RemoteVideoStatus _shown;
    private long _statusSeq;
    private bool _workerRunning;
    private Task _worker = Task.CompletedTask;
    private bool _closed;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    // The gateway's current enable, kept (token included, memory only) so a failed start can be retried; null when the
    // gateway does not want video (disable, a refused frame, link end).
    private RemoteVideoRequest? _wanted;
    private int _retryAttempt;            // retries since the gateway's last frame; reset on live
    private long _retryArmedGen = -1;     // the generation a pending retry belongs to
    private RetryKind _retryKind;
    private int _retryWaitSeconds;
    private CancellationTokenSource? _retryCts;
    private bool _retrying;               // a failure streak is being retried (logged once, success logged once)
    // The accepted enable the core is running for this link: its revision (null from a core without revisions: parked failures are
    // then never retried) and the core instance it went to.
    private long? _appliedRevision;
    private long _appliedEpoch = -1;

    private readonly HashSet<string> _unexpected = new(StringComparer.Ordinal);
    private string? _lastRefusalLogged;  // "on|reason": a refusal is logged once per change, not per attempt

    private enum RetryKind { Refusal, Parked, CoreRestarted }

    /// <param name="retryDelay">The wait before a retry (default <see cref="Task.Delay(TimeSpan, CancellationToken)"/>); its own seam,
    /// never the link's reconnect backoff.</param>
    public GatewayVideoLink(IRemoteVideoOutput output, Uri gatewayBase, Action<string> log, Action<byte[], long> sendFrame, Func<DateTimeOffset>? now = null,
        Func<TimeSpan, CancellationToken, Task>? retryDelay = null)
    {
        _delay = retryDelay ?? Task.Delay;
        _output = output;
        _gatewayBase = gatewayBase;
        _log = log;
        _sendFrame = sendFrame;
        _now = now ?? (() => DateTimeOffset.UtcNow);
        _shown = SafeOutputStatus();
        _output.StatusChanged += OnOutputStatusChanged;
        _output.CoreStarted += OnCoreStarted;
    }

    public event Action<RemoteVideoStatus>? StatusChanged;

    public RemoteVideoStatus Status { get { lock (_lock) return Effective(); } }

    /// <summary>The core may be publishing for this link (an enable was sent and no disable has
    /// been confirmed since).</summary>
    public bool Active { get { lock (_lock) return _coreMaybeOn || _desired.Enabled; } }

    // ---- inputs ----

    public void HandleFrame(JsonElement root)
    {
        var request = RemoteVideoRequest.Parse(root, _gatewayBase, out var reason, out var message);
        if (request is null)
        {
            _log($"gateway: video: refused a request from the gateway — {reason}: {message}");
            lock (_lock)
            {
                CancelRetryLocked();
                _local = RemoteVideoStatus.Failed(reason, message);
                // An instruction CVP cannot trust never leaves the old one publishing.
                if (_desired.Enabled || _coreMaybeOn) SetDesiredLocked(RemoteVideoRequest.Disable);
            }

            Publish(force: true);
            return;
        }

        if (!request.Enabled)
        {
            lock (_lock)
            {
                CancelRetryLocked();
                _local = null;
                if (_desired.Enabled || _coreMaybeOn) SetDesiredLocked(RemoteVideoRequest.Disable);
            }

            Publish(force: true);  // a disable while already off is still answered
            return;
        }

        if (IsAlreadyRunning(request))
        {
            // Contract §9: the gateway re-sends enable (reconnect, token heal). Identical while the
            // core is healthy: nothing to do; anything else restarts with the new URL/token.
            _log("gateway: video: unchanged request while already running; nothing to do");
            lock (_lock)
            {
                CancelRetryLocked();  // the gateway's word replaces any armed retry
                _wanted = request;
            }

            Publish(force: true);
            return;
        }

        _log("gateway: video: " + request);  // ToString never carries the token
        lock (_lock)
        {
            // An identical re-sent enable (a gateway reconnect) keeps the backoff; a changed request starts over.
            var identical = _wanted is { } previous && previous.Fingerprint() == request.Fingerprint();
            var attempt = _retryAttempt;
            var retrying = _retrying;
            CancelRetryLocked();
            if (identical)
            {
                _retryAttempt = attempt;
                _retrying = retrying;
            }
            else _lastRefusalLogged = null;
            _wanted = request;
            _local = null;
            SetDesiredLocked(request);
        }

        Publish(force: true);
    }

    /// <summary>The gateway session ended (or the client is going away): turn the video off.</summary>
    public void Stop(string why)
    {
        lock (_lock)
        {
            CancelRetryLocked();  // the gateway no longer wants video from this link
            _local = null;  // a stale failure is not reported on the next link
            if (!_desired.Enabled && !_coreMaybeOn) return;
            if (!_desired.Enabled && _workerRunning) return;  // already on its way off
            _log("gateway: video: turning off — " + why);
            SetDesiredLocked(RemoteVideoRequest.Disable);
        }
    }

    /// <summary>Sends the current status (on every (re)connect).</summary>
    public void Announce() => Publish(force: true);

    /// <summary>Turns the video off, waits up to <paramref name="wait"/> for the core, then
    /// releases ownership: from then on nothing this link started can reach the core.</summary>
    public async Task CloseAsync(TimeSpan wait)
    {
        Stop("gateway-stopped");
        Task worker;
        lock (_lock) worker = _worker;
        try
        {
            await worker.WaitAsync(wait).ConfigureAwait(false);
        }
        catch (TimeoutException)
        {
            _log($"gateway: video: the media engine did not confirm video off within {wait.TotalSeconds:0} s; releasing it");
        }
        catch
        {
            // logged by the worker
        }

        lock (_lock) _closed = true;
        _cts.Cancel();
        _output.StatusChanged -= OnOutputStatusChanged;
        _output.CoreStarted -= OnCoreStarted;
        try
        {
            _output.Release(this);
        }
        catch (Exception ex)
        {
            _log("gateway: video: release failed — " + ex.Message);
        }
    }

    // ---- worker ----

    private void SetDesiredLocked(RemoteVideoRequest request)
    {
        _desired = request;
        _gen++;
        _retries = 0;
        if (_workerRunning || _closed) return;
        _workerRunning = true;
        _worker = Task.Run(WorkAsync);
    }

    private bool IsAlreadyRunning(RemoteVideoRequest request)
    {
        var fingerprint = request.Fingerprint();
        lock (_lock)
        {
            if (!_desired.Enabled || _attemptedGen != _gen || _workerRunning || _local is not null) return false;
            if (!string.Equals(fingerprint, _onFingerprint, StringComparison.Ordinal)) return false;
        }

        RemoteVideoStatus status;
        DateTimeOffset? observed;
        try
        {
            status = _output.Status;
            observed = _output.StatusObservedAt;
        }
        catch
        {
            return false;
        }

        return HealthyStates.Contains(status.State) && observed is { } at && _now() - at <= FreshStatus;
    }

    private async Task WorkAsync()
    {
        while (true)
        {
            RemoteVideoRequest request;
            long gen;
            lock (_lock)
            {
                if (_closed || _cts.IsCancellationRequested || _attemptedGen == _gen)
                {
                    _workerRunning = false;
                    // A core status that arrived while this worker was busy is judged now, never lost.
                    EvaluateLocked(SafeOutputStatus());
                    return;
                }

                request = _desired;
                gen = _gen;
                _attemptedGen = gen;
                if (!request.Enabled && !_coreMaybeOn) continue;  // nothing of ours to turn off
                if (request.Enabled) _coreMaybeOn = true;          // from now on an end must turn it off
            }

            var fingerprint = request.Enabled ? request.Fingerprint() : null;
            RemoteVideoApplyResult result;
            try
            {
                using var timeout = CancellationTokenSource.CreateLinkedTokenSource(_cts.Token);
                timeout.CancelAfter(TimeSpan.FromSeconds(10));
                result = await _output.ApplyAsync(request, this, timeout.Token).ConfigureAwait(false);
            }
            catch (OperationCanceledException) when (_cts.IsCancellationRequested)
            {
                result = RemoteVideoApplyResult.Refused("superseded", "This gateway link is closing.");  // our own close: quiet
            }
            catch (OperationCanceledException)
            {
                // The output answers a core that is not running itself (core-unavailable). A call that does not come back in 10 s is
                // a stuck engine: reported and parked, never retried in a loop.
                result = RemoteVideoApplyResult.Refused("core-timeout", "The media engine did not answer within 10 s.");
            }
            catch (Exception ex)
            {
                // Loud once per kind of error (with the stack); later ones of the same kind are one short line, never a flood.
                bool first;
                lock (_lock) first = _unexpected.Add(ex.GetType().FullName + ": " + ex.Message);
                _log(first ? "gateway: video: UNEXPECTED error from the media engine — " + ex
                           : "gateway: video: the media engine failed again (core-error): " + ex.GetType().Name);
                result = RemoteVideoApplyResult.Refused("core-error", ex.Message);
            }

            if (!result.Accepted && !_cts.IsCancellationRequested)
            {
                var why = string.IsNullOrWhiteSpace(result.Reason) ? "core-refused" : result.Reason!;
                var key = (request.Enabled ? "on|" : "off|") + why;
                bool news;
                lock (_lock)
                {
                    news = key != _lastRefusalLogged;
                    _lastRefusalLogged = key;
                }

                if (news) _log($"gateway: video: the media engine refused {(request.Enabled ? "video on" : "video off")} — {why}{(string.IsNullOrWhiteSpace(result.Message) ? "" : ": " + result.Message)}");
            }
            else if (result.Accepted)
            {
                lock (_lock) _lastRefusalLogged = null;
            }

            lock (_lock)
            {
                var latest = gen == _gen;
                if (result.Accepted)
                {
                    if (request.Enabled)
                    {
                        _onFingerprint = latest ? fingerprint : null;
                        if (latest)
                        {
                            // From here a status is this request's only once it carries this revision on this core instance.
                            _appliedRevision = result.Revision;
                            _appliedEpoch = result.CoreEpoch;
                        }
                    }
                    else
                    {
                        _coreMaybeOn = false;  // the core confirmed off (one worker: nothing else in flight)
                        _onFingerprint = null;
                    }
                }
                else if (request.Enabled)
                {
                    _onFingerprint = null;
                    if (latest)
                    {
                        // The core keeps its previous session when it refuses a new one: stop it. Not when the engine is not
                        // running at all: nothing of ours is publishing, so no disable is sent.
                        _local = RemoteVideoStatus.Failed(result.Reason ?? "core-refused", result.Message);
                        _desired = RemoteVideoRequest.Disable;
                        _gen++;
                        _retries = 0;
                        if (result.Reason == "core-unavailable")
                        {
                            _coreMaybeOn = false;
                            _attemptedGen = _gen;  // nothing to turn off
                        }
                        _appliedRevision = null;
                        if (IsTransientRefusal(result.Reason)) ScheduleRetryLocked(RetryKind.Refusal, result.Reason);
                        else StopRetryingLocked();
                    }
                }
                else if (latest && _retries++ < 1)
                {
                    _attemptedGen = -1;  // retry the disable once
                }
            }

            Publish(force: false);
        }
    }

    // ---- status ----

    private RemoteVideoStatus SafeOutputStatus()
    {
        try
        {
            return _output.Status;
        }
        catch
        {
            return RemoteVideoStatus.Off;
        }
    }

    // Under _lock. While a retry is armed the status stays failed and says when the next try is.
    private RemoteVideoStatus Effective()
    {
        var status = _local ?? SafeOutputStatus();
        return _retryArmedGen >= 0 && status.State == "failed" ? status with { RetryInSeconds = _retryWaitSeconds } : status;
    }

    private void OnOutputStatusChanged(RemoteVideoStatus status)
    {
        lock (_lock)
        {
            // While the worker is busy the status is judged when it finishes (WorkAsync), so it is never lost.
            if (!_workerRunning) EvaluateLocked(status);
        }

        Publish(force: false);
    }

    // Under _lock. Judges the core's status against this link's accepted enable.
    private void EvaluateLocked(RemoteVideoStatus status)
    {
        if (_closed || _wanted is null || !_desired.Enabled || _onFingerprint is null || _attemptedGen != _gen) return;
        if (status.CoreEpoch != _appliedEpoch)
        {
            // The media engine stopped or restarted under the accepted request: the new core knows nothing of it.
            if (_local is null) _local = RemoteVideoStatus.Failed("core-restarted", "The media engine restarted.");
            ScheduleRetryLocked(RetryKind.CoreRestarted, "core-restarted");
            return;
        }

        // Not this request's status yet: an older revision. A core without revisions cannot say, so its parked failures are never
        // retried, and a healthy state is taken as this request's (so a retried start still clears its failure).
        if (_appliedRevision is { } applied && status.Revision < applied) return;
        if (status.State == "failed")
        {
            if (_appliedRevision is null) return;
            if (status.Retryable) ScheduleRetryLocked(RetryKind.Parked, status.Reason);
            else StopRetryingLocked();
            return;
        }

        if (HealthyStates.Contains(status.State))
        {
            _local = null;  // this request runs: the failure that was being retried is over
            if (status.State == "live")
            {
                if (_retrying) _log($"gateway: video: started after {_retryAttempt} {(_retryAttempt == 1 ? "retry" : "retries")}");
                _retrying = false;
                _retryAttempt = 0;
            }
        }
    }

    // ---- retry ----

    /// <summary>A refusal of an enable that can clear by waiting: only the output's "the media engine is not running"
    /// (<c>core-unavailable</c>). Every other refusal (settings the core rejects, a released link, an engine that errored or did not
    /// answer) is reported and parked; the gateway's next enable is the retry.</summary>
    public static bool IsTransientRefusal(string? reason) => reason == "core-unavailable";

    /// <summary>The wait before retry number <paramref name="attempt"/> (0-based): 2 s, 5 s, 10 s, then every 30 s.</summary>
    public static TimeSpan RetryDelay(int attempt) => attempt switch
    {
        <= 0 => TimeSpan.FromSeconds(2),
        1 => TimeSpan.FromSeconds(5),
        2 => TimeSpan.FromSeconds(10),
        _ => TimeSpan.FromSeconds(30),
    };

    // Under _lock. The gateway's word replaces any armed retry: frames, link ends and close.
    private void CancelRetryLocked()
    {
        _wanted = null;
        _retryAttempt = 0;
        _retrying = false;
        DisarmLocked();
    }

    // Under _lock. A failure that cannot clear ends the streak (the armed wait, if any, is dropped).
    private void StopRetryingLocked()
    {
        if (_retrying) _log("gateway: video: not retrying — the failure cannot clear by waiting");
        _retrying = false;
        DisarmLocked();
    }

    private void DisarmLocked()
    {
        _retryArmedGen = -1;
        if (_retryCts is { } cts)
        {
            _retryCts = null;
            cts.Cancel();
            cts.Dispose();
        }
    }

    // Under _lock. Arms one retry of the gateway's current enable for the current generation.
    private void ScheduleRetryLocked(RetryKind kind, string? reason)
    {
        if (_closed || _wanted is null || _retryArmedGen == _gen) return;
        DisarmLocked();
        var gen = _gen;
        var wait = RetryDelay(_retryAttempt);
        _retryAttempt++;
        _retryArmedGen = gen;
        _retryKind = kind;
        _retryWaitSeconds = (int)wait.TotalSeconds;
        if (!_retrying) _log($"gateway: video: {reason}; retrying while the gateway wants video (2 s, 5 s, 10 s, then every 30 s)");
        _retrying = true;
        var cts = CancellationTokenSource.CreateLinkedTokenSource(_cts.Token);
        _retryCts = cts;
        var token = cts.Token;
        _ = Task.Run(async () =>
        {
            try
            {
                await _delay(wait, token).ConfigureAwait(false);
            }
            catch
            {
                return;  // cancelled: a frame, a link end, close, or a newer arm
            }

            FireRetry(gen, token);
        });
        _ = Task.Run(() => Publish(force: true));  // the gateway and Settings see "failed — retrying in N s"
    }

    /// <summary>The engine is running again: a retry waiting for it (a refusal because it was not running, or a restart) fires now.</summary>
    private void OnCoreStarted()
    {
        lock (_lock)
        {
            if (_closed || _retryArmedGen != _gen || _wanted is not { } wanted) return;
            var waitingForEngine = _retryKind == RetryKind.CoreRestarted || _retryKind == RetryKind.Refusal && _local?.Reason == "core-unavailable";
            if (!waitingForEngine) return;
            DisarmLocked();
            SetDesiredLocked(wanted);
        }

        Publish(force: false);
    }

    private void FireRetry(long gen, CancellationToken token)
    {
        lock (_lock)
        {
            // Only the generation it was armed for: any frame, link end or close since then cancelled it.
            if (_closed || token.IsCancellationRequested || _gen != gen || _retryArmedGen != gen || _wanted is not { } wanted) return;
            _retryArmedGen = -1;
            // Re-check what armed it: never re-POST after the failure became one that cannot clear, nor for one the core has since
            // recovered from on its own.
            var still = _retryKind switch
            {
                RetryKind.Refusal => IsTransientRefusal(_local?.Reason),
                RetryKind.Parked => SafeOutputStatus() is { State: "failed", Retryable: true } status && status.CoreEpoch == _appliedEpoch &&
                                    _appliedRevision is { } applied && status.Revision >= applied,
                _ => true,
            };
            if (!still) return;
            SetDesiredLocked(wanted);  // keeps _local: no failed -> off -> failed flicker while it starts again
        }

        Publish(force: false);
    }

    /// <summary>Computes, numbers and serializes the status under one lock, so frames carry a
    /// strictly increasing number; one log line and one event per change.</summary>
    private void Publish(bool force)
    {
        RemoteVideoStatus next;
        byte[] frame;
        long seq;
        bool changed;
        var raise = false;
        lock (_lock)
        {
            if (_closed) return;
            next = Effective();
            changed = !next.SameAs(_shown);
            var retryChanged = next.RetryInSeconds != _shown.RetryInSeconds;
            if (!changed && !retryChanged && !force) return;
            raise = changed || retryChanged;
            _shown = next;
            seq = ++_statusSeq;
            frame = Serialize(next);
        }

        _sendFrame(frame, seq);
        if (!raise) return;
        if (changed) _log("gateway: video: " + next.State + (next.Reason is { Length: > 0 } r ? " (" + r + ")" : ""));
        try
        {
            StatusChanged?.Invoke(next);
        }
        catch (Exception ex)
        {
            _log("gateway: video status listener failed — " + ex.Message);
        }
    }

    /// <summary><c>{type:"video-status", state, reason, message}</c> (remote-protocol.md §9). Never
    /// carries the token or the WHIP URL.</summary>
    public static byte[] Serialize(RemoteVideoStatus status)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteString("type", "video-status");
            writer.WriteString("state", status.State);
            if (status.Reason is null) writer.WriteNull("reason"); else writer.WriteString("reason", status.Reason);
            writer.WriteString("message", RemoteVideoStatusText.Line(status));
            writer.WriteEndObject();
        }

        return stream.ToArray();
    }

    public static byte[] Unavailable(bool enabled) =>
        Serialize(enabled ? RemoteVideoStatus.Failed("unavailable") : RemoteVideoStatus.Off);
}
