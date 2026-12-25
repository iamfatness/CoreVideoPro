namespace CoreVideoPro.Control;

/// <summary>One control action a remote client (the gateway's crew) ran: when, who and a short label such as
/// <c>Take · Solo A</c>.</summary>
public sealed record ControlRemoteAction(DateTimeOffset At, string ClientId, string ClientName, string Role, string ActionId, string Label);

/// <summary>The last few control actions remote clients ran, newest first, kept in memory only (the Studio Remote flyout's
/// LAST REMOTE ACTIONS). A small fixed ring: recording never allocates beyond <see cref="Capacity"/> entries and never blocks
/// for long. Thread-safe; <see cref="Changed"/> is raised outside the lock on the recording thread.</summary>
public sealed class ControlRemoteActionLog
{
    public const int DefaultCapacity = 8;

    private readonly object _gate = new();
    private readonly ControlRemoteAction[] _ring;
    private int _next;
    private int _count;

    public ControlRemoteActionLog(int capacity = DefaultCapacity)
    {
        if (capacity < 1) throw new ArgumentOutOfRangeException(nameof(capacity));
        _ring = new ControlRemoteAction[capacity];
    }

    public int Capacity => _ring.Length;

    public event EventHandler? Changed;

    /// <summary>The same person repeating the same action within this window (an A1 fader drag, a held nudge) updates the
    /// newest entry's time instead of filling the ring.</summary>
    public static readonly TimeSpan RepeatWindow = TimeSpan.FromSeconds(2);

    /// <summary>Records an action that ran for <paramref name="client"/>. The local operator (null or
    /// <see cref="ControlClient.Local"/>) and an anonymous caller are not recorded. Returns true when recorded.</summary>
    public bool Record(ControlClient? client, string actionId, string label, DateTimeOffset at)
    {
        if (client is null || client.IsLocal || client.IsAnonymous || string.IsNullOrWhiteSpace(actionId)) return false;
        var entry = new ControlRemoteAction(at, client.Id, client.Name, client.Role, actionId,
            string.IsNullOrWhiteSpace(label) ? actionId : label.Trim());
        lock (_gate)
        {
            var newest = (_next - 1 + _ring.Length) % _ring.Length;
            if (_count > 0 && _ring[newest] is { } last && last.ClientId == entry.ClientId && last.ActionId == entry.ActionId &&
                last.Label == entry.Label && entry.At - last.At <= RepeatWindow && entry.At >= last.At)
            {
                _ring[newest] = entry;
            }
            else
            {
                _ring[_next] = entry;
                _next = (_next + 1) % _ring.Length;
                if (_count < _ring.Length) _count++;
            }
        }
        Changed?.Invoke(this, EventArgs.Empty);
        return true;
    }

    /// <summary>Newest first, at most <paramref name="max"/> entries.</summary>
    public IReadOnlyList<ControlRemoteAction> Recent(int max = DefaultCapacity)
    {
        lock (_gate)
        {
            var take = Math.Clamp(max, 0, _count);
            var list = new ControlRemoteAction[take];
            for (var i = 0; i < take; i++)
            {
                list[i] = _ring[(_next - 1 - i + _ring.Length * 2) % _ring.Length];
            }
            return list;
        }
    }
}
