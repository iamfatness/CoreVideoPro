using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>One BRANDING switch's behaviour without any XAML (so it runs headless in tests). The switch shows the core's state and nothing
/// else: <see cref="IsOn"/> only ever changes in <see cref="Apply"/>, from the row's tally (on = on air or held). A click sends
/// <c>graphics.row.toggle</c> through the operator path and changes nothing locally. A refusal leaves the switch where the core has it and
/// <see cref="Reason"/> carries the core's words, so the control snaps back and says why.</summary>
internal sealed class GraphicsRailSwitchModel
{
    private string _clickError = "";

    /// <summary>Runs an action id with its args on the operator path (the host binds <c>InvokeFromOperatorAsync(studio, root, ...)</c>).</summary>
    public Func<string, object?[], Task<ControlInvokeResult>>? Invoke { get; set; }

    /// <summary>The row's operator cue ids (fix round 1, C1); the host binds <see cref="GraphicsRailCues.CuedIds"/>.</summary>
    public Func<string, IReadOnlyList<string>>? CuedInstanceIds { get; set; }
    public bool CanRemoveCue(string rowId) => (CuedInstanceIds?.Invoke(rowId).Count ?? 0) > 0;

    /// <summary>Remove cue on the switch row: every cue of the row; the first failure is the line under the switch.</summary>
    public async Task RemoveCueAsync(string rowId)
    {
        _clickError = await GraphicsRailCues.RemoveAsync(Invoke, CuedInstanceIds?.Invoke(rowId) ?? []);
        Reason = _clickError;
    }

    /// <summary>The core's state: on air or held.</summary>
    public bool IsOn { get; private set; }

    /// <summary>The line under the switch: the core's refusal on the row, else the last click's refusal, else "".</summary>
    public string Reason { get; private set; } = "";

    public static bool On(GraphicsTileTally tally) => tally.Kind is GraphicsTileTallyKind.OnAir or GraphicsTileTallyKind.Held;

    /// <summary>Takes the core's state. A change of state clears an old click refusal (the world moved on).</summary>
    public void Apply(GraphicsTileTally tally)
    {
        var on = On(tally);
        if (on != IsOn) _clickError = "";
        IsOn = on;
        Reason = tally.Refusal.Length > 0 ? tally.Refusal : _clickError;
    }

