using System.Globalization;
using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The control API's half of the account (contract P3, docs/reference/cvp-licence.md): the <c>account</c> state node and the
/// <c>account.renew</c> action. Pure functions over a <see cref="LicenceSnapshot"/>, which carries no secret, so neither can leak one.
/// </summary>
public static class AccountControlNode
{
    /// <summary>The node for <paramref name="s"/> (null: no licence service). Until L3 nothing enforces a licence, so runningTier is
    /// null, watermark <c>unsupported</c> and enforcement <c>dev</c> in every build.</summary>
    public static ControlAccountState From(LicenceSnapshot? s)
    {
        if (s is null) return ControlAccountState.Unavailable;
        return new ControlAccountState(
            SignedIn: s.SignedIn,
            Org: s.SignedIn && s.Org is { } org ? new ControlAccountRef(org.Id, org.Name) : null,
            Show: s.SignedIn && s.Show is { } show ? new ControlAccountRef(show.Id, show.Name) : null,
            Product: LicenceService.Product,
            Kind: s.SignedIn ? s.Kind : null,
            Tier: s.LeaseTier switch
            {
                LicenceTier.Licensed => "licensed",
                LicenceTier.Trial => "trial",
                _ => "none",
            },
            LeaseExpires: Rfc3339(s.LeaseExpires),
            RenewAfter: Rfc3339(s.RenewAfter),
            LastRenewal: s.LastRenewal is { } last ? new ControlAccountRenewal(Rfc3339(last.At)!, Outcome(last.Result)) : null,
            RunningTier: null,
            Watermark: "unsupported",
            Enforcement: "dev");
    }

    public static string Outcome(RenewalResult result) => result switch
    {
        RenewalResult.Renewed => "renewed",
        RenewalResult.Unreachable => "unreachable",
        RenewalResult.Quarantined => "quarantined",
        RenewalResult.Refused => "refused",
        RenewalResult.SignedOut => "signed-out",
        RenewalResult.NotSignedIn => "not-signed-in",
        RenewalResult.AccountLocked => "account-locked",
        RenewalResult.Busy => "busy",
        _ => "failed",
    };

    /// <summary><c>account.renew</c>: <c>{started:true}</c>, or <c>{started:false, reason}</c>. Returns at once.</summary>
    public static ControlInvokeResult Renew(AccountViewModel? account)
    {
        var (started, reason) = account?.TryStartRenew() ?? (false, "unavailable");
        return ControlInvokeResult.WithData(started
            ? "{\"started\":true}"
            : JsonSerializer.Serialize(new Dictionary<string, object?> { ["started"] = false, ["reason"] = reason }));
    }

    private static string? Rfc3339(DateTimeOffset? at) =>
        at?.ToUniversalTime().ToString("yyyy-MM-dd'T'HH:mm:ss'Z'", CultureInfo.InvariantCulture);
}
