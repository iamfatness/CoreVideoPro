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
    /// <summary>P2 Task 6 (the P1 I2 carry-over): instances whose Show was accepted but which the core has not yet reported
    /// on Program (or held), with when the Show was accepted. A toggle in that window means hide-after-show, never a replay.</summary>
    private readonly Dictionary<string, (DateTime At, string Epoch)> _showsAwaitingProgram = new(StringComparer.Ordinal);
    /// <summary>How long a hide-after-show waits for the shown instance to appear on Program before it gives up.</summary>
    public static readonly TimeSpan HideAfterShowWait = TimeSpan.FromSeconds(3);

    /// <summary>A status line from an operator path that changed nothing (a confirmation another dialog blocked): the rail footer
    /// and the playlist status show it, so the gesture is never a silent no-op.</summary>
    public void ReportStatus(string text) { Status = text; Changed?.Invoke(this, EventArgs.Empty); }

    /// <summary>The instance ids of <paramref name="rowId"/> that count as showing: the Show is in flight or queued, or it was
    /// accepted and the core has not yet reported the instance on Program (or held, or refused).</summary>
    public IReadOnlyList<string> ShowsPending(string rowId)
    {
        lock (_showsInFlight)
        {
            ExpireAwaiting(_observedGraphics ?? _observe());
            return _showsInFlight.Keys.Concat(_showsAwaitingProgram.Keys).Distinct(StringComparer.Ordinal).Where(id => (RowOf(id)?.Id ?? "") == rowId).ToArray();
        }
    }

    private Task<NativeGraphicsOperationResult> TrackShow(string instanceId, Func<Task<NativeGraphicsOperationResult>> show)
    {
        var task = show();
        lock (_showsInFlight) _showsInFlight[instanceId] = task;
        _ = task.ContinueWith(done => {
            lock (_showsInFlight)
            {
                if (!_showsInFlight.TryGetValue(instanceId, out var current) || !ReferenceEquals(current, done)) return;
                // An accepted native Show keeps counting as showing until the core reports it (no gap between the two sets).
                if (done.IsCompletedSuccessfully && done.Result.Accepted && RowOf(instanceId) is not { IsNonInstance: true })
                    _showsAwaitingProgram[instanceId] = (_utcNow(), _epoch);
                _showsInFlight.Remove(instanceId);
            }
            if (_observe() is { } state) SettleShows(state);
        }, CancellationToken.None, TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
        return task;
    }

    /// <summary>Drop the awaiting Shows the core has answered: on Program, held by a slot rule, slot-refused, gone, or from an
    /// older core epoch. A Show unanswered after <see cref="HideAfterShowWait"/> (and not reported show-pending) stops counting
    /// too, so a lost snapshot never leaves a row stuck as showing.</summary>
    private void SettleShows(NativeGraphicsState state)
    {
        lock (_showsInFlight)
        {
            if (_showsAwaitingProgram.Count == 0) return;
            foreach (var (id, pending) in _showsAwaitingProgram.ToArray())
            {
                var instance = state.Instances.FirstOrDefault(i => i.InstanceId == id);
                if (instance is null || pending.Epoch != state.CoreEpoch || IsOnProgram(instance) || IsHeld(instance) || instance.SlotRefusal.Length > 0)
                    _showsAwaitingProgram.Remove(id);
            }
            ExpireAwaiting(state);
        }
    }

    /// <summary>Time expiry covers only a Show the core reports nothing about: while the core still reports the instance
    /// show-pending (it will present when ready), the Show keeps counting as showing.</summary>
    private void ExpireAwaiting(NativeGraphicsState? state)
    {
        var now = _utcNow();
        foreach (var (id, pending) in _showsAwaitingProgram.ToArray())
            if (now - pending.At >= HideAfterShowWait && state?.Instances.FirstOrDefault(i => i.InstanceId == id) is not { ShowPending: true })
                _showsAwaitingProgram.Remove(id);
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
            if (IsTileNamesRow(Row(rowId) ?? new())) {
                // The group Show is one tracked task per row; once it settles, the Hide is one group trigger.
                Task<NativeGraphicsOperationResult>? groupShow; lock (_showsInFlight) groupShow = _showsInFlight.GetValueOrDefault(InstanceIdFor(rowId, ""));
                if (groupShow is not null && await groupShow is { Accepted: false }) return new() { Accepted = true, Reason = $"{name} was not shown, so there is nothing to hide." };
                return await HideTileNamesAsync(rowId, cancellation);
            }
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
            if (_observe()?.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } instance && (instance.ProgramRevision > 0 || instance.ShowPending || instance.Visibility == "waiting-for-slot"))
                return await PlayOutAsync(instanceId, cancellation);
            if (_utcNow() >= until) return RefuseOnRow(instanceId, "The graphic did not reach Program, so it was not hidden. Check Program and press again.");
            await _delay(TimeSpan.FromMilliseconds(50), cancellation);
        }
    }
}
