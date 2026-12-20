using System.Text.RegularExpressions;

namespace CoreVideoPro.Control.Gateway;

/// <summary>What Settings > Remote saves (in the app settings file). The show secret is NOT here:
/// it lives in <see cref="IGatewaySecretStore"/> (a DPAPI file in the shell).</summary>
public sealed record GatewaySettings(bool Enabled, string? Url, string? ShowId)
{
    public static GatewaySettings Default { get; } = new(false, GatewaySettingsResolver.DefaultUrl, "");
}

/// <summary>Holds show secrets outside the settings file, one per show id. Saving one show's secret
/// never removes another's, and a secret saved for one show is never sent to another.</summary>
public interface IGatewaySecretStore
{
    /// <summary>The secret saved for <paramref name="showId"/>, or null. Never throws.</summary>
    string? Read(string showId);

    /// <summary>Saves (or replaces) the secret for <paramref name="showId"/> only. Throws when the
    /// store cannot save (loud, not silent).</summary>
    void Write(string showId, string secret);

    /// <summary>Removes the secret for <paramref name="showId"/> only.</summary>
    void Delete(string showId);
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

/// <summary>Why a Settings > Remote gateway URL was refused.</summary>
public enum GatewayUrlProblem
{
    None,
    /// <summary>Not an absolute http(s)/ws(s) URL.</summary>
    NotAUrl,
    /// <summary>http:// or ws:// for a host that is not this PC.</summary>
    PlainTextNotLoopback,
    /// <summary>Has a path (e.g. /admin/): the dial would go to the wrong place.</summary>
    HasPath,
    /// <summary>Has a ?query or #fragment.</summary>
    HasQueryOrFragment
}

/// <summary>The outcome of combining the environment and the saved settings. <see cref="Options"/>
/// is null when the link should be off; <see cref="Reason"/> then says why, in plain words with no
/// "off" prefix (the status line adds it once). <see cref="EnvironmentInControl"/> is true whenever
/// any gateway variable is set, even when the result is off (partly set variables).</summary>
public sealed record GatewayResolution(GatewayConfigSource Source, GatewayClientOptions? Options, string Reason, bool EnvironmentInControl);

/// <summary>Precedence: if any of <c>COREVIDEO_GATEWAY_URL/SHOW/KEY</c> is set, the environment is in
/// control and the saved settings are ignored (all three are then required, as before). Otherwise
/// the settings decide: "Allow remote crew" on, a valid https site address (http only for
/// loopback), a show id and a saved secret for that show.</summary>
public static class GatewaySettingsResolver
{
    public const string DefaultUrl = "https://remote.corevideo.io";

    public const string ToggleOffReason = "Allow remote crew is off";

    public static readonly string[] EnvironmentVariables =
        [GatewayClientOptions.UrlVariable, GatewayClientOptions.ShowVariable, GatewayClientOptions.KeyVariable];

    /// <summary>The gateway's own show id rule (<c>services/remote-gateway/src/validate.ts</c>).</summary>
    private static readonly Regex ShowIdPattern = new("^[A-Za-z0-9_-]{3,64}$", RegexOptions.CultureInvariant);

    public static IReadOnlyList<string> EnvironmentVariablesSet(Func<string, string?> getEnvironment) =>
        EnvironmentVariables.Where(name => !string.IsNullOrWhiteSpace(getEnvironment(name))).ToArray();

    public static bool EnvironmentIsSet(Func<string, string?> getEnvironment) =>
        EnvironmentVariablesSet(getEnvironment).Count > 0;

