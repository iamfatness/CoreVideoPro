using System.Net;

namespace CoreVideoPro.Control.Gateway;

/// <summary>Settings for the outbound CVP Remote gateway link (contract v0 §5, v0.1 §6). CVP dials
/// OUT to <c>wss://&lt;host&gt;/show/&lt;showId&gt;/cvp</c> with <c>Authorization: Bearer
/// &lt;showSecret&gt;</c>, so the venue needs no open inbound ports and the secret is never in a
/// URL. The secret is never written to a log, a status string or <see cref="ToString"/>; every
/// text that leaves this class goes through <see cref="Redact"/>.</summary>
public sealed class GatewayClientOptions
{
    public const string UrlVariable = "COREVIDEO_GATEWAY_URL";
    public const string ShowVariable = "COREVIDEO_GATEWAY_SHOW";
    public const string KeyVariable = "COREVIDEO_GATEWAY_KEY";

    public GatewayClientOptions(Uri baseUri, string showId, string key)
    {
        ArgumentNullException.ThrowIfNull(baseUri);
        if (string.IsNullOrWhiteSpace(showId)) throw new ArgumentException("A gateway show id is required.", nameof(showId));
        if (string.IsNullOrWhiteSpace(key)) throw new ArgumentException("A gateway show key is required.", nameof(key));

        BaseUri = NormalizeBase(baseUri);
        ShowId = showId.Trim();
        Key = key.Trim();
    }

    /// <summary>Gateway origin, <c>wss://host[:port][/prefix]</c>. <c>ws://</c> is accepted only
    /// for a loopback host (tests, a local <c>wrangler dev</c>).</summary>
    public Uri BaseUri { get; }

    public string ShowId { get; }

    /// <summary>The show secret. Read only to build the <c>Authorization</c> header.</summary>
    internal string Key { get; }

    /// <summary>The <c>Authorization</c> header value for the dial. Never log it.</summary>
    public string AuthorizationHeader => "Bearer " + Key;

    /// <summary>WebSocket ping interval (and pong timeout). The contract asks for 15 s.</summary>
    public TimeSpan HeartbeatInterval { get; init; } = TimeSpan.FromSeconds(15);

    public TimeSpan MinBackoff { get; init; } = TimeSpan.FromSeconds(1);

    public TimeSpan MaxBackoff { get; init; } = TimeSpan.FromSeconds(30);

    public TimeSpan ConnectTimeout { get; init; } = TimeSpan.FromSeconds(15);

    /// <summary>A single frame that cannot be written in this long means the uplink is stuck;
    /// the link is dropped and redialled rather than queueing behind it.</summary>
    public TimeSpan SendTimeout { get; init; } = TimeSpan.FromSeconds(10);

    /// <summary>A session that stayed up at least this long resets the backoff to its minimum.
    /// A gateway that accepts and immediately drops the link keeps backing off.</summary>
    public TimeSpan StableSessionAfter { get; init; } = TimeSpan.FromSeconds(10);

    public int MaxInboundMessageBytes { get; init; } = 1024 * 1024;

    /// <summary>Outbound frames larger than this are not sent: the gateway drops CVP frames over
    /// 1 MB (contract v0.1 §6). Kept under 1 MB with headroom.</summary>
    public int MaxOutboundFrameBytes { get; init; } = 900 * 1024;

    /// <summary>Meter poll and forward cadence (contract §3: 25 Hz).</summary>
    public TimeSpan MeterInterval { get; init; } = TimeSpan.FromMilliseconds(40);

    /// <summary>Invoke results are never dropped silently. If this many are waiting on a slow
    /// uplink the link is torn down loudly and redialled (state and meters are dropped long
    /// before this, newest-wins).</summary>
    public int MaxPendingResults { get; init; } = 256;

