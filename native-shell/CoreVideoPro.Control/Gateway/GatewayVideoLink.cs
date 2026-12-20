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
/// <item><b>Ordered status.</b> The status is computed, numbered and serialized under one lock; the
/// client keeps only the highest-numbered frame, so statuses never go out of order.</item>
/// </list>
/// The publish token lives only on the desired request until the worker hands it over.</summary>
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

    public GatewayVideoLink(IRemoteVideoOutput output, Uri gatewayBase, Action<string> log, Action<byte[], long> sendFrame, Func<DateTimeOffset>? now = null)
    {
        _output = output;
        _gatewayBase = gatewayBase;
        _log = log;
        _sendFrame = sendFrame;
        _now = now ?? (() => DateTimeOffset.UtcNow);
        _shown = SafeOutputStatus();
        _output.StatusChanged += OnOutputStatusChanged;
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
                _local = null;
                if (_desired.Enabled || _coreMaybeOn) SetDesiredLocked(RemoteVideoRequest.Disable);
            }

            Publish(force: true);  // a disable while already off is still answered
            return;
        }

        if (IsAlreadyRunning(request))
        {
            // Contract §8: the gateway re-sends enable (reconnect, token heal). Identical while the
            // core is healthy: nothing to do; anything else restarts with the new URL/token.
            _log("gateway: video: unchanged request while already running; nothing to do");
            Publish(force: true);
            return;
        }

        _log("gateway: video: " + request);  // ToString never carries the token
        lock (_lock)
        {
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
            catch (Exception ex)
            {
                result = RemoteVideoApplyResult.Refused("core-unavailable", ex.Message);
            }

            if (!result.Accepted)
            {
                var why = string.IsNullOrWhiteSpace(result.Reason) ? "core-refused" : result.Reason!;
                _log($"gateway: video: the media engine refused {(request.Enabled ? "video on" : "video off")} — {why}{(string.IsNullOrWhiteSpace(result.Message) ? "" : ": " + result.Message)}");
            }

            lock (_lock)
            {
                var latest = gen == _gen;
                if (result.Accepted)
                {
                    if (request.Enabled) _onFingerprint = latest ? fingerprint : null;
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
                        // The core keeps its previous session when it refuses a new one: stop it.
                        _local = RemoteVideoStatus.Failed(result.Reason ?? "core-refused", result.Message);
                        _desired = RemoteVideoRequest.Disable;
                        _gen++;
                        _retries = 0;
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

    // Under _lock.
    private RemoteVideoStatus Effective() => _local ?? SafeOutputStatus();

    private void OnOutputStatusChanged(RemoteVideoStatus _) => Publish(force: false);

    /// <summary>Computes, numbers and serializes the status under one lock, so frames carry a
    /// strictly increasing number; one log line and one event per change.</summary>
    private void Publish(bool force)
    {
        RemoteVideoStatus next;
        byte[] frame;
        long seq;
        bool changed;
        lock (_lock)
        {
            if (_closed) return;
            next = Effective();
            changed = !next.SameAs(_shown);
            if (!changed && !force) return;
            _shown = next;
            seq = ++_statusSeq;
            frame = Serialize(next);
        }

        _sendFrame(frame, seq);
        if (!changed) return;
        _log("gateway: video: " + next.State + (next.Reason is { Length: > 0 } r ? " (" + r + ")" : ""));
        try
        {
            StatusChanged?.Invoke(next);
        }
        catch (Exception ex)
        {
            _log("gateway: video status listener failed — " + ex.Message);
        }
    }

    /// <summary><c>{type:"video-status", state, reason, message}</c> (remote-protocol.md §8). Never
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
