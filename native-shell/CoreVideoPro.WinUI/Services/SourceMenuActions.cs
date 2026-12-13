using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The local handlers behind the Source menu's <c>local.source.*</c> ids, shared by the Sources list (Task 9), the Studio
/// wall (Task 10) and scene layers (Task 12): preview, rename, grade, ISO and remove from scene. None of them changes Program.</summary>
internal static class SourceMenuActions
{
    /// <summary>The menu context for a Show Input row. The audio channel is the one <c>edit://audio/</c> resolves for the source. An
    /// unassigned input has no source id (null), so Edit source… and Send to Preview are disabled rather than acting on <c>input-N</c>.</summary>
    public static SourceMenuContext ContextFor(StudioViewModel studio, ShowInputSlotViewModel input, string? sceneId = null, string? routeId = null)
    {
        var sourceId = input.IsAssigned && input.SourceId is { Length: > 0 } id ? id : null;
        var channel = input.SourceId is { Length: > 0 } source
            ? EditTargetResolver.AudioChannel(source, studio.AudioParticipantRows.Select(r => r.Id).ToList()) : null;
        return WithTileNames(studio, new SourceMenuContext(sourceId, input.DisplayName, input.SlotNumber, input.IsAssigned, input.IsDisplayNameEditable,
            input.ShowIsoToggle, input.IsoEnabled, channel, sceneId, routeId,
            sceneId is not null && string.Equals(sceneId, studio.ActiveSceneId, StringComparison.Ordinal)));
    }

    /// <summary>Adds what the menu's Fix name (for tile names)… and Hide / Show tile name items need (P4 Task 9): the Tile names row, whether
    /// it hides this person, and why the items are off for a source that is not a person. Every Source menu context goes through here.</summary>
    public static SourceMenuContext WithTileNames(StudioViewModel studio, SourceMenuContext context)
    {
        var (row, rowId, hidden, reason) = studio.TileNameMenuState(context.SourceId);
        return context with { TileNamesRow = row, TileNamesRowId = rowId, TileNameHidden = hidden, TileNamesReason = reason };
    }

    /// <summary>The handler table <see cref="ContextMenuDispatcher.InvokeAsync"/> takes. <paramref name="input"/> finds a Show Input by slot number.</summary>
    public static IReadOnlyDictionary<string, Func<IReadOnlyList<object?>, Task>> Handlers(StudioViewModel studio, XamlRoot? root,
        Func<int, ShowInputSlotViewModel?> input) => new Dictionary<string, Func<IReadOnlyList<object?>, Task>>
    {
        [SourceMenuBuilder.Preview] = args => { Preview(studio, args); return Task.CompletedTask; },
        [SourceMenuBuilder.Rename] = args => RenameAsync(studio, root, Slot(args) is { } s ? input(s) : null),
        [SourceMenuBuilder.Grade] = args => { if (Slot(args) is { } s && input(s) is { } row) SourceGradeLauncher.Open(studio, row); return Task.CompletedTask; },
        [SourceMenuBuilder.Iso] = args => { if (Slot(args) is { } s && input(s) is { } row) row.IsoEnabled = !row.IsoEnabled; return Task.CompletedTask; },
        [SourceMenuBuilder.FixTileName] = args => args is [string sourceId, ..] ? TileNameFix.AskAsync(studio, root, sourceId, studio.TileNameCurrent(sourceId)) : Task.CompletedTask,
        [SourceMenuBuilder.RemoveFromScene] = args =>
        {
            if (args is [string sceneId, string routeId] && studio.RemovePreviewSceneRoute(sceneId, routeId) is { } refusal) studio.CommandStatus = refusal;
            return Task.CompletedTask;
        },
    };

    /// <summary>Cues a one-up of the source in Preview; Program is unchanged.</summary>
    public static void Preview(StudioViewModel studio, IReadOnlyList<object?> args)
    {
        if (args is not [string sourceId, string name, ..]) return;
        var slot = args.Count > 2 && args[2] is int n ? n - 1 : 0;
        studio.PreviewMultiviewTileCommand.Execute(MultiviewSurfaceTiles.ForSource(sourceId, name, slot));
    }

    /// <summary>Asks for a new name (blank resets to the derived name), then applies it as <c>input.name</c> does.</summary>
    public static async Task RenameAsync(StudioViewModel studio, XamlRoot? root, ShowInputSlotViewModel? input)
    {
        if (input is null) return;
        if (root is null) { studio.CommandStatus = "Rename needs the window open to ask first."; return; }
        var shownDefault = input.DefaultDisplayName;   // #1425: the default shown at open, not the one at Apply
        var field = new TextBox { Name = "SourceNameField", Text = input.DisplayName, PlaceholderText = input.DefaultDisplayName, MinWidth = 320 };
        AutomationPropertiesName(field, $"Name for input {input.SlotNumber}");
        var dialog = new ContentDialog
        {
            XamlRoot = root, Title = $"Rename input {input.SlotNumber}", Content = field,
            PrimaryButtonText = "Rename", CloseButtonText = GraphicsOperateWords.Cancel, DefaultButton = ContentDialogButton.Primary,
        };
        ContentDialogResult result;
        try { result = await dialog.ShowAsync(); }
        catch (Exception ex) when (ex is InvalidOperationException or System.Runtime.InteropServices.COMException)
        {
            studio.CommandStatus = GraphicsConfirm.BlockedReason("rename the source");
            return;
        }
        if (result == ContentDialogResult.Primary) input.SetDisplayNameFromDialog(field.Text ?? string.Empty, shownDefault);
    }

    private static void AutomationPropertiesName(DependencyObject element, string name) =>
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(element, name);

    private static int? Slot(IReadOnlyList<object?> args) => args.Count > 0 && args[0] is int n ? n : null;
}
