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

    async Task<bool> IAccountDialogs.ConfirmSignOutAsync(string title, string message)
    {
        if (Content?.XamlRoot is not { } root) return false;
        return await AccountDialogs.SignOutConfirm(root, title, message).ShowAsync() == ContentDialogResult.Primary;
    }

    async Task<SignOutRetryChoice> IAccountDialogs.AskAfterFailedSignOutAsync(string message)
    {
        if (Content?.XamlRoot is not { } root) return SignOutRetryChoice.Cancel;
        return AccountDialogs.Choice(await AccountDialogs.SignOutFailed(root, message).ShowAsync());
    }
}
