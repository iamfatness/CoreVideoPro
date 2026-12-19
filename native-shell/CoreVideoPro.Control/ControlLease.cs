namespace CoreVideoPro.Control;

/// <summary>Who sent a control request (remote protocol v0, section 1). A request with no client is
/// the LOCAL operator: the CVP machine itself (its UI, F-keys, loopback OSC/HTTP, Companion). Remote
/// clients come through the gateway, which always names them.</summary>
public sealed record ControlClient(string Id, string Name, string Role)
{
    public const string LocalId = "local";

    /// <summary>The operator at the CVP machine. Always outranks remote lease holders.</summary>
    public static ControlClient Local { get; } = new(LocalId, "CVP operator", "local");

    /// <summary>A caller with no client from a non-local transport (a LAN HTTP or OSC sender): covered by the lease.</summary>
    public static ControlClient AnonymousRemote { get; } = new("anonymous", "Network control", "");

    /// <summary>Only the <see cref="Local"/> instance itself: a client named "local" by a request body is not local
    /// (transports never build one; the HTTP router refuses the id).</summary>
    public bool IsLocal => ReferenceEquals(this, Local);

    /// <summary>True when <paramref name="id"/> is the reserved local id (refused from request bodies).</summary>
    public static bool IsReservedId(string? id) =>
        string.Equals(id?.Trim(), LocalId, StringComparison.OrdinalIgnoreCase) || string.Equals(id?.Trim(), "anonymous", StringComparison.OrdinalIgnoreCase);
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

    /// <summary>Actions that change nothing (they only answer with data). Explicit, never derived from a name pattern.</summary>
    public static IReadOnlySet<string> ReadOnlyActionIds { get; } = new HashSet<string>(StringComparer.Ordinal)
    {
        "scene.list", "qa.list", "zoom.speaker.status", "tiles.hands.state", "mukana.names.state",
        "graphics.playlist.list", "graphics.layout.list", "graphics.template.list", "graphics.strip",
    };

    /// <summary>The lease covers EVERY action except the explicit exemptions: reads (<see cref="ReadOnlyActionIds"/>),
    /// audio (<c>audio.*</c>: the A1 desk is not the switcher, contract section 1) and the lease actions themselves. An
    /// allow-list of exemptions, so a new Program-changing action is covered by default.</summary>
    public static bool IsSwitcherAction(string actionId) =>
        !IsReadOnlyAction(actionId) &&
        !actionId.StartsWith("audio.", StringComparison.Ordinal) &&
        !actionId.StartsWith("control.lease.", StringComparison.Ordinal);

    public static bool IsReadOnlyAction(string actionId) => ReadOnlyActionIds.Contains(actionId);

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
