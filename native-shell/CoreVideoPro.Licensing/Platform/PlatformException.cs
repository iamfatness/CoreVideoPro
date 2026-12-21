using System.Text.RegularExpressions;

namespace CoreVideoPro.Licensing;

/// <summary>
/// A platform call that did not give the expected answer (platform-api.md C6). <see cref="Status"/> is the HTTP status (0 when no
/// answer came back); <see cref="Code"/> is the contract's <c>error</c> code, <c>unexpected-answer</c> for a 2xx that does not match
/// the contract, <c>http-&lt;status&gt;</c> for an error without a contract-shaped code, or <c>timeout</c>/<c>transport</c> when the
/// answer was lost (<see cref="Transport"/>). The message is the status and code only: never a URL, body, token, credential, code or
/// proof, and no inner exception is kept (a socket or JSON message could quote either).
/// </summary>
public sealed partial class PlatformException : Exception
{
    public PlatformException(int status, string code, bool transport)
        : base(transport ? $"The platform's answer was lost ({Safe(code)})." : $"The platform answered {status} {Safe(code)}.")
    {
        Status = status;
        Code = Safe(code);
        Transport = transport;
    }

    public int Status { get; }

    public string Code { get; }

    /// <summary>No answer came back (timeout, reset, no status): the platform may or may not have acted.</summary>
    public bool Transport { get; }

    /// <summary>The machine is signed out (R40 refresh client rules): sign in again.</summary>
    public bool MeansSignedOut => Code is "invalid_grant" or "machine-revoked" or "org-suspended";

    internal static PlatformException Unexpected(int status) => new(status, "unexpected-answer", transport: false);

    /// <summary>A contract error code is a short lower-case word; anything else is replaced, so a body can never smuggle text into a message.</summary>
    internal static bool IsCode(string? code) => code is not null && CodePattern().IsMatch(code);

    private static string Safe(string code) => IsCode(code) ? code : "unexpected-answer";

    [GeneratedRegex("^[a-z][a-z0-9_-]{0,39}$", RegexOptions.CultureInvariant)]
    private static partial Regex CodePattern();
}

/// <summary>
/// The machine is signed out and must sign in again. <see cref="Reason"/>: a platform code (<c>invalid_grant</c>,
/// <c>machine-revoked</c>, <c>org-suspended</c>) or <c>refresh-lost</c> (two answers lost in a row, or the one retry failed),
/// <c>refresh-interrupted</c> (an R40 was in flight past the retry window, or its retry was already used), <c>signed-out</c> (no
/// credential stored), <c>no-account</c>, <c>account-unreadable</c>. Never carries a secret.
/// </summary>
public sealed class SignedOutException(string reason) : Exception($"Signed out: {reason}.")
{
    public string Reason { get; } = reason;
}

/// <summary>
/// The refresh cannot run now, but the machine is still signed in (Task 3 fix round 2 ruling). <see cref="Reason"/>:
/// <c>refresh-quarantined</c>, meaning the stored credential may already have been rotated by an answer the client never received,
/// so it is held back until the platform answers a reachability probe. Retryable: keep the current lease and the app running, and
/// try again later. Never carries a secret.
/// </summary>
public sealed class PlatformUnavailableException(string reason) : Exception($"The platform is unavailable for refresh: {reason}.")
{
    public string Reason { get; } = reason;
}
