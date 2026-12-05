using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Dispatching;
using Microsoft.Windows.AppLifecycle;

namespace CoreVideoPro.WinUI.Services;

public sealed class ZoomOAuthAppCoordinator
{
    // "corevideo" is THE OAuth app-return scheme: the deployed broker
    // (corevideo.iamfatness.us site-worker.js) hard-rejects any return_uri other
    // than corevideo://oauth/callback, and ZoomOAuthManifest.DefaultAppReturnUri
    // + Package.appxmanifest both declare it. "corevideopro" is kept as a legacy
    // alias only (older HKCU registrations / docs).
    public const string Protocol = "corevideo";
    public const string LegacyProtocol = "corevideopro";
    public static readonly string[] SupportedProtocols = [Protocol, LegacyProtocol];

    private readonly ZoomOAuthService _oauth;
    private readonly DispatcherQueue _dispatcher;
    private readonly OAuthCallbackDedup _handled = new();
    private Action<string>? _statusChanged;

    public ZoomOAuthAppCoordinator(ZoomOAuthService oauth, DispatcherQueue dispatcher)
    {
        _oauth = oauth;
        _dispatcher = dispatcher;
    }

    public ZoomOAuthService OAuth => _oauth;

    public void SetStatusChangedHandler(Action<string>? handler) => _statusChanged = handler;

    public void Initialize()
    {
        AppInstance.GetCurrent().Activated += OnAppActivated;
        TryHandleActivationArguments(Environment.GetCommandLineArgs());
        TryDrainPendingCallback();
    }

    public void TryDrainPendingCallback()
    {
        var pending = OAuthCallbackRelay.TryConsume();
        if (!string.IsNullOrWhiteSpace(pending))
        {
            TryHandleOAuthCallback(pending);
        }
    }

    public void Dispose()
    {
        AppInstance.GetCurrent().Activated -= OnAppActivated;
    }

    public bool TryRegisterProtocolHandler(string exePath, out string? error)
    {
        error = null;
        try
        {
            foreach (var protocol in SupportedProtocols)
            {
                using var protocolKey = Microsoft.Win32.Registry.CurrentUser.CreateSubKey($@"Software\Classes\{protocol}");
                protocolKey.SetValue("", $"URL:{protocol} Protocol");
                protocolKey.SetValue("URL Protocol", "");
                using var commandKey = protocolKey.CreateSubKey(@"shell\open\command");
                commandKey.SetValue("", $"\"{exePath}\" \"%1\"");
            }

            return true;
        }
        catch (Exception ex)
        {
            error = ex.Message;
            return false;
        }
    }

    // Raised on the activation worker thread for every second launch: nothing may escape into the running app (fix round 5).
    private void OnAppActivated(object? sender, AppActivationArguments args)
    {
        try { HandleActivationArguments(args); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { LaunchLog.Write($"oauth: activation handling failed: {ex.GetType().Name}: {ex.Message}"); }
    }

    private void TryHandleActivationArguments(string[] args)
    {
        var callback = args.FirstOrDefault(IsOAuthCallbackUrl);
        if (!string.IsNullOrWhiteSpace(callback))
        {
            TryHandleOAuthCallback(callback);
        }
    }

    public static bool IsOAuthCallbackUrl(string? value) =>
        !string.IsNullOrWhiteSpace(value) &&
        SupportedProtocols.Any(protocol =>
            value.StartsWith($"{protocol}://", StringComparison.OrdinalIgnoreCase));

    public void TryHandleOAuthCallback(string? callbackUrl)
    {
        if (!IsOAuthCallbackUrl(callbackUrl))
        {
            return;
        }

        // Fix round 4: the same callback can arrive from the pending file and from the redirected activation's arguments (and an
        // activation is handled twice, by AppInstance and by the window). It is handled once.
        if (!_handled.TryClaim(callbackUrl!))
        {
            LaunchLog.Write("oauth: duplicate callback ignored");
            return;
        }

        LaunchLog.Write("oauth: callback received");
        _ = Task.Run(async () =>
        {
            try
            {
                await _oauth.HandleRedirectUrlAsync(callbackUrl).ConfigureAwait(false);
                LaunchLog.Write("oauth: sign-in completed");
                _dispatcher.TryEnqueue(() => _statusChanged?.Invoke("Signed in with Zoom."));
            }
            catch (Exception ex)
            {
                LaunchLog.Write($"oauth: callback failed: {ex.Message}");
                _dispatcher.TryEnqueue(() => _statusChanged?.Invoke(ex.Message));
            }
        });
    }

    public void HandleActivationArguments(AppActivationArguments args)
    {
        LaunchLog.Write($"activation: kind={args.Kind}");
        // One planner, shared with the tests (fix round 5): the activation's own callback alone; else this process's command line, then
        // the pending file (a normal user's path, unchanged), then the redirected Launch activation's arguments (fix round 4: the only copy
        // an isolated primary gets; read in a try, logged on failure). The same callback from two sources is handled once.
        foreach (var callback in OAuthCallbackRelay.ActivationCallbacks(OAuthCallbackRelay.ExtractFromActivation(args), Environment.GetCommandLineArgs(),
                     OAuthCallbackRelay.TryConsume, () => OAuthCallbackRelay.LaunchArgumentsOf(args), LaunchLog.Write))
            TryHandleOAuthCallback(callback);
    }
}

/// <summary>Each OAuth callback (unique code and state) is handled once per process; bounded to the most recent <see cref="Capacity"/>.</summary>
public sealed class OAuthCallbackDedup
{
    public const int Capacity = 16;
    private readonly object _gate = new();
    private readonly LinkedList<string> _order = new();
    private readonly HashSet<string> _seen = new(StringComparer.Ordinal);

    public int Count { get { lock (_gate) return _seen.Count; } }

    public bool TryClaim(string callback)
    {
        lock (_gate)
        {
            if (!_seen.Add(callback)) return false;
            _order.AddLast(callback);
            while (_order.Count > Capacity) { _seen.Remove(_order.First!.Value); _order.RemoveFirst(); }
            return true;
        }
    }
}