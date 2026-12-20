using System.Text.Json;

namespace CoreVideoPro.Control.Gateway;

/// <summary>A validated <c>{type:"video"}</c> request from the gateway (CVP Remote video over WHIP).
/// The bearer token is held only until the request reaches the core: it is never part of
/// <see cref="ToString"/>, a log line, a status or a state frame.</summary>
public sealed class RemoteVideoRequest
{
    public const string TrackMultiview = "multiview";
    public const string TrackProgramAudio = "pgm-audio";
    public const string TrackMonitorAudio = "monitor-audio";

    public static readonly IReadOnlyList<string> AllTracks = [TrackMultiview, TrackProgramAudio, TrackMonitorAudio];

    public const int DefaultFps = 60;
    public const int DefaultVideoKbps = 6000;

    // The core's own limits, mirrored from native/src/modules/WhipPolicy.h
    // (validateRemoteVideoRequest); GatewayRemoteVideoTests reads that header and fails if they drift.

    /// <summary><c>kRemoteVideoMinKbps</c> / <c>kRemoteVideoMaxKbps</c>.</summary>
    public const int MinVideoKbps = 300;
    public const int MaxVideoKbps = 20000;

    /// <summary>The core refuses a longer bearer token (<c>invalid-bearer-token</c>).</summary>
    public const int MaxBearerTokenLength = 4096;

    /// <summary>The core refuses a longer whipUrl (<c>invalid-whip-url</c>).</summary>
    public const int MaxWhipUrlLength = 2048;

    /// <summary><c>whipUrlHasSafeCharacters</c>: printable ASCII without space, quote, backslash,
    /// angle brackets or backtick.</summary>
    public static bool IsSafeWhipUrlText(string url) =>
        url.All(c => c > ' ' && c < (char)0x7F && c is not ('"' or '\\' or '<' or '>' or '`'));

    /// <summary>The core's token rule: printable ASCII (0x21-0x7E), no spaces.</summary>
    public static bool IsValidBearerToken(string token) =>
        token.Length is > 0 and <= MaxBearerTokenLength && token.All(c => c > ' ' && c < (char)0x7F);

    public static readonly RemoteVideoRequest Disable = new(false, null, null, DefaultFps, DefaultVideoKbps, AllTracks);

    private RemoteVideoRequest(bool enabled, Uri? whipUrl, string? bearerToken, int fps, int videoKbps, IReadOnlyList<string> tracks)
    {
        Enabled = enabled;
        WhipUrl = whipUrl;
        BearerToken = bearerToken;
        Fps = fps;
        VideoKbps = videoKbps;
        Tracks = tracks;
    }

    public bool Enabled { get; }

    public Uri? WhipUrl { get; }

    /// <summary>The short-lived publish token. Sent to the core only; never log, store or show it.</summary>
    public string? BearerToken { get; }

    public int Fps { get; }

    public int VideoKbps { get; }

    public IReadOnlyList<string> Tracks { get; }

    /// <summary>The WHIP URL without query or fragment (a token may hide in a query).</summary>
    public string? DisplayWhipUrl => WhipUrl is null ? null : WhipUrl.GetLeftPart(UriPartial.Path);

