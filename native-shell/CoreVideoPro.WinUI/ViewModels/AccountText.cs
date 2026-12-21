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
    string SignedOutReasonLine,
    string NonProductionLine,
    string PreviousSeatLine,
    string ProblemLine);

/// <summary>The Account page's copy, as pure functions (docs/reference/honest-reporting.md: every value is the service's fact).</summary>
public static class AccountText
{
    public const string ProductName = "CoreVideo Pro";

    public const string SignOutConfirmText =
        "Sign out frees this PC's seat. CoreVideo keeps running until you close it. The next launch asks you to sign in.";

    /// <summary>Settings → Account in one composition. <paramref name="unavailable"/> is set when no service could be built.</summary>
    public static AccountLines Compose(LicenceSnapshot? s, bool holdsLock, Uri origin, string? unavailable, string? proxyRefusal,
        DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture)
    {
        var host = Host(origin);
        if (s is null || unavailable is not null)
        {
            return new AccountLines("Account unavailable", false, false, false, false, "", "", "", "", "", "", "", "", "", "",
                unavailable ?? "CoreVideo could not start the account service.");
        }

        var loading = !s.SignedIn && s.SignedOutReason == "loading";
        var headline = loading ? "Loading…" : s.SignedIn ? "Signed in" : "Signed out";
        var problem = LockProblem(s, holdsLock, loading) ?? proxyRefusal ?? "";
        var nonProduction = s.NonProductionOrigin
            ? $"Not production: this PC uses {origin.GetLeftPart(UriPartial.Authority)} ({LicenceComposition.PlatformUrlVariable})."
            : "";

        if (!s.SignedIn)
        {
            return new AccountLines(headline, loading, true, false, holdsLock, "", "", "", "", "", "", "",
                loading ? "" : SignedOutReason(s.SignedOutReason, host), nonProduction, "", problem);
        }

        return new AccountLines(
            headline,
            false,
            true,
            true,
            holdsLock,
            s.Org?.Name ?? "",
            s.Show?.Name ?? "All shows", // a machine with no show reaches every show of its organisation (platform-api.md R38)
            ProductName,
            Tier(s),
            Lease(s, now, zone, culture, host),
            Kind(s.Kind),
            LastRenewal(s.LastRenewal, now, zone, culture, host),
            "",
            nonProduction,
            PreviousSeat(s, zone, culture, host),
            problem);
    }

    /// <summary><c>Licensed</c>, <c>Trial: no free Pro seats in &lt;org&gt;</c>, <c>Trial: seats over limit</c>, <c>Trial</c>, or the
    /// lease that does not verify yet.</summary>
    public static string Tier(LicenceSnapshot s) => s.LeaseTier switch
    {
        LicenceTier.Licensed => "Licensed",
        LicenceTier.Trial => s.TrialReason switch
        {
            "no-free-seats" => $"Trial: no free Pro seats in {s.Org?.Name ?? "your organisation"}",
            "seats-over-limit" => "Trial: seats over limit",
            _ => "Trial",
        },
        _ => "No licence this PC can verify yet; renewing",
    };

    public static string Lease(LicenceSnapshot s, DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (s.LeaseExpires is not { } expires) return "";
        var when = DateAndTime(expires, zone, culture);
        // A clock that passes the end while running changes nothing (spec 8.2); the line says so plainly.
        return expires > now
            ? $"Licence valid until {when}; renews automatically"
            : $"Licence ended {when}. CoreVideo keeps running and renews when {host} answers.";
    }

    public static string Kind(string? kind) => kind switch
    {
        "venue" => "Venue",
        "cloud" => "Cloud",
        _ => "",
    };

