using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class StudioWorkspace
{
    private void OnOpenHealth(object sender, RoutedEventArgs e)
    {
        ViewModel?.SelectTabCommand.Execute("settings");
        StudioSettingsPage.OpenHealth();
    }

    private void OnEditTiles(object sender, RoutedEventArgs e)
    {
        if (sender is FrameworkElement { Tag: string id }) ViewModel?.EditTiles(id);
    }

    private async void OnOpenSpeakerDirector(object sender, Microsoft.UI.Xaml.RoutedEventArgs e)
    {
        if (ViewModel is { } studio && XamlRoot is { } root)
            await CoreVideoPro.WinUI.Controls.SpeakerDirectorDialog.ShowForAsync(studio, root);
    }

    /// <summary>P6 Task 11: the Scene menu on a rail button, rebuilt from the scene's row on every Opening.</summary>
    private void OnSceneMenuOpening(object? sender, object e)
    {
        if (sender is not Microsoft.UI.Xaml.Controls.MenuFlyout flyout) return;
        var target = flyout.Target as FrameworkElement;
        var id = (target as Microsoft.UI.Xaml.Controls.Button)?.CommandParameter as string ?? target?.Tag as string;
        Services.SceneMenuActions.Render(ViewModel, XamlRoot, flyout, id, target);
    }
}