    /// <summary>Resolves with an already-read secret (no store I/O here): <paramref name="secretForShow"/>
    /// is the secret saved for <paramref name="settings"/>' show id, or null.</summary>
    public static GatewayResolution Resolve(GatewaySettings settings, string? secretForShow, Func<string, string?> getEnvironment)
    {
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(getEnvironment);

        var set = EnvironmentVariablesSet(getEnvironment);
        if (set.Count > 0)
        {
            if (set.Count < EnvironmentVariables.Length)
            {
                var missing = EnvironmentVariables.Except(set);
                return new GatewayResolution(GatewayConfigSource.Off, null, "environment variables partly set, missing " + string.Join(", ", missing), true);
            }

            var fromEnv = GatewayClientOptions.FromEnvironment(getEnvironment, out var reason);
            return fromEnv is null
                ? new GatewayResolution(GatewayConfigSource.Off, null, StripOffPrefix(reason), true)
                : new GatewayResolution(GatewayConfigSource.Environment, fromEnv, "", true);
        }

        if (!settings.Enabled) return new GatewayResolution(GatewayConfigSource.Off, null, ToggleOffReason, false);

        if (!TryParseUrl(settings.Url, out var baseUri, out var urlProblem))
        {
            return new GatewayResolution(GatewayConfigSource.Off, null, UrlMessage(urlProblem), false);
        }

        var show = (settings.ShowId ?? "").Trim();
        if (!IsValidShowId(show, out var showError))
        {
            return new GatewayResolution(GatewayConfigSource.Off, null, showError, false);
        }

        if (string.IsNullOrWhiteSpace(secretForShow))
        {
            return new GatewayResolution(GatewayConfigSource.Off, null, "Paste the show secret from the gateway's admin page", false);
        }

        return new GatewayResolution(GatewayConfigSource.Settings, new GatewayClientOptions(baseUri!, show, secretForShow), "", false);
    }

    /// <summary>Convenience overload that reads the secret through <paramref name="readSecret"/> once.</summary>
    public static GatewayResolution Resolve(GatewaySettings settings, Func<string, string?> readSecret, Func<string, string?> getEnvironment)
    {
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(readSecret);
        var show = (settings.ShowId ?? "").Trim();
        var needsSecret = !EnvironmentIsSet(getEnvironment) && settings.Enabled && show.Length > 0;
        return Resolve(settings, needsSecret ? readSecret(show) : null, getEnvironment);
    }

    /// <summary>The Settings URL field: the gateway's SITE ADDRESS only. https:// (or wss://) for any
    /// host; http:// or ws:// only for a loopback host (a local gateway). Empty means the default.
    /// A path, query or fragment is refused (a path would send the dial to the wrong place).</summary>
    public static bool TryParseUrl(string? value, out Uri? baseUri, out GatewayUrlProblem problem)
    {
        baseUri = null;
        var text = string.IsNullOrWhiteSpace(value) ? DefaultUrl : value.Trim();
        if (!Uri.TryCreate(text, UriKind.Absolute, out var parsed) ||
            parsed.Scheme is not ("https" or "wss" or "http" or "ws") ||
            string.IsNullOrEmpty(parsed.Host))
        {
            problem = GatewayUrlProblem.NotAUrl;
            return false;
        }

        if (parsed.Scheme is "http" or "ws" && !GatewayClientOptions.IsLoopback(parsed.Host))
        {
            problem = GatewayUrlProblem.PlainTextNotLoopback;
            return false;
        }

        if (!string.IsNullOrEmpty(parsed.Query) || !string.IsNullOrEmpty(parsed.Fragment) || text.Contains('?') || text.Contains('#'))
        {
            problem = GatewayUrlProblem.HasQueryOrFragment;
            return false;
        }

        if (parsed.AbsolutePath != "/")
        {
            problem = GatewayUrlProblem.HasPath;
            return false;
        }

        if (!GatewayClientOptions.TryParseBase(parsed.GetLeftPart(UriPartial.Authority), out baseUri, out _))
        {
            problem = GatewayUrlProblem.NotAUrl;  // unreachable after the checks above; kept loud
            return false;
        }

        problem = GatewayUrlProblem.None;
        return true;
    }

