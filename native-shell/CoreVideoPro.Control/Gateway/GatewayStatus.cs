namespace CoreVideoPro.Control.Gateway;

public enum GatewayLinkState
{
    /// <summary>Not configured (or partly configured — <see cref="GatewayStatus.LastError"/> says which).</summary>
    Disabled,
    Connecting,
    Connected,
    /// <summary>The last dial or session failed; the client is waiting out its backoff.</summary>
    Error
}

/// <summary>Why the link is not up, in terms the operator can act on. Classified from the
/// handshake's HTTP status and the gateway's close code, never from error text.</summary>
public enum GatewayProblem
{
    None,
    /// <summary>The gateway could not be reached (DNS, TLS, timeout, dropped link, 5xx).</summary>
    Unreachable,
    /// <summary>The gateway refused the secret at the handshake (HTTP 401/403). The gateway answers
    /// an unknown-but-well-formed show the same way, so this also covers a show that was never set up.</summary>
    SecretRejected,
    /// <summary>The gateway closed the link with 4001: the show secret was rotated in /admin. The
    /// client holds the link down (no redial) until it is restarted with a new secret.</summary>
    SecretRotated,
    /// <summary>HTTP 404 at the handshake: the show id is not one the gateway accepts.</summary>
    ShowNotFound,
    /// <summary>The gateway closed the link with 4000: another CVP connected to the same show. The
    /// client holds the link down (no redial, so two CVPs never flap) until Connect.</summary>
    Replaced,
    /// <summary>The connector could not be built or started (set by the controller, not the client).</summary>
    StartFailed
}

/// <summary>Observable gateway link status. Never contains the show key.</summary>
public sealed record GatewayStatus(
    GatewayLinkState State,
    string? LastError,
    DateTimeOffset Since,
    string? Endpoint,
    int ConsecutiveFailures,
    TimeSpan? NextRetryIn,
    long DroppedStateFrames,
    long DroppedMeterFrames)
{
    /// <summary>The last failure's class. Kept while the client redials (Connecting after an
    /// error), cleared once connected.</summary>
    public GatewayProblem Problem { get; init; }

    public static GatewayStatus Disabled(string? reason) =>
        new(GatewayLinkState.Disabled, string.IsNullOrWhiteSpace(reason) ? null : reason, DateTimeOffset.UtcNow, null, 0, null, 0, 0);

    /// <summary>One line for the launch log and the shell's status surface.</summary>
    public string Describe()
    {
        var text = State switch
        {
            GatewayLinkState.Disabled => "gateway: disabled",
            GatewayLinkState.Connecting => $"gateway: connecting to {Endpoint}" + (ConsecutiveFailures > 0 ? $" (retry {ConsecutiveFailures})" : string.Empty),
            GatewayLinkState.Connected => $"gateway: connected to {Endpoint}",
            _ => $"gateway: link error" + (NextRetryIn is { } wait ? $", retrying in {wait.TotalSeconds:0.0} s" : string.Empty)
        };

        return LastError is { Length: > 0 } && State != GatewayLinkState.Connected ? $"{text} — {LastError}" : text;
    }
}
