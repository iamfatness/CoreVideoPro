using Microsoft.Windows.AppLifecycle;

namespace CoreVideoPro.WinUI.Services;

public sealed class AppActivationCoordinator
{
    public const string InstanceKey = "CoreVideoPro.WinUI.Primary";

    private readonly AppInstance _current = AppInstance.GetCurrent();
    private readonly AppInstance _primary;
    private Action<AppActivationArguments>? _onActivated;

    /// <summary>Held by the outputs drill's app (fix round 3; gated on <see cref="OutputsDrillVariable"/> in fix round 4, never on the
    /// app-folder override, so a --verify-* probe never raises it) so the browser-launched secondary, which does not inherit the drill's
    /// variables, redirects the OAuth callback without persisting a pending file into the owner's folder. A kernel object, not a file.</summary>
    internal const string IsolatedPrimaryMutexName = @"Local\CoreVideoPro.IsolatedPrimary";
    /// <summary>Set to "1" only by scripts/qa/outputs-drill.ps1 for the app it launches.</summary>
    public const string OutputsDrillVariable = "COREVIDEO_OUTPUTS_DRILL";
    private static Mutex? _isolatedPrimaryMarker;

    public static bool IsOutputsDrillRun(string? value) => value == "1";

    public AppActivationCoordinator()
    {
        _primary = AppInstance.FindOrRegisterForKey(InstanceKey);
        if (_primary.IsCurrent && IsOutputsDrillRun(Environment.GetEnvironmentVariable(OutputsDrillVariable)))
            _isolatedPrimaryMarker ??= new Mutex(false, IsolatedPrimaryMutexName);
    }

    /// <summary>Fix round 4 (re-review D): a process started with an OAuth callback while the drill's marker is up is the browser-launched
    /// copy for the drill's sign-in. It keeps its log out of the owner's folder (Program points it at %TEMP%). The drill's own app logs
    /// to its profile already.</summary>
    internal static bool ShouldLogAside(bool markerUp, bool hasCallback, bool isDrillItself) => markerUp && hasCallback && !isDrillItself;

    internal static bool CallbackCopyShouldLogAside(string[] args) =>
        ShouldLogAside(IsolatedPrimaryRunning(), args.Any(ZoomOAuthAppCoordinator.IsOAuthCallbackUrl),
            IsOutputsDrillRun(Environment.GetEnvironmentVariable(OutputsDrillVariable)));

    /// <summary>Whether a secondary persists the callback file before redirecting: only when it has a callback and the primary is not an
    /// isolated run (whose app folder the secondary cannot see; the redirected activation alone carries the callback to it).</summary>
    internal static bool ShouldPersistCallback(bool hasCallback, bool isolatedPrimaryRunning) => hasCallback && !isolatedPrimaryRunning;

    internal static bool IsolatedPrimaryRunning()
    {
        try { if (Mutex.TryOpenExisting(IsolatedPrimaryMutexName, out var marker)) { marker.Dispose(); return true; } }
        catch (Exception) { }
        return false;
    }

    public bool IsPrimaryInstance => _primary.IsCurrent;

    public AppActivationArguments CurrentActivationArguments => _current.GetActivatedEventArgs();

    public void SetActivationHandler(Action<AppActivationArguments>? handler) => _onActivated = handler;

    public void Subscribe()
    {
        _primary.Activated += OnPrimaryActivated;
    }

    public void Unsubscribe()
    {
        _primary.Activated -= OnPrimaryActivated;
    }

    public async Task<bool> TryRedirectToPrimaryAsync()
    {
        if (IsPrimaryInstance)
        {
            return false;
        }

        var activationArgs = CurrentActivationArguments;
        var callback = OAuthCallbackRelay.ExtractFromActivation(activationArgs);
        if (ShouldPersistCallback(!string.IsNullOrWhiteSpace(callback), IsolatedPrimaryRunning()))
        {
            OAuthCallbackRelay.Persist(callback!);
        }

        LaunchLog.Write("activation: redirecting secondary instance to primary");
        AllowPrimaryForeground(_primary.ProcessId, AllowSetForegroundWindow, LaunchLog.Write);
        await _primary.RedirectActivationToAsync(activationArgs).AsTask()
            .ConfigureAwait(false);
        return true;
    }

    /// <summary>
    /// Lets the primary take the foreground for this activation (Task 10 fix round): the second launch is the one the person just
    /// started, so it holds the foreground right and hands it on, and the primary's window (the Studio, or a sign-in window that opened
    /// behind other apps) can come to the front. True when granted. Never throws.
    /// </summary>
    internal static bool AllowPrimaryForeground(uint pid, Func<uint, bool> allow, Action<string> log)
    {
        if (pid == 0) return false;
        bool granted;
        try
        {
            granted = allow(pid);
        }
        catch (Exception)
        {
            granted = false;
        }
        log(granted ? "activation: the primary may take the foreground" : "activation: could not let the primary take the foreground");
        return granted;
    }

    [System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
    [return: System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.Bool)]
    private static extern bool AllowSetForegroundWindow(uint processId);

    public static string? FindOAuthCallbackUrl(IReadOnlyList<string> args) =>
        args.FirstOrDefault(ZoomOAuthAppCoordinator.IsOAuthCallbackUrl);

    private void OnPrimaryActivated(object? sender, AppActivationArguments args) =>
        _onActivated?.Invoke(args);
}