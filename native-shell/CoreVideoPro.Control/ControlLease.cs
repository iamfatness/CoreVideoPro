using System.Text.Json;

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
/// (acquire = takeover for local) and may release a remote holder's lease. Which actions it covers is the
/// registry's <see cref="ControlAction.Switcher"/> flag. Thread-safe; <see cref="Changed"/> is raised outside the lock.</summary>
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

    /// <summary>The lease rules CVP applies, advertised in every state (<see cref="ControlState.LeaseRules"/>) so the gateway and
    /// its pages apply the same ones. 1 (absent: v1.5.0 and older): every action but reads, audio and the lease actions. 2: the
    /// registry's <see cref="ControlAction.Switcher"/> flags and argument rules (owner ruling 2026-12-20).</summary>
    public const int RulesVersion = 2;

    private static readonly Lazy<IReadOnlySet<string>> Reads = new(() =>
        ControlActionRegistry.Actions.Where(a => a.ReadOnly).Select(a => a.Id).ToHashSet(StringComparer.Ordinal));

    /// <summary>Actions that change nothing (they only answer with data): the registry's <see cref="ControlAction.ReadOnly"/> flag.</summary>
    public static IReadOnlySet<string> ReadOnlyActionIds => Reads.Value;

    /// <summary>The lease covers an action whose registry entry says <see cref="ControlAction.Switcher"/> (the default), or one call
    /// of an exempt action whose arguments match <see cref="ControlAction.SwitcherWhen"/>; never a read. One source: the registry,
    /// exported in contracts/control.manifest.json, from which the gateway and the pages are generated.
    /// <paramref name="boundArgs"/> null judges the action alone (its flag).</summary>
    public static bool IsSwitcherAction(ControlAction action, IReadOnlyList<object?>? boundArgs = null)
    {
        if (action.ReadOnly) return false;
        if (action.Switcher) return true;
        if (boundArgs is null || action.SwitcherWhen is not { Count: > 0 } rules) return false;
        foreach (var rule in rules)
            if (Matches(action, rule, boundArgs)) return true;
        return false;
    }

    /// <summary>By id; an id the registry does not know is covered (a new action is covered by default).</summary>
    public static bool IsSwitcherAction(string actionId, IReadOnlyList<object?>? boundArgs = null) =>
        ControlActionRegistry.TryGet(actionId, out var action) ? IsSwitcherAction(action, boundArgs) : true;

    private static bool Matches(ControlAction action, ControlLeaseCondition rule, IReadOnlyList<object?> boundArgs)
    {
        var index = -1;
        for (var i = 0; i < action.Params.Count; i++)
            if (string.Equals(action.Params[i].Name, rule.Param, StringComparison.Ordinal)) index = i;
        if (index < 0 || index >= boundArgs.Count || boundArgs[index] is not string text) return true;  // unreadable: covered
        try
        {
            using var doc = JsonDocument.Parse(text);
            if (doc.RootElement.ValueKind != JsonValueKind.Object) return true;
            if (!doc.RootElement.TryGetProperty(rule.Field, out var value)) return false;
            var present = value.ValueKind switch
            {
                JsonValueKind.Null or JsonValueKind.Undefined or JsonValueKind.False => false,
                JsonValueKind.String => value.GetString() is { Length: > 0 },
                JsonValueKind.Array => value.GetArrayLength() > 0,
                _ => true,
            };
            if (!present) return false;
            return rule.Values is null || (value.ValueKind == JsonValueKind.String && rule.Values.Contains(value.GetString()!));
        }
        catch (JsonException)
        {
            return true;
        }
    }

    public static bool IsReadOnlyAction(string actionId) => ReadOnlyActionIds.Contains(actionId);

    /// <summary>Null when <paramref name="client"/> may run <paramref name="actionId"/>, else <see cref="LeaseHeldError"/>.</summary>
    public string? Refusal(string actionId, ControlClient? client, IReadOnlyList<object?>? boundArgs = null)
    {
        var caller = client ?? ControlClient.Local;
        if (caller.IsLocal || !IsSwitcherAction(actionId, boundArgs ?? [])) return null;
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
