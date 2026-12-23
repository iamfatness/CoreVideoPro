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
    /// <summary>The node for <paramref name="s"/> (null: no licence service) and <paramref name="running"/> (Task 11): runningTier is
    /// the tier this process runs with (null when not enforced), watermark the core's <c>compositor.outputWatermark.state</c> (null until
    /// a core reported one: the shell's intent is never shown as the fact) and enforcement this build's (<see cref="BuildLicencePolicy.Enforcement"/>).</summary>
    public static ControlAccountState From(LicenceSnapshot? s, RunningLicenceState? running = null)
    {
        var runningTier = running?.RunningTierName;
        var watermark = running?.WatermarkFact;
        var enforcement = running?.Enforcement ?? BuildLicencePolicy.Enforcement;
        if (s is null) return ControlAccountState.Unavailable with { RunningTier = runningTier, Watermark = watermark, Enforcement = enforcement };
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
            RunningTier: runningTier,
            Watermark: watermark,
            Enforcement: enforcement);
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
