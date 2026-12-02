using Microsoft.Windows.AppLifecycle;
using Windows.ApplicationModel.Activation;

namespace CoreVideoPro.WinUI.Services;

internal static class OAuthCallbackRelay
{
    private static string PendingPath => CoreVideoPro.MediaCore.Services.CoreVideoAppData.PathOf("oauth-callback.pending");

    public static void Persist(string callbackUrl)
    {
        if (!ZoomOAuthAppCoordinator.IsOAuthCallbackUrl(callbackUrl))
        {
            return;
        }

        Directory.CreateDirectory(Path.GetDirectoryName(PendingPath)!);
        File.WriteAllText(PendingPath, callbackUrl);
        LaunchLog.Write("oauth: callback persisted for primary instance");
    }

    public static string? TryConsume()
    {
        if (!File.Exists(PendingPath))
        {
            return null;
        }

        try
        {
            var callback = File.ReadAllText(PendingPath).Trim();
            File.Delete(PendingPath);
            return ZoomOAuthAppCoordinator.IsOAuthCallbackUrl(callback) ? callback : null;
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"oauth: failed to consume pending callback: {ex.Message}");
            return null;
        }
    }

    /// <summary>Fix round 4: the protocol is registered by hand as <c>"exe" "%1"</c>, so the browser-launched copy redirects a Launch
    /// activation whose arguments carry the callback. The callback URL in those arguments (quoted or bare, after the exe or alone), or null.</summary>
    public static string? FindCallbackInLaunchArguments(string? arguments)
    {
        if (string.IsNullOrWhiteSpace(arguments)) return null;
        foreach (System.Text.RegularExpressions.Match token in System.Text.RegularExpressions.Regex.Matches(arguments, "\"([^\"]*)\"|(\\S+)"))
        {
            var value = (token.Groups[1].Success ? token.Groups[1].Value : token.Groups[2].Value).Trim();
            if (ZoomOAuthAppCoordinator.IsOAuthCallbackUrl(value)) return value;
        }
        return null;
    }

    /// <summary>The arguments of a Launch activation (a redirected one carries the secondary's command line), else null.</summary>
    public static string? LaunchArgumentsOf(AppActivationArguments args) =>
        args.Kind == ExtendedActivationKind.Launch && args.Data is ILaunchActivatedEventArgs launch ? launch.Arguments : null;

    /// <summary>The callbacks one activation hands over, in order (before the once-only gate). A Protocol activation's URI alone, as
    /// before. Otherwise, as before, this process's own command line and then the pending file (which the secondary writes on a normal
    /// user's path, so that path is unchanged), and last, new in fix round 4, the redirected Launch activation's arguments: the only
    /// copy an isolated primary (the drill's sign-in) receives. The same callback from two sources is handled once (OAuthCallbackDedup).
    /// ZoomOAuthAppCoordinator.HandleActivationArguments calls exactly this (fix round 5). Reading the Launch arguments runs on the
    /// activation worker thread; a throw there is logged (<paramref name="log"/>) and never escapes into the running app.</summary>
    public static IReadOnlyList<string> ActivationCallbacks(string? activationCallback, IReadOnlyList<string> commandLine, Func<string?> drainPending,
        Func<string?> launchArguments, Action<string> log)
    {
        if (!string.IsNullOrWhiteSpace(activationCallback)) return [activationCallback];
        var callbacks = new List<string>();
        if (commandLine.FirstOrDefault(ZoomOAuthAppCoordinator.IsOAuthCallbackUrl) is { } own) callbacks.Add(own);
        if (drainPending() is { Length: > 0 } pending) callbacks.Add(pending);
        string? arguments = null;
        try { arguments = launchArguments(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { log($"oauth: could not read the activation's launch arguments: {ex.GetType().Name}: {ex.Message}"); }
        if (FindCallbackInLaunchArguments(arguments) is { } launched) callbacks.Add(launched);
        return callbacks;
    }

    public static string? ExtractFromActivation(AppActivationArguments args)
    {
        if (args.Kind == ExtendedActivationKind.Protocol &&
            args.Data is IProtocolActivatedEventArgs protocolArgs)
        {
            return protocolArgs.Uri?.ToString();
        }

        return AppActivationCoordinator.FindOAuthCallbackUrl(Environment.GetCommandLineArgs());
    }
}