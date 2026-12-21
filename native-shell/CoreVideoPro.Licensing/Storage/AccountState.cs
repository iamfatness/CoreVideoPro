using System.Text;

namespace CoreVideoPro.Licensing;

/// <summary>
/// <c>account.json</c> (contract P1): <c>{v:1, origin, issuer, machine_id, org:{id,name}, show:{id,name,slug}|null, kind, product,
/// key_name, signed_in_by:"device"|"enrolment", lease, refresh:"dpapi:…", refresh_in_flight:{sent_at, retry_used}|null}</c>.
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

    private bool PrintMembers(StringBuilder b)
    {
        b.Append($"V = {V}, Origin = {Origin}, Issuer = {Issuer}, MachineId = {MachineId}, Org = {Org}, Show = {Show?.ToString() ?? "null"}, ");
        b.Append($"Kind = {Kind}, Product = {Product}, KeyName = {KeyName}, SignedInBy = {SignedInBy}, Lease = <{Lease.Length} chars>, ");
        b.Append($"Refresh = {(Refresh is null ? "null" : "<redacted>")}, RefreshInFlight = {RefreshInFlight?.ToString() ?? "null"}");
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
/// </summary>
public sealed record AccountLoad(AccountState? State, string? Unreadable);
