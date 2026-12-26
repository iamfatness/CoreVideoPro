namespace CoreVideoPro.MediaCore.Services;

// Admit a timer tick before it can block on application monitors. Reset retires
// queued callbacks without overlapping old and new in-flight generations.
internal sealed class SingleFlightTimerWork
{
    private int _inFlight;
    private long _generation;
    public long Reset() => Interlocked.Increment(ref _generation);
    public long CurrentGeneration => Volatile.Read(ref _generation);
    /// <returns>True when this call was admitted (it owned the slot, whether or not the work ran), false
    /// when the generation was stale or other work was in flight. #1616: an owner that re-checks a
    /// request flag after an admitted run closes the lost wakeup of a request turned away mid-release.</returns>
    public async Task<bool> RunAsync(long generation, Func<Task> work)
    {
        if (generation != Volatile.Read(ref _generation) || Interlocked.CompareExchange(ref _inFlight, 1, 0) != 0) return false;
        try { if (generation == Volatile.Read(ref _generation)) await work().ConfigureAwait(false); }
        // A full fence (not Volatile.Write): the owner's later read of a request flag must not move before this release.
        finally { Interlocked.Exchange(ref _inFlight, 0); }
        return true;
    }
}
