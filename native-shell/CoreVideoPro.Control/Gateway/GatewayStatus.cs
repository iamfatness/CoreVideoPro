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
