using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Keyed row cards (P1 final review I3). A card is rebuilt only when its STRUCTURE changes (rows added, removed or
/// reordered; a change of kind, name, hotkey, text, timing, guests or the Q&amp;A queue). Air state, pending, refusals, selection
/// and the Manage remove state are written into the existing elements, so a Show click, a refusal or another row's tally
/// change never destroys the card under keyboard focus (spec section 3: focus survives a live state refresh) and never churns
/// the rail's element tree (stutter anti-goal, winui-crash-class-0xc000027b.md).</summary>
public sealed partial class GraphicsPlayoutControl
{
    private sealed class InstanceView
    {
        public required string InstanceId { get; init; }
        public required object?[] Target { get; init; }
        public bool NoCue { get; init; }
        public Ellipse? Dot { get; set; }
        public Button? Cue { get; set; }
        public Button? Primary { get; set; }
        public Button? Remove { get; set; }
        public Grid? Line { get; set; }
        public string LineKey { get; init; } = "";
        public AirState? Shown { get; set; }
    }

    private sealed class RowView
    {
        public required string Key { get; init; }
        public required string RowId { get; init; }
        public required Border Card { get; init; }
        public bool Multi { get; init; }
        public List<InstanceView> Instances { get; } = [];
        public TextBlock Refusal { get; set; } = null!;
        public Button? ManageRemove { get; set; }
        public TextBlock? ClockReadout { get; set; }
        public List<Button> ClockChips { get; } = [];
        /// <summary>Focusable parts by a role that is stable across a rebuild, so focus can follow a rebuilt card.</summary>
        public Dictionary<string, UIElement> Focusables { get; } = new(StringComparer.Ordinal);
    }

    private readonly Dictionary<string, RowView> _rowViews = new(StringComparer.Ordinal);
    private FrameworkElement? _emptyState;
    private static readonly Brush Transparent = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
    /// <summary>Row cards built since the control was created (the probe reads it to prove a state refresh rebuilt nothing).</summary>
    internal int CardBuildsForProbe { get; private set; }

    private string RowStructureKey(GraphicsPlaylistRow row, IReadOnlyList<GraphicsPlaylistEntry> guests, string subject, int index, int count, GraphicsPlayoutService playout)
    {
        var key = $"{row.Id}:{row.Kind}:{row.Feed}:{row.Name}:{row.Hotkey}:{row.PlayOutAfterMs}:{row.FollowSources}:{row.TemplateId}:{row.HasVariants}:{row.Clock?.Mode}:{row.Clock?.DurationSeconds}:{CurrentText(row)}:{(IsManage ? $"{index}/{count}" : "")}|" +
            string.Join('|', guests.Select(e => $"{e.SourceId}:{e.Label}:{e.Title}:{e.SourceId == subject}"));
        if (row.Feed == GraphicsPlaylistRow.QuestionFeed)
            key += $"|q:{playout.NextQuestion?.Text}\u001f{playout.NextQuestion?.Title}|{playout.ApprovedQuestions}|{_attached?.OhgShow is not null}";
        return key;
    }

    private void RefreshList(StudioViewModel studio, IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<GraphicsPlaylistEntry> entries, string subject, bool libraryBusy)
    {
        var playout = studio.GraphicsPlayout;
        // _listSignature is the list's global key: a mode change (or a reset to "") rebuilds every card.
        var global = $"{Mode}|{rows.Count == 0 && libraryBusy}";
        if (global != _listSignature) { _listSignature = global; _rowViews.Clear(); _emptyState = null; }
        if (rows.Count == 0)
        {
            _rowViews.Clear();
            _emptyState ??= EmptyState(libraryBusy);
            if (_list.Children.Count != 1 || !ReferenceEquals(_list.Children[0], _emptyState)) { _list.Children.Clear(); _list.Children.Add(_emptyState); }
            return;
        }
        _emptyState = null;
        var focusRole = FocusedRole(out var focused);
        var desired = new List<RowView>(rows.Count);
        for (var index = 0; index < rows.Count; index++)
        {
            var row = rows[index];
            var guests = entries.Where(e => e.RowId == row.Id).ToArray();
            var key = RowStructureKey(row, guests, subject, index, rows.Count, playout);
            if (!_rowViews.TryGetValue(row.Id, out var view) || view.Key != key) view = RowCard(row, guests, key);
            desired.Add(view);
        }
        _rowViews.Clear();
        foreach (var view in desired) _rowViews[view.RowId] = view;
        var same = _list.Children.Count == desired.Count;
        for (var i = 0; same && i < desired.Count; i++) same = ReferenceEquals(_list.Children[i], desired[i].Card);
        if (!same)
        {
            // Structural change: keep every unchanged card element, move only what moved, insert only what is new.
            var wanted = desired.Select(v => (UIElement)v.Card).ToList();
            for (var i = _list.Children.Count - 1; i >= 0; i--) if (!wanted.Contains(_list.Children[i])) _list.Children.RemoveAt(i);
            for (var i = 0; i < wanted.Count; i++)
            {
                var at = _list.Children.IndexOf(wanted[i]);
                if (at == i) continue;
                if (at < 0) _list.Children.Insert(i, wanted[i]); else _list.Children.Move((uint)at, (uint)i);
            }
        }
        for (var i = 0; i < rows.Count; i++) UpdateRowView(desired[i], rows[i], playout);
        RestoreFocus(focusRole, focused);
    }

    /// <summary>The role ("rowId|role") of the focused rail element, or null when focus is outside the row cards.</summary>
    private string? FocusedRole(out UIElement? focused)
    {
        focused = XamlRoot is null ? null : FocusManager.GetFocusedElement(XamlRoot) as UIElement;
        if (focused is null) return null;
        foreach (var view in _rowViews.Values)
            foreach (var (role, element) in view.Focusables)
                if (ReferenceEquals(element, focused)) return view.RowId + "|" + role;
        return null;
    }

    /// <summary>Puts focus back after a refresh when it was lost: on the same element when it survived, else on the element with
    /// the same role in the rebuilt card, else on the rebuilt card itself.</summary>
    private void RestoreFocus(string? role, UIElement? focused)
    {
        if (role is null || focused is null || focused.FocusState != FocusState.Unfocused) return;
        var rowId = role[..role.IndexOf('|')]; var part = role[(rowId.Length + 1)..];
        if (!_rowViews.TryGetValue(rowId, out var view)) return;
        var target = view.Focusables.TryGetValue(part, out var match) && match.Visibility == Visibility.Visible ? match : view.Card;
        target.Focus(FocusState.Programmatic);
    }

    /// <summary>Writes air state, pending, refusal, selection and the Manage remove state into an existing card.</summary>
    private void UpdateRowView(RowView view, GraphicsPlaylistRow row, GraphicsPlayoutService playout)
    {
        var selected = _selectedKey == row.Id || (view.Multi && _selectedKey.StartsWith(row.Id + "|", StringComparison.Ordinal));
        var border = selected ? StudioBrushes.Text : StudioBrushes.Border;
        if (!ReferenceEquals(view.Card.BorderBrush, border)) view.Card.BorderBrush = border;
        foreach (var instance in view.Instances)
        {
            var state = StateOf(instance.InstanceId);
            if (instance.Dot is { } dot && instance.Shown != state) dot.Fill = DotBrush(state);
            ApplyButtons(instance, state, playout.IsPending(instance.InstanceId));
            instance.Shown = state;
            if (instance.Line is { } line)
            {
                var background = _selectedKey == instance.LineKey ? StudioBrushes.SurfaceRaised : Transparent;
                if (!ReferenceEquals(line.Background, background)) line.Background = background;
            }
        }
        var refusal = playout.Refusal(row.Id) ?? "";
        if (view.Refusal.Text != refusal) view.Refusal.Text = refusal;
        view.Refusal.Visibility = refusal.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        if (view.ManageRemove is { } remove)
        {
            var onAir = RowIsAir(row.Id);
            remove.IsEnabled = !onAir;
            ToolTipService.SetToolTip(remove, onAir ? "On air: hide it first" : GraphicsOperateWords.RemoveGraphic);
        }
        if (view.ClockReadout is { } readout && row.Clock is { } settings)
        {
            var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
            var instance = _attached?.GraphicsWorkspace.State?.Instances.FirstOrDefault(i => i.InstanceId == id);
            var text = instance?.Clock is { } clock ? $"{clock.Text} · {clock.State}" : $"{TimeSpan.FromSeconds(settings.DurationSeconds):m\\:ss} · not cued";
            if (readout.Text != text) readout.Text = text;
            var enabled = instance is not null && !playout.IsPending(id);
            foreach (var chip in view.ClockChips) chip.IsEnabled = enabled;
        }
    }

    /// <summary>The row's Cue, Show/Hide and Remove cue (✕) buttons, built once. <see cref="ApplyButtons"/> shows the right ones:
    /// Cue + Show when off, Show + ✕ when cued, Hide when on Program. Show becomes Hide on the same button, so the key the operator
    /// just pressed keeps focus. The rail labels Remove cue as ✕ (named "Remove cue" for assistive tech and the tooltip).</summary>
    private StackPanel ActionButtons(RowView view, InstanceView instance)
    {
        var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        Button Make(string label, string role)
        {
            var button = StudioBrushes.ChipButton(label);
            panel.Children.Add(button);
            view.Focusables[role + ":" + instance.InstanceId] = button;
            return button;
        }
        if (!instance.NoCue) // a Caption row has no Preview stage
        {
            instance.Cue = Make(GraphicsOperateWords.Cue, "cue");
            instance.Cue.Click += async (_, _) => { if (!Inert(instance.Cue)) await Invoke(GraphicsPlayoutActions.ToPreview, instance.Target); };
        }
        // The primary button: Show (off or cued) or Hide (on Program), a neutral button (P1 final review triage: green is
        // reserved for cued and red for on air, so the button that changes Program is neither).
        instance.Primary = Make(GraphicsOperateWords.Show, "primary");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(instance.Primary, "primary:" + instance.InstanceId);
        instance.Primary.Click += async (_, _) =>
        {
            if (Inert(instance.Primary)) return;
            // The label the operator saw decides the action (Tag is written together with the label).
            if (instance.Primary.Tag is AirState.Program) await Invoke(GraphicsPlayoutActions.PlayOut, instance.InstanceId);
            else await Invoke(GraphicsPlayoutActions.PlayIn, instance.Target);
        };
        instance.Remove = Make(IsRail ? "✕" : GraphicsOperateWords.RemoveCue, "remove");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(instance.Remove, GraphicsOperateWords.RemoveCue);
        ToolTipService.SetToolTip(instance.Remove, GraphicsOperateWords.RemoveCue);
        instance.Remove.Click += async (_, _) => { if (!Inert(instance.Remove)) await Invoke(GraphicsPlayoutActions.PreviewRemove, instance.InstanceId); };
        instance.Remove.Visibility = Visibility.Collapsed;
        return panel;
    }

    /// <summary>A pending button holding focus stays focusable but does nothing (see <see cref="ApplyButtons"/>).</summary>
    private bool Inert(Button? button) => _attached is null || button is null ||
        Microsoft.UI.Xaml.Automation.AutomationProperties.GetItemStatus(button) == StillChanging;
    private const string StillChanging = "Still changing";

    /// <summary>Shows the right buttons for <paramref name="state"/>. A pending button is disabled, except the one holding focus,
    /// which stays focusable but inert (dimmed, status "Still changing"), so focus is never thrown away mid-operation.</summary>
    private void ApplyButtons(InstanceView view, AirState state, bool pending)
    {
        if (view.Primary is not { } primary) return;
        SetVisible(view.Cue, state == AirState.Off && !view.NoCue, primary);
        SetVisible(view.Remove, state == AirState.Preview, primary);
        var label = state == AirState.Program ? GraphicsOperateWords.Hide : GraphicsOperateWords.Show;
        if (primary.Content as string != label) primary.Content = label;
        primary.Tag = state;
        foreach (var button in new[] { view.Cue, primary, view.Remove })
        {
            if (button is null) continue;
            var keepFocus = pending && button.FocusState != FocusState.Unfocused;
            button.IsEnabled = !pending || keepFocus;
            button.Opacity = pending ? 0.5 : 1;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetItemStatus(button, pending ? StillChanging : "");
        }
    }

    private static void SetVisible(Button? button, bool visible, Button fallback)
    {
        if (button is null) return;
        var want = visible ? Visibility.Visible : Visibility.Collapsed;
        if (button.Visibility == want) return;
        if (!visible && button.FocusState != FocusState.Unfocused) fallback.Focus(FocusState.Programmatic);
        button.Visibility = want;
    }
}
