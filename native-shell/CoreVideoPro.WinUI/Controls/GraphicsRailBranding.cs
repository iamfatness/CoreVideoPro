using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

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

/// <summary>The rail's BRANDING section (Direction A): one row per Logo / Live bug / Sponsor row, each with the row's picture (the same thumbnail the SHOW
/// tiles use, an honest kind label when the core has none), the F-key tag on the picture, a tally ring on the row (red on air, green cued, none off), the
/// row name over a second line ("on air 0:13", "cued", "off") and a ToggleSwitch (tally red when on). Built once per set of rows; the switch, its lines,
/// the picture and its automation name are written in place from the core's state (winui-crash-class-0xc000027b.md: keyed in-place updates, UI thread
/// only, detach on <c>Studio = null</c>).</summary>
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
        public Border Frame = null!; public ToggleSwitch Toggle = null!; public TextBlock Label = null!, Sub = null!, Reason = null!, Placeholder = null!; public Button Remove = null!;
        public Image Picture = null!;
        public byte[]? PictureShown, PictureLoading;
        public int PictureGeneration;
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
    internal IReadOnlyList<FrameworkElement> RowsForProbe => [.. _byRow.Values.Select(r => r.Frame)];

    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }

    private void Attach()
    {
        if (Studio is null || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio;
        _attached.PropertyChanged += OnStudioProperty;
        _attached.GraphicsThumbnailChanged += OnThumbnailChanged;
        _library = _attached.GraphicsLibrary; _library.Changed += OnLibraryChanged;
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, Refresh); _refusals.Attach(_attached.GraphicsPlayout);
        Refresh();
    }

    private void Detach()
    {
        if (_attached is not null) { _attached.PropertyChanged -= OnStudioProperty; _attached.GraphicsThumbnailChanged -= OnThumbnailChanged; }
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        _attached = null; _library = null; _refusals?.Detach();
        foreach (var row in _byRow.Values) row.Model.Invoke = null;
        _rows.Children.Clear(); _byRow.Clear(); _structure = "";
    }

    private void OnLibraryChanged(object? sender, EventArgs e) => Refresh();
    private void OnThumbnailChanged(string rowId) { if (_byRow.ContainsKey(rowId)) Refresh(); }
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.GraphicsPlayoutStatus) or nameof(StudioViewModel.GraphicsPlayoutBusy)) Refresh();
    }

    public void Refresh()
    {
        if (_attached is not { } studio) return;
        var playout = studio.GraphicsPlayout;
        var rows = GraphicsRailSwitchModel.SwitchRows(playout.Playlist);
        var structure = string.Join("|", rows.Select(r => r.Id + ":" + r.Kind + ":" + r.Hotkey));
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
            Write(item, studio.GraphicsThumbnails.Bytes(row.Id));
        }
    }

    /// <summary>The second line under the row name: what the row is doing, from the core's state only.</summary>
    internal static string SubLine(GraphicsTileTally tally) => tally.Kind switch
    {
        GraphicsTileTallyKind.OnAir => tally.AirTime.Length > 0 ? "on air " + tally.AirTime : "on air",
        GraphicsTileTallyKind.Held => "held",
        GraphicsTileTallyKind.Armed => "armed",
        GraphicsTileTallyKind.Cued => "cued",
        _ => "off",
    };

    private static string PlaceholderOf(GraphicsPlaylistRow row) => row.Kind switch { GraphicsPlaylistRow.Logo => "LOGO", GraphicsPlaylistRow.LiveBug => "BUG", GraphicsPlaylistRow.Sponsor => "SPONSOR", _ => "" };

    private SwitchRow Build(GraphicsPlaylistRow row)
    {
        var item = new SwitchRow { Row = row };
        item.Model.Invoke = (id, args) => _attached is { } s ? GraphicsPlayoutActions.InvokeFromOperatorAsync(s, XamlRoot, id, args) : Task.FromResult(ControlInvokeResult.Fail("The rail is not attached."));
        item.Model.CuedInstanceIds = rowId => _attached is { } st ? GraphicsRailCues.CuedIds(st.GraphicsStrip, rowId) : [];
        item.Remove = GraphicsRailLook.IconButton("✕"); item.Remove.Tag = "rail-switch-remove-cue"; item.Remove.Width = 24; item.Remove.MinHeight = 24; item.Remove.Height = 24; item.Remove.Visibility = Visibility.Collapsed;
        item.Remove.VerticalAlignment = VerticalAlignment.Center;
        ToolTipService.SetToolTip(item.Remove, GraphicsOperateWords.RemoveCue);
        item.Remove.Click += async (_, _) => { item.Remove.IsEnabled = false; await item.Model.RemoveCueAsync(item.Row.Id); Refresh(); };
        item.Label = new TextBlock { FontSize = GraphicsRailLook.TileNameSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        item.Sub = new TextBlock { FontSize = GraphicsRailLook.TileStateSize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis, Tag = "rail-branding-sub" };
        item.Reason = new TextBlock { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Tag = "rail-switch-reason" };
        item.Toggle = GraphicsRailLook.TallySwitch(new ToggleSwitch { OnContent = "", OffContent = "", MinWidth = 0, Tag = "rail-switch", HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Center });
        item.Toggle.Toggled += async (_, _) =>
        {
            if (_syncing) return;
            await item.Model.ClickAsync(item.Row.Id, item.Tally);
            Refresh(); // the core's state, not the click: a refused or ignored toggle snaps back here
        };
        // The picture: the tile's thumbnail source at 64x36 with the F-key tag on it; the kind label stands in when the core has no picture.
        item.Picture = new Image { Stretch = Stretch.Uniform, Tag = "rail-branding-image" };
        item.Placeholder = new TextBlock { Text = PlaceholderOf(row), FontSize = GraphicsRailLook.BadgeSize, FontFamily = StudioBrushes.Mono, CharacterSpacing = 120, Foreground = StudioBrushes.Muted,
            HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, IsHitTestVisible = false };
        var well = new Grid { Background = StudioBrushes.Field, CornerRadius = new CornerRadius(4), Tag = "rail-branding-picture" };
        well.Children.Add(item.Placeholder); well.Children.Add(item.Picture);
        var picture = GraphicsRailLook.Tile(well, row.Hotkey);
        var text = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
        text.Children.Add(item.Label); text.Children.Add(item.Sub);
        var line = new Grid { ColumnSpacing = 8 };
        line.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); line.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        line.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        line.Children.Add(picture); Grid.SetColumn(text, 1); line.Children.Add(text);
        Grid.SetColumn(item.Remove, 2); line.Children.Add(item.Remove); Grid.SetColumn(item.Toggle, 3); line.Children.Add(item.Toggle);
        var stack = new StackPanel(); stack.Children.Add(line); stack.Children.Add(item.Reason);
        item.Frame = new Border { CornerRadius = new CornerRadius(GraphicsRailLook.ControlRadius + 2), BorderThickness = new Thickness(GraphicsRailLook.TileTallyThickness), Background = StudioBrushes.Surface,
            Padding = new Thickness(GraphicsRailLook.CardPadX - 2, 6, GraphicsRailLook.CardPadX - 4, 6), Child = stack, Tag = "rail-branding-row" };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(item.Frame, "rail-branding-" + row.Id);
        // The row menu (right-click, Menu key; Shift+F10 never): Show / Hide, Remove cue when cued, Update, Edit text… (fix round 1, C1).
        AttachRowMenu?.Invoke(item.Frame, () => item.Row.Id);
        return item;
    }

    private void Write(SwitchRow item, byte[]? picture)
    {
        item.Model.Apply(item.Tally);
        // The F-key is on the picture; the full "Logo · F3" is the tooltip.
        if (item.Label.Text != item.Row.Name) item.Label.Text = item.Row.Name;
        var tip = GraphicsRailSwitchModel.Label(item.Row);
        if (!Equals(ToolTipService.GetToolTip(item.Frame), tip)) ToolTipService.SetToolTip(item.Frame, tip);
        var sub = SubLine(item.Tally);
        if (item.Sub.Text != sub) item.Sub.Text = sub;
        var subBrush = item.Tally.Kind switch { GraphicsTileTallyKind.OnAir => StudioBrushes.AirText, GraphicsTileTallyKind.Cued => StudioBrushes.Preview, GraphicsTileTallyKind.Armed or GraphicsTileTallyKind.Held => StudioBrushes.Pending, _ => StudioBrushes.Muted };
        if (!ReferenceEquals(item.Sub.Foreground, subBrush)) item.Sub.Foreground = subBrush;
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
        WritePicture(item, picture);
    }

    /// <summary>Writes the picture only when the bytes object changed; no bytes keeps the last picture, or the kind label if there never was one.</summary>
    private static void WritePicture(SwitchRow item, byte[]? picture)
    {
        if (picture is null || ReferenceEquals(picture, item.PictureShown) || ReferenceEquals(picture, item.PictureLoading)) return;   // a 1 Hz refresh never starts the same load twice
        item.PictureLoading = picture;
        var generation = ++item.PictureGeneration;
        var key = "tile:" + Convert.ToHexString(System.Security.Cryptography.SHA1.HashData(picture));
        _ = LoadAsync();

        async Task LoadAsync()
        {
            try
            {
                var bitmap = await GraphicsThumbnailImageCache.Shared.GetAsync(key, picture);
                if (bitmap is null || generation != item.PictureGeneration) return;   // an older load never overwrites a newer picture
                item.Picture.Source = bitmap; item.PictureShown = picture; item.Placeholder.Text = "";
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { /* undecodable: the kind label stays */ }
            finally { if (ReferenceEquals(item.PictureLoading, picture)) item.PictureLoading = null; }
        }
    }
}
