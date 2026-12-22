using System.Runtime.CompilerServices;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The media core's CVP Remote video output (<c>set-remote-video-output</c>) as the
/// gateway connector sees it. Requests go straight to the core over the bridge (root-level RPC,
/// never a production sync), one at a time and in order; the status comes from
/// <c>compositor.remoteVideoOutput</c> in each snapshot. Nothing here touches Program outputs: the
/// core runs the remote encode in its own session. The publish token is passed through to the core
/// only: never logged or kept.
///
/// One instance is shared by every gateway client the app creates over its lifetime. Each client
/// is an owner; once released (<see cref="Release"/>) its calls are refused, so a client being torn
/// down can never turn off the next client's video.</summary>
public sealed class BridgeRemoteVideoOutput : IRemoteVideoOutput
{
    public delegate Task<RemoteVideoOutputAck> SendRequest(bool enabled, string? whipUrl, string? bearerToken,
        int fps, int videoKbps, IReadOnlyList<string> tracks, CancellationToken cancellationToken);

    private readonly SendRequest _send;
    private readonly Func<bool> _coreRunning;
    private readonly Func<DateTimeOffset> _now;
    private readonly object _gate = new();
    private readonly SemaphoreSlim _order = new(1, 1);
    private readonly ConditionalWeakTable<object, object> _released = new();
    private RemoteVideoStatus _status = RemoteVideoStatus.Off;
    private DateTimeOffset? _observedAt;
    // The core instance: bumped each time the core stops, so a status from a restarted core is told apart from the old one's.
    private long _epoch;
    private bool _lastRunning;

    public BridgeRemoteVideoOutput(SendRequest send, Func<bool> coreRunning, Func<DateTimeOffset>? now = null)
    {
        _send = send ?? throw new ArgumentNullException(nameof(send));
        _coreRunning = coreRunning ?? throw new ArgumentNullException(nameof(coreRunning));
        _now = now ?? (() => DateTimeOffset.UtcNow);
        _lastRunning = SafeRunning();
    }

    /// <summary>Off whenever the core is not running, whatever the last snapshot said.</summary>
    public RemoteVideoStatus Status
    {
        get
        {
            var running = SafeRunning();  // never under _gate: no lock chains into the bridge
            lock (_gate) return running ? _status : RemoteVideoStatus.Off with { CoreEpoch = _epoch };
        }
    }

    public DateTimeOffset? StatusObservedAt
    {
        get
        {
            var running = SafeRunning();
            lock (_gate) return running ? _observedAt : null;
        }
    }

    public event Action<RemoteVideoStatus>? StatusChanged;

    public event Action? CoreStarted;

    /// <summary>Fed from the bridge's status events. Only a real transition counts: running to not-running starts a new core instance
    /// (<see cref="CoreStopped"/>, once per stop), not-running to running announces <see cref="CoreStarted"/>.</summary>
    public void ObserveRunning(bool running)
    {
        bool stopped, started;
        lock (_gate)
        {
            stopped = _lastRunning && !running;
            started = !_lastRunning && running;
            _lastRunning = running;
        }

        if (stopped) CoreStopped();
        if (started) CoreStarted?.Invoke();
    }

    public void Release(object owner)
    {
        ArgumentNullException.ThrowIfNull(owner);
        lock (_gate) _released.AddOrUpdate(owner, owner);
    }

