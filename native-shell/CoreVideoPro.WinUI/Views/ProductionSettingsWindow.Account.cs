using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

/// <summary>Settings → Account's dialogs (<see cref="IAccountDialogs"/>), over this window's XamlRoot. Only one ContentDialog may be
/// open per XamlRoot; the view model's commands never overlap (each is an AsyncRelayCommand and Busy gates the others).</summary>
public sealed partial class ProductionSettingsWindow
{
    private ContentDialog? _signInDialog;

    async Task IAccountDialogs.ShowSignInAsync(DeviceSignInFlow flow)
    {
        if (Content?.XamlRoot is not { } root) return;
        var panel = new DeviceSignInPanel(flow);
        var dialog = new ContentDialog
        {
            XamlRoot = root,
            RequestedTheme = ElementTheme.Dark,
            Title = "Sign in to CoreVideo",
            Content = panel,
            CloseButtonText = "Cancel",
            DefaultButton = ContentDialogButton.None,
        };
        void OnSignedIn() => dialog.Hide();
        flow.SignedIn += OnSignedIn;
        _signInDialog = dialog;
        try
        {
            await dialog.ShowAsync();
        }
        finally
        {
            flow.SignedIn -= OnSignedIn;
            _signInDialog = null;
        }
    }

    async Task<bool> IAccountDialogs.ConfirmSignOutAsync()
    {
        if (Content?.XamlRoot is not { } root) return false;
        var dialog = new ContentDialog
        {
            XamlRoot = root,
            RequestedTheme = ElementTheme.Dark,
            Title = "Sign out of CoreVideo?",
            Content = new TextBlock { Text = AccountText.SignOutConfirmText, TextWrapping = TextWrapping.WrapWholeWords, MaxWidth = 420 },
            PrimaryButtonText = "Sign out",
            CloseButtonText = "Cancel",
            // A destructive confirm focuses Cancel (the platform's own rule for /org and /activate).
            DefaultButton = ContentDialogButton.Close,
        };
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }

    async Task<SignOutRetryChoice> IAccountDialogs.AskAfterFailedSignOutAsync(string message)
    {
        if (Content?.XamlRoot is not { } root) return SignOutRetryChoice.Cancel;
        var dialog = new ContentDialog
        {
            XamlRoot = root,
            RequestedTheme = ElementTheme.Dark,
            Title = "This PC is still signed in",
            Content = new TextBlock { Text = message, TextWrapping = TextWrapping.WrapWholeWords, MaxWidth = 420 },
            PrimaryButtonText = "Try again",
            SecondaryButtonText = "Sign out anyway",
            CloseButtonText = "Cancel",
            DefaultButton = ContentDialogButton.Close,
        };
        return await dialog.ShowAsync() switch
        {
            ContentDialogResult.Primary => SignOutRetryChoice.TryAgain,
            ContentDialogResult.Secondary => SignOutRetryChoice.SignOutAnyway,
            _ => SignOutRetryChoice.Cancel,
        };
    }
}
