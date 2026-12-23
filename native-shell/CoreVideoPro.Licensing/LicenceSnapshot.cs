using System.Text;

namespace CoreVideoPro.Licensing;

/// <summary>The tier of the lease the app holds: <c>None</c> (no lease it can verify), <c>Trial</c> (no seat), <c>Licensed</c>.</summary>
public enum LicenceTier
{
    None,
    Trial,
    Licensed,
}

/// <summary>How the last renewal (or renewal attempt) ended.</summary>
public enum RenewalResult
{
    /// <summary>A new lease was stored.</summary>
    Renewed,

    /// <summary>No answer in time (timeout, reset, 5xx). Backs off; the current lease is kept.</summary>
    Unreachable,

    /// <summary>
    /// The refresh credential is held back because the platform may already have rotated it (<see cref="RefreshRotation.Quarantined"/>).
    /// Not a sign-out: the app keeps its current lease, backs off, and the credential is presented again only after the platform answers
    /// a reachability probe.
    /// </summary>
    Quarantined,

    /// <summary>The platform answered with a refusal that is not a sign-out (a 4xx), or the lease it sent did not verify.</summary>
    Refused,

    /// <summary>The machine is signed out (<see cref="LicenceSnapshot.SignedOutReason"/>). The loop stops.</summary>
    SignedOut,

    /// <summary>There is no account to renew.</summary>
    NotSignedIn,

    /// <summary>This process does not hold the account folder's lock (another CoreVideo Pro has it): it never refreshes.</summary>
    AccountLocked,

    /// <summary>An unexpected local failure. Backs off.</summary>
    Failed,

    /// <summary>
    /// Another licence operation (a sign-out, a sign-in commit, another renewal) held the service for the whole budget, so nothing
    /// was sent. Not a failure: no backoff step.
    /// </summary>
    Busy,
}

/// <summary>One renewal's end. <see cref="Reason"/> is a short code (a platform error code, <c>timeout</c>, ...), never a secret.</summary>
public sealed record RenewalOutcome(DateTimeOffset At, RenewalResult Result, string? Reason);

/// <summary>
/// What the app knows about its licence, for the UI, the control API's <c>account</c> node (contract P3) and the launch decision. It
/// holds no token, credential, code, proof or lease JWS.
/// <list type="bullet">
/// <item><see cref="LeaseTier"/>, <see cref="LeaseExpires"/> and <see cref="RenewAfter"/> are the last lease the app verified. A clock
/// that passes <see cref="LeaseExpires"/> while running changes none of them (spec 8.2: only a renewal's answer moves the tier).</item>
/// <item><see cref="SignedOutReason"/>: why <see cref="SignedIn"/> went false (a platform code such as <c>invalid_grant</c>, or
/// <c>signed-out</c>, <c>refresh-reuse</c>, <c>account-unreadable</c>, <c>key-missing</c>, <c>origin-changed</c>).</item>
/// <item><see cref="TrialReason"/>: <c>no-free-seats</c> or <c>seats-over-limit</c> from the last trial renewal.</item>
/// <item><see cref="NonProductionOrigin"/>: the platform is not <c>https://manage.corevideo.io</c> (a dev override).</item>
/// </list>
/// </summary>
public sealed record LicenceSnapshot(
    bool SignedIn,
    OrgRef? Org,
    ShowRef? Show,
    string? Kind,
    LicenceTier LeaseTier,
    DateTimeOffset? LeaseExpires,
    DateTimeOffset? RenewAfter,
    RenewalOutcome? LastRenewal,
    string? SignedOutReason,
    string? TrialReason,
    bool NonProductionOrigin)
{
    /// <summary>
    /// After a re-sign-in (fix round 1 ruling): the previous machine on this PC could not be signed out at the platform (R42 failed or
    /// was unreachable), so its seat stays held until <see cref="PreviousSeatHeldUntil"/> (its lease's end, when known) or until an
    /// admin releases it. Its key and account are deleted locally either way.
    /// </summary>
    public bool PreviousSeatHeld { get; init; }

    /// <summary>The previous machine's lease expiry when <see cref="PreviousSeatHeld"/>, if its lease still verified.</summary>
    public DateTimeOffset? PreviousSeatHeldUntil { get; init; }

    /// <summary>
    /// Why the stored lease did not verify when it was last checked (L1 landing fix I2), in the launch gate's words (contract P4):
    /// <c>lease-expired</c>, <c>lease-wrong-machine</c>, <c>lease-unknown-key</c>, <c>wrong-product</c> or <c>lease-invalid</c>.
    /// Null when it verified, or when no lease could be checked (no account, another origin, the key missing). Set only when a lease
    /// is verified (at initialisation, sign-in or renewal): a clock passing <see cref="LeaseExpires"/> while running changes nothing.
    /// </summary>
    public string? LeaseProblem { get; init; }

    /// <summary>How the stored account signed in: <c>device</c> or <c>enrolment</c> (an enrolment machine signs out at a clean close,
    /// Task 10). Null with no account.</summary>
    public string? SignedInBy { get; init; }

    /// <summary>
    /// When <see cref="LeaseProblem"/> is <c>lease-expired</c>: the end of that lease, read from a lease whose signature, issuer, key and
    /// account all verified (only its time had passed). For the sign-in window's reason line; never a running tier fact.
    /// </summary>
    public DateTimeOffset? LeaseEnded { get; init; }
}

