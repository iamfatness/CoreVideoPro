using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Settings → Account's dialogs, built in one place so the window shows them and the account-page probe captures them.</summary>
public static class AccountDialogs
{
    /// <summary>The sign-out confirm: names the organisation, says the show and Zoom are unaffected, and focuses Cancel.</summary>
    public static ContentDialog SignOutConfirm(XamlRoot root, string title, string message) => new()
    {
        XamlRoot = root,
        RequestedTheme = ElementTheme.Dark,
        Title = title,
        Content = Body(message),
        PrimaryButtonText = "Sign out this PC",
        CloseButtonText = "Cancel",
        // A destructive confirm focuses Cancel (the platform's own rule for /org and /activate).
        DefaultButton = ContentDialogButton.Close,
    };

    /// <summary>After a sign-out the platform did not confirm: Try again, Sign out anyway, or Cancel (focused).</summary>
    public static ContentDialog SignOutFailed(XamlRoot root, string message) => new()
    {
        XamlRoot = root,
        RequestedTheme = ElementTheme.Dark,
        Title = "This PC is still signed in",
        Content = Body(message),
        PrimaryButtonText = "Try again",
        SecondaryButtonText = "Sign out anyway",
        CloseButtonText = "Cancel",
        DefaultButton = ContentDialogButton.Close,
    };

    public static SignOutRetryChoice Choice(ContentDialogResult result) => result switch
    {
        ContentDialogResult.Primary => SignOutRetryChoice.TryAgain,
        ContentDialogResult.Secondary => SignOutRetryChoice.SignOutAnyway,
        _ => SignOutRetryChoice.Cancel,
    };

    private static TextBlock Body(string message) => new() { Text = message, TextWrapping = TextWrapping.WrapWholeWords, MaxWidth = 420 };
}
