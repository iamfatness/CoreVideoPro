using System.Globalization;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Windows.System;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsDesignerControl
{
    private readonly Button _motionTab = StudioBrushes.GhostButton("Motion");
    private readonly StackPanel _motionPanel = new() { Spacing = 8, Padding = new Thickness(0, 0, 8, 8) };
    private readonly ScrollViewer _motionScroll = new() { VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, Visibility = Visibility.Collapsed };
    private string _motionPanelSignature = "";
    /// <summary>The roles the core inferred on the draft, for the first motion edit's role stamping (Task 14).</summary>
    private NativeGraphicsLayout? RoleLayout => _session?.RoleLayout;

    private void RefreshMotionPanel(IReadOnlyList<GraphicsDesignerRow> rows)
    {
        if (_motionScroll.Visibility != Visibility.Visible || _session is not { } session || _motionDrag is not null) return;
        try
        {
            var row = rows.FirstOrDefault(layer => layer.Id == session.SelectedLayerId);
            var document = session.TemplateDocument;
            var signature = $"{document?.Hash}:{row?.Id}:{_motionPhase}:{CanEdit}";
            _inspectorTitle.Text = row is null ? "NO LAYER SELECTED" :
                $"{row.Label.ToUpperInvariant()} · {(_motionPhase == "in" ? "HOW IT COMES IN" : "HOW IT LEAVES")}";
            if (_motionPanelSignature == signature) return;
            _motionPanelSignature = signature;
            _motionPanel.Children.Clear();
            if (row is null || document is null)
            {
                _motionPanel.Children.Add(Note("Choose a layer to set its motion."));
                return;
            }
            BuildMotionPanel(row.Id, row.Kind, document);
        }
        catch (Exception ex) when (ex is InvalidDataException or InvalidOperationException or System.Text.Json.JsonException)
        {
            Say(ex.Message);
        }
    }

    private void BuildMotionPanel(string id, string kind, NativeGraphicsScratch document)
    {
        var phase = _motionPhase;
        var readOnly = phase == "out" && GraphicsTemplateEditor.OutMirrorsIn(document);
        var canEdit = CanEdit && !readOnly;
        var own = GraphicsTemplateEditor.LayerMotion(document, id, phase);
        var follows = new CheckBox { Content = "Moves with the graphic", IsChecked = own is null, IsEnabled = canEdit,
            FontSize = 14, MinWidth = 0 };
        AutomationProperties.SetName(follows, "Moves with the graphic");
        follows.Click += (_, _) =>
        {
            CommitPendingText();
            var applied = Apply(scratch =>
            {
                if (follows.IsChecked == true) return GraphicsTemplateEditor.SetLayerMotion(scratch, id, phase, null, RoleLayout);
                var bar = GraphicsMotionModel.Bars(scratch, phase).Single(item => item.LayerId == id);
                return GraphicsTemplateEditor.SetLayerMotion(scratch, id, phase, MotionForBar(scratch, bar, phase), RoleLayout);
            });
            if (!applied) _motionPanelSignature = "";
            RefreshAll();
        };
        _motionPanel.Children.Add(follows);
        if (readOnly) _motionPanel.Children.Add(Note("Turn off Out mirrors In to edit the way out."));

        var moves = new Grid { RowSpacing = 4, ColumnSpacing = 4 };
        for (var i = 0; i < 4; i++) moves.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        for (var i = 0; i < (GraphicsMotionModel.Moves.Count + 3) / 4; i++) moves.RowDefinitions.Add(new() { Height = GridLength.Auto });
        for (var i = 0; i < GraphicsMotionModel.Moves.Count; i++)
        {
            var (type, label) = GraphicsMotionModel.Moves[i];
            var button = StudioBrushes.GhostButton(label);
            button.Content = new TextBlock { Text = label, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center };
            button.FontSize = 12; button.MinWidth = 0; button.MinHeight = 31; button.Padding = new Thickness(2, 2, 2, 2);
            button.HorizontalAlignment = HorizontalAlignment.Stretch;
            // Choosing a move is also a shortcut for giving this layer its own motion.
            button.IsEnabled = canEdit;
            if (own?.Type == type) { button.BorderBrush = StudioBrushes.Accent; button.Foreground = StudioBrushes.Accent; }
            AutomationProperties.SetName(button, label);
            button.Click += (_, _) =>
            {
                CommitPendingText();
                Apply(scratch =>
                {
                    var start = GraphicsTemplateEditor.LayerMotion(scratch, id, phase)?.StartMs ?? 0;
                    var move = GraphicsMotionModel.DefaultFor(type);
                    return GraphicsTemplateEditor.SetLayerMotion(scratch, id, phase,
                        move with { StartMs = Math.Min(start, 3000 - move.DurationMs) }, RoleLayout);
                });
            };
            Grid.SetColumn(button, i % 4); Grid.SetRow(button, i / 4); moves.Children.Add(button);
        }
        _motionPanel.Children.Add(moves);
        var timing = new Grid { ColumnSpacing = 6 };
        timing.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        timing.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        var basis = own ?? GraphicsMotionModel.DefaultFor("cut");
        var startBox = MotionTime(id, phase, "Starts at", basis.StartMs, duration: false, canEdit && own is not null);
        var durationBox = MotionTime(id, phase, "Takes", basis.DurationMs, duration: true, canEdit && own is not null && basis.Type != "cut");
        timing.Children.Add(startBox);
        Grid.SetColumn(durationBox, 1); timing.Children.Add(durationBox);
        _motionPanel.Children.Add(timing);
        _motionPanel.Children.Add(MotionChoice(id, phase, "Feel", GraphicsMotionModel.FeelsFor(basis.Type), basis.Easing,
            canEdit && own is not null, (move, choice) => move with { Easing = choice,
                Overshoot = choice == "back-out" ? move.Overshoot ?? 0.5 : null }));
        if (GraphicsMotionModel.Amounts(basis.Easing) is { Count: > 0 } amounts)
            _motionPanel.Children.Add(MotionChoice(id, phase, "Amount", amounts,
                (basis.Overshoot ?? 0.5).ToString(CultureInfo.InvariantCulture), canEdit && own is not null,
                (move, choice) => move with { Overshoot = double.Parse(choice, CultureInfo.InvariantCulture) }));
        if (GraphicsMotionModel.Scales(basis.Type) is { Count: > 0 } scales)
            _motionPanel.Children.Add(MotionChoice(id, phase, "Scale", scales,
                (basis.From ?? 1.06).ToString(CultureInfo.InvariantCulture), canEdit,
                (move, choice) => move with { From = double.Parse(choice, CultureInfo.InvariantCulture) }));
        if (GraphicsMotionModel.Blurs(basis.Type) is { Count: > 0 } blurs)
            _motionPanel.Children.Add(MotionChoice(id, phase, "Blur", blurs,
                (basis.Radius ?? 12).ToString(CultureInfo.InvariantCulture), canEdit,
                (move, choice) => move with { Radius = double.Parse(choice, CultureInfo.InvariantCulture) }));
        if (GraphicsMotionModel.Directions(basis.Type) is { Count: > 0 } directions)
            _motionPanel.Children.Add(MotionChoice(id, phase, basis.Type == "grow" ? "Grows" : "From", directions,
                basis.Direction, canEdit, (move, choice) => move with { Direction = choice }));
        if (GraphicsMotionModel.Distances(basis.Type) is { Count: > 0 } distances)
            _motionPanel.Children.Add(MotionChoice(id, phase, basis.Type == "rise" ? "Rises by" : "Travels", distances,
                basis.FromEdge ? "edge" : basis.Distance?.ToString(CultureInfo.InvariantCulture), canEdit,
                (move, choice) => move with { FromEdge = choice == "edge", Distance = choice == "edge" ? null : double.Parse(choice, CultureInfo.InvariantCulture) }));
        if (GraphicsMotionModel.Feathers(basis.Type) is { Count: > 0 } feathers)
            _motionPanel.Children.Add(MotionChoice(id, phase, "Edge", feathers,
                (basis.Feather ?? 0).ToString(CultureInfo.InvariantCulture), canEdit,
                (move, choice) => move with { Feather = double.Parse(choice, CultureInfo.InvariantCulture) }));
        if (kind is "Text" or "Clock") BuildStaggerChoices(id, CanEdit && own is not null);
        BuildLoopChoices(id, CanEdit);
        _motionPanel.Children.Add(Heading("WHOLE-GRAPHIC PRESETS"));
        foreach (var (preset, label) in GraphicsMotionModel.Presets)
        {
            var button = StudioBrushes.GhostButton(label);
            button.FontSize = 13; button.Padding = new Thickness(6, 3, 6, 3);
            button.HorizontalAlignment = HorizontalAlignment.Stretch;
            button.IsEnabled = canEdit;
            AutomationProperties.SetName(button, label);
            button.Click += (_, _) => { CommitPendingText(); Apply(scratch => GraphicsTemplateEditor.ApplyMotionPreset(scratch, preset)); };
            _motionPanel.Children.Add(button);
        }
        _motionPanel.Children.Add(Note("A preset fills every bar; adjust any one afterwards."));
    }

    // P6: a text layer's own move can repeat line by line or word by word.
    // Both phases share it, so it is editable whenever the layer has its own move.
    private void BuildStaggerChoices(string id, bool enabled)
    {
        var document = _session?.TemplateDocument;
        if (document is null) return;
        var stagger = GraphicsTemplateEditor.LayerStagger(document, id);
        _motionPanel.Children.Add(Heading("BUILD"));
        _motionPanel.Children.Add(PanelChoice("Builds", GraphicsMotionModel.Staggers, stagger?.By ?? "none", enabled,
            choice => scratch => GraphicsTemplateEditor.SetLayerStagger(scratch, id, choice == "none" ? null :
                new(choice, GraphicsTemplateEditor.LayerStagger(scratch, id)?.Ms ?? 80))));
        if (stagger is not null)
            _motionPanel.Children.Add(PanelChoice("Gap", GraphicsMotionModel.StaggerDelays,
                stagger.Ms.ToString(CultureInfo.InvariantCulture), enabled,
                choice => scratch => GraphicsTemplateEditor.SetLayerStagger(scratch, id,
                    stagger with { Ms = double.Parse(choice, CultureInfo.InvariantCulture) })));
        if (!enabled && stagger is null) _motionPanel.Children.Add(Note("Give this layer its own move to build it line by line or word by word."));
    }

    // P7: a looping accent runs while the graphic is on air, on top of its In and Out.
    private void BuildLoopChoices(string id, bool enabled)
    {
        var document = _session?.TemplateDocument;
        if (document is null) return;
        var loop = GraphicsTemplateEditor.LayerLoop(document, id);
        _motionPanel.Children.Add(Heading("LOOP"));
        _motionPanel.Children.Add(PanelChoice("Loops", GraphicsMotionModel.Loops, loop?.Type ?? "none", enabled,
            choice => scratch => GraphicsTemplateEditor.SetLayerLoop(scratch, id,
                choice == "none" ? null : GraphicsMotionModel.DefaultLoop(choice))));
        if (loop is not null)
        {
            _motionPanel.Children.Add(PanelChoice("Repeats", GraphicsMotionModel.LoopPeriods,
                loop.PeriodMs.ToString(CultureInfo.InvariantCulture), enabled,
                choice => scratch =>
                {
                    var period = double.Parse(choice, CultureInfo.InvariantCulture);
                    var current = GraphicsTemplateEditor.LayerLoop(scratch, id) ?? loop;
                    return GraphicsTemplateEditor.SetLayerLoop(scratch, id, current with { PeriodMs = period,
                        DurationMs = current.DurationMs is { } crossing ? Math.Min(crossing, period) : null });
                }));
            if (loop.Type is "sweep" or "drift")
                _motionPanel.Children.Add(PanelChoice(loop.Type == "sweep" ? "Crosses from" : "Drifts",
                    GraphicsMotionModel.LoopDirections(loop.Type), loop.Direction, enabled,
                    choice => scratch => GraphicsTemplateEditor.SetLayerLoop(scratch, id,
                        (GraphicsTemplateEditor.LayerLoop(scratch, id) ?? loop) with { Direction = choice })));
            _motionPanel.Children.Add(Note("Loops play on Program, on a cued Preview, and in Loop on this canvas."));
        }
    }

    private ComboBox PanelChoice(string label, IReadOnlyList<(string Id, string Label)> choices, string? selected, bool enabled,
        Func<string, Func<NativeGraphicsScratch, NativeGraphicsScratch>> change)
    {
        var combo = new ComboBox { Header = label, HorizontalAlignment = HorizontalAlignment.Stretch, IsEnabled = enabled };
        foreach (var choice in choices) combo.Items.Add(new ComboBoxItem { Content = choice.Label, Tag = choice.Id });
        combo.SelectedItem = combo.Items.OfType<ComboBoxItem>().FirstOrDefault(item => item.Tag as string == selected);
        AutomationProperties.SetName(combo, label);
        combo.SelectionChanged += (_, _) =>
        {
            if (_loading || combo.SelectedItem is not ComboBoxItem { Tag: string choice }) return;
            DispatcherQueue.TryEnqueue(() => { if (!Apply(change(choice))) _motionPanelSignature = ""; });
        };
        return combo;
    }

    private TextBox MotionTime(string id, string phase, string label, double milliseconds, bool duration, bool enabled)
    {
        var initial = FormattableString.Invariant($"{milliseconds / 1000:0.00#} s");
        var box = new TextBox { Header = label, Text = initial,
            IsEnabled = enabled, MinWidth = 0, FontSize = 14 };
        AutomationProperties.SetName(box, label);
        bool Commit()
        {
            try
            {
                var value = GraphicsMotionModel.ParseSeconds(box.Text) * 1000;
                return Apply(scratch =>
                {
                    var own = GraphicsTemplateEditor.LayerMotion(scratch, id, phase)
                        ?? throw new InvalidOperationException("Give this layer its own motion first.");
                    return GraphicsTemplateEditor.SetLayerMotion(scratch, id, phase,
                        duration ? own with { DurationMs = value } : own with { StartMs = value }, RoleLayout);
                });
            }
            catch (InvalidDataException ex) { Say(ex.Message); return false; }
        }
        box.TextChanging += (_, _) => { if (!_loading && box.Text != initial) _pending.Track(id, Commit); };
        box.KeyDown += (_, e) => { if (e.Key == VirtualKey.Enter) { e.Handled = true; CommitPendingText(); } };
        box.LostFocus += (_, _) => DispatcherQueue.TryEnqueue(CommitPendingText);
        return box;
    }

    private ComboBox MotionChoice(string id, string phase, string label, IReadOnlyList<(string Id, string Label)> choices,
        string? selected, bool enabled, Func<GraphicsLayerMotion, string, GraphicsLayerMotion> change)
    {
        var combo = new ComboBox { Header = label, HorizontalAlignment = HorizontalAlignment.Stretch, IsEnabled = enabled };
        foreach (var choice in choices) combo.Items.Add(new ComboBoxItem { Content = choice.Label, Tag = choice.Id });
        combo.SelectedItem = combo.Items.OfType<ComboBoxItem>().FirstOrDefault(item => item.Tag as string == selected);
        AutomationProperties.SetName(combo, label);
        combo.SelectionChanged += (_, _) =>
        {
            if (_loading || combo.SelectedItem is not ComboBoxItem { Tag: string choice }) return;
            DispatcherQueue.TryEnqueue(() => Apply(scratch =>
            {
                var own = GraphicsTemplateEditor.LayerMotion(scratch, id, phase)
                    ?? throw new InvalidOperationException("Give this layer its own motion first.");
                return GraphicsTemplateEditor.SetLayerMotion(scratch, id, phase, change(own, choice), RoleLayout);
            }));
        };
        return combo;
    }
}
