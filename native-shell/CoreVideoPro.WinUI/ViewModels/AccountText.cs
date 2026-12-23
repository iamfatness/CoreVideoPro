using System.Globalization;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Every line Settings → Account shows, composed from one <see cref="LicenceSnapshot"/>. A record, so its equality is the view
/// model's signature gate: the page re-binds only when a line actually changed. Holds no secret (the snapshot has none).
/// </summary>
public sealed record AccountLines(
    string Headline,
    bool Loading,
    bool Available,
    bool SignedIn,
    bool HoldsLock,
    string OrgName,
    string ShowName,
    string ProductLine,
    string TierLine,
    string LeaseLine,
    string KindLine,
    string LastRenewalLine,
    bool LastRenewalProblem,
    string SignedOutReasonLine,
    string NonProductionLine,
    string PreviousSeatLine,
    string ProblemLine,
    bool HoldsSeat);

/// <summary>
/// What the running licence shows (Task 11): the Studio's trial bar and licence warning bar, and the Account page's RUNNING and
/// WATERMARK tiles (landing L3 design review Must 4: labelled values, never a sentence). A record, so its equality is the signature gate
/// (0xc000027b rules). <see cref="WatermarkFact"/> is the core's; <see cref="WatermarkMismatch"/> colours the WATERMARK value.
/// </summary>
public sealed record RunningLines(
    bool TrialBar,
    bool WarningVisible,
    string WarningText,
    bool ShowRunning,
    string RunningTierValue,
    string WatermarkValue,
    bool WatermarkMismatch,
    string? WatermarkFact)
{
    public static RunningLines None { get; } = new(false, false, "", false, "", "", false, null);
}

/// <summary>
/// The Account page's copy, as pure functions (docs/reference/honest-reporting.md: every value is the service's fact). Owner ruling
/// 2026-12-21: no explanatory prose in the UI. Only labels and values, actions, status and errors a person acts on, and
/// confirmations that state their consequence, each as short as it can be. Only the RUNNING and WATERMARK tiles (Task 11,
/// <see cref="Running"/>) mention the watermark, WATERMARK only as the core reports it; only the sign-out confirm of a release build names the next launch.
/// </summary>
public static class AccountText
{
    public const string ProductName = "CoreVideo Pro";

    public const string TrialBarMessage = "Trial: outputs are watermarked. Add a seat to remove it.";
    public const string AddSeatLabel = "Add a seat";
    public const string LicenceWarningTitle = "Licence";
    public const string LicenceWarningPrefix = "Sign in again before your next launch.";

    /// <summary>
    /// The running licence's lines. The trial bar follows the running tier. The Account page's RUNNING tile is the running tier, never
    /// the stored lease (that is SAVED LICENCE): <c>Licensed</c>, <c>Trial · watermarked</c> or, in a dev build, <c>Not enforced</c>.
    /// WATERMARK is the core's fact (<see cref="WatermarkValue"/>), in the warning colour when it contradicts the tier.
    /// </summary>
    public static RunningLines Running(RunningLicenceState? r)
    {
        if (r is null) return RunningLines.None;
        var warning = r.Warning is { } w ? (w.Length > 0 ? $"{LicenceWarningPrefix} {w}" : LicenceWarningPrefix) : "";
        var tier = r.Tier switch
        {
            LaunchTier.Licensed => "Licensed",
            LaunchTier.Trial => "Trial · watermarked",
            _ => "Not enforced",
        };
        return new RunningLines(r.Tier == LaunchTier.Trial, r.Warning is not null, warning, true, tier, WatermarkValue(r.WatermarkFact),
            r.WatermarkMismatch is not null, r.WatermarkFact);
    }

    /// <summary>The core's <c>compositor.outputWatermark.state</c> as a value: <c>On</c>, <c>Off</c>, <c>Unsupported</c>,
    /// <c>Unavailable</c>, or <c>Not reported</c> before a core reported one (no core yet, or it stopped).</summary>
    public static string WatermarkValue(string? fact) => fact switch
    {
        null or "" => "Not reported",
        "on" => "On",
        "off" => "Off",
        "unsupported" => "Unsupported",
        "unavailable" => "Unavailable",
        _ => char.ToUpperInvariant(fact[0]) + fact[1..],
    };

    private const string ShowUnaffected = "Your show and Zoom meeting keep running.";

    /// <summary>A failed check raises the banner when the licence ends within this long.</summary>
    public static readonly TimeSpan EndingSoon = TimeSpan.FromDays(3);

