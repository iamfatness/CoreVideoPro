namespace CoreVideoPro.Control;

/// <summary>Who sent a control request (remote protocol v0, section 1). A request with no client is
/// the LOCAL operator: the CVP machine itself (its UI, F-keys, loopback OSC/HTTP, Companion). Remote
/// clients come through the gateway, which always names them.</summary>
public sealed record ControlClient(string Id, string Name, string Role)
{
    public const string LocalId = "local";

    /// <summary>The operator at the CVP machine. Always outranks remote lease holders.</summary>
    public static ControlClient Local { get; } = new(LocalId, "CVP operator", "local");

    /// <summary>A caller with no client from a non-local transport (a LAN HTTP or OSC sender), named by transport and
    /// address (<c>anonymous:http:192.168.1.20</c>) so state and logs say who it was. Covered by the lease, and it can
    /// never hold the lease: an address is not an identity (NAT, two tools on one PC), so one anonymous tool's lease
    /// would silently belong to every other one.</summary>
    public static ControlClient Anonymous(string transport, string? address) =>
        new($"{AnonymousPrefix}{transport}:{(string.IsNullOrWhiteSpace(address) ? "unknown" : address)}", $"Network control ({transport} {address ?? "unknown"})", "");

    public const string AnonymousPrefix = "anonymous:";

    public bool IsAnonymous => Id.StartsWith(AnonymousPrefix, StringComparison.Ordinal);

    /// <summary>Only the <see cref="Local"/> instance itself: a client named "local" by a request body is not local
    /// (transports never build one; the HTTP router refuses the id).</summary>
    public bool IsLocal => ReferenceEquals(this, Local);

    /// <summary>True when <paramref name="id"/> is the reserved local id (refused from request bodies).</summary>
    public static bool IsReservedId(string? id) =>
        string.Equals(id?.Trim(), LocalId, StringComparison.OrdinalIgnoreCase) ||
        (id?.Trim().StartsWith("anonymous", StringComparison.OrdinalIgnoreCase) ?? false);
}

/// <summary><c>state.lease</c>: who holds the switcher, since when, and whether it is the local operator.</summary>
public sealed record ControlLeaseState(string HolderId, string HolderName, string Role, DateTimeOffset Since, bool Local);

/// <summary>The switcher lease (remote protocol v0, section 1). One holder at a time. While a lease is
/// held, a SWITCHER action (<see cref="IsSwitcherAction"/>) from any other remote client fails with
/// <see cref="LeaseHeldError"/>. The local operator is never blocked, may take the lease at any time
/// (acquire = takeover for local) and may release a remote holder's lease. Audio, graphics and Q&amp;A
/// actions are outside the lease (<see cref="LeaseExemptPrefixes"/>). Thread-safe; <see cref="Changed"/>
/// is raised outside the lock.</summary>
public sealed class ControlLease
{
    public const string LeaseHeldError = "lease-held";
    public const string NotHolderError = "not-holder";
    /// <summary>An anonymous network caller (no client) cannot acquire or take over the lease.</summary>
    public const string LeaseNeedsIdentityError = "lease-needs-identity";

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

    /// <summary>Namespaces outside the lease. <c>audio.*</c>: the A1 desk is not the switcher (contract section 1).
    /// <c>control.lease.*</c>: the lease actions themselves. <c>graphics.*</c>, <c>qa.*</c> and <c>ohg.gfx.*</c> (the
    /// Q&amp;A question and headline rows): graphics are not switcher actions (owner ruling 2026-12-20), so a graphics
    /// operator fires them while a TD holds the switcher. Roles still decide who may. The graphics actions that drive
    /// the switcher stay covered (<see cref="SwitcherGraphicsActionIds"/>).</summary>
    public static IReadOnlyList<string> LeaseExemptPrefixes { get; } = ["audio.", "control.lease.", "graphics.", "qa.", "ohg.gfx."];

    /// <summary>Graphics actions that change the switcher, so the lease still covers them although they sit in
    /// <c>graphics.*</c>: a shot layout cues its scene to Preview (<c>graphics.layout.cue</c>) and Takes
    /// (<c>graphics.layout.take</c>), <c>graphics.layout.cancel</c> cancels that cue, and <c>graphics.cut.ties</c> arms
    /// what the next cut does. Explicit, never derived from a name pattern.</summary>
    public static IReadOnlySet<string> SwitcherGraphicsActionIds { get; } = new HashSet<string>(StringComparer.Ordinal)
    {
        "graphics.layout.cue", "graphics.layout.take", "graphics.layout.cancel", "graphics.cut.ties",
    };

    /// <summary>The lease covers EVERY action except the explicit exemptions: reads (<see cref="ReadOnlyActionIds"/>)
    /// and the <see cref="LeaseExemptPrefixes"/> namespaces, less <see cref="SwitcherGraphicsActionIds"/>. An allow-list
    /// of exemptions, so a new Program-changing action outside those namespaces is covered by default.</summary>
    public static bool IsSwitcherAction(string actionId)
    {
        if (IsReadOnlyAction(actionId)) return false;
        if (SwitcherGraphicsActionIds.Contains(actionId)) return true;
        foreach (var prefix in LeaseExemptPrefixes)
            if (actionId.StartsWith(prefix, StringComparison.Ordinal)) return false;
        return true;
    }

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
        if (caller.IsAnonymous) return LeaseNeedsIdentityError;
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

    /// <summary>The caller becomes the holder (shown to both sides through state.lease). Always succeeds, except for an
    /// anonymous network caller (<see cref="LeaseNeedsIdentityError"/>).</summary>
    public string? Takeover(ControlClient? client)
    {
        var caller = client ?? ControlClient.Local;
        if (caller.IsAnonymous) return LeaseNeedsIdentityError;
        lock (_gate) _current = NewState(caller);
        Changed?.Invoke(this, EventArgs.Empty);
        return null;
    }

    private ControlLeaseState NewState(ControlClient caller) =>
        new(caller.Id, caller.Name, caller.Role, _time.GetUtcNow(), caller.IsLocal);
}