    /// <summary>SHA-256 over everything the core would be given (URL, token, fps, bitrate,
    /// tracks): lets an identical re-send be recognised without keeping the token.</summary>
    public string Fingerprint()
    {
        var text = string.Join('\n', Enabled ? "on" : "off", WhipUrl?.AbsoluteUri ?? "", BearerToken ?? "", Fps.ToString(System.Globalization.CultureInfo.InvariantCulture),
            VideoKbps.ToString(System.Globalization.CultureInfo.InvariantCulture), string.Join(",", Tracks));
        return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text)));
    }

    public override string ToString() => Enabled
        ? $"video on: {DisplayWhipUrl}, {Fps} fps, {VideoKbps} kbps, tracks {string.Join("+", Tracks)}, token {(BearerToken is null ? "none" : "set")}"
        : "video off";

    /// <summary>Validates a gateway <c>video</c> frame against the gateway this client dialled.
    /// Returns null and a reason id (<c>refused-…</c>) when the frame must not be acted on.
    /// <list type="bullet">
    /// <item><c>whipUrl</c> must be <c>https</c> on the SAME host and port as the configured gateway
    /// (and under its path prefix): the gateway can never point CVP's picture at another host.</item>
    /// <item><c>fps</c> 30 or 60 (default 60); <c>videoKbps</c> 300-20000 (default 6000);
    /// <c>tracks</c> a non-empty subset of multiview, pgm-audio, monitor-audio (default all).</item>
    /// </list></summary>
    public static RemoteVideoRequest? Parse(JsonElement frame, Uri gatewayBase, out string reason, out string message)
    {
        ArgumentNullException.ThrowIfNull(gatewayBase);
        reason = "";
        message = "";
        if (frame.ValueKind != JsonValueKind.Object) return Refuse("refused-frame", "The video request was not an object.", out reason, out message);

        if (!frame.TryGetProperty("enabled", out var enabledEl) || enabledEl.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
        {
            return Refuse("refused-enabled", "The video request did not say enabled true or false.", out reason, out message);
        }

        if (!enabledEl.GetBoolean()) return Disable;

        // "://" is required: on Linux/macOS a bare "/path" parses as an absolute file:// URI.
        if (!frame.TryGetProperty("whipUrl", out var urlEl) || urlEl.ValueKind != JsonValueKind.String ||
            urlEl.GetString() is not { } urlText || !urlText.Contains("://", StringComparison.Ordinal) ||
            urlText.Length > MaxWhipUrlLength || !IsSafeWhipUrlText(urlText) ||
            !Uri.TryCreate(urlText, UriKind.Absolute, out var whipUrl))
        {
            return Refuse("refused-whip-url", "The video request had no valid WHIP URL.", out reason, out message);
        }

        // https everywhere; http only for a local gateway (ws:// on loopback, e.g. `wrangler dev`),
        // and then only to that same loopback host and port (checked below).
        var localGateway = string.Equals(gatewayBase.Scheme, "ws", StringComparison.OrdinalIgnoreCase) && GatewayClientOptions.IsLoopback(gatewayBase.Host);
        var schemeOk = string.Equals(whipUrl.Scheme, Uri.UriSchemeHttps, StringComparison.OrdinalIgnoreCase) ||
            (localGateway && string.Equals(whipUrl.Scheme, Uri.UriSchemeHttp, StringComparison.OrdinalIgnoreCase));
        if (!schemeOk)
        {
            return Refuse("refused-not-https", "The video request's WHIP URL was not https.", out reason, out message);
        }

        if (!string.IsNullOrEmpty(whipUrl.UserInfo))
        {
            return Refuse("refused-whip-url", "The video request's WHIP URL carried a user name.", out reason, out message);
        }

        if (!string.Equals(whipUrl.IdnHost, gatewayBase.IdnHost, StringComparison.OrdinalIgnoreCase) || whipUrl.Port != gatewayBase.Port)
        {
            return Refuse("refused-host-mismatch", "The gateway asked CVP to send video to a different server than the one it is connected to.", out reason, out message);
        }

        var prefix = gatewayBase.AbsolutePath.EndsWith('/') ? gatewayBase.AbsolutePath : gatewayBase.AbsolutePath + "/";
        if (!whipUrl.AbsolutePath.StartsWith(prefix, StringComparison.Ordinal))
        {
            return Refuse("refused-host-mismatch", "The gateway asked CVP to send video outside its own address.", out reason, out message);
        }

        string? token = null;
        if (frame.TryGetProperty("bearerToken", out var tokenEl) && tokenEl.ValueKind != JsonValueKind.Null)
        {
            token = tokenEl.ValueKind == JsonValueKind.String ? tokenEl.GetString() : null;
            if (token is null || !IsValidBearerToken(token))
            {
                return Refuse("refused-token", "The video request's publish token was not usable.", out reason, out message);
            }
        }

        var fps = DefaultFps;
        if (frame.TryGetProperty("fps", out var fpsEl) && fpsEl.ValueKind != JsonValueKind.Null)
        {
            if (fpsEl.ValueKind != JsonValueKind.Number || !fpsEl.TryGetInt32(out fps) || fps is not (30 or 60))
            {
                return Refuse("refused-fps", "The video request asked for a frame rate other than 30 or 60.", out reason, out message);
            }
        }

        var kbps = DefaultVideoKbps;
        if (frame.TryGetProperty("videoKbps", out var kbpsEl) && kbpsEl.ValueKind != JsonValueKind.Null)
        {
            if (kbpsEl.ValueKind != JsonValueKind.Number || !kbpsEl.TryGetInt32(out kbps) || kbps < MinVideoKbps || kbps > MaxVideoKbps)
            {
                return Refuse("refused-bitrate", $"The video request's bitrate was outside {MinVideoKbps}-{MaxVideoKbps} kbps.", out reason, out message);
            }
        }

        IReadOnlyList<string> tracks = AllTracks;
        if (frame.TryGetProperty("tracks", out var tracksEl) && tracksEl.ValueKind != JsonValueKind.Null)
        {
            if (tracksEl.ValueKind != JsonValueKind.Array)
            {
                return Refuse("refused-tracks", "The video request's tracks were not a list.", out reason, out message);
            }

            var list = new List<string>();
            foreach (var item in tracksEl.EnumerateArray())
            {
                var name = item.ValueKind == JsonValueKind.String ? item.GetString() : null;
                if (name is null || !AllTracks.Contains(name, StringComparer.Ordinal) || list.Contains(name, StringComparer.Ordinal))
                {
                    return Refuse("refused-tracks", "The video request named a track other than multiview, pgm-audio and monitor-audio.", out reason, out message);
                }

                list.Add(name);
            }

            if (list.Count == 0) return Refuse("refused-tracks", "The video request named no tracks.", out reason, out message);
            tracks = list;
        }

        return new RemoteVideoRequest(true, whipUrl, token, fps, kbps, tracks);
    }

    private static RemoteVideoRequest? Refuse(string id, string text, out string reason, out string message)
    {
        reason = id;
        message = text;
        return null;
    }
}

