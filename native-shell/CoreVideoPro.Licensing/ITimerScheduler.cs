namespace CoreVideoPro.Licensing;

/// <summary>
/// One-shot timers for the licence service: the renewal tick, the backoff, the per-call budget and the device-flow poll interval.
/// Callbacks run off the caller's thread. Disposing the handle cancels a timer that has not fired. Tests use a fake driven by a
/// hand-moved clock.
/// </summary>
public interface ITimerScheduler
{
    IDisposable Schedule(TimeSpan due, Func<Task> callback);
}

/// <summary>The production scheduler: <see cref="TimeProvider"/> timers whose callbacks run on the thread pool.</summary>
public sealed class TimeProviderTimerScheduler(TimeProvider? time = null) : ITimerScheduler
{
    private readonly TimeProvider _time = time ?? TimeProvider.System;

    public IDisposable Schedule(TimeSpan due, Func<Task> callback)
    {
        ArgumentNullException.ThrowIfNull(callback);
        var fired = 0;
        return _time.CreateTimer(_ =>
        {
            if (Interlocked.Exchange(ref fired, 1) != 0) return;
            _ = Task.Run(async () =>
            {
                try
                {
                    await callback().ConfigureAwait(false);
                }
                catch (Exception)
                {
                    // A timer callback never takes the process down; the service's own callbacks catch everything already.
                }
            });
        }, null, due < TimeSpan.Zero ? TimeSpan.Zero : due, Timeout.InfiniteTimeSpan);
    }
}