    public static string UrlMessage(GatewayUrlProblem problem) => problem switch
    {
        GatewayUrlProblem.None => "",
        GatewayUrlProblem.PlainTextNotLoopback => "Gateway URL must start with https:// (http:// only for this PC)",
        GatewayUrlProblem.HasPath or GatewayUrlProblem.HasQueryOrFragment => "Use the site address only, e.g. " + DefaultUrl,
        _ => "Gateway URL must start with https://, e.g. " + DefaultUrl
    };

    /// <summary>The secret box takes a paste only once a valid Show ID is entered: the secret is
    /// saved for that show, and the admin page shows it only once.</summary>
    public static bool CanPasteSecret(string? showId) => IsValidShowId(showId, out _);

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

    private static string StripOffPrefix(string reason)
    {
        var text = (reason ?? "").Trim();
        if (text.StartsWith("off:", StringComparison.OrdinalIgnoreCase)) text = text[4..].TrimStart();
        else if (text.StartsWith("off ", StringComparison.OrdinalIgnoreCase)) text = text[4..].TrimStart();
        return text;
    }
}

/// <summary>Plain lines for Settings > Remote. Problems come from <see cref="GatewayStatus.Problem"/>
/// (HTTP status and close code), never from parsing error text.</summary>
public static class GatewayStatusText
{
    public static string Line(GatewayResolution resolution, GatewayStatus? status, bool heldDown)
    {
        ArgumentNullException.ThrowIfNull(resolution);
        if (resolution.Options is null)
        {
            return resolution.Reason.Length == 0 || resolution.Reason == GatewaySettingsResolver.ToggleOffReason
                ? "Off"
                : "Off — " + resolution.Reason;
        }

        if (heldDown) return "Off — disconnected (press Connect)";
        if (status is null) return "Off";
        if (status.State == GatewayLinkState.Connected) return "Connected";
        if (status.Problem == GatewayProblem.StartFailed)
        {
            // Plain language only; the raw exception goes to launch.log.
            return "Couldn't start the gateway link (details in launch.log) — press Connect to retry";
        }

        if (status.State == GatewayLinkState.Disabled) return "Off";

        var admin = AdminHost(resolution.Options.BaseUri);
        var retry = status.NextRetryIn is { } wait ? $" (retrying in {Math.Max(1, Math.Round(wait.TotalSeconds)):0} s)" : "";
        return status.Problem switch
        {
            GatewayProblem.SecretRejected or GatewayProblem.SecretRotated => $"Secret rejected — paste a new one from {admin}/admin",
            GatewayProblem.ShowNotFound => "Show not found — check the Show ID",
            GatewayProblem.Replaced => "Another CoreVideo Pro took over this show (press Connect to take it back)",
            GatewayProblem.Unreachable => "Can't reach gateway" + retry,
            _ => "Connecting"
        };
    }

    /// <summary>The note shown when environment variables are in control. Names exactly which are
    /// set and, when the set is partial, which are missing. Empty when none is set.</summary>
    public static string EnvironmentNote(Func<string, string?> getEnvironment)
    {
        var set = GatewaySettingsResolver.EnvironmentVariablesSet(getEnvironment);
        if (set.Count == 0) return "";
        var missing = GatewaySettingsResolver.EnvironmentVariables.Except(set).ToArray();
        var setText = $"{string.Join(", ", set)} {(set.Count == 1 ? "is" : "are")} set on this PC";
        return missing.Length == 0
            ? setText + ", so environment variables are in control. The settings below are ignored until they are removed."
            : setText + $", so environment variables are in control, but {string.Join(", ", missing)} {(missing.Length == 1 ? "is" : "are")} missing and the link stays off. Set the missing {(missing.Length == 1 ? "one" : "ones")}, or remove {(set.Count == 1 ? "it" : "them")} to use the settings below.";
    }

    /// <summary>"remote.corevideo.io" (host[:port], no scheme), for copy that names the admin page.</summary>
    public static string AdminHost(Uri baseUri)
    {
        ArgumentNullException.ThrowIfNull(baseUri);
        return baseUri.IsDefaultPort ? baseUri.Host : $"{baseUri.Host}:{baseUri.Port}";
    }
}