    public async Task<RemoteVideoApplyResult> ApplyAsync(RemoteVideoRequest request, object owner, CancellationToken cancellationToken)
    {
        ArgumentNullException.ThrowIfNull(request);
        ArgumentNullException.ThrowIfNull(owner);
        try
        {
            await _order.WaitAsync(cancellationToken).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;  // the caller's own cancellation (a closing link): cancellation, never a refusal
        }

        try
        {
            // Checked after waiting our turn: a release while queued still stops this call.
            lock (_gate)
            {
                if (_released.TryGetValue(owner, out _))
                    return RemoteVideoApplyResult.Refused("superseded", "This gateway link has been closed.");
            }

            if (!SafeRunning())
            {
                // A core that is not running is not publishing: "off" needs nothing more.
                return request.Enabled
                    ? RemoteVideoApplyResult.Refused("core-unavailable", "The media engine is not running.")
                    : RemoteVideoApplyResult.Ok(RemoteVideoStatus.Off);
            }

            // The core instance the request goes to, read BEFORE the call: a restart while it is out is then seen (a newer
            // epoch than the request's), and the link arms a core-restarted retry.
            long epoch;
            lock (_gate) epoch = _epoch;
            RemoteVideoOutputAck ack;
            try
            {
                ack = await _send(request.Enabled, request.WhipUrl?.AbsoluteUri, request.BearerToken, request.Fps,
                    request.VideoKbps, request.Tracks, cancellationToken).ConfigureAwait(false);
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
            {
                throw;  // the caller's own cancellation
            }
            catch (Exception ex) when (ex is TimeoutException or OperationCanceledException)
            {
                // A stuck or timed-out engine: reported once and parked by the link, never retried as "not running".
                return RemoteVideoApplyResult.Refused("core-timeout", ex.Message);
            }
            catch (Exception ex) when (ex is InvalidOperationException or IOException)
            {
                return RemoteVideoApplyResult.Refused("core-unavailable", ex.Message);  // the engine is not running (or its pipe is gone)
            }

            if (!ack.Accepted) return RemoteVideoApplyResult.Refused(ack.Reason ?? "core-refused", ack.Message);
            bool sameCore;
            lock (_gate) sameCore = _epoch == epoch;
            if (sameCore) Observe(ack.Status);  // a reply from a core that has since stopped describes nothing current
            return RemoteVideoApplyResult.Ok(Map(ack.Status) with { CoreEpoch = epoch }) with { Revision = ack.RequestRevision, CoreEpoch = epoch };
        }
        finally
        {
            _order.Release();
        }
    }

    /// <summary>Feeds one snapshot's <c>compositor.remoteVideoOutput</c> (null from an older core,
    /// or when the engine stopped: shown as off). Raises <see cref="StatusChanged"/> only when state
    /// or reason changed.</summary>
    public void Observe(NativeRemoteVideoOutputState? state) => Observe(state, newCore: false);

    private void Observe(NativeRemoteVideoOutputState? state, bool newCore)
    {
        RemoteVideoStatus next;
        bool news;
        lock (_gate)
        {
            if (newCore) _epoch++;
            next = Map(state) with { CoreEpoch = _epoch };
            // A new core instance is news even when it says "off" again: the request it was running is gone.
            news = newCore || !next.SameAs(_status) || next.Revision != _status.Revision || next.Retryable != _status.Retryable;
            _status = next;
            _observedAt = state is null ? null : _now();
        }

        if (news) StatusChanged?.Invoke(next);
    }

    /// <summary>The engine stopped or the core exited: no snapshot will say so, so reset to off. The next core is a new instance
    /// (<see cref="RemoteVideoStatus.CoreEpoch"/>), so the gateway link retries the request it had while the gateway wants video.</summary>
    public void CoreStopped() => Observe(null, newCore: true);

    public static RemoteVideoStatus Map(NativeRemoteVideoOutputState? state)
    {
        if (state is null) return RemoteVideoStatus.Off;
        var name = string.IsNullOrWhiteSpace(state.State) ? "off" : state.State.Trim();
        return new RemoteVideoStatus(name,
            string.IsNullOrWhiteSpace(state.Reason) ? null : state.Reason,
            string.IsNullOrWhiteSpace(state.Error) ? null : state.Error)
        {
            Revision = state.Revision,
            Retryable = state.Retryable && name == "failed",
        };
    }

    private bool SafeRunning()
    {
        try
        {
            return _coreRunning();
        }
        catch
        {
            return false;
        }
    }
}
