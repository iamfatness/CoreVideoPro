using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Hide-after-show (P1 final review I2, coordinator ruling): a toggle (F-key, Companion, the control API, the row
/// menu) that arrives while the same row's Show is still pending means Hide once that Show settles, never a second Show.
/// The strip can't answer that question yet (the Show has not reached Program), so the service tracks its own in-flight
/// Shows per instance.</summary>
public sealed partial class GraphicsPlayoutService
{
    private readonly Dictionary<string, Task<NativeGraphicsOperationResult>> _showsInFlight = new(StringComparer.Ordinal);
    private readonly HashSet<string> _hidesQueued = new(StringComparer.Ordinal);
    /// <summary>How long a hide-after-show waits for the shown instance to appear on Program before it gives up.</summary>
    public static readonly TimeSpan HideAfterShowWait = TimeSpan.FromSeconds(3);

    /// <summary>A status line from an operator path that changed nothing (a confirmation another dialog blocked): the rail footer
    /// and the playlist status show it, so the gesture is never a silent no-op.</summary>
    public void ReportStatus(string text) { Status = text; Changed?.Invoke(this, EventArgs.Empty); }

    /// <summary>The instance ids of <paramref name="rowId"/> whose Show is in flight or queued.</summary>
    public IReadOnlyList<string> ShowsPending(string rowId)
    {
        lock (_showsInFlight) return _showsInFlight.Keys.Where(id => (RowOf(id)?.Id ?? "") == rowId).ToArray();
    }

    private Task<NativeGraphicsOperationResult> TrackShow(string instanceId, Func<Task<NativeGraphicsOperationResult>> show)
    {
        var task = show();
        lock (_showsInFlight) _showsInFlight[instanceId] = task;
        _ = task.ContinueWith(done => { lock (_showsInFlight) if (_showsInFlight.TryGetValue(instanceId, out var current) && ReferenceEquals(current, done)) _showsInFlight.Remove(instanceId); },
            CancellationToken.None, TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
        return task;
    }

    /// <summary>Queue the Hide of <paramref name="instanceIds"/> (Shows still pending) to run once each Show settles. A Show that
    /// was refused has nothing to hide (accepted no-op). A second toggle while one hide is already queued is refused on the row
    /// ("still changing"), so a triple press never ends in a surprise.</summary>
    public async Task<NativeGraphicsOperationResult> HideAfterShowAsync(string rowId, IReadOnlyList<string> instanceIds, CancellationToken cancellation = default)
    {
        var name = Row(rowId)?.Name ?? rowId;
        lock (_hidesQueued) if (!_hidesQueued.Add(rowId)) return RefuseOnRow(instanceIds.FirstOrDefault() ?? InstanceIdFor(rowId, ""), $"{name} is still changing. Press again in a moment.");
        try
        {
            NativeGraphicsOperationResult result = new() { Accepted = true, Reason = $"{name} was not shown, so there is nothing to hide." };
            foreach (var instanceId in instanceIds)
            {
                Task<NativeGraphicsOperationResult>? show; lock (_showsInFlight) show = _showsInFlight.GetValueOrDefault(instanceId);
                var shown = show is null ? null : await show;
                if (shown is { Accepted: false }) continue;
                result = await HideWhenOnProgramAsync(instanceId, cancellation);
                if (!result.Accepted) return result;
            }
            return result;
        }
        finally { lock (_hidesQueued) _hidesQueued.Remove(rowId); }
    }

    /// <summary>Hide an instance whose Show was just accepted. A Web page or Caption row hides at once (its host state already
    /// says it is up); a native instance is hidden as soon as the core reports it on Program or show-pending.</summary>
    private async Task<NativeGraphicsOperationResult> HideWhenOnProgramAsync(string instanceId, CancellationToken cancellation)
    {
        if (RowOf(instanceId) is { IsNonInstance: true }) return await PlayOutAsync(instanceId, cancellation);
        var until = _utcNow() + HideAfterShowWait;
        while (true)
        {
            if (_observe()?.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } instance && (instance.ProgramRevision > 0 || instance.ShowPending))
                return await PlayOutAsync(instanceId, cancellation);
            if (_utcNow() >= until) return RefuseOnRow(instanceId, "The graphic did not reach Program, so it was not hidden. Check Program and press again.");
            await _delay(TimeSpan.FromMilliseconds(50), cancellation);
        }
    }
}
