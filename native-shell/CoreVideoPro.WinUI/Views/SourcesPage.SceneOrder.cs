using CoreVideoPro.WinUI.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;

namespace CoreVideoPro.WinUI.Views;

/// <summary>#1610: reorder in the Sources page scene list, the same gestures as the Studio rail. A drag never changes the
/// selection (so never cues Preview); Alt+Up / Alt+Down is taken before the list's own arrow handling, so it moves the focused
/// scene instead of selecting the next one.</summary>
public sealed partial class SourcesPage
{
    private void OnSceneDragStarting(object sender, DragItemsStartingEventArgs e)
    {
        if (e.Items.FirstOrDefault() is SceneDisplayItem item) SceneReorderInput.Start(e.Data, item.Id);
        else e.Cancel = true;
    }

    private void OnSceneDragOver(object sender, DragEventArgs e) => SceneReorderInput.Over(e);

    private async void OnSceneDrop(object sender, DragEventArgs e) =>
        await SceneReorderInput.DropAsync(ViewModel, e, SceneReorderInput.SceneIdOf(sender));

    private void OnScenePickerKeyDown(object sender, KeyRoutedEventArgs e)
    {
        var step = SceneReorderInput.Step(e);
        if (step == 0 || ViewModel is not { } studio) return;
        var id = (e.OriginalSource as ListViewItem)?.Content is SceneDisplayItem focused ? focused.Id : SceneReorderInput.SceneIdOf(e.OriginalSource);
        if (id is null) return;
        e.Handled = true;
        if (studio.MoveScene(id, step)) FocusScenePickerRow(id);
    }

    /// <summary>The list rebuilds after a move; put keyboard focus back on the moved scene's row once it has.</summary>
    private void FocusScenePickerRow(string sceneId) =>
        UiDispatch.Enqueue(DispatcherQueue, Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, () =>
        {
            if (!IsLoaded || ViewModel?.SceneItems.FirstOrDefault(item => item.Id == sceneId) is not { } item) return;
            ScenePicker.ScrollIntoView(item);
            ScenePicker.UpdateLayout();
            // Programmatic, not Keyboard: a keyboard focus can move the single selection, which would cue Preview.
            (ScenePicker.ContainerFromItem(item) as ListViewItem)?.Focus(FocusState.Programmatic);
        }, "scene-picker.focus-moved-scene");
}
