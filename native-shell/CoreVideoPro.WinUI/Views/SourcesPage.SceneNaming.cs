using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class SourcesPage
{
    private async void OnCreateNamedScene(object sender, RoutedEventArgs e)
    {
        if (ViewModel is { } studio && XamlRoot is { } root)
            await SceneNamingDialog.CreateAsync(studio, root, (sender as FrameworkElement)?.Tag as string);
    }

    private async void OnRenameScene(object sender, RoutedEventArgs e)
    {
        if (ViewModel is { } studio && XamlRoot is { } root)
            await SceneNamingDialog.RenameAsync(studio, root,
                (sender as FrameworkElement)?.Tag as string ?? studio.PreviewSceneId);
    }

    /// <summary>P6 Task 11: the Scene menu on a Scenes list row, rebuilt from the row's scene on every Opening. Edit scene… cues in
    /// place (the edit navigation reveals and focuses the row).</summary>
    private void OnSceneMenuOpening(object? sender, object e)
    {
        if (sender is not Microsoft.UI.Xaml.Controls.MenuFlyout flyout) return;
        var target = flyout.Target as FrameworkElement;
        Services.SceneMenuActions.Render(ViewModel, XamlRoot, flyout, (target?.DataContext as Models.SceneDisplayItem)?.Id, target);
    }
}
