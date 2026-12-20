using System.Text.RegularExpressions;

namespace CoreVideoPro.Control.Gateway;

/// <summary>What Settings > Remote saves (in the app settings file). The show secret is NOT here:
/// it lives in <see cref="IGatewaySecretStore"/> (Windows Credential Manager in the shell).</summary>
public sealed record GatewaySettings(bool Enabled, string? Url, string? ShowId)
{
    public static GatewaySettings Default { get; } = new(false, GatewaySettingsResolver.DefaultUrl, "");
}

/// <summary>Holds the show secret outside the settings file. Keyed by show id: a secret saved for
/// one show is never sent to another.</summary>
public interface IGatewaySecretStore
{
    /// <summary>The secret saved for <paramref name="showId"/>, or null (none saved, or it was saved
    /// for a different show). Never throws.</summary>
    string? Read(string showId);

    /// <summary>Replaces the saved secret. Throws when the store cannot save (loud, not silent).</summary>
    void Write(string showId, string secret);

    void Delete();
}

public enum GatewayConfigSource
{
    /// <summary>The link is off (see <see cref="GatewayResolution.Reason"/>).</summary>
    Off,
    /// <summary>Settings > Remote drives the link.</summary>
    Settings,
    /// <summary><c>COREVIDEO_GATEWAY_URL/SHOW/KEY</c> drive the link; the settings are ignored.</summary>
    Environment
}

/// <summary>The outcome of combining the environment and the saved settings. <see cref="Options"/>
/// is null when the link should be off. <see cref="EnvironmentInControl"/> is true whenever any
/// gateway variable is set, even when the result is off (partly set variables).</summary>
public sealed record GatewayResolution(GatewayConfigSource Source, GatewayClientOptions? Options, string Reason, bool EnvironmentInControl);

/// <summary>Precedence: if any of <c>COREVIDEO_GATEWAY_URL/SHOW/KEY</c> is set, the environment is in
/// control and the saved settings are ignored (all three are then required, as before). Otherwise
/// the settings decide: "Allow remote crew" on, a valid https URL (http/ws only for loopback), a
/// show id and a saved secret for that show.</summary>
public static class GatewaySettingsResolver
{
    public const string DefaultUrl = "https://remote.corevideo.io";

    /// <summary>The gateway's own show id rule (<c>services/remote-gateway/src/validate.ts</c>).</summary>
    private static readonly Regex ShowIdPattern = new("^[A-Za-z0-9_-]{3,64}$", RegexOptions.CultureInvariant);

    public static bool EnvironmentIsSet(Func<string, string?> getEnvironment) =>
        !string.IsNullOrWhiteSpace(getEnvironment(GatewayClientOptions.UrlVariable)) ||
        !string.IsNullOrWhiteSpace(getEnvironment(GatewayClientOptions.ShowVariable)) ||
        !string.IsNullOrWhiteSpace(getEnvironment(GatewayClientOptions.KeyVariable));

    public static GatewayResolution Resolve(GatewaySettings settings, Func<string, string?> readSecret, Func<string, string?> getEnvironment)
    {
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(readSecret);
        ArgumentNullException.ThrowIfNull(getEnvironment);

        if (EnvironmentIsSet(getEnvironment))
        {
            var fromEnv = GatewayClientOptions.FromEnvironment(getEnvironment, out var reason);
            return fromEnv is null
                ? new GatewayResolution(GatewayConfigSource.Off, null, reason, true)
                : new GatewayResolution(GatewayConfigSource.Environment, fromEnv, "", true);
        }

        if (!settings.Enabled) return new GatewayResolution(GatewayConfigSource.Off, null, "Allow remote crew is off", false);

        if (!TryParseUrl(settings.Url, out var baseUri, out var urlError))
        {
            return new GatewayResolution(GatewayConfigSource.Off, null, urlError, false);
        }

        var show = (settings.ShowId ?? "").Trim();
        if (!IsValidShowId(show, out var showError))
        {
            return new GatewayResolution(GatewayConfigSource.Off, null, showError, false);
        }

        var secret = readSecret(show);
        if (string.IsNullOrWhiteSpace(secret))
        {
            return new GatewayResolution(GatewayConfigSource.Off, null, "Paste the show secret from the gateway's admin page", false);
        }

        return new GatewayResolution(GatewayConfigSource.Settings, new GatewayClientOptions(baseUri!, show, secret), "", false);
    }

