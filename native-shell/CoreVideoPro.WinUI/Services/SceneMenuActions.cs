using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The Scene menu's context and local handlers, shared by the Studio rail and the Scenes list (P6 Task 11). Only Take changes
/// Program; Cue to Preview, Rename, Duplicate, Move up / Move down (#1610) and Remove… leave it alone (Remove… is refused for the on-air scene).</summary>
internal static class SceneMenuActions
{
    public static SceneMenuContext ContextFor(StudioViewModel studio, string sceneId)
    {
        var (index, count) = studio.ScenePosition(sceneId);
        return new(sceneId,
            studio.Scenes.FirstOrDefault(s => s.Id == sceneId)?.Name ?? sceneId,
            string.Equals(sceneId, studio.ActiveSceneId, StringComparison.Ordinal),
            string.Equals(sceneId, studio.PreviewSceneId, StringComparison.Ordinal), studio.SceneRemovalRefusalFor(sceneId),
            TiedRows: GraphicsSceneTieRules.RowsTiedTo(sceneId, studio.GraphicsPlayout.Playlist),
            NamesOn: TileNamesSceneMigration.Tied(studio.GraphicsPlayout.Playlist, sceneId),
            Index: index, Count: count);
    }

    public static IReadOnlyDictionary<string, Func<IReadOnlyList<object?>, Task>> Handlers(StudioViewModel studio, XamlRoot? root) =>
        new Dictionary<string, Func<IReadOnlyList<object?>, Task>>
        {
            [SceneMenuBuilder.Take] = args => TakeAsync(studio, args),
            [SceneMenuBuilder.Rename] = async args =>
            {
                if (args is [string id] && root is not null) await SceneNamingDialog.RenameAsync(studio, root, id);
                else if (root is null) studio.CommandStatus = "Rename needs the window open to ask first.";
            },
            [SceneMenuBuilder.Duplicate] = args => { if (args is [string id]) studio.DuplicateSceneCommand.Execute(id); return Task.CompletedTask; },
            [SceneMenuBuilder.Remove] = args => { if (args is [string id]) studio.RemoveSceneCommand.Execute(id); return Task.CompletedTask; },
            [SceneMenuBuilder.MoveUp] = args => { if (args is [string id]) studio.MoveScene(id, -1); return Task.CompletedTask; },
            [SceneMenuBuilder.MoveDown] = args => { if (args is [string id]) studio.MoveScene(id, 1); return Task.CompletedTask; },
            [SceneMenuBuilder.Names] = async args =>
            {
                if (args is not [string id, bool on]) return;
                try { await studio.SetSceneNames(id, on); }
                catch (Exception ex) when (ex is not OutOfMemoryException) { studio.CommandStatus = ex.Message; }
            },
        };

    /// <summary>scene.select, then the ordinary Take (the labelled Program change).</summary>
    private static async Task TakeAsync(StudioViewModel studio, IReadOnlyList<object?> args)
    {
        if (args is not [string id]) return;
        studio.SelectSceneCommand.Execute(id);
        if (!string.Equals(studio.PreviewSceneId, id, StringComparison.Ordinal)) { studio.CommandStatus = "That scene could not be queued on Preview, so nothing was taken."; return; }
        if (!studio.TakeCommand.CanExecute(null)) { studio.CommandStatus = "Take is not available right now."; return; }
        var result = await studio.TakeForControlAsync();
        if (!result.Succeeded) studio.CommandStatus = result.Error ?? "Take was not confirmed by the media core.";
    }

    /// <summary>Fills <paramref name="flyout"/> for <paramref name="sceneId"/> on its Opening. <paramref name="focusOrigin"/> is where
    /// focus returns on Back after Edit scene….</summary>
    public static void Render(StudioViewModel? studio, XamlRoot? root, MenuFlyout flyout, string? sceneId, object? focusOrigin)
    {
        if (studio is null || sceneId is not { Length: > 0 }) { flyout.Items.Clear(); return; }
        ContextMenuRenderer.Render(flyout, SceneMenuBuilder.BuildItems(ContextFor(studio, sceneId)),
            item => ContextMenuDispatcher.InvokeAsync(studio, root, item, Handlers(studio, root), focusOrigin: focusOrigin),
            message => studio.CommandStatus = message);
    }
}
