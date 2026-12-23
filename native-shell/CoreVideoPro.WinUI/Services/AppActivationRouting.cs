namespace CoreVideoPro.WinUI.Services;

/// <summary>Where an activation from another launch (a second double-click, an OAuth callback) goes.</summary>
internal enum ActivationTarget
{
    /// <summary>Nothing can take it: logged and dropped.</summary>
    None,

    /// <summary>The Studio's window handles it and comes to the front.</summary>
    Studio,

    /// <summary>Only the launch sign-in window is up (Task 10): it is re-activated and brought to the front; nothing else happens.</summary>
    SignInWindow,
}

/// <summary>The activation routing rule (Task 10 fix round), pure for tests.</summary>
internal static class AppActivationRouting
{
    public static ActivationTarget Route(bool hasStudio, bool studioShuttingDown, bool signInWindowUp)
    {
        if (hasStudio) return studioShuttingDown ? ActivationTarget.None : ActivationTarget.Studio;
        return signInWindowUp ? ActivationTarget.SignInWindow : ActivationTarget.None;
    }
}
