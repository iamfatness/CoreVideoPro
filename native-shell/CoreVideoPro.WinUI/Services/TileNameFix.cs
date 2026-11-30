using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Fix name… (P4 Task 9): a person's Sources name, from the rail's people list, Manage and the Source menu. One dialog, one path:
/// <c>graphics.tileNames.fixName</c>, so the control API, the dialog and Companion agree. It changes the Sources name only; a plate on air
/// takes the new name with Update (the row turns amber), never by itself.</summary>
internal static class TileNameFix
{
    public const string FieldName = "TileNameFixField";

    /// <summary>Asks for the name (prefilled with <paramref name="current"/>), then saves it. False when the operator cancelled or it was
    /// refused; a refusal is also written to the command status so it is never silent.</summary>
    public static async Task<bool> AskAsync(StudioViewModel studio, XamlRoot? root, string sourceId, string current)
    {
        if (root is null) { studio.CommandStatus = "Fix name needs the window open to ask first."; return false; }
        var field = new TextBox { Name = FieldName, Text = current, MaxLength = 128, MinWidth = 320, PlaceholderText = "Name on the tile" };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(field, "Name for the tile name plate");
        var dialog = new ContentDialog
        {
            XamlRoot = root, Title = GraphicsOperateWords.FixName.TrimEnd('…'), Content = field,
            PrimaryButtonText = "Save name", CloseButtonText = GraphicsOperateWords.Cancel, DefaultButton = ContentDialogButton.Primary,
        };
        ContentDialogResult result;
        try { result = await dialog.ShowAsync(); }
        catch (Exception ex) when (ex is InvalidOperationException or System.Runtime.InteropServices.COMException)
        {
            studio.CommandStatus = GraphicsConfirm.BlockedReason("fix the name");
            return false;
        }
        if (result != ContentDialogResult.Primary) return false;
        return await SaveAsync(studio, sourceId, field.Text ?? "");
    }

    /// <summary>The save behind the dialog (also what a probe presses): the control id, so the same validation applies.</summary>
    public static async Task<bool> SaveAsync(StudioViewModel studio, string sourceId, string name)
    {
        var saved = await GraphicsPlayoutActions.InvokeAsync(studio, "graphics.tileNames.fixName", sourceId, name.Trim());
        if (saved.Ok) return true;
        studio.CommandStatus = saved.Error ?? "Refused.";
        return false;
    }
}