    public static string LastRenewal(RenewalOutcome? last, DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (last is null) return "";
        var what = last.Result switch
        {
            RenewalResult.Renewed => "renewed",
            RenewalResult.Unreachable => $"{host} did not answer; retrying",
            RenewalResult.Quarantined => $"waiting for {host} before renewing (an earlier answer was lost)",
            RenewalResult.Refused => $"refused ({last.Reason ?? "no reason"}); retrying",
            RenewalResult.SignedOut => "signed out",
            RenewalResult.NotSignedIn => "not signed in",
            RenewalResult.Failed => $"failed ({last.Reason ?? "no reason"}); retrying",
            RenewalResult.Busy => "another account change was running; retrying",
            _ => "", // AccountLocked: the problem line says it
        };
        if (what.Length == 0) return "";
        var local = TimeZoneInfo.ConvertTime(last.At, zone);
        var today = TimeZoneInfo.ConvertTime(now, zone).Date == local.Date;
        var at = today ? local.ToString("t", culture) : DateAndTime(last.At, zone, culture);
        return $"Last check {at}: {what}";
    }

    /// <summary>The reason sentence for a signed-out PC (empty when there is nothing to explain: never signed in).</summary>
    public static string SignedOutReason(string? reason, string host) => reason switch
    {
        null or "loading" or "no-account" => "",
        "signed-out" => "This PC was signed out.",
        "invalid_grant" or "machine-revoked" or "revoked" => $"This PC was signed out at {host}.",
        "org-suspended" => "Your organisation is suspended.",
        "refresh-lost" or "refresh-interrupted" => "CoreVideo could not confirm this PC's sign-in.",
        "refresh-reuse" => $"{host} ended this PC's sign-in because its credential was presented twice.",
        "account-unreadable" => "This PC's saved sign-in cannot be read. Was the account folder copied from another PC or Windows user?",
        "key-missing" => "This PC's sign-in key is missing.",
        "origin-changed" => "The saved sign-in is for a different platform address.",
        _ => $"Signed out ({reason}).",
    };

    public static string PreviousSeat(LicenceSnapshot s, TimeZoneInfo zone, CultureInfo culture, string host)
    {
        if (!s.PreviousSeatHeld) return "";
        var until = s.PreviousSeatHeldUntil is { } u ? $"until {DateAndTime(u, zone, culture)} or " : "until ";
        return $"The previous sign-in on this PC could not be signed out at {host}, so its seat stays taken {until}an admin releases it.";
    }

    /// <summary>What a failed sign-out means for the seat, for the "Sign out anyway" question.</summary>
    public static string FailedSignOut(SignOutResult r, Uri origin, TimeZoneInfo zone, CultureInfo culture)
    {
        var host = Host(origin);
        var first = r.Status == SignOutStatus.Unreachable
            ? $"CoreVideo could not reach {host}, so this PC is still signed in."
            : $"{host} did not accept the sign-out ({r.Reason ?? "no reason"}), so this PC is still signed in.";
        var seat = r.LeaseExpires is { } e
            ? $"Sign out anyway clears this PC now, but its seat stays taken until {DateAndTime(e, zone, culture)} or an admin releases it."
            : "Sign out anyway clears this PC now, but its seat stays taken until an admin releases it.";
        return first + " " + seat;
    }

    public static string DateAndTime(DateTimeOffset at, TimeZoneInfo zone, CultureInfo culture)
    {
        var local = TimeZoneInfo.ConvertTime(at, zone);
        return $"{local.ToString("D", culture)}, {local.ToString("t", culture)}";
    }

    /// <summary><c>manage.corevideo.io</c> for the production origin (the host and any port, no scheme).</summary>
    public static string Host(Uri origin) => origin.IsDefaultPort ? origin.Host : $"{origin.Host}:{origin.Port}";

    private static string? LockProblem(LicenceSnapshot s, bool holdsLock, bool loading)
    {
        if (holdsLock || loading) return null;
        return s.LastRenewal is { Result: RenewalResult.AccountLocked, Reason: "account-folder-unusable" }
            ? "The account folder cannot be used (check that it is a writable folder). Until it can, this CoreVideo Pro does not renew, sign in or sign out."
            : "Another CoreVideo Pro on this PC is using the account, so this one does not renew, sign in or sign out. Close the other one, then try again.";
    }
}
