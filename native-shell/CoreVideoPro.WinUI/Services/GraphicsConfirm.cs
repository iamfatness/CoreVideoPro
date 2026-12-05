using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What became of a confirmation request.</summary>
public enum GraphicsConfirmAnswer { Confirmed, Declined, Blocked }

/// <summary>The one yes/no question the graphics surfaces ask before a destructive operator gesture
/// (P1 Task 5: Clear all). Cancel is the default button, so a stray Enter never clears Program.
/// WinUI allows one ContentDialog per window at a time; a request while another dialog is open answers
/// <see cref="GraphicsConfirmAnswer.Blocked"/> instead of throwing, and the caller must say so (P1 final review:
/// Clear all is the panic action and must never do nothing silently). API calls never come here (the control
/// surface does not confirm).</summary>
public static class GraphicsConfirm
{
    private static bool _open;

    /// <summary>What the operator is told when a confirmation can't open because another dialog is open.</summary>
    public static string BlockedReason(string what) => $"Close the open dialog to {what}.";

    /// <summary>True while a confirmation is on screen (probes and the hotkey path read it).</summary>
    public static bool IsOpen => _open;

    /// <summary>Shows the dialog on <paramref name="root"/>; true only when the operator pressed <paramref name="confirm"/>.</summary>
    public static async Task<bool> ConfirmAsync(XamlRoot root, string title, string body, string confirm) =>
        await AskAsync(root, title, body, confirm) == GraphicsConfirmAnswer.Confirmed;

    /// <summary>Shows the dialog on <paramref name="root"/>. Blocked = another dialog owns the window, so nothing was asked.</summary>
    public static async Task<GraphicsConfirmAnswer> AskAsync(XamlRoot root, string title, string body, string confirm)
    {
        if (_open) return GraphicsConfirmAnswer.Blocked;
        _open = true;
        try
        {
            var dialog = new ContentDialog
            {
                XamlRoot = root, Title = title, Content = new TextBlock { Text = body, TextWrapping = TextWrapping.Wrap, MaxWidth = 420 },
                PrimaryButtonText = confirm, CloseButtonText = GraphicsOperateWords.Cancel, DefaultButton = ContentDialogButton.Close,
            };
            return await dialog.ShowAsync() == ContentDialogResult.Primary ? GraphicsConfirmAnswer.Confirmed : GraphicsConfirmAnswer.Declined;
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.Runtime.InteropServices.COMException)
        {
            return GraphicsConfirmAnswer.Blocked; // another dialog already owns the window: nothing was asked
        }
        finally { _open = false; }
    }
}
