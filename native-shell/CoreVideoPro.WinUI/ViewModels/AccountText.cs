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
    string KindDetail,
    string LastRenewalLine,
    bool LastRenewalProblem,
    string SignedOutReasonLine,
    string NonProductionLine,
    string PreviousSeatLine,
    string ProblemLine,
    bool HoldsSeat,
    string ManageHint);

/// <summary>The Account page's copy, as pure functions (docs/reference/honest-reporting.md: every value is the service's fact).</summary>
public static class AccountText
{
    public const string ProductName = "CoreVideo Pro";

    /// <summary>L1: nothing enforces a licence, so a trial limits nothing and the page says so (never a watermark).</summary>
    public const string NothingLimited = "Nothing is limited in this version.";

    private const string ShowUnaffected = "CoreVideo keeps running, and your show and Zoom meeting aren't affected.";

    /// <summary>A failed check shows a warning when the licence ends within this long (S3).</summary>
    public static readonly TimeSpan EndingSoon = TimeSpan.FromDays(3);

    /// <summary>Settings → Account in one composition. <paramref name="unavailable"/> is set when no service could be built.</summary>
    public static AccountLines Compose(LicenceSnapshot? s, bool holdsLock, Uri origin, string? unavailable, string? proxyRefusal,
        DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture)
    {
        var host = Host(origin);
        if (s is null || unavailable is not null)
        {
            return new AccountLines("Account unavailable", false, false, false, false, "", "", "", "", "", "", "", "", false, "", "", "",
                unavailable ?? "CoreVideo could not start the account service.", false, ManageHintSignedOut(host));
        }

        var loading = !s.SignedIn && s.SignedOutReason == "loading";
        var nonProduction = s.NonProductionOrigin
            ? $"Test platform: licences here are not your organisation's real licences. This PC uses {origin.GetLeftPart(UriPartial.Authority)} ({LicenceComposition.PlatformUrlVariable})."
            : "";
        var problem = LockProblem(s, holdsLock, loading) ?? proxyRefusal ?? "";

        if (!s.SignedIn)
        {
            return new AccountLines(loading ? "Loading…" : "Signed out", loading, true, false, holdsLock, "", "", "", "", "", "", "", "", false,
                loading ? "" : SignedOutReason(s.SignedOutReason, host), nonProduction, "", problem, false, ManageHintSignedOut(host));
        }

        var org = s.Org?.Name ?? "";
        var (renewal, renewalProblem) = LastRenewal(s.LastRenewal, s.LeaseExpires, now, zone, culture, host);
        if (problem.Length == 0 && renewalProblem && s.LeaseExpires is { } ends && ends - now < EndingSoon)
        {
            problem = ends > now
                ? $"Your licence ends {DateAndTime(ends, zone, culture)} and the last check did not renew it. CoreVideo keeps retrying; check this PC's internet connection."
                : $"Your licence ended {DateAndTime(ends, zone, culture)} and the last check did not renew it. CoreVideo keeps running and keeps retrying; check this PC's internet connection.";
        }
        var holdsSeat = s.LeaseTier == LicenceTier.Licensed;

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
            Lease(s, now, zone, culture, host),
            Kind(s.Kind),
            KindDetail(s.Kind),
            renewal,
            renewalProblem,
            "",
            nonProduction,
            PreviousSeat(s, zone, culture, host),
            problem,
            holdsSeat,
            "Seats, machines and people are managed on the web. Signing out here, or releasing this PC there, frees any seat it holds.");
    }

    /// <summary>
    /// <c>Licensed</c>; on a trial (which holds no seat) the reason and, in L1, that nothing is limited; or a lease that does not
    /// verify yet.
    /// </summary>
    public static string Tier(LicenceSnapshot s) => s.LeaseTier switch
    {
        LicenceTier.Licensed => "Licensed",
        LicenceTier.Trial => s.TrialReason switch
        {
            "no-free-seats" => $"Trial: no free Pro seats in {s.Org?.Name ?? "your organisation"}. {NothingLimited}",
            "seats-over-limit" => $"Trial: {s.Org?.Name ?? "your organisation"} has more machines than seats. {NothingLimited}",
            _ => $"Trial. {NothingLimited}",
        },
        _ => "No licence this PC can verify yet. CoreVideo retries automatically.",
    };

    public static string Lease(LicenceSnapshot s, DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (s.LeaseExpires is not { } expires) return "";
        var when = DateAndTime(expires, zone, culture);
        // A clock that passes the end while running changes nothing (spec 8.2); the line says so plainly.
        return expires > now
            ? $"Licence valid until {when} ({Relative(expires - now)}); renews automatically"
            : $"Licence ended {when}. CoreVideo keeps running and renews when {host} answers.";
    }

    public static string Kind(string? kind) => kind switch
    {
        "venue" => "Venue",
        "cloud" => "Cloud",
        _ => "",
    };

    /// <summary>What the kind means for the operator (platform C2 lifetimes).</summary>
    public static string KindDetail(string? kind) => kind switch
    {
        "venue" => "Renews daily. Each licence lasts 30 days.",
        "cloud" => "Renews hourly. Each licence lasts 6 hours.",
        _ => "",
    };

    /// <summary>The last check in plain words, and whether it is a problem (anything but renewed; shown in the warning tone).</summary>
    public static (string Line, bool Problem) LastRenewal(RenewalOutcome? last, DateTimeOffset? leaseExpires, DateTimeOffset now,
        TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (last is null) return ("", false);
        var local = TimeZoneInfo.ConvertTime(last.At, zone);
        var today = TimeZoneInfo.ConvertTime(now, zone).Date == local.Date;
        var at = today ? local.ToString("t", culture) : DateAndTime(last.At, zone, culture);
        var holds = leaseExpires is { } e && e > now
            ? $" Your licence stays valid until {DateAndTime(e, zone, culture)}; CoreVideo retries automatically."
            : " CoreVideo retries automatically.";
        return last.Result switch
        {
            RenewalResult.Renewed => ($"Last check {at}: renewed.", false),
            RenewalResult.Unreachable => ($"Last check {at}: {host} didn't answer.{holds}", true),
            RenewalResult.Quarantined => ($"Last check {at}: {host} couldn't confirm the last check.{holds}", true),
            RenewalResult.Refused when last.Reason == "lease-invalid" => ($"Last check {at}: the new licence from {host} couldn't be verified.{holds}", true),
            RenewalResult.Refused => ($"Last check {at}: {host} turned the renewal down.{holds} If this keeps happening, sign out and sign in again.", true),
            RenewalResult.Failed => ($"Last check {at}: something on this PC stopped the renewal.{holds}", true),
            RenewalResult.Busy => ($"Last check {at}: another account change was running. CoreVideo retries automatically.", false),
            _ => ("", false), // SignedOut and NotSignedIn show the signed-out reason; AccountLocked shows the problem line
        };
    }

    /// <summary>The reason sentence for a signed-out PC: what it means and what to do (empty when never signed in).</summary>
    public static string SignedOutReason(string? reason, string host) => reason switch
    {
        null or "loading" or "no-account" => "",
        "signed-out" => "This PC was signed out. Sign in to use it with your organisation again.",
        "invalid_grant" or "machine-revoked" or "revoked" => $"This PC was signed out at {host}. Sign in again, or ask an admin if you did not expect this.",
        "org-suspended" => "Your organisation is suspended. Ask its owner to contact CoreVideo.",
        "refresh-lost" or "refresh-interrupted" => "CoreVideo could not confirm this PC's sign-in. Sign in again.",
        "refresh-reuse" => $"{host} ended this PC's sign-in because its credential was presented twice. Sign in again.",
        "account-unreadable" => "This PC's saved sign-in cannot be read. Was the account folder copied from another PC or Windows user? Sign in again.",
        "key-missing" => "This PC's sign-in key is missing. Sign in again.",
        "origin-changed" => "The saved sign-in is for a different platform address. Sign in again.",
        _ => "This PC is signed out. Sign in again.",
    };

    public static string PreviousSeat(LicenceSnapshot s, TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (!s.PreviousSeatHeld) return "";
        var until = s.PreviousSeatHeldUntil is { } u ? $"until {DateAndTime(u, zone, culture)} or " : "until ";
        return $"The previous sign-in on this PC could not be signed out at {host}, so its seat stays taken {until}an admin releases it at {host}/org.";
    }

    /// <summary>The sign-out confirm's title. L1: no launch promise (ruling M1; Task 10 restores the launch sentence).</summary>
    public static string SignOutConfirmTitle(string? org) => string.IsNullOrEmpty(org) ? "Sign this PC out?" : $"Sign this PC out of {org}?";

    /// <summary>The sign-out confirm's body, correct for the tier: only a licensed PC holds a seat.</summary>
    public static string SignOutConfirmText(string? org, bool holdsSeat)
    {
        var name = string.IsNullOrEmpty(org) ? "your organisation" : org;
        return holdsSeat
            ? $"Sign out frees this PC's seat in {name}. {ShowUnaffected}"
            : $"This PC is on a trial and holds no seat in {name}. {ShowUnaffected}";
    }

    /// <summary>After a confirmed sign-out: the confirm's promise, minus the seat.</summary>
    public static string SignedOutAction(string? org) =>
        (string.IsNullOrEmpty(org) ? "Signed out. " : $"Signed out of {org}. ") + ShowUnaffected;

    /// <summary>What a failed sign-out means for the seat, for the "Sign out anyway" question.</summary>
    public static string FailedSignOut(SignOutResult r, Uri origin, bool holdsSeat, TimeZoneInfo zone, CultureInfo culture)
    {
        var host = Host(origin);
        var first = r.Status == SignOutStatus.Unreachable
            ? $"CoreVideo could not reach {host}, so this PC is still signed in."
            : $"{host} did not accept the sign-out, so this PC is still signed in.";
        var seat = !holdsSeat
            ? "Sign out anyway clears this PC now. It holds no seat."
            : r.LeaseExpires is { } e
                ? $"Sign out anyway clears this PC now, but its seat stays taken until {DateAndTime(e, zone, culture)} or an admin releases it."
                : "Sign out anyway clears this PC now, but its seat stays taken until an admin releases it.";
        return first + " " + seat;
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

    private static string ManageHintSignedOut(string host) => $"Seats, machines and people are managed at {host}.";

    private static string? LockProblem(LicenceSnapshot s, bool holdsLock, bool loading)
    {
        if (holdsLock || loading) return null;
        return s.LastRenewal is { Result: RenewalResult.AccountLocked, Reason: "account-folder-unusable" }
            ? "The account folder cannot be used (check that it is a writable folder). Until it can, this CoreVideo Pro does not renew, sign in or sign out. Fix it, then press Try again."
            : "Another CoreVideo Pro on this PC is using the account, so this one does not renew, sign in or sign out. Close the other one, then press Try again.";
    }
}