    /// <summary>The operator flipped the switch. Sends the toggle and leaves <see cref="IsOn"/> alone; the caller rewrites the control
    /// from <see cref="IsOn"/> afterwards, which is the snap-back when the core refused or did nothing.</summary>
    public async Task ClickAsync(string rowId, GraphicsTileTally current)
    {
        _clickError = "";
        try
        {
            var result = Invoke is { } invoke ? await invoke(GraphicsPlayoutActions.RowToggle, [rowId]) : ControlInvokeResult.Fail("The rail is not attached.");
            if (!result.Ok) _clickError = result.Error ?? "Refused.";
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { _clickError = ex.Message.Length > 0 ? ex.Message : "Refused."; }
        Apply(current);
    }

    /// <summary>The label: the row name and its F-key.</summary>
    public static string Label(GraphicsPlaylistRow row) => row.Hotkey.Length > 0 ? $"{row.Name} · {row.Hotkey}" : row.Name;

    public static string AutomationName(GraphicsPlaylistRow row, GraphicsTileTally tally) =>
        GraphicsRailTileBehavior.AutomationName(row, tally, row.Hotkey);

    /// <summary>Which rows get a switch, in playlist order.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> SwitchRows(IEnumerable<GraphicsPlaylistRow> rows) =>
        [.. rows.Where(row => GraphicsRailSections.SectionOf(row) == GraphicsRailSection.Branding)];
}

/// <summary>The rail's BRANDING section (Direction A): one ToggleSwitch per Logo / Live bug / Sponsor row, labelled with the row name and F-key.
/// Built once per set of rows; the switch, its state line and its automation name are written in place from the core's state
/// (winui-crash-class-0xc000027b.md: keyed in-place updates, UI thread only, detach on <c>Studio = null</c>).</summary>
internal sealed class GraphicsRailBranding : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsRailBranding), new PropertyMetadata(null, (d, e) => ((GraphicsRailBranding)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    private readonly StackPanel _rows = new() { Spacing = GraphicsRailLook.CardGap };
    private readonly Dictionary<string, SwitchRow> _byRow = [];
    private StudioViewModel? _attached;
    private GraphicsWorkspaceLibrary? _library;
    private GraphicsRefusalWatcher? _refusals;
    private string _structure = "";
    private bool _syncing;

    private sealed class SwitchRow
    {
        public GraphicsRailSwitchModel Model = new();
        public Border Frame = null!; public ToggleSwitch Toggle = null!; public TextBlock Label = null!, Reason = null!; public Button Remove = null!;
        public GraphicsPlaylistRow Row = new(); public GraphicsTileTally Tally = new(GraphicsTileTallyKind.None, false, "", "", false, "");
    }

    /// <summary>The host's row menu (the rail binds <c>GraphicsPlayoutControl.AttachRowMenu</c>).</summary>
    internal Action<FrameworkElement, Func<string>>? AttachRowMenu { get; set; }

    public GraphicsRailBranding()
    {
        Content = _rows;
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    internal bool IsAttachedForProbe => _attached is not null;

    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }

    private void Attach()
    {
        if (Studio is null || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio;
        _attached.PropertyChanged += OnStudioProperty;
        _library = _attached.GraphicsLibrary; _library.Changed += OnLibraryChanged;
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, Refresh); _refusals.Attach(_attached.GraphicsPlayout);
        Refresh();
    }

    private void Detach()
    {
        if (_attached is not null) _attached.PropertyChanged -= OnStudioProperty;
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        _attached = null; _library = null; _refusals?.Detach();
        foreach (var row in _byRow.Values) row.Model.Invoke = null;
        _rows.Children.Clear(); _byRow.Clear(); _structure = "";
    }

    private void OnLibraryChanged(object? sender, EventArgs e) => Refresh();
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.GraphicsPlayoutStatus) or nameof(StudioViewModel.GraphicsPlayoutBusy)) Refresh();
    }

    public void Refresh()
    {
        if (_attached is not { } studio) return;
        var playout = studio.GraphicsPlayout;
        var rows = GraphicsRailSwitchModel.SwitchRows(playout.Playlist);
        var structure = string.Join("|", rows.Select(r => r.Id + ":" + r.Kind));
        if (structure != _structure)
        {
            _rows.Children.Clear(); _byRow.Clear();
            foreach (var row in rows) { var built = Build(row); _byRow[row.Id] = built; _rows.Children.Add(built.Frame); }
            _structure = structure;
        }
        var state = studio.GraphicsWorkspace.State;
        foreach (var row in rows)
        {
            var item = _byRow[row.Id];
            item.Row = row;
            item.Tally = GraphicsRailSections.TallyOf(playout, state, row, DateTimeOffset.UtcNow);
            Write(item);
        }
    }

    private SwitchRow Build(GraphicsPlaylistRow row)
    {
        var item = new SwitchRow { Row = row };
        item.Model.Invoke = (id, args) => _attached is { } s ? GraphicsPlayoutActions.InvokeFromOperatorAsync(s, XamlRoot, id, args) : Task.FromResult(ControlInvokeResult.Fail("The rail is not attached."));
        item.Model.CuedInstanceIds = rowId => _attached is { } st ? GraphicsRailCues.CuedIds(st.GraphicsStrip, rowId) : [];
        item.Remove = GraphicsRailLook.IconButton("✕"); item.Remove.Tag = "rail-switch-remove-cue"; item.Remove.Width = 24; item.Remove.MinHeight = 24; item.Remove.Height = 24; item.Remove.Visibility = Visibility.Collapsed;
        ToolTipService.SetToolTip(item.Remove, GraphicsOperateWords.RemoveCue);
        item.Remove.Click += async (_, _) => { item.Remove.IsEnabled = false; await item.Model.RemoveCueAsync(item.Row.Id); Write(item); };
        item.Label = new TextBlock { FontSize = GraphicsRailLook.ControlSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        item.Reason = new TextBlock { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Tag = "rail-switch-reason" };
        item.Toggle = new ToggleSwitch { OnContent = "", OffContent = "", MinWidth = 0, Tag = "rail-switch", HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Center };
        item.Toggle.Toggled += async (_, _) =>
        {
            if (_syncing) return;
            await item.Model.ClickAsync(item.Row.Id, item.Tally);
            Write(item); // the core's state, not the click: a refused or ignored toggle snaps back here
        };
        var line = new Grid { ColumnSpacing = 8 };
        line.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); line.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        line.Children.Add(item.Label); Grid.SetColumn(item.Remove, 1); line.Children.Add(item.Remove); Grid.SetColumn(item.Toggle, 2); line.Children.Add(item.Toggle);
        var stack = new StackPanel(); stack.Children.Add(line); stack.Children.Add(item.Reason);
        item.Frame = new Border { CornerRadius = new CornerRadius(GraphicsRailLook.ControlRadius), BorderThickness = new Thickness(1), Background = StudioBrushes.Surface, Padding = new Thickness(GraphicsRailLook.CardPadX, 4, GraphicsRailLook.CardPadX, 4), Child = stack, Tag = "rail-branding-row" };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(item.Frame, "rail-branding-" + row.Id);
        // The row menu (right-click, Menu key; Shift+F10 never): Show / Hide, Remove cue when cued, Update, Edit text… (fix round 1, C1).
        AttachRowMenu?.Invoke(item.Frame, () => item.Row.Id);
        return item;
    }

    private void Write(SwitchRow item)
    {
        item.Model.Apply(item.Tally);
        var label = GraphicsRailSwitchModel.Label(item.Row);
        if (item.Label.Text != label) item.Label.Text = label;
        _syncing = true;
        try { if (item.Toggle.IsOn != item.Model.IsOn) item.Toggle.IsOn = item.Model.IsOn; }
        finally { _syncing = false; }
        item.Toggle.IsEnabled = !item.Tally.Pending;
        // Remove cue sits beside the switch while the row is cued (green): the same automation name as the tile's.
        var removable = item.Tally.Kind == GraphicsTileTallyKind.Cued && item.Model.CanRemoveCue(item.Row.Id);
        var wantRemove = removable ? Visibility.Visible : Visibility.Collapsed;
        if (item.Remove.Visibility != wantRemove) item.Remove.Visibility = wantRemove;
        item.Remove.IsEnabled = removable && !item.Tally.Pending;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(item.Remove, GraphicsRailCues.RemoveName(item.Row));
        var name = GraphicsRailSwitchModel.AutomationName(item.Row, item.Tally);
        if (Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(item.Toggle) != name) Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(item.Toggle, name);
        var reason = item.Model.Reason;
        if (item.Reason.Text != reason) item.Reason.Text = reason;
        var wanted = reason.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (item.Reason.Visibility != wanted) item.Reason.Visibility = wanted;
        var border = GraphicsRailLook.TallyBorder(item.Tally.Kind);
        if (!ReferenceEquals(item.Frame.BorderBrush, border)) item.Frame.BorderBrush = border;
    }
}