    /// <summary>The Settings URL field: https:// (or wss://) for any host; http:// or ws:// only for a
    /// loopback host (a local gateway). Empty means the default gateway. No path query or fragment.</summary>
    public static bool TryParseUrl(string? value, out Uri? baseUri, out string error)
    {
        var text = string.IsNullOrWhiteSpace(value) ? DefaultUrl : value.Trim();
        if (!Uri.TryCreate(text, UriKind.Absolute, out var parsed) ||
            parsed.Scheme is not ("https" or "wss" or "http" or "ws"))
        {
            baseUri = null;
            error = "Gateway URL must start with https:// (for example " + DefaultUrl + ")";
            return false;
        }

        if (!GatewayClientOptions.TryParseBase(text, out baseUri, out var baseError))
        {
            error = baseError.Contains("wss://", StringComparison.Ordinal)
                ? "Gateway URL must start with https:// (http:// only for this PC)"
                : "Gateway URL must not have a ? or # part";
            return false;
        }

        error = "";
        return true;
    }

    public static bool IsValidShowId(string? showId, out string error)
    {
        var show = (showId ?? "").Trim();
        if (show.Length == 0)
        {
            error = "Enter the Show ID from the gateway's admin page";
            return false;
        }

        if (!ShowIdPattern.IsMatch(show))
        {
            error = "Show ID is 3 to 64 letters, numbers, - or _";
            return false;
        }

        error = "";
        return true;
    }

    /// <summary>The gateway's https origin for links (admin page, home), from the base URL.</summary>
    public static string WebOrigin(Uri? baseUri)
    {
        if (baseUri is null) return DefaultUrl;
        var scheme = baseUri.Scheme switch { "wss" => "https", "ws" => "http", var other => other };
        var builder = new UriBuilder(baseUri) { Scheme = scheme, Port = baseUri.IsDefaultPort ? -1 : baseUri.Port, Path = "", Query = "", Fragment = "" };
        return builder.Uri.GetLeftPart(UriPartial.Authority);
    }
}

/// <summary>One plain line for Settings > Remote. Problems come from <see cref="GatewayStatus.Problem"/>
/// (HTTP status and close code), never from parsing error text.</summary>
public static class GatewayStatusText
{
    public static string Line(GatewayResolution resolution, GatewayStatus? status, bool heldDown)
    {
        ArgumentNullException.ThrowIfNull(resolution);
        if (resolution.Options is null)
        {
            return resolution.Reason.Length == 0 || resolution.Reason == "Allow remote crew is off"
                ? "Off"
                : "Off — " + resolution.Reason;
        }

        if (heldDown) return "Off — disconnected (press Connect)";
        if (status is null || status.State == GatewayLinkState.Disabled) return "Off";
        if (status.State == GatewayLinkState.Connected) return "Connected";

        var admin = AdminHost(resolution.Options.BaseUri);
        var retry = status.NextRetryIn is { } wait ? $" (retrying in {Math.Max(1, Math.Round(wait.TotalSeconds)):0} s)" : "";
        return status.Problem switch
        {
            GatewayProblem.SecretRejected or GatewayProblem.SecretRotated => $"Secret rejected — paste a new one from {admin}/admin",
            GatewayProblem.ShowNotFound => "Show not found — check the Show ID",
            GatewayProblem.Replaced => "Another CoreVideo Pro connected to this show" + retry,
            GatewayProblem.Unreachable => "Can't reach gateway" + retry,
            _ => "Connecting"
        };
    }

    /// <summary>"remote.corevideo.io" (host[:port], no scheme), for copy that names the admin page.</summary>
    public static string AdminHost(Uri baseUri)
    {
        ArgumentNullException.ThrowIfNull(baseUri);
        return baseUri.IsDefaultPort ? baseUri.Host : $"{baseUri.Host}:{baseUri.Port}";
    }
}
