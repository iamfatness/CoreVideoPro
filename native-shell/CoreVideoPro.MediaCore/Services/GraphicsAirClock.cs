namespace CoreVideoPro.MediaCore.Services;

/// <summary>Shell-observed time on air and auto-hide countdown. The core reports neither,
/// so this records when the shell FIRST SAW an instance on Program and the deadline the
/// shell itself armed (docs/reference/honest-reporting.md). Values are never invented:
/// an instance the shell has not observed on Program, or has no armed deadline for, is null.
/// Thread-safe (Observe runs on core callbacks, Armed on the playout gate).</summary>
public sealed class GraphicsAirClock(Func<DateTime> utcNow)
{
    private readonly object _lock = new();
    private readonly Dictionary<string, DateTime> _since = new(StringComparer.Ordinal);
    private readonly Dictionary<string, DateTime> _deadline = new(StringComparer.Ordinal);

    /// <summary>Feed the instance ids currently on Program. New ids start counting; ids that
    /// have left stop (their armed deadline goes with them).</summary>
    public void Observe(IEnumerable<string> onProgramInstanceIds)
    {
        var ids = onProgramInstanceIds.ToHashSet(StringComparer.Ordinal);
        lock (_lock) {
            foreach (var gone in _since.Keys.Where(k => !ids.Contains(k)).ToArray()) { _since.Remove(gone); _deadline.Remove(gone); }
            var now = utcNow();
            foreach (var id in ids) _since.TryAdd(id, now);
        }
    }

    /// <summary>The shell armed an auto-hide for this instance.</summary>
    public void Armed(string instanceId, DateTime deadlineUtc) { lock (_lock) _deadline[instanceId] = deadlineUtc; }

    /// <summary>The shell cancelled the auto-hide for this instance.</summary>
    public void Disarmed(string instanceId) { lock (_lock) _deadline.Remove(instanceId); }

    /// <summary>Core epoch changed: nothing observed before it is true any more.</summary>
    public void Reset() { lock (_lock) { _since.Clear(); _deadline.Clear(); } }

    public DateTime? OnAirSinceUtc(string instanceId) { lock (_lock) return _since.TryGetValue(instanceId, out var t) ? t : null; }
    public DateTime? DeadlineUtc(string instanceId) { lock (_lock) return _deadline.TryGetValue(instanceId, out var t) ? t : null; }

    public TimeSpan? OnAirFor(string instanceId) =>
        OnAirSinceUtc(instanceId) is { } since ? Max0(utcNow() - since) : null;

    public TimeSpan? HidesIn(string instanceId) =>
        DeadlineUtc(instanceId) is { } deadline ? Max0(deadline - utcNow()) : null;

    private static TimeSpan Max0(TimeSpan t) => t < TimeSpan.Zero ? TimeSpan.Zero : t;
}
