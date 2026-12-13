using System;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Input;
using Windows.System;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class StudioWorkspace
{
    /// <summary>Studio width (px) from which the top-bar Settings button shows its word beside the gear.
    /// Below it the gear, tooltip and automation name remain (#1427, docs/reference/studio-layout-fit.md).</summary>
    internal const double SettingsLabelMinWidth = 1600;

    internal static bool ShowsSettingsLabel(double clientWidth) => clientWidth >= SettingsLabelMinWidth;

    /// <summary>The Ctrl+comma accelerator opens Settings from every tab, whatever has focus (it is not a typing key).</summary>
    private void AttachSettingsShortcut()
    {
        var accelerator = new KeyboardAccelerator { Key = (VirtualKey)188, Modifiers = VirtualKeyModifiers.Control };
        accelerator.Invoked += (_, args) =>
        {
            args.Handled = true;
            try
            {
                var command = ViewModel?.OpenProductionSettingsCommand;
                if (command is not null && command.CanExecute(null)) command.Execute(null);
            }
            catch (Exception ex) { LaunchLog.Write($"settings: Ctrl+, failed {ex.GetType().Name}: {ex.Message}"); }
        };
        KeyboardAccelerators.Add(accelerator);
    }

    /// <summary>Shows the word beside the gear only when the bar is wide enough (see <see cref="SettingsLabelMinWidth"/>).</summary>
    private void AttachSettingsLabelFit()
    {
        SizeChanged += (_, args) =>
            SettingsButtonLabel.Visibility = ShowsSettingsLabel(args.NewSize.Width) ? Visibility.Visible : Visibility.Collapsed;
    }
}
