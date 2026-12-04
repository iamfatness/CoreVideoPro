using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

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

    private void OnSceneRailButtonLoaded(object sender, RoutedEventArgs e)
    {
        if (sender is not Button button || button.ContextFlyout is not null) return;
        var menu = new MenuFlyout();
        button.ContextFlyout = menu;
        // The rail recycles rows. Flyout.Target can still refer to a previous opening.
        menu.Opening += (_, _) => SceneMenuActions.Render(ViewModel, button.XamlRoot, menu,
            button.CommandParameter as string, button);
        button.RegisterPropertyChangedCallback(Button.CommandParameterProperty, (_, _) =>
        {
            if (menu.IsOpen) menu.Hide();
        });
    }
}
