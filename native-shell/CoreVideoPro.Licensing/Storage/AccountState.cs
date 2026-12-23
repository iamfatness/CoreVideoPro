using System.Text;

namespace CoreVideoPro.Licensing;

/// <summary>
/// <c>account.json</c> (contract P1): <c>{v:1, origin, issuer, machine_id, org:{id,name}, show:{id,name,slug}|null, kind, product,
/// key_name, signed_in_by:"device"|"enrolment", lease, refresh:"dpapi:…", refresh_in_flight:{sent_at, retry_used}|null, possibly_spent?, signed_out_reason?}</c>.
/// <see cref="Refresh"/> is the protected blob (<c>"dpapi:"</c> + base64), never the credential; it is null once the credential is
/// dropped. <see cref="ToString"/> redacts it.
/// </summary>
public sealed record AccountState(
    int V,
    string Origin,
    string Issuer,
    string MachineId,
    AccountOrg Org,
    AccountShow? Show,
    string Kind,
    string Product,
    string KeyName,
    string SignedInBy,
    string Lease,
    string? Refresh,
    RefreshInFlight? RefreshInFlight)
{
    public const int CurrentVersion = 1;

    /// <summary>
    /// <c>possibly_spent</c> (Task 3 fix round 2): the platform may already have rotated <see cref="Refresh"/> (two ambiguous R40
    /// answers in a row, or an R40 in flight past the retry window). The credential is kept but quarantined: it is presented again only
    /// after the platform answers a reachability probe, one presentation per probe. Absent in the file means false.
    /// </summary>
    public bool PossiblySpent { get; init; }

    /// <summary>
    /// <c>signed_out_reason</c> (L1 landing fix I2): why the credential was dropped (<c>invalid_grant</c>, <c>machine-revoked</c>,
    /// <c>org-suspended</c>, <c>refresh-reuse</c>, ...), so the reason survives a restart for the launch gate. Written with the
    /// drop, cleared by a successful refresh. A short code, never a secret. Absent means none.
    /// </summary>
    public string? SignedOutReason { get; init; }

    private bool PrintMembers(StringBuilder b)
    {
        b.Append($"V = {V}, Origin = {Origin}, Issuer = {Issuer}, MachineId = {MachineId}, Org = {Org}, Show = {Show?.ToString() ?? "null"}, ");
        b.Append($"Kind = {Kind}, Product = {Product}, KeyName = {KeyName}, SignedInBy = {SignedInBy}, Lease = <{Lease.Length} chars>, ");
        b.Append($"Refresh = {(Refresh is null ? "null" : "<redacted>")}, RefreshInFlight = {RefreshInFlight?.ToString() ?? "null"}, PossiblySpent = {PossiblySpent}, SignedOutReason = {SignedOutReason ?? "null"}");
        return true;
    }
}

public sealed record AccountOrg(string Id, string Name);

public sealed record AccountShow(string Id, string Name, string Slug);

/// <summary>An R40 refresh request was sent at <see cref="SentAt"/> and its answer not yet saved (Review Focus 1).</summary>
public sealed record RefreshInFlight(DateTimeOffset SentAt, bool RetryUsed);

/// <summary>
/// What <see cref="AccountStore.Load"/> found. Both null: no account (signed out, never signed in). <see cref="Unreadable"/> set:
/// an account file exists but cannot be used (signed out with that reason, which names no secret); <see cref="State"/> is then null.
/// <see cref="ReadFailed"/>: the file could not be read at all (an <see cref="System.IO.IOException"/>, such as a sharing violation
/// while another writer replaces it), which may succeed a moment later; a damaged or unsupported file never sets it (landing L3 M-1).
/// </summary>
public sealed record AccountLoad(AccountState? State, string? Unreadable, bool ReadFailed = false);
