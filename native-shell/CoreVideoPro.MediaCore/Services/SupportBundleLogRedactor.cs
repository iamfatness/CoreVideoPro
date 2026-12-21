using System.Text.RegularExpressions;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// Line filter applied to raw log tails (launch.log / media-core.log / perf.log /
/// vcam-serve.log) before they are zipped into a support bundle archive.
///
/// The bundle JSON is redacted builder-side (<see cref="SupportBundleBuilder"/>),
/// but the logs are raw process output. The 2026-07-18 audit found no site that
/// deliberately echoes a secret (the zoom engine emits jwt_present/has_user_zak
/// BOOLEANS, ffmpeg's stderr — which would print the rtmp URL incl. stream key —
/// goes to a separate temp file that is NOT collected, and the core's snapshot
/// endpoints go through redactedEndpoint). Two soft vectors remain, so this
/// belt-and-braces pass runs over every collected tail anyway:
///  - JsonRpcServer's parse-failure diagnostic echoes the first 60 chars of a raw
///    command line; configure-outputs command JSON carries streamKey/passphrase.
///  - Any future log line quoting a join/output payload or URL.
///
/// What it scrubs (case-insensitive):
///  - rtmp(s)://host/app/&lt;stream-key-path&gt; → path after the host is redacted
///  - key/token/passphrase/password/secret/pwd/zak/jwt style query or key=value
///    assignments (streamKey=..., access_token=..., pwd=...)
///  - the same names as quoted JSON string fields ("streamKey":"...")
///  - "Bearer &lt;token&gt;" authorization values
///  - bare JWT-shaped tokens (eyJ&lt;header&gt;.&lt;payload&gt;.&lt;sig&gt;), which covers a DPoP proof, access token or lease
///  - CoreVideo platform credentials (cvr_/cvd_/cve_), dpapi: blobs, and the user code in an /activate?code= link
/// </summary>
public static class SupportBundleLogRedactor
{
    public const string Placeholder = "[redacted]";

    // rtmp://host/anything — everything after the authority can carry the stream
    // key (ffmpeg-style single-URL endpoints append the key as the last path
    // segment), so the whole path is dropped.
    private static readonly Regex RtmpUrlPath = new(
        @"(rtmps?://[^/\s""']+/)\S+",
        RegexOptions.IgnoreCase | RegexOptions.Compiled);

    // streamKey=..., access_token=..., pwd=..., srtPassphrase=... in query strings,
    // key=value logs, or command lines. The value stops at common delimiters.
    //
    // #998: no leading \w*. It bought nothing (the prefix is not part of the replacement) and made
    // the scan quadratic: on a long run of word characters every start position ran to the end of
    // the run and backed up looking for a keyword.
    private static readonly Regex SecretAssignment = new(
        @"((?:key|token|passphrase|password|secret|pwd|zak|jwt))=([^&\s""',}\]]+)",
        RegexOptions.IgnoreCase | RegexOptions.Compiled);

    // "streamKey":"...", "sdkJwt": "...", "userZak":"..." JSON fields echoed raw.
    private static readonly Regex SecretJsonField = new(
        // #998: the keyword test is a lookahead and the name is an atomic run, so each opening quote
        // costs one pass over its own word run instead of nested backtracking.
        @"""(?=\w*(?:key|token|passphrase|password|secret|pwd|zak|jwt))((?>\w+))""\s*:\s*""([^""]*)""",
        RegexOptions.IgnoreCase | RegexOptions.Compiled);

    private static readonly Regex BearerToken = new(
        @"\bBearer\s+[A-Za-z0-9\-_.=+/]+",
        RegexOptions.Compiled);

    // Bare JWTs (three dot-joined base64url segments starting with eyJ).
    //
    // #998 follow-on: many "eyJ" starts inside one long run of class characters each rescan the
    // run, and the trailing {4,}\b backtracks over it (measured 4x per doubling). Atomic groups
    // cannot fix that: the rescans happen at DIFFERENT start positions. NonBacktracking runs in
    // time linear in the input, with the same matches for this alternation-free pattern.
    private static readonly Regex JwtShaped = new(
        @"\beyJ[A-Za-z0-9_\-]{8,}\.[A-Za-z0-9_\-]{8,}\.[A-Za-z0-9_\-]{4,}\b",
        RegexOptions.NonBacktracking);

    // CoreVideo platform secrets (docs/reference/cvp-licence.md): a refresh credential (cvr_), device code (cvd_) or enrolment
    // token (cve_) is the prefix plus 43 base64url characters. No log line writes one; this is the belt to that braces.
    private static readonly Regex PlatformCredential = new(
        @"\bcv[rde]_[A-Za-z0-9_\-]{20,}",
        RegexOptions.NonBacktracking);

    // A DPAPI-protected value ("dpapi:" + base64): ciphertext, but it decrypts for this Windows user, so it never leaves the PC.
    private static readonly Regex DpapiBlob = new(
        @"\bdpapi:[A-Za-z0-9+/=]{8,}",
        RegexOptions.NonBacktracking);

    // The device sign-in user code inside an activation link (/activate?code=XXXX-XXXX): the code is for the screen only.
    private static readonly Regex ActivationCode = new(
        @"(/activate\?(?:[^\s#]*&)?(?:code|user_code)=)[^&\s#""']+",
        RegexOptions.IgnoreCase | RegexOptions.Compiled);

    /// <summary>Redacts secret-shaped content in a chunk of log text.</summary>
    public static string Redact(string text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return text;
        }

        text = RtmpUrlPath.Replace(text, m => $"{m.Groups[1].Value}{Placeholder}");
        text = SecretJsonField.Replace(text, m => $"\"{m.Groups[1].Value}\":\"{Placeholder}\"");
        text = SecretAssignment.Replace(text, m => $"{m.Groups[1].Value}={Placeholder}");
        text = BearerToken.Replace(text, $"Bearer {Placeholder}");
        text = JwtShaped.Replace(text, Placeholder);
        text = PlatformCredential.Replace(text, Placeholder);
        text = DpapiBlob.Replace(text, Placeholder);
        text = ActivationCode.Replace(text, m => $"{m.Groups[1].Value}{Placeholder}");
        return text;
    }
}
