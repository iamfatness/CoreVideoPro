using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Windows.System;
using XamlControl = Microsoft.UI.Xaml.Controls.Control;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>One field form for Studio EDIT and the Designer's private operator test.</summary>
internal sealed class GraphicsOperatorForm : StackPanel
{
    private readonly Dictionary<string, XamlControl> _inputs = new(StringComparer.Ordinal);
    private readonly List<Action<IReadOnlyDictionary<string, JsonElement>>> _updates = [];
    private bool _refreshing;
    internal IEnumerable<(string Id, TextBox Box)> TextInputs => _inputs.Where(p => p.Value is TextBox).Select(p => (p.Key, (TextBox)p.Value));

    public GraphicsOperatorForm(IReadOnlyList<NativeGraphicsTemplateField> fields, bool question, string idPrefix,
        Func<string, string?> readOnlyReason, Action<NativeGraphicsTemplateField, JsonElement, bool> change)
    {
        Spacing = 6;
        foreach (var field in fields.Where(GraphicsOperatorFields.Visible)) {
            var label = GraphicsOperatorFields.Label(field, question);
            var reason = readOnlyReason(field.Id);
            var message = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
            void Send(JsonElement value, bool commit)
            {
                if (_refreshing || reason is not null) return;
                if (!GraphicsOperatorFields.Valid(field, value)) {
                    message.Text = field.Type == "string" ? $"Use up to {field.MaxLength ?? 512} UTF-8 bytes." : $"Enter a valid {field.Type} value.";
                    message.Visibility = Visibility.Visible;
                    change(field, default, false);
                    return;
                }
                message.Visibility = Visibility.Collapsed;
                change(field, value, commit);
            }
            XamlControl input;
            Action<JsonElement> update;
            if (field.Choices.Count != 0) {
                var box = new ComboBox { Header = label, ItemsSource = field.Choices.Select(Display).ToArray() };
                box.SelectionChanged += (_, _) => { if (box.SelectedIndex >= 0) Send(field.Choices[box.SelectedIndex], true); };
                update = value => box.SelectedIndex = field.Choices.ToList().FindIndex(choice => value.ValueKind != JsonValueKind.Undefined && JsonElement.DeepEquals(choice, value));
                input = box;
            } else if (field.Type == "boolean") {
                var box = new ToggleSwitch { Header = label };
                box.Toggled += (_, _) => Send(JsonSerializer.SerializeToElement(box.IsOn), true);
                update = value => box.IsOn = value.ValueKind == JsonValueKind.True;
                input = box;
            } else if (field.Type == "number") {
                var box = new NumberBox { Header = label, Minimum = field.Minimum ?? -1e9, Maximum = field.Maximum ?? 1e9,
                    SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Compact };
                box.ValueChanged += (_, args) => { if (double.IsFinite(args.NewValue)) Send(JsonSerializer.SerializeToElement(args.NewValue), true); };
                update = value => box.Value = value.ValueKind == JsonValueKind.Number ? value.GetDouble() : double.NaN;
                input = box;
            } else {
                var box = new TextBox { Header = label, TextWrapping = TextWrapping.Wrap, MaxLength = field.MaxLength is > 0 and <= 4096 ? field.MaxLength.Value : 4096,
                    PlaceholderText = field.Type == "color" ? "#RRGGBB" : field.Type == "image" ? "Asset ID" : "", IsReadOnly = reason is not null };
                box.TextChanging += (_, _) => Send(JsonSerializer.SerializeToElement(box.Text), false);
                box.LostFocus += (_, _) => Send(JsonSerializer.SerializeToElement(box.Text), true);
                box.KeyDown += (_, e) => { if (e.Key == VirtualKey.Enter) Send(JsonSerializer.SerializeToElement(box.Text), true); };
                update = value => { var text = Display(value); if (box.Text != text) box.Text = text; };
                input = box;
            }
            if (reason is not null) {
                if (input is not TextBox) input.IsEnabled = false;
                ToolTipService.SetToolTip(input, reason);
                AutomationProperties.SetHelpText(input, reason);
            }
            input.HorizontalAlignment = HorizontalAlignment.Stretch;
            AutomationProperties.SetAutomationId(input, idPrefix + field.Id);
            AutomationProperties.SetName(input, label);
            _inputs[field.Id] = input;
            _updates.Add(values => {
                if (input.FocusState == FocusState.Unfocused || reason is not null)
                    update(GraphicsOperatorFields.DisplayValue(field, values));
            });
            Children.Add(input);
            if (reason is not null) Children.Add(new TextBlock { Text = reason, FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
            Children.Add(message);
        }
        if (_inputs.Count == 0)
            Children.Add(new TextBlock { Text = "This design has no published fields.", Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
    }

    private static string Display(JsonElement value) => value.ValueKind switch {
        JsonValueKind.String => value.GetString() ?? "", JsonValueKind.Undefined or JsonValueKind.Null => "", _ => value.ToString()
    };

    public void SetValues(IReadOnlyDictionary<string, JsonElement> values)
    {
        _refreshing = true;
        try { foreach (var update in _updates) update(values); } finally { _refreshing = false; }
    }

    public bool FocusField(string id)
    {
        if (!_inputs.TryGetValue(id, out var input)) return false;
        input.Focus(FocusState.Programmatic);
        if (input is TextBox text) text.SelectAll();
        input.StartBringIntoView();
        return true;
    }
}
