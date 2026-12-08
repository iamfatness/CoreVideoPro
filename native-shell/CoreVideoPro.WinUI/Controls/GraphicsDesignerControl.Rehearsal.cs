using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsDesignerControl
{
    private readonly ToggleButton _previewScene = new() {
        Content = "Preview scene", FontSize = 12, MinHeight = 28, Padding = new Thickness(8, 3, 8, 3),
        HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(6),
    };

    private Border BuildRehearsalMonitor()
    {
        AutomationProperties.SetAutomationId(_previewScene, "DesignerPreviewScene");
        AutomationProperties.SetName(_previewScene, "Preview scene");
        ToolTipService.SetToolTip(_previewScene, "Rehearse this graphic over the Studio Preview scene on this monitor.");
        _previewScene.Checked += (_, _) => UpdatePreviewLease();
        _previewScene.Unchecked += (_, _) => UpdatePreviewLease();
        var monitor = new Grid();
        monitor.Children.Add(_canvas);
        monitor.Children.Add(_previewScene);
        return new Border { Background = StudioBrushes.Field, BorderBrush = StudioBrushes.Border,
            BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8), Padding = new Thickness(2), Child = monitor };
    }

    internal void SetPreviewScene(bool active) => _previewScene.IsChecked = active;

    private string[]? RehearsalInstances()
    {
        if (_previewScene.IsChecked != true) return null;
        if (_attached is not { DesignerPlaylistRowId: { } row } studio) return [];
        var ids = new List<string> { GraphicsPlayoutService.InstanceIdFor(row, "") };
        foreach (var instance in studio.GraphicsWorkspace.State?.Instances ?? []) {
            if (instance.InstanceId != ids[0] && studio.GraphicsPlayout.RowOf(instance.InstanceId)?.Id == row)
                ids.Add(instance.InstanceId);
        }
        return ids.ToArray();
    }
}