    /// <summary>Settings → Account in one composition. <paramref name="unavailable"/> is set when no service could be built.</summary>
    public static AccountLines Compose(LicenceSnapshot? s, bool holdsLock, Uri origin, string? unavailable, string? proxyRefusal,
        DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture)
    {
        var host = Host(origin);
        if (s is null || unavailable is not null)
        {
            return new AccountLines("Account unavailable", false, false, false, false, "", "", "", "", "", "", "", false, "", "", "",
                unavailable ?? "CoreVideo could not start the account service.", false);
        }

        var loading = !s.SignedIn && s.SignedOutReason == "loading";
        var nonProduction = s.NonProductionOrigin
            ? $"Test platform: {origin.GetLeftPart(UriPartial.Authority)} ({LicenceComposition.PlatformUrlVariable})"
            : "";
        var problem = LockProblem(s, holdsLock, loading) ?? proxyRefusal ?? "";

        if (!s.SignedIn)
        {
            return new AccountLines(loading ? "Loading…" : "Signed out", loading, true, false, holdsLock, "", "", "", "", "", "", "", false,
                loading ? "" : SignedOutReason(s.SignedOutReason, host), nonProduction, "", problem, false);
        }

        var org = s.Org?.Name ?? "";
        var (renewal, renewalProblem) = LastRenewal(s.LastRenewal, s.LeaseExpires, now, zone, culture, host);
        if (problem.Length == 0 && renewalProblem && s.LeaseExpires is { } ends && ends - now < EndingSoon)
        {
            problem = ends > now
                ? $"Licence ends {DateAndTime(ends, zone, culture)} and the last check failed. Check this PC's internet connection."
                : $"Licence ended {DateAndTime(ends, zone, culture)} and the last check failed. Check this PC's internet connection.";
        }

        return new AccountLines(
            org.Length > 0 ? $"Signed in to {org}" : "Signed in",
            false,
            true,
            true,
            holdsLock,
            org,
            s.Show?.Name ?? "All shows", // a machine with no show reaches every show of its organisation (platform-api.md R38)
            ProductName,
            Tier(s),
            Lease(s, now, zone, culture),
            Kind(s.Kind),
            renewal,
            renewalProblem,
            "",
            nonProduction,
            PreviousSeat(s, zone, culture, host),
            problem,
            s.LeaseTier == LicenceTier.Licensed);
    }

    /// <summary><c>Licensed</c>; on a trial (which holds no seat) its reason; or a lease that does not verify yet.</summary>
    public static string Tier(LicenceSnapshot s) => s.LeaseTier switch
    {
        LicenceTier.Licensed => "Licensed",
        LicenceTier.Trial => s.TrialReason switch
        {
            "no-free-seats" => $"Trial: no free Pro seats in {s.Org?.Name ?? "your organisation"}",
            "seats-over-limit" => "Trial: seats over limit",
            _ => "Trial",
        },
        _ => "Not verified yet",
    };

    /// <summary><c>Licence valid until Tue 19 Jan 2027, 14:05 (in 30 days)</c>, or when it ended.</summary>
    public static string Lease(LicenceSnapshot s, DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture)
    {
        if (s.LeaseExpires is not { } expires) return "";
        var when = DateAndTime(expires, zone, culture);
        // A clock that passes the end while running changes nothing (spec 8.2).
        return expires > now ? $"Licence valid until {when} ({Relative(expires - now)})" : $"Licence ended {when}";
    }

    public static string Kind(string? kind) => kind switch
    {
        "venue" => "Venue",
        "cloud" => "Cloud",
        _ => "",
    };

    /// <summary>The last check as a short status, and whether it is a problem (anything but renewed; shown in the warning tone).</summary>
    public static (string Line, bool Problem) LastRenewal(RenewalOutcome? last, DateTimeOffset? leaseExpires, DateTimeOffset now,
        TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (last is null) return ("", false);
        var local = TimeZoneInfo.ConvertTime(last.At, zone);
        var today = TimeZoneInfo.ConvertTime(now, zone).Date == local.Date;
        var at = today ? local.ToString("t", culture) : DateAndTime(last.At, zone, culture);
        var valid = leaseExpires is { } e && e > now ? $" Licence valid until {DateAndTime(e, zone, culture)}." : "";
        return last.Result switch
        {
            RenewalResult.Renewed => ($"Last check {at}: renewed.", false),
            RenewalResult.Unreachable => ($"Last check {at}: couldn't reach {host}.{valid}", true),
            RenewalResult.Quarantined => ($"Last check {at}: {host} couldn't confirm it.{valid}", true),
            RenewalResult.Refused when last.Reason == "lease-invalid" => ($"Last check {at}: the new licence couldn't be verified.{valid}", true),
            RenewalResult.Refused => ($"Last check {at}: {host} refused the renewal.{valid}", true),
            RenewalResult.Failed => ($"Last check {at}: renewal failed on this PC.{valid}", true),
            RenewalResult.Busy => ($"Last check {at}: busy, retrying.", false),
            _ => ("", false), // SignedOut and NotSignedIn show the signed-out reason; AccountLocked shows the problem line
        };
    }

