using System.Net;
using System.Net.Http.Headers;

namespace CoreVideoPro.Control.Gateway;

/// <summary>The outcome of revoking one invite.</summary>
public enum GatewayRevokeOutcome
{
    /// <summary>The gateway revoked the invite and closed its pages.</summary>
    Revoked,
    /// <summary>No invite with that id for this show (already revoked, expired, or an account, not an invite).</summary>
    NotFound,
    /// <summary>The gateway refused the show secret.</summary>
    Unauthorized,
    /// <summary>The link is not configured (Remote off or no secret), so there is nothing to authenticate with.</summary>
    NotConfigured,
    /// <summary>The gateway could not be reached or answered with another error.</summary>
    Failed,
}

/// <summary>Revokes one invite with the show secret CVP already dials the gateway with: <c>DELETE
/// /show/&lt;showId&gt;/invites/&lt;inviteId&gt;</c> with <c>Authorization: Bearer &lt;showSecret&gt;</c>, the gateway's
/// show-secret invite API (services/remote-gateway/src/index.ts <c>legacyRevokeInvite</c>, audited as the show secret).
/// The gateway closes that invite's pages. Accounts are not invites: the gateway answers 404 and an account's access is
/// managed on the admin page. The secret is only ever put in the Authorization header; no text built here carries it.</summary>
public static class GatewayInviteRevoke
{
    /// <summary>The HTTPS (HTTP for a loopback <c>ws://</c> test gateway) URL of one invite, under the gateway's base path.</summary>
    public static Uri BuildUri(GatewayClientOptions options, string inviteId)
    {
        ArgumentNullException.ThrowIfNull(options);
        if (string.IsNullOrWhiteSpace(inviteId)) throw new ArgumentException("An invite id is required.", nameof(inviteId));
        var scheme = options.BaseUri.Scheme switch { "wss" => "https", "ws" => "http", var other => other };
        var http = new UriBuilder(options.BaseUri) { Scheme = scheme, Port = options.BaseUri.IsDefaultPort ? -1 : options.BaseUri.Port }.Uri;
        return new Uri(http, $"show/{Uri.EscapeDataString(options.ShowId)}/invites/{Uri.EscapeDataString(inviteId.Trim())}");
    }

    public static async Task<GatewayRevokeOutcome> RevokeAsync(HttpClient http, GatewayClientOptions options, string inviteId,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(http);
        using var request = new HttpRequestMessage(HttpMethod.Delete, BuildUri(options, inviteId));
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", options.Key);
        try
        {
            using var response = await http.SendAsync(request, cancellationToken).ConfigureAwait(false);
            return response.StatusCode switch
            {
                HttpStatusCode.OK => GatewayRevokeOutcome.Revoked,
                HttpStatusCode.NotFound => GatewayRevokeOutcome.NotFound,
                HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden => GatewayRevokeOutcome.Unauthorized,
                _ => GatewayRevokeOutcome.Failed
            };
        }
        catch (Exception ex) when (ex is HttpRequestException or TaskCanceledException && !cancellationToken.IsCancellationRequested)
        {
            return GatewayRevokeOutcome.Failed;
        }
    }
}
