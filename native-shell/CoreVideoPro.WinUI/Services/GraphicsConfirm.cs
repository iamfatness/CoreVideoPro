using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The one yes/no question the graphics surfaces ask before a destructive operator gesture
/// (P1 Task 5: Clear all). Cancel is the default button, so a stray Enter never clears Program.
/// WinUI allows one ContentDialog per window at a time; a second request while one is open answers
/// "no" instead of throwing. API calls never come here (the control surface does not confirm).</summary>
public static class GraphicsConfirm
{
    private static bool _open;

    /// <summary>True while a confirmation is on screen (probes and the hotkey path read it).</summary>
    public static bool IsOpen => _open;

    /// <summary>Shows the dialog on <paramref name="root"/>; true only when the operator pressed <paramref name="confirm"/>.</summary>
    public static async Task<bool> ConfirmAsync(XamlRoot root, string title, string body, string confirm)
    {
        if (_open) return false;
        _open = true;
        try
        {
            var dialog = new ContentDialog
            {
                XamlRoot = root, Title = title, Content = new TextBlock { Text = body, TextWrapping = TextWrapping.Wrap, MaxWidth = 420 },
                PrimaryButtonText = confirm, CloseButtonText = GraphicsOperateWords.Cancel, DefaultButton = ContentDialogButton.Close,
            };
            return await dialog.ShowAsync() == ContentDialogResult.Primary;
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.Runtime.InteropServices.COMException)
        {
            return false; // another dialog already owns the window: nothing was confirmed
        }
        finally { _open = false; }
    }
}
