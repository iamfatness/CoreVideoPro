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
    /// <summary>A remote role that can never hold the switcher (GFX) made a call whose target drives it (a Tile names or scene-tied
    /// graphic): refused whether or not the lease is held.</summary>
    public const string NeedsSwitcherError = "needs-switcher";

    /// <summary>The target of a call could not be resolved (the UI did not answer, the show was changing): refused, honestly and
    /// retryably, never guessed either way.</summary>
    public const string TargetUnknownError = "target-unknown";

    /// <summary>The gateway roles that may hold the switcher: generated from services/remote-gateway/role-table.json (the roles allowed
    /// <c>control.lease.*</c>; <see cref="ControlSwitcherRoles"/>). A remote caller with any other non-empty role never runs a
    /// target-covered call. Callers without a role (LAN tools) follow the lease.</summary>
    public static IReadOnlySet<string> SwitcherRoles { get; } = new HashSet<string>(ControlSwitcherRoles.Roles, StringComparer.Ordinal);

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
    /// registry's <see cref="ControlAction.Switcher"/> flags and content allow-lists (owner ruling 2026-12-20).</summary>
    public const int RulesVersion = 2;

    private static readonly Lazy<IReadOnlySet<string>> Reads = new(() =>
        ControlActionRegistry.Actions.Where(a => a.ReadOnly).Select(a => a.Id).ToHashSet(StringComparer.Ordinal));

    /// <summary>Actions that change nothing (they only answer with data): the registry's <see cref="ControlAction.ReadOnly"/> flag.</summary>
    public static IReadOnlySet<string> ReadOnlyActionIds => Reads.Value;

    /// <summary>The lease covers an action whose entry says <see cref="ControlAction.Switcher"/> (the default); an exempt action with
    /// <see cref="ControlAction.ExemptFields"/> only when the call carries nothing but those content fields; never a read. One source:
    /// the action's own entry (the registry, or a provider's action through the catalog), exported in contracts/control.manifest.json,
    /// from which the gateway and the pages are generated. <paramref name="boundArgs"/> null judges the action alone.</summary>
    /// <param name="rawArgCount">How many arguments the caller sent before binding (the binder drops extras): more than the action
    /// takes covers a positional exempt call.</param>
    public static bool IsSwitcherAction(ControlAction action, IReadOnlyList<object?>? boundArgs = null, int? rawArgCount = null)
    {
        if (action.ReadOnly) return false;
        if (action.Switcher) return true;
        if (action.ExemptFields is not { } fields) return false;
        if (boundArgs is null) return true;
        return action.ExemptParam is null
            ? !OnlyExemptValues(action, fields, boundArgs, rawArgCount)
            : !OnlyContentFields(action, fields, boundArgs);
    }

    // A positional exempt action: no more arguments than it takes, and each listed value among its allowed values.
    private static bool OnlyExemptValues(ControlAction action, IReadOnlyList<ControlExemptField> fields, IReadOnlyList<object?> boundArgs, int? rawArgCount)
    {
        if (rawArgCount is { } raw && raw > action.Params.Count) return false;
        for (var i = 0; i < action.Params.Count; i++)
        {
            var field = fields.FirstOrDefault(f => string.Equals(f.Name, action.Params[i].Name, StringComparison.Ordinal));
            var value = i < boundArgs.Count ? boundArgs[i] : null;
            if (field is null) { if (value is not null) return false; continue; }
            if (field.Values is { } values && value is not null && !(value is string text && values.Contains(text))) return false;
        }

        return true;
    }

    /// <summary>By id, looked up in <paramref name="catalog"/> (the registry plus providers; the static registry when null), the same
    /// lookup the manifest is built from. An id nobody knows is covered (a new action is covered by default).</summary>
    public static bool IsSwitcherAction(string actionId, IReadOnlyList<object?>? boundArgs = null, ControlCatalog? catalog = null, int? rawArgCount = null) =>
        (catalog ?? ControlCatalog.StaticOnly).TryGet(actionId, out var action) ? IsSwitcherAction(action, boundArgs, rawArgCount) : true;

    private static bool OnlyContentFields(ControlAction action, IReadOnlyList<ControlExemptField> fields, IReadOnlyList<object?> boundArgs)
    {
        var index = -1;
        for (var i = 0; i < action.Params.Count; i++)
            if (string.Equals(action.Params[i].Name, action.ExemptParam, StringComparison.Ordinal)) index = i;
        if (index < 0 || index >= boundArgs.Count || boundArgs[index] is not string text) return false;
        try
        {
            using var doc = JsonDocument.Parse(text);
            if (doc.RootElement.ValueKind != JsonValueKind.Object) return false;
            foreach (var property in doc.RootElement.EnumerateObject())
            {
                var field = fields.FirstOrDefault(f => string.Equals(f.Name, property.Name, StringComparison.Ordinal));
                if (field is null) return false;  // any other field, known or not, covers the call
                if (field.Values is { } values &&
                    !(property.Value.ValueKind == JsonValueKind.String && values.Contains(property.Value.GetString()!))) return false;
            }

            return true;
        }
        catch (JsonException)
        {
            return false;
        }
    }

    /// <summary>A read, looked up in <paramref name="catalog"/> (the registry plus providers; the static registry when null): the same
    /// one lookup as <see cref="IsSwitcherAction(string, IReadOnlyList{object?}?, ControlCatalog?, int?)"/>.</summary>
    public static bool IsReadOnlyAction(string actionId, ControlCatalog? catalog = null) =>
        (catalog ?? ControlCatalog.StaticOnly).TryGet(actionId, out var action) && action.ReadOnly;

    /// <summary>True when a remote <paramref name="client"/> is not the holder of a held lease: only then can a call be lease-held.</summary>
    public bool HeldByAnother(ControlClient? client)
    {
        var caller = client ?? ControlClient.Local;
        if (caller.IsLocal) return false;
        var holder = Current;
        return holder is not null && !string.Equals(holder.HolderId, caller.Id, StringComparison.Ordinal);
    }

    /// <summary>Null when <paramref name="client"/> may run <paramref name="actionId"/>, else <see cref="LeaseHeldError"/>.</summary>
    /// <param name="boundArgs">The call's bound arguments. Null is judged covered (fail closed): only a real argument list can earn an
    /// exemption; a read never needs one.</param>
    /// <param name="targetDrivesSwitcher">True when the surface resolved this call's target as one that drives the switcher.</param>
    /// <param name="snapshot">The lease read once for this call (before the target was resolved), so the decision never mixes two
    /// lease states; null reads it now.</param>
    /// <param name="covered">The call's own coverage when the caller already computed it (once per call); null computes it here.</param>
    public string? Refusal(string actionId, ControlClient? client, IReadOnlyList<object?>? boundArgs = null, ControlCatalog? catalog = null,
        int? rawArgCount = null, bool targetDrivesSwitcher = false, LeaseSnapshot? snapshot = null, bool? covered = null)
    {
        var caller = client ?? ControlClient.Local;
        if (caller.IsLocal || IsReadOnlyAction(actionId, catalog)) return null;
        covered ??= boundArgs is null || IsSwitcherAction(actionId, boundArgs, catalog, rawArgCount);
        if (covered == false && targetDrivesSwitcher && caller.Role.Length > 0 && !SwitcherRoles.Contains(caller.Role)) return NeedsSwitcherError;
        if (covered == false && !targetDrivesSwitcher) return null;
        var holder = (snapshot ?? Snapshot()).Holder;
        return holder is null || string.Equals(holder.HolderId, caller.Id, StringComparison.Ordinal) ? null : LeaseHeldError;
    }

    /// <summary>One read of the lease, taken before any await so a decision is made on a single lease state.</summary>
    public LeaseSnapshot Snapshot() => new(Current);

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

    /// <summary>The local operator frees the lease only if <paramref name="holderId"/> still holds it (the Studio Remote flyout's
    /// Release on one person's row): one check-and-clear under the lease lock, so a lease that moved to someone else in between is
    /// never cleared by a press aimed at the previous holder. True when it was released.</summary>
    public bool ReleaseHolder(string holderId)
    {
        if (string.IsNullOrEmpty(holderId)) return false;
        lock (_gate)
        {
            if (_current is null || !string.Equals(_current.HolderId, holderId, StringComparison.Ordinal)) return false;
            _current = null;
        }
        Changed?.Invoke(this, EventArgs.Empty);
        return true;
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

/// <summary>The lease as one call saw it (<see cref="ControlLease.Snapshot"/>).</summary>
public sealed record LeaseSnapshot(ControlLeaseState? Holder);
