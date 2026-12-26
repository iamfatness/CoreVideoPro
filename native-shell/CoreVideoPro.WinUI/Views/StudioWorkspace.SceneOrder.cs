using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Views;

/// <summary>#1610: reorder on the Studio Scenes rail. Drag a scene button onto another row, or Alt+Up / Alt+Down on a focused
/// scene button (focus stays on the moved scene so the key can repeat). The Scene menu's Move up / Move down is in
/// <see cref="Services.SceneMenuActions"/>.</summary>
public sealed partial class StudioWorkspace
{
    private void OnSceneRailDragStarting(UIElement sender, Microsoft.UI.Xaml.DragStartingEventArgs e)
    {
        if (sender is Button { CommandParameter: string id }) SceneReorderInput.Start(e.Data, id);
        else e.Cancel = true;
    }

    private void OnSceneRailDragOver(object sender, DragEventArgs e) => SceneReorderInput.Over(e);

    private async void OnSceneRailDrop(object sender, DragEventArgs e) =>
        await SceneReorderInput.DropAsync(ViewModel, e, SceneReorderInput.SceneIdOf(sender));

    private void OnSceneRailKeyDown(object sender, KeyRoutedEventArgs e)
    {
        var step = SceneReorderInput.Step(e);
        if (step == 0 || sender is not Button { CommandParameter: string id } || ViewModel is not { } studio) return;
        e.Handled = true;
        if (studio.MoveScene(id, step)) FocusSceneRailButton(id);
    }

    /// <summary>The rail rebuilds after a move; put keyboard focus back on the moved scene once it has.</summary>
    private void FocusSceneRailButton(string sceneId) =>
        UiDispatch.Enqueue(DispatcherQueue, Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, () =>
        {
            if (!IsLoaded || ViewModel is not { } studio) return;
            var index = studio.SceneItems.ToList().FindIndex(item => item.Id == sceneId);
            if (index < 0) return;
            SceneRailRepeater.UpdateLayout();
            var row = SceneRailRepeater.TryGetElement(index) ?? SceneRailRepeater.GetOrCreateElement(index);
            SceneRailButton(row, sceneId)?.Focus(FocusState.Keyboard);
        }, "scene-rail.focus-moved-scene");

    internal static Button? SceneRailButton(DependencyObject? row, string sceneId)
    {
        if (row is null) return null;
        if (row is Button { CommandParameter: string id } button && id == sceneId) return button;
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(row); i++)
            if (SceneRailButton(VisualTreeHelper.GetChild(row, i), sceneId) is { } found) return found;
        return null;
    }
}
