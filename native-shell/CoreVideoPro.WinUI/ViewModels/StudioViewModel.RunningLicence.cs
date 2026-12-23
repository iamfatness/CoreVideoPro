using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Platform phase 2, Task 11, strangler partial: the core's side of <see cref="RunningLicence"/>. The bridge's snapshots hand the core's
/// <c>compositor.outputWatermark.state</c> to it (a string compare on the bridge's thread; any work goes to the thread pool), and a core
/// that stops sends no snapshot, so a stop makes the fact unknown rather than leaving a stale one. The supervisor's
/// <c>OutputWatermarkClearFailedStatus</c> marks the clear failed, so the next <c>on</c> snapshot resends it. The clear is the
/// supervisor's <c>ClearOutputWatermarkAsync</c> (one command to the core's stdin; never a render, output or UI path).
/// <see cref="DetachRunningLicence"/> (MainWindow's shutdown) unhooks both handlers and disposes it.
/// </summary>
public sealed partial class StudioViewModel
{
    private RunningLicence? _runningLicence;
    private Action<NativeMediaCoreStateSnapshot>? _runningLicenceSnapshot;
    private Action<string>? _runningLicenceStatus;

    internal void AttachRunningLicence(RunningLicence running)
    {
        ArgumentNullException.ThrowIfNull(running);
        DetachRunningLicence();
        _runningLicence = running;
        _runningLicenceSnapshot = snapshot => running.ObserveOutputWatermark(snapshot.Compositor?.OutputWatermark?.State);
        _runningLicenceStatus = status =>
        {
            if (status == MediaCoreSupervisor.OutputWatermarkClearFailedStatus) running.ReportClearFailed();
            else if (!_bridge.Running) running.ObserveOutputWatermark(null);
        };
        _bridge.SnapshotChanged += _runningLicenceSnapshot;
        _bridge.StatusChanged += _runningLicenceStatus;
        running.ObserveOutputWatermark(_bridge.LastSnapshot?.Compositor?.OutputWatermark?.State);
    }

    /// <summary>Unhooks the bridge handlers and disposes the running licence (no clear starts after this). Idempotent.</summary>
    internal void DetachRunningLicence()
    {
        if (_runningLicenceSnapshot is { } snapshot) _bridge.SnapshotChanged -= snapshot;
        if (_runningLicenceStatus is { } status) _bridge.StatusChanged -= status;
        _runningLicenceSnapshot = null;
        _runningLicenceStatus = null;
        _runningLicence?.Dispose();
        _runningLicence = null;
    }

    /// <summary>Takes the trial output watermark off the running core and every later respawn (fire and forget from the caller).</summary>
    internal Task ClearOutputWatermarkAsync(CancellationToken cancellationToken) => _bridge.ClearOutputWatermarkAsync(cancellationToken);
}
