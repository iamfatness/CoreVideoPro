using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsDesignerControl
{
    private readonly NumberBox _graphicWidth = SizeBox("Width", "DesignerGraphicWidth");
    private readonly NumberBox _graphicHeight = SizeBox("Height", "DesignerGraphicHeight");
    private readonly StackPanel _graphicSize = new() { Spacing = 3, Margin = new Thickness(0, 0, 0, 5) };
    private readonly ToggleButton _editFrame = new() { Content = "Edit frame", FontSize = 12, MinHeight = 0,
        Padding = new Thickness(8, 2, 8, 2), HorizontalAlignment = HorizontalAlignment.Right };
    private readonly Button _framePresets = SmallButton("Frame presets ▾");
    private string? _sizeHash;
    private (double Width, double Height)? _size;

    private static NumberBox SizeBox(string dimension, string automationId)
    {
        var box = new NumberBox { Header = dimension, MinWidth = 0, Minimum = 1, Maximum = 8192,
            SmallChange = 1, LargeChange = 10, SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Compact };
        AutomationProperties.SetName(box, $"Graphic {dimension.ToLowerInvariant()} in pixels");
        AutomationProperties.SetAutomationId(box, automationId);
        return box;
    }

    private FrameworkElement BuildGraphicSize()
    {
        var header = new Grid { ColumnSpacing = 5 };
        header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        var title = Heading("GRAPHIC SIZE (PX)");
        title.VerticalAlignment = VerticalAlignment.Center;
        header.Children.Add(title);
        Grid.SetColumn(_editFrame, 1); header.Children.Add(_editFrame);
        AutomationProperties.SetName(_editFrame, "Edit graphic frame");
        ToolTipService.SetToolTip(_editFrame, "Drag an edge in the preview to reshape the graphic around its placement anchor.");
        _editFrame.Checked += (_, _) => _canvas.EditFrame = true;
        _editFrame.Unchecked += (_, _) => _canvas.EditFrame = false;
        _graphicSize.Children.Add(header);
        _graphicSize.Children.Add(Columns([_graphicWidth, _graphicHeight], [1, 1]));
        var presets = _framePresets;
        presets.HorizontalAlignment = HorizontalAlignment.Left;
        AutomationProperties.SetName(presets, "Frame presets");
        var menu = new MenuFlyout();
        foreach (var (label, width, height) in new[] { ("Full width", 1d, 0d), ("80% width", .8, 0d), ("80% width · one-third height", .8, 1d / 3) }) {
            var item = new MenuFlyoutItem { Text = label };
            item.Click += (_, _) => {
                if (!CanEdit || _session?.CompareOriginal != false) return;
                CommitPendingText();
                Apply(s => GraphicsTemplateEditor.ResizeToCanvas(s, width, height));
            };
            menu.Items.Add(item);
        }
        presets.Flyout = menu;
        _graphicSize.Children.Add(presets);
        _inspectorQueueCheck = BuildQueueCheckButton();
        _graphicSize.Children.Add(_inspectorQueueCheck);
        _graphicWidth.ValueChanged += (_, args) => ChangeGraphicSize(args.NewValue, true);
        _graphicHeight.ValueChanged += (_, args) => ChangeGraphicSize(args.NewValue, false);
        return _graphicSize;
    }

    private void RefreshGraphicSize()
    {
        var document = _session?.Draft?.Declarative == true ? _session.TemplateDocument : null;
        if (_sizeHash != document?.Hash) {
            _sizeHash = document?.Hash;
            _size = document is null ? null : GraphicsTemplateEditor.GraphicSize(document);
        }
        _graphicSize.Visibility = _size.HasValue ? Visibility.Visible : Visibility.Collapsed;
        if (_inspectorQueueCheck is not null)
            _inspectorQueueCheck.Visibility = _session?.HasQuestionSamples == true ? Visibility.Visible : Visibility.Collapsed;
        _framePresets.IsEnabled = _editFrame.IsEnabled = _graphicWidth.IsEnabled = _graphicHeight.IsEnabled = CanEdit && _session?.CompareOriginal == false;
        if (_size is { } size) {
            if (_graphicWidth.Value != size.Width) _graphicWidth.Value = size.Width;
            if (_graphicHeight.Value != size.Height) _graphicHeight.Value = size.Height;
        }
    }

    private void ChangeGraphicSize(double value, bool width)
    {
        if (_loading || !CanEdit || _session?.CompareOriginal != false || _size is not { } size) return;
        if (double.IsFinite(value) && Apply(s => GraphicsTemplateEditor.ResizeGraphic(s,
                width ? value : size.Width, width ? size.Height : value))) return;
        _loading = true;
        try { RefreshGraphicSize(); } finally { _loading = false; }
    }
}
