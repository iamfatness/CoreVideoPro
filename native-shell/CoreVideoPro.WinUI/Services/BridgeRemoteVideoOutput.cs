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

    public BridgeRemoteVideoOutput(SendRequest send, Func<bool> coreRunning, Func<DateTimeOffset>? now = null)
    {
        _send = send ?? throw new ArgumentNullException(nameof(send));
        _coreRunning = coreRunning ?? throw new ArgumentNullException(nameof(coreRunning));
        _now = now ?? (() => DateTimeOffset.UtcNow);
    }

    /// <summary>Off whenever the core is not running, whatever the last snapshot said.</summary>
    public RemoteVideoStatus Status
    {
        get
        {
            if (!SafeRunning()) return RemoteVideoStatus.Off;
            lock (_gate) return _status;
        }
    }

    public DateTimeOffset? StatusObservedAt
    {
        get
        {
            if (!SafeRunning()) return null;
            lock (_gate) return _observedAt;
        }
    }

    public event Action<RemoteVideoStatus>? StatusChanged;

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
        catch (OperationCanceledException)
        {
            return RemoteVideoApplyResult.Refused("core-unavailable", "Cancelled before it reached the media engine.");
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

            RemoteVideoOutputAck ack;
            try
            {
                ack = await _send(request.Enabled, request.WhipUrl?.AbsoluteUri, request.BearerToken, request.Fps,
                    request.VideoKbps, request.Tracks, cancellationToken).ConfigureAwait(false);
            }
            catch (Exception ex) when (ex is InvalidOperationException or TimeoutException or OperationCanceledException or IOException)
            {
                return RemoteVideoApplyResult.Refused("core-unavailable", ex.Message);
            }

            if (!ack.Accepted) return RemoteVideoApplyResult.Refused(ack.Reason ?? "core-refused", ack.Message);
            Observe(ack.Status);
            return RemoteVideoApplyResult.Ok(Map(ack.Status));
        }
        finally
        {
            _order.Release();
        }
    }

    /// <summary>Feeds one snapshot's <c>compositor.remoteVideoOutput</c> (null from an older core,
    /// or when the engine stopped: shown as off). Raises <see cref="StatusChanged"/> only when state
    /// or reason changed.</summary>
    public void Observe(NativeRemoteVideoOutputState? state)
    {
        var next = Map(state);
        bool news;
        lock (_gate)
        {
            news = !next.SameAs(_status);
            _status = next;
            _observedAt = state is null ? null : _now();
        }

        if (news) StatusChanged?.Invoke(next);
    }

    /// <summary>The engine stopped or the core exited: no snapshot will say so, so reset to off.</summary>
    public void CoreStopped() => Observe(null);

    public static RemoteVideoStatus Map(NativeRemoteVideoOutputState? state)
    {
        if (state is null) return RemoteVideoStatus.Off;
        var name = string.IsNullOrWhiteSpace(state.State) ? "off" : state.State.Trim();
        return new RemoteVideoStatus(name,
            string.IsNullOrWhiteSpace(state.Reason) ? null : state.Reason,
            string.IsNullOrWhiteSpace(state.Error) ? null : state.Error);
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
