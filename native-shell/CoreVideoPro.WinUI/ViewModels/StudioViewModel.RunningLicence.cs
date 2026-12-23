using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Platform phase 2, Task 11, strangler partial: the core's side of <see cref="RunningLicence"/>. The bridge's snapshots hand the core's
/// <c>compositor.outputWatermark.state</c> to it (a string compare on the bridge's thread; any work goes to the thread pool), and a core
/// that stops sends no snapshot, so a stop makes the fact unknown rather than leaving a stale one. The clear is the supervisor's
/// <c>ClearOutputWatermarkAsync</c> (one command to the core's stdin; never a render, output or UI path).
/// </summary>
public sealed partial class StudioViewModel
{
    internal void AttachRunningLicence(RunningLicence running)
    {
        ArgumentNullException.ThrowIfNull(running);
        _bridge.SnapshotChanged += snapshot => running.ObserveOutputWatermark(snapshot.Compositor?.OutputWatermark?.State);
        _bridge.StatusChanged += _ =>
        {
            if (!_bridge.Running) running.ObserveOutputWatermark(null);
        };
        running.ObserveOutputWatermark(_bridge.LastSnapshot?.Compositor?.OutputWatermark?.State);
    }

    /// <summary>Takes the trial output watermark off the running core and every later respawn (fire and forget from the caller).</summary>
    internal Task ClearOutputWatermarkAsync(CancellationToken cancellationToken) => _bridge.ClearOutputWatermarkAsync(cancellationToken);
}
