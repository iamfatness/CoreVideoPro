using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsDesignerControl
{
    private readonly Button _operatorTest = StudioBrushes.GhostButton("Test as operator");
    private readonly StackPanel _authorCommands = new() { Orientation = Orientation.Horizontal, Spacing = 5 };
    private readonly StackPanel _operatorFields = new() { Spacing = 8 };
    private Border? _authorLayers, _authorInspector, _operatorPanel;
    private Button? _operatorCheckQueue;
    private GraphicsOperatorForm? _operatorForm;
    private string? _operatorFormHash;
    private bool _operatorFormQuestion;

    private Border BuildOperatorPanel()
    {
        var content = new StackPanel { Spacing = 8 };
        content.Children.Add(Heading("OPERATOR TEST"));
        var motion = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4 };
        foreach (var (label, action) in new[] { ("Play in", "in"), ("Hold", "hold"), ("Play out", "out") }) {
            var play = StudioBrushes.GhostButton(label);
            CompactButton(play);
            AutomationProperties.SetAutomationId(play, "DesignerOperatorMotion_" + action);
            play.Click += (_, _) => {
                if (action == "hold") _session?.StopPreviewPlay();
                else _session?.PlayPreview(action);
            };
            motion.Children.Add(play);
        }
        content.Children.Add(motion);
        _operatorCheckQueue = BuildQueueCheckButton();
        AutomationProperties.SetAutomationId(_operatorCheckQueue, "DesignerOperatorCheckQueue");
        content.Children.Add(_operatorCheckQueue);
        content.Children.Add(_operatorFields);
        var panel = Panel(new ScrollViewer { Content = content, VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled });
        panel.Visibility = Visibility.Collapsed;
        return panel;
    }

    internal void SetOperatorTest(bool active)
    {
        if (_session is null || (_session.OperatorTestActive == active) || (active && !CanEdit)) return;
        if (active) CommitPendingText();
        _session.SetOperatorTest(active);
        RefreshOperatorTest();
        Say(active ? "Testing this graphic privately. Click text in the picture to edit its value." : "Back in the Designer. Your authored copy is restored.");
    }

    private void RefreshOperatorTest()
    {
        if (_session is null || _operatorPanel is null || _authorInspector is null || _authorLayers is null) return;
        bool active = _session.OperatorTestActive;
        _operatorTest.IsEnabled = CanEdit;
        _operatorTest.Content = active ? "Done testing" : "Test as operator";
        var authorVisibility = active ? Visibility.Collapsed : Visibility.Visible;
        _authorCommands.Visibility = _playPreview.Visibility = _compareOriginal.Visibility = _motionExpand.Visibility = authorVisibility;
        if (_motionStrip is not null) _motionStrip.Visibility = !active && _motionExpanded ? Visibility.Visible : Visibility.Collapsed;
        _operatorPanel.Visibility = active ? Visibility.Visible : Visibility.Collapsed;
        _authorInspector.Visibility = _authorLayers.Visibility = active ? Visibility.Collapsed : Visibility.Visible;
        _body.ColumnDefinitions[0].Width = new GridLength(active ? 0 : 210);
        _compareOriginal.IsEnabled = !active && CanEdit;
        _undo.IsEnabled &= !active;
        if (!active || _session.TemplateDocument is not { } document) {
            _operatorFormHash = null;
            if (_operatorForm is not null) {
                _operatorForm = null;
                _operatorFields.Children.Clear();
            }
            return;
        }
        bool question = _session.HasQuestionSamples || GraphicsOperatorFields.IsQuestionLook(_session.Draft?.TemplateId ?? "");
        if (_operatorCheckQueue is not null) _operatorCheckQueue.Visibility = _session.HasQuestionSamples ? Visibility.Visible : Visibility.Collapsed;
        if (_operatorFormHash != document.Hash || _operatorFormQuestion != question) {
            _operatorFormHash = document.Hash;
            _operatorFormQuestion = question;
            _operatorForm = new GraphicsOperatorForm(GraphicsTemplateEditor.TemplateFields(document), question, "DesignerOperatorField_", _ => null,
                (field, value, _) => { if (value.ValueKind != JsonValueKind.Undefined) _session.TryOperatorValue(field, value); });
            _operatorFields.Children.Clear();
            _operatorFields.Children.Add(_operatorForm);
        }
        if (_session.Preview?.Fields is { ValueKind: JsonValueKind.Object } values)
            _operatorForm?.SetValues(values.EnumerateObject().ToDictionary(p => p.Name, p => p.Value, StringComparer.Ordinal));
    }

    private bool FocusOperatorFieldForLayer(string id)
    {
        if (_session?.OperatorTestActive != true || _session.TemplateDocument is not { } document) return false;
        var layer = GraphicsTemplateEditor.Layer(document, id);
        return layer.ValueKind == JsonValueKind.Object && layer.TryGetProperty("type", out var type) && type.GetString() == "text" &&
            layer.TryGetProperty("text", out var text) && text.ValueKind == JsonValueKind.Object && text.TryGetProperty("field", out var bound) &&
            bound.ValueKind == JsonValueKind.String && _operatorForm?.FocusField(bound.GetString()!) == true;
    }
}