/// <summary>What the core says about the remote video (<c>compositor.remoteVideoOutput</c>), or a
/// shell-side refusal. <see cref="State"/> is the core's: off, starting, connecting, live,
/// reconnecting, failed.</summary>
public sealed record RemoteVideoStatus(string State, string? Reason, string? Error)
{
    public static readonly RemoteVideoStatus Off = new("off", null, null);

    public static RemoteVideoStatus Failed(string reason, string? error = null) => new("failed", reason, error);

    /// <summary>The core's request revision this status describes (<c>remoteVideoOutput.revision</c>; 0 from an older core or a
    /// shell-side status). The link trusts a failure only once this has reached the revision the core gave its request.</summary>
    public long Revision { get; init; }

    /// <summary>The core instance this status came from (the output counts core restarts). A different one than the link's accepted
    /// request went to means the core restarted under it.</summary>
    public long CoreEpoch { get; init; }

    /// <summary>A parked failure the core says can clear by waiting (<c>remoteVideoOutput.retryable</c>).</summary>
    public bool Retryable { get; init; }

    /// <summary>Set by the link while a retry is armed: the wait before it, shown as "retrying in N s".</summary>
    public int? RetryInSeconds { get; init; }

    /// <summary>Same state and reason (the error sentence may vary without it being news).</summary>
    public bool SameAs(RemoteVideoStatus? other) =>
        other is not null && string.Equals(State, other.State, StringComparison.Ordinal) && string.Equals(Reason ?? "", other.Reason ?? "", StringComparison.Ordinal);
}

/// <summary>Result of handing a request to the core: accepted, or refused with the core's reason
/// id (e.g. <c>invalid-bitrate</c>, <c>core-unavailable</c>).</summary>
public sealed record RemoteVideoApplyResult(bool Accepted, string? Reason, string? Message, RemoteVideoStatus? Status)
{
    /// <summary>Accepted: the revision the core gave this request (its <c>requestRevision</c>), or null from an older core.</summary>
    public long? Revision { get; init; }

    /// <summary>The core instance that accepted it.</summary>
    public long CoreEpoch { get; init; }

    public static RemoteVideoApplyResult Ok(RemoteVideoStatus? status = null) => new(true, null, null, status);

    public static RemoteVideoApplyResult Refused(string reason, string? message) => new(false, reason, message, null);
}

/// <summary>The core's remote video output (<c>set-remote-video-output</c>, PR #1476). The shell
/// implements it over the media-core bridge; tests use a fake.</summary>
public interface IRemoteVideoOutput
{
    /// <summary>Sends the request to the core on behalf of <paramref name="owner"/> (one gateway
    /// link). Calls are sent one at a time, in order. Never throws for a refusal: it returns it.
    /// A released owner's calls are refused (<c>superseded</c>) and never reach the core.</summary>
    Task<RemoteVideoApplyResult> ApplyAsync(RemoteVideoRequest request, object owner, CancellationToken cancellationToken);

