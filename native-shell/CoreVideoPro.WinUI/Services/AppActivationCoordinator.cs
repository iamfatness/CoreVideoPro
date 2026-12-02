using Microsoft.Windows.AppLifecycle;

namespace CoreVideoPro.WinUI.Services;

public sealed class AppActivationCoordinator
{
    public const string InstanceKey = "CoreVideoPro.WinUI.Primary";

    private readonly AppInstance _current = AppInstance.GetCurrent();
    private readonly AppInstance _primary;
    private Action<AppActivationArguments>? _onActivated;

    /// <summary>Held by an isolated primary (COREVIDEO_APP_DATA_DIR, the outputs drill's sign-in run) so the browser-launched secondary,
    /// which does not inherit that variable, redirects the OAuth callback to it without persisting a pending file into the owner's folder
    /// (fix round 3). A kernel object, not a file.</summary>
    internal const string IsolatedPrimaryMutexName = @"Local\CoreVideoPro.IsolatedPrimary";
    private static Mutex? _isolatedPrimaryMarker;

    public AppActivationCoordinator()
    {
        _primary = AppInstance.FindOrRegisterForKey(InstanceKey);
        if (_primary.IsCurrent && CoreVideoPro.MediaCore.Services.CoreVideoAppData.Overridden)
            _isolatedPrimaryMarker ??= new Mutex(false, IsolatedPrimaryMutexName);
    }

    /// <summary>Whether a secondary persists the callback file before redirecting: only when it has a callback and the primary is not an
    /// isolated run (whose app folder the secondary cannot see; the redirected activation alone carries the callback to it).</summary>
    internal static bool ShouldPersistCallback(bool hasCallback, bool isolatedPrimaryRunning) => hasCallback && !isolatedPrimaryRunning;

    private static bool IsolatedPrimaryRunning()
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
        await _primary.RedirectActivationToAsync(activationArgs).AsTask()
            .ConfigureAwait(false);
        return true;
    }

    public static string? FindOAuthCallbackUrl(IReadOnlyList<string> args) =>
        args.FirstOrDefault(ZoomOAuthAppCoordinator.IsOAuthCallbackUrl);

    private void OnPrimaryActivated(object? sender, AppActivationArguments args) =>
        _onActivated?.Invoke(args);
}