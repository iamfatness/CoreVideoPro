namespace CoreVideoPro.Control;

/// <summary>Who sent a control request (remote protocol v0, section 1). A request with no client is
/// the LOCAL operator: the CVP machine itself (its UI, F-keys, loopback OSC/HTTP, Companion). Remote
/// clients come through the gateway, which always names them.</summary>
public sealed record ControlClient(string Id, string Name, string Role)
{
    public const string LocalId = "local";

    /// <summary>The operator at the CVP machine. Always outranks remote lease holders.</summary>
    public static ControlClient Local { get; } = new(LocalId, "CVP operator", "local");

    public bool IsLocal => string.Equals(Id, LocalId, StringComparison.Ordinal);
}

/// <summary><c>state.lease</c>: who holds the switcher, since when, and whether it is the local operator.</summary>
public sealed record ControlLeaseState(string HolderId, string HolderName, string Role, DateTimeOffset Since, bool Local);

/// <summary>The switcher lease (remote protocol v0, section 1). One holder at a time. While a lease is
/// held, a SWITCHER action (<see cref="IsSwitcherAction"/>) from any other remote client fails with
/// <see cref="LeaseHeldError"/>. The local operator is never blocked, may take the lease at any time
/// (acquire = takeover for local) and may release a remote holder's lease. Audio actions are outside
/// the lease. Thread-safe; <see cref="Changed"/> is raised outside the lock.</summary>
public sealed class ControlLease
{
    public const string LeaseHeldError = "lease-held";
    public const string NotHolderError = "not-holder";

    private readonly object _gate = new();
    private readonly TimeProvider _time;
    private ControlLeaseState? _current;

    public ControlLease(TimeProvider? time = null) => _time = time ?? TimeProvider.System;

    public event EventHandler? Changed;

    public ControlLeaseState? Current
    {
        get { lock (_gate) return _current; }
    }

    /// <summary>The ids the lease covers: transport.*, scene.*, input.preview/program, graphics.*,
    /// qa.* (contract), and the legacy ohg.gfx.* Q&amp;A/Headline in/out ids, which do exactly what qa.in/out do.</summary>
    public static bool IsSwitcherAction(string actionId) =>
        !IsReadOnlyAction(actionId) && (
        actionId.StartsWith("transport.", StringComparison.Ordinal) ||
        actionId.StartsWith("scene.", StringComparison.Ordinal) ||
        actionId.StartsWith("graphics.", StringComparison.Ordinal) ||
        actionId.StartsWith("qa.", StringComparison.Ordinal) ||
        actionId.StartsWith("ohg.gfx.", StringComparison.Ordinal) ||
        actionId is "input.preview" or "input.program");

    /// <summary>Reads that change nothing are never blocked by the lease: every <c>*.list</c>, <c>*.state</c> and
    /// <c>*.status</c> action, and <c>graphics.strip</c>.</summary>
    public static bool IsReadOnlyAction(string actionId) =>
        actionId.EndsWith(".list", StringComparison.Ordinal) ||
        actionId.EndsWith(".state", StringComparison.Ordinal) ||
        actionId.EndsWith(".status", StringComparison.Ordinal) ||
        actionId is "graphics.strip";

    /// <summary>Null when <paramref name="client"/> may run <paramref name="actionId"/>, else <see cref="LeaseHeldError"/>.</summary>
    public string? Refusal(string actionId, ControlClient? client)
    {
        var caller = client ?? ControlClient.Local;
        if (caller.IsLocal || !IsSwitcherAction(actionId)) return null;
        var holder = Current;
        return holder is null || string.Equals(holder.HolderId, caller.Id, StringComparison.Ordinal) ? null : LeaseHeldError;
    }

    /// <summary>Succeeds when the lease is free or already the caller's. The local operator always succeeds.</summary>
    public string? Acquire(ControlClient? client)
    {
        var caller = client ?? ControlClient.Local;
        bool changed;
        lock (_gate)
        {
            if (_current is not null && !string.Equals(_current.HolderId, caller.Id, StringComparison.Ordinal) && !caller.IsLocal)
                return LeaseHeldError;
            changed = _current is null || !string.Equals(_current.HolderId, caller.Id, StringComparison.Ordinal);
            if (changed) _current = NewState(caller);
        }
        if (changed) Changed?.Invoke(this, EventArgs.Empty);
        return null;
    }

    /// <summary>Frees the lease. A no-op success when free. A remote client may release only its own lease; the local operator may release any.</summary>
    public string? Release(ControlClient? client)
    {
        var caller = client ?? ControlClient.Local;
        lock (_gate)
        {
            if (_current is null) return null;
            if (!caller.IsLocal && !string.Equals(_current.HolderId, caller.Id, StringComparison.Ordinal)) return NotHolderError;
            _current = null;
        }
        Changed?.Invoke(this, EventArgs.Empty);
        return null;
    }

    /// <summary>Always succeeds: the caller becomes the holder (shown to both sides through state.lease).</summary>
    public void Takeover(ControlClient? client)
    {
        var caller = client ?? ControlClient.Local;
        lock (_gate) _current = NewState(caller);
        Changed?.Invoke(this, EventArgs.Empty);
    }

    private ControlLeaseState NewState(ControlClient caller) =>
        new(caller.Id, caller.Name, caller.Role, _time.GetUtcNow(), caller.IsLocal);
}
