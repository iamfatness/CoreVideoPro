using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.ApplicationModel.DataTransfer;
using Windows.System;
using Windows.UI.Core;

namespace CoreVideoPro.WinUI.Views;

/// <summary>#1610: the drag and keyboard plumbing both scene lists share (the Studio rail and the Sources page scene list).
/// A drag carries the scene id in its own format, so a source-layer drag on the Sources page never reorders scenes and a scene
/// drag never reorders layers. Drop on a row: the dragged scene takes that row's place (<see cref="StudioViewModel.MoveSceneTo"/>).
/// Alt+Up / Alt+Down on a focused row moves it one place, like the Sources layer list.</summary>
internal static class SceneReorderInput
{
    public const string Format = "CoreVideoPro.SceneId";

    public static void Start(DataPackage data, string sceneId)
    {
        data.SetData(Format, sceneId);
        data.RequestedOperation = DataPackageOperation.Move;
    }

    public static void Over(DragEventArgs e)
    {
        if (e.DataView.Contains(Format)) e.AcceptedOperation = DataPackageOperation.Move;
    }

    /// <summary>Moves the dropped scene onto <paramref name="targetSceneId"/>'s place. Never throws: it runs from async void
    /// Drop handlers (docs/reference/winui-crash-class-0xc000027b.md).</summary>
    public static async Task DropAsync(StudioViewModel? studio, DragEventArgs e, string? targetSceneId)
    {
        try
        {
            if (studio is null || targetSceneId is not { Length: > 0 } || !e.DataView.Contains(Format)) return;
            var deferral = e.GetDeferral();
            try
            {
                if (await e.DataView.GetDataAsync(Format) is string sceneId) studio.MoveSceneTo(sceneId, targetSceneId);
            }
            finally { deferral.Complete(); }
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            if (studio is not null) studio.CommandStatus = "The scene could not be moved.";
        }
    }

    /// <summary>-1 for Alt+Up, +1 for Alt+Down, else 0.</summary>
    public static int Step(KeyRoutedEventArgs e)
    {
        if (e.Key is not (VirtualKey.Up or VirtualKey.Down)) return 0;
        if (!InputKeyboardSource.GetKeyStateForCurrentThread(VirtualKey.Menu).HasFlag(CoreVirtualKeyStates.Down)) return 0;
        return e.Key == VirtualKey.Up ? -1 : 1;
    }

    /// <summary>The scene of the row that holds <paramref name="source"/> (the element a key or drop landed on).</summary>
    public static string? SceneIdOf(object? source)
    {
        for (var current = source as DependencyObject; current is not null; current = VisualTreeHelper.GetParent(current))
            if (current is FrameworkElement { DataContext: Models.SceneDisplayItem item }) return item.Id;
        return null;
    }
}