public enum SignInStatus
{
    SignedIn,

    /// <summary>The person declined on the activation page (<c>access_denied</c>).</summary>
    Denied,

    /// <summary>The code ran out before it was approved.</summary>
    Expired,

    Cancelled,

    /// <summary>Anything else; <see cref="SignInResult.Reason"/> has the code.</summary>
    Failed,
}

/// <summary>How a sign-in ended. <see cref="Reason"/> is a short code, never a secret.</summary>
public sealed record SignInResult(SignInStatus Status, string? Reason)
{
    public bool Succeeded => Status == SignInStatus.SignedIn;
}

public enum SignOutStatus
{
    /// <summary>Signed out: the key and the account are gone.</summary>
    SignedOut,

    /// <summary>The platform could not be reached. Nothing changed; offer Retry or "Sign out anyway" (<c>force: true</c>).</summary>
    Unreachable,

    /// <summary>The platform refused (or the key is missing). Nothing changed; "Sign out anyway" still clears locally.</summary>
    Failed,
}

/// <summary>
/// How a sign-out ended. <see cref="LeaseExpires"/> (when not signed out) tells the UI how long the seat stays taken if the person
/// signs out anyway: until the lease ends, or an admin releases it.
/// </summary>
public sealed record SignOutResult(SignOutStatus Status, DateTimeOffset? LeaseExpires, string? Reason);

/// <summary>
/// A device sign-in in progress (R37/R38). <see cref="UserCode"/> is shown on screen only: <see cref="ToString"/> redacts it and the
/// address that embeds it, and it never reaches a snapshot, event or log.
/// </summary>
public sealed class DeviceSignIn
{
    private readonly CancellationTokenSource _cancel;

    internal DeviceSignIn(string userCode, Uri verificationUri, Uri verificationUriComplete, DateTimeOffset expiresAt, CancellationTokenSource cancel)
    {
        UserCode = userCode;
        VerificationUri = verificationUri;
        VerificationUriComplete = verificationUriComplete;
        ExpiresAt = expiresAt;
        _cancel = cancel;
    }

    public string UserCode { get; }

    public Uri VerificationUri { get; }

    public Uri VerificationUriComplete { get; }

    public DateTimeOffset ExpiresAt { get; }

    /// <summary>Completes when the sign-in ends; never faults (a failure is a <see cref="SignInResult"/>).</summary>
    public Task<SignInResult> Completion { get; internal set; } = null!;

    /// <summary>Stops polling; <see cref="Completion"/> ends <see cref="SignInStatus.Cancelled"/> and the new key is deleted.</summary>
    public void Cancel()
    {
        try
        {
            _cancel.Cancel();
        }
        catch (ObjectDisposedException)
        {
        }
    }

    public override string ToString()
    {
        var b = new StringBuilder("DeviceSignIn { UserCode = <redacted>, ");
        b.Append($"VerificationUri = {VerificationUri}, VerificationUriComplete = <redacted>, ExpiresAt = {ExpiresAt:O} }}");
        return b.ToString();
    }
}