    /// <summary>Reads the three environment variables. Returns null (gateway off) unless all are
    /// set; <paramref name="disabledReason"/> says why, without echoing the key.</summary>
    public static GatewayClientOptions? FromEnvironment(Func<string, string?> getEnvironment, out string disabledReason)
    {
        ArgumentNullException.ThrowIfNull(getEnvironment);
        var url = getEnvironment(UrlVariable);
        var show = getEnvironment(ShowVariable);
        var key = getEnvironment(KeyVariable);

        var missing = new List<string>();
        if (string.IsNullOrWhiteSpace(url)) missing.Add(UrlVariable);
        if (string.IsNullOrWhiteSpace(show)) missing.Add(ShowVariable);
        if (string.IsNullOrWhiteSpace(key)) missing.Add(KeyVariable);

        if (missing.Count == 3)
        {
            disabledReason = "off (COREVIDEO_GATEWAY_URL, COREVIDEO_GATEWAY_SHOW and COREVIDEO_GATEWAY_KEY are not set)";
            return null;
        }

        if (missing.Count > 0)
        {
            // Partly configured is an operator mistake: say so loudly rather than stay quiet.
            disabledReason = "off: partly configured, missing " + string.Join(", ", missing);
            return null;
        }

        if (!TryParseBase(url!.Trim(), out var baseUri, out var urlError))
        {
            disabledReason = "off: " + urlError;
            return null;
        }

        disabledReason = string.Empty;
        return new GatewayClientOptions(baseUri!, show!, key!);
    }

    public static bool TryParseBase(string value, out Uri? baseUri, out string error)
    {
        baseUri = null;
        if (!Uri.TryCreate(value, UriKind.Absolute, out var parsed))
        {
            error = $"{UrlVariable} is not an absolute URL";
            return false;
        }

        var scheme = parsed.Scheme.ToLowerInvariant();
        if (scheme == "https") scheme = "wss";
        if (scheme == "http") scheme = "ws";

        if (scheme == "ws" && !IsLoopback(parsed.Host))
        {
            error = $"{UrlVariable} must use wss:// (plain ws:// is accepted only for a loopback host)";
            return false;
        }

        if (scheme != "wss" && scheme != "ws")
        {
            error = $"{UrlVariable} must be a wss:// URL";
            return false;
        }

        if (!string.IsNullOrEmpty(parsed.Query) || !string.IsNullOrEmpty(parsed.Fragment))
        {
            error = $"{UrlVariable} must not carry a query or fragment (the key goes in {KeyVariable})";
            return false;
        }

        baseUri = new UriBuilder(parsed) { Scheme = scheme, Port = parsed.IsDefaultPort ? -1 : parsed.Port }.Uri;
        error = string.Empty;
        return true;
    }

    /// <summary>The dial URL. It carries no query string and no secret: the secret goes in
    /// <see cref="AuthorizationHeader"/> (contract v0.1 §6).</summary>
    public Uri BuildConnectUri() => new(BaseUri, $"show/{Uri.EscapeDataString(ShowId)}/cvp");

    /// <summary>The dial URL for logs and status (identical to <see cref="BuildConnectUri"/>).</summary>
    public string DisplayUri => BuildConnectUri().ToString();

    /// <summary>Removes the key (raw and URL-escaped) from any text before it is logged or shown.</summary>
    public string Redact(string? text)
    {
        if (string.IsNullOrEmpty(text)) return text ?? string.Empty;
        var result = text.Replace(Key, "***", StringComparison.Ordinal);
        var escaped = Uri.EscapeDataString(Key);
        if (!string.Equals(escaped, Key, StringComparison.Ordinal))
        {
            result = result.Replace(escaped, "***", StringComparison.OrdinalIgnoreCase);
        }

        return result;
    }

    public override string ToString() => $"gateway {DisplayUri} (key set)";

    private static Uri NormalizeBase(Uri uri)
    {
        // Uri(base, relative) drops the last segment unless the base ends in '/'.
        var text = uri.ToString();
        return text.EndsWith('/') ? uri : new Uri(text + "/");
    }

    private static bool IsLoopback(string host) =>
        string.Equals(host, "localhost", StringComparison.OrdinalIgnoreCase) ||
        (IPAddress.TryParse(host.Trim('[', ']'), out var address) && IPAddress.IsLoopback(address));
}