    /// <summary>The owner is gone: refuse every later call from it.</summary>
    void Release(object owner);

    /// <summary>The newest <c>compositor.remoteVideoOutput</c> seen (off while the core is not running).</summary>
    RemoteVideoStatus Status { get; }

    /// <summary>When <see cref="Status"/> was last confirmed by the core (null: never, or the core stopped).</summary>
    DateTimeOffset? StatusObservedAt { get; }

    /// <summary>Raised (any thread) when the core's state or reason changes.</summary>
    event Action<RemoteVideoStatus>? StatusChanged;

    /// <summary>Raised (any thread) when the media engine starts running again (not-running to running): a retry waiting for it fires
    /// at once.</summary>
    event Action? CoreStarted;
}

/// <summary>Plain words for Settings > Remote and the <c>video-status</c> frame.</summary>
public static class RemoteVideoStatusText
{
    public static string Line(RemoteVideoStatus? status)
    {
        if (status is null) return "Video: off";
        return status.State switch
        {
            "off" => "Video: off",
            "starting" or "connecting" => "Video: starting",
            "live" => "Video: sending to remote viewers",
            "reconnecting" => "Video: reconnecting — " + Reason(status.Reason),
            "failed" => "Video: failed — " + Reason(status.Reason) + (status.RetryInSeconds is { } wait ? $" — retrying in {wait} s" : ""),
            var other => "Video: " + other
        };
    }

    /// <summary>One word for the link status line, or null while the video is off.</summary>
    public static string? Short(RemoteVideoStatus? status) => status?.State switch
    {
        null or "off" => null,
        "starting" or "connecting" => "starting",
        "live" => "sending",
        var other => other
    };

    /// <summary>The core's reason ids (docs/reference/remote-video-whip.md "Loud failures") and the
    /// shell's own refusals, in words an operator can act on.</summary>
    public static string Reason(string? reason)
    {
        if (string.IsNullOrWhiteSpace(reason)) return "no reason given";
        switch (reason)
        {
            case "no-free-encoder-session": return "No free video encoder — close an ISO or stream output";
            case "no-multiview-picture": return "The multiview is not rendering";
            case "no-multiview-exporter": return "Nothing is drawing the multiview for remote video (the monitor renderer did not start)";
            case "no-hardware-encoder": return "This PC has no hardware video encoder";
            case "encoder-unhealthy": return "The video encoder stopped working";
            case "encoder-start-timeout": return "The video encoder did not start in time";
            case "whip-unreachable": return "Cannot reach the remote video server";
            case "whip-no-answer":
            case "whip-bad-answer":
            case "whip-no-location": return "The remote video server did not answer properly";
            case "ice-failed": return "No network path to the remote video server (UDP may be blocked)";
            case "dtls-failed": return "The secure video connection could not be set up";
            case "peer-silent": return "The remote video server stopped responding";
            case "webrtc-unavailable": return "This build of CoreVideo Pro cannot send remote video";
            case "core-unavailable": return "The media engine is not running";
            case "core-restarted": return "The media engine restarted";
            case "core-timeout": return "The media engine did not answer";
            case "core-error": return "The media engine failed unexpectedly";
            case "unavailable": return "Remote video is not available in this session";
            case "gateway-disconnected": return "The gateway link dropped";
            case "refused-host-mismatch": return "The gateway asked to send video to another server; refused";
            case "refused-not-https": return "The gateway's video address was not secure (https); refused";
            case "refused-fps":
            case "refused-bitrate":
            case "refused-tracks":
            case "refused-token":
            case "refused-whip-url":
            case "refused-enabled":
            case "refused-frame": return "The gateway sent a video request CoreVideo Pro could not use";
        }

        if (reason.StartsWith("whip-http-", StringComparison.Ordinal) && int.TryParse(reason.AsSpan("whip-http-".Length), out var code))
        {
            return code switch
            {
                401 or 403 => "The remote video server refused the publish token",
                >= 500 => $"The remote video server had an error (HTTP {code})",
                _ => $"The remote video server refused the video (HTTP {code})"
            };
        }

        if (reason.StartsWith("invalid-", StringComparison.Ordinal) || reason.StartsWith("missing-", StringComparison.Ordinal) ||
            reason is "unsupported-protocol" or "no-tracks")
        {
            return "The media engine refused the video settings (" + reason + ")";
        }

        return reason;
    }
}
