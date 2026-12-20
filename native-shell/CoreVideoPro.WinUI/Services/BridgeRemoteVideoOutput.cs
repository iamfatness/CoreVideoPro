using CoreVideoPro.Control.Gateway;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The media core's CVP Remote video output (<c>set-remote-video-output</c>) as the
/// gateway connector sees it. Requests go straight to the core over the bridge (root-level RPC,
/// never a production sync); the status comes from <c>compositor.remoteVideoOutput</c> in each
/// snapshot. Nothing here touches Program outputs: the core runs the remote encode in its own
/// session. The publish token is passed through to the core only: never logged or kept.</summary>
public sealed class BridgeRemoteVideoOutput : IRemoteVideoOutput
{
    public delegate Task<RemoteVideoOutputAck> SendRequest(bool enabled, string? whipUrl, string? bearerToken,
        int fps, int videoKbps, IReadOnlyList<string> tracks, CancellationToken cancellationToken);

    private readonly SendRequest _send;
    private readonly Func<bool> _coreRunning;
    private readonly object _gate = new();
    private RemoteVideoStatus _status = RemoteVideoStatus.Off;

    public BridgeRemoteVideoOutput(SendRequest send, Func<bool> coreRunning)
    {
        _send = send ?? throw new ArgumentNullException(nameof(send));
        _coreRunning = coreRunning ?? throw new ArgumentNullException(nameof(coreRunning));
    }

    public RemoteVideoStatus Status { get { lock (_gate) return _status; } }

    public event Action<RemoteVideoStatus>? StatusChanged;

    public async Task<RemoteVideoApplyResult> ApplyAsync(RemoteVideoRequest request, CancellationToken cancellationToken)
    {
        ArgumentNullException.ThrowIfNull(request);
        if (!_coreRunning())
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
        var status = Map(ack.Status);
        Observe(ack.Status);
        return RemoteVideoApplyResult.Ok(status);
    }

    /// <summary>Feeds one snapshot's <c>compositor.remoteVideoOutput</c> (null from an older core:
    /// shown as off). Raises <see cref="StatusChanged"/> only when state or reason changed.</summary>
    public void Observe(NativeRemoteVideoOutputState? state)
    {
        var next = Map(state);
        lock (_gate)
        {
            if (next.SameAs(_status) && string.Equals(next.Error, _status.Error, StringComparison.Ordinal)) return;
            var news = !next.SameAs(_status);
            _status = next;
            if (!news) return;
        }

        StatusChanged?.Invoke(next);
    }

    public static RemoteVideoStatus Map(NativeRemoteVideoOutputState? state)
    {
        if (state is null) return RemoteVideoStatus.Off;
        var name = string.IsNullOrWhiteSpace(state.State) ? "off" : state.State.Trim();
        return new RemoteVideoStatus(name,
            string.IsNullOrWhiteSpace(state.Reason) ? null : state.Reason,
            string.IsNullOrWhiteSpace(state.Error) ? null : state.Error);
    }
}