    /// <summary>Why a PC is signed out, as status plus action (empty when there is nothing to say: never signed in, or signed out here).</summary>
    public static string SignedOutReason(string? reason, string host) => reason switch
    {
        null or "loading" or "no-account" or "signed-out" => "",
        "invalid_grant" or "machine-revoked" or "revoked" => $"Signed out at {host}. Sign in again.",
        "org-suspended" => "Organisation suspended.",
        "refresh-reuse" => $"{host} ended this sign-in (credential used twice). Sign in again.",
        "account-unreadable" => "Saved sign-in can't be read. Sign in again.",
        "key-missing" => "Sign-in key missing. Sign in again.",
        "origin-changed" => "Saved sign-in is for another platform address. Sign in again.",
        _ => "Sign in again.",
    };

    public static string PreviousSeat(LicenceSnapshot s, TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (!s.PreviousSeatHeld) return "";
        var until = s.PreviousSeatHeldUntil is { } u ? $" until {DateAndTime(u, zone, culture)}" : "";
        return $"The previous sign-in still holds a seat{until}. Release it at {host}/org.";
    }

    /// <summary>The sign-out confirm's title.</summary>
    public static string SignOutConfirmTitle(string? org) => string.IsNullOrEmpty(org) ? "Sign this PC out?" : $"Sign this PC out of {org}?";

    /// <summary>
    /// The sign-out confirm's consequence, correct for the tier: only a licensed PC holds a seat. When <paramref name="launchGated"/>
    /// (a release build: <see cref="BuildLicencePolicy.Enforced"/>), it ends <see cref="NextLaunchSignsIn"/>, which the launch gate
    /// makes true (Task 10 restored it; ruling M1 had removed it while nothing gated launch). A dev build promises nothing about launch.
    /// </summary>
    public static string SignOutConfirmText(string? org, bool holdsSeat, bool launchGated)
    {
        var text = holdsSeat
            ? $"Frees this PC's seat in {(string.IsNullOrEmpty(org) ? "your organisation" : org)}. {ShowUnaffected}"
            : $"This trial PC holds no seat. {ShowUnaffected}";
        return launchGated ? $"{text} {NextLaunchSignsIn}" : text;
    }

    public const string NextLaunchSignsIn = "The next launch asks you to sign in.";

    /// <summary>After a confirmed sign-out (the confirm already said the show is unaffected).</summary>
    public static string SignedOutAction(string? org) => string.IsNullOrEmpty(org) ? "Signed out." : $"Signed out of {org}.";

    /// <summary>What a failed sign-out means for the seat, for the "Sign out anyway" question.</summary>
    public static string FailedSignOut(SignOutResult r, Uri origin, bool holdsSeat, TimeZoneInfo zone, CultureInfo culture)
    {
        var host = Host(origin);
        var first = r.Status == SignOutStatus.Unreachable ? $"Couldn't reach {host}." : $"{host} refused the sign-out.";
        if (!holdsSeat) return first;
        return r.LeaseExpires is { } e
            ? $"{first} Signing out anyway leaves the seat taken until {DateAndTime(e, zone, culture)} or an admin releases it."
            : $"{first} Signing out anyway leaves the seat taken until an admin releases it.";
    }

    /// <summary><c>Tue 19 Jan 2027, 14:05</c> in the given culture.</summary>
    public static string DateAndTime(DateTimeOffset at, TimeZoneInfo zone, CultureInfo culture)
    {
        var local = TimeZoneInfo.ConvertTime(at, zone);
        return $"{local.ToString("ddd d MMM yyyy", culture)}, {local.ToString("t", culture)}";
    }

    /// <summary><c>in 30 days</c>, <c>in 5 hours</c>, <c>in 12 minutes</c>.</summary>
    public static string Relative(TimeSpan left)
    {
        if (left.TotalDays >= 1.5) return $"in {Math.Round(left.TotalDays)} days";
        if (left.TotalHours >= 1.5) return $"in {Math.Round(left.TotalHours)} hours";
        var minutes = Math.Max(1, (int)Math.Round(left.TotalMinutes));
        return minutes == 1 ? "in 1 minute" : $"in {minutes} minutes";
    }

    /// <summary><c>manage.corevideo.io</c> for the production origin (the host and any port, no scheme).</summary>
    public static string Host(Uri origin) => origin.IsDefaultPort ? origin.Host : $"{origin.Host}:{origin.Port}";

    private static string? LockProblem(LicenceSnapshot s, bool holdsLock, bool loading)
    {
        if (holdsLock || loading) return null;
        return s.LastRenewal is { Result: RenewalResult.AccountLocked, Reason: "account-folder-unusable" }
            ? "The account folder can't be used."
            : "Another CoreVideo Pro on this PC is using the account.";
    }
}
