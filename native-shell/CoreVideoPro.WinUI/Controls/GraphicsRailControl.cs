using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The Studio graphics rail (P1, spec 6.1; rebuilt in W4 as Direction A, picture tiles): docked right, expanded by default, resizable
/// (300..560, <see cref="GraphicsRailLayout.ClampWidth"/>) and collapsible to a 44 px ON AIR tally column so live graphics are never invisible.
/// Expanded, one vertical scroller holds, top to bottom: ON AIR (<see cref="GraphicsRailOnAir"/>: the leased live key preview, the count,
/// Hide all and the chips), FOR THIS SHOT (<see cref="GraphicsRailShot"/>, shown when the show has a Tile names or Guest row), SHOW (one
/// <see cref="GraphicsRailTile"/> per SHOW row in <see cref="GraphicsRailLayout.TileColumns"/> columns), BRANDING
/// (<see cref="GraphicsRailBranding"/>) and DATA (<see cref="GraphicsRailData"/>), each collapsed when empty, then SHOT LAYOUTS and EDIT
/// (<see cref="GraphicsPlayoutControl"/> in <see cref="GraphicsPlayoutMode.Rail"/>; EDIT only while a row is selected). A footer carries the
/// latest refusal or status. While the core is reconnecting (<see cref="StudioViewModel.GraphicsRailBlockedReason"/>) every graphics control
/// is disabled, the tiles stay listed and the footer names the reason. Tiles are keyed by row id and written in place
/// (winui-crash-class-0xc000027b.md): a state refresh never rebuilds a tile, so focus survives; everything detaches on <c>Studio = null</c>.</summary>
public sealed class GraphicsRailControl : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsRailControl), new PropertyMetadata(null, (d, e) => ((GraphicsRailControl)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    internal const double CollapsedWidth = 44;
    private const double GripWidth = 6, TileGap = 8;
    internal const string StepMenuText = "Step through Show with Ctrl+Space";

    private StudioViewModel? _attached;
    private GraphicsWorkspaceLibrary? _library;
    private readonly GraphicsRailOnAir _strip = new();
    private readonly GraphicsRailShot _shot = new();
    private readonly GraphicsRailBranding _branding = new();
    private readonly GraphicsRailData _data = new();
    private readonly GraphicsPlayoutControl _playout = new() { Mode = GraphicsPlayoutMode.Rail };
    private readonly Border _shotSection, _showSection, _brandingSection, _dataSection;
    private readonly Grid _tileGrid = new() { ColumnSpacing = TileGap, RowSpacing = TileGap, Tag = "rail-tiles" };
    private readonly ContentControl _showEmpty = new() { HorizontalContentAlignment = HorizontalAlignment.Stretch, Visibility = Visibility.Collapsed };
    private readonly Button _addButton = GraphicsRailLook.Button("＋ Add");
    private readonly Dictionary<string, GraphicsRailTile> _tiles = new(StringComparer.Ordinal);
    private readonly List<string> _tileOrder = [];
    private readonly GraphicsRailTileBehavior _tileBehavior = new();
    private int _columns = 2;
    private bool _emptyBusy;
    private readonly Grid _root = new();
    private readonly RailResizeGrip _grip = new() { Width = GripWidth };
    private readonly Border _expanded, _collapsed;
    private readonly TextBlock _footer = new() { FontSize = 11, TextWrapping = TextWrapping.Wrap, MaxLines = 3, TextTrimming = TextTrimming.CharacterEllipsis, LineHeight = 16 };
    private readonly Button _collapseButton, _expandButton, _menuButton;
    private readonly ToggleMenuFlyoutItem _stepItem = new() { Text = StepMenuText };
    private readonly StackPanel _tally = new() { Spacing = 6, HorizontalAlignment = HorizontalAlignment.Center };
    private readonly List<string> _tallyIds = [];
    private string _tallySignature = "", _lastStatus = "";
    private GraphicsRefusalWatcher? _refusals;
    private DispatcherQueueTimer? _tick;
    private double _dragStartX, _dragStartWidth;
    private bool _dragging;

    public GraphicsRailControl()
    {
        HorizontalAlignment = HorizontalAlignment.Left;
        _root.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        _root.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        _root.Children.Add(_grip);

        // ---- expanded --------------------------------------------------------------------
        // The panel title matches the Scenes column's (14 px SemiBold); the rail's sections then follow on one 4 px grid.
        var title = new Grid { ColumnSpacing = 4, Margin = new Thickness(0, 0, GraphicsRailLook.PanelPadding - 4, GraphicsRailLook.PanelPadding) };
        title.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); title.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); title.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        title.Children.Add(new TextBlock { Text = "Graphics", FontSize = 14, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center });
        _menuButton = IconButton("", "Graphics rail options", "Rail options: step through Show with Ctrl+Space");
        var menu = new MenuFlyout(); menu.Items.Add(_stepItem);
        menu.Opening += (_, _) => _stepItem.IsChecked = _attached?.GraphicsRailStepKeyEnabled == true;
        _stepItem.Click += (_, _) => { if (_attached is { } s) { s.GraphicsRailStepKeyEnabled = _stepItem.IsChecked; ShowStatus(_stepItem.IsChecked ? "Ctrl+Space shows the next Show graphic (and hides the one before)." : "Ctrl+Space step is off."); } };
        _menuButton.Flyout = menu;
        Grid.SetColumn(_menuButton, 1); title.Children.Add(_menuButton);
        _collapseButton = IconButton("", "Collapse graphics rail", "Collapse to the ON AIR tally column (the Graphics button above expands it again)");
        _collapseButton.Click += (_, _) => { if (_attached is { } s) s.ShowGraphicsPanel = false; };
        Grid.SetColumn(_collapseButton, 2); title.Children.Add(_collapseButton);

        _shotSection = Section(GraphicsOperateWords.ForThisShotHeader, "follows Program", _shot);
        _addButton.Tag = "rail-show-add"; _addButton.MinHeight = 22; _addButton.Padding = new Thickness(8, 1, 8, 2); _addButton.FontSize = GraphicsRailLook.SecondarySize;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_addButton, "Add graphic");
        ToolTipService.SetToolTip(_addButton, "Add a graphic. An empty show installs the starter graphics; otherwise Design opens.");
        _addButton.Click += async (_, _) => await _playout.AddGraphicFromRailAsync();
        var showBody = new StackPanel { Spacing = GraphicsRailLook.HeaderGap };
        showBody.Children.Add(GraphicsRailLook.SectionHeader(GraphicsOperateWords.ShowHeader, "click to show or hide", _addButton));
        showBody.Children.Add(_tileGrid); showBody.Children.Add(_showEmpty);
        _showSection = GraphicsRailLook.Section(showBody);
        _brandingSection = Section(GraphicsOperateWords.BrandingHeader, "stays up", _branding);
        _dataSection = Section(GraphicsOperateWords.DataHeader, "", _data);
        _tileGrid.SizeChanged += (_, e) => { var columns = GraphicsRailLayout.TileColumns(e.NewSize.Width); if (columns != _columns) { _columns = columns; PlaceTiles(); } };

        // The right pad is the scrollbar's gutter, so content sits centred in the panel whether or not the bar shows.
        var sections = new StackPanel { Spacing = GraphicsRailLook.SectionGap - 6, Padding = new Thickness(0, 0, GraphicsRailLook.PanelPadding - 4, GraphicsRailLook.PanelPadding) };
        foreach (var part in new UIElement[] { _strip, _shotSection, _showSection, _brandingSection, _dataSection, _playout }) sections.Children.Add(part);
        var scroll = new ScrollViewer { Tag = "rail-scroll", Content = sections, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            HorizontalScrollMode = ScrollMode.Disabled };
        _footer.Foreground = StudioBrushes.Muted;
        var footer = new Border { BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(0, 1, 0, 0), Padding = new Thickness(0, 8, GraphicsRailLook.PanelPadding - 4, 0), Child = _footer };
        var expandedBody = new Grid();
        expandedBody.RowDefinitions.Add(new() { Height = GridLength.Auto });
        expandedBody.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        expandedBody.RowDefinitions.Add(new() { Height = GridLength.Auto });
        expandedBody.Children.Add(title);
        Grid.SetRow(scroll, 1); expandedBody.Children.Add(scroll);
        Grid.SetRow(footer, 2); expandedBody.Children.Add(footer);
        _expanded = Panel(expandedBody, new Thickness(GraphicsRailLook.PanelPadding, GraphicsRailLook.PanelPadding, 4, GraphicsRailLook.PanelPadding - 2));

        // ---- collapsed: the ON AIR tally column --------------------------------------------
        _expandButton = IconButton("", "Expand graphics rail", "Expand the graphics rail");
        _expandButton.HorizontalAlignment = HorizontalAlignment.Center;
        _expandButton.Click += (_, _) => { if (_attached is { } s) s.ShowGraphicsPanel = true; };
        var collapsedBody = new StackPanel { Spacing = 8, HorizontalAlignment = HorizontalAlignment.Center };
        collapsedBody.Children.Add(_expandButton);
        collapsedBody.Children.Add(new TextBlock { Text = "AIR", FontSize = 9, CharacterSpacing = 160, Margin = new Thickness(0, 2, 0, 0), FontFamily = StudioBrushes.Mono, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            Foreground = StudioBrushes.Air, HorizontalAlignment = HorizontalAlignment.Center });
        collapsedBody.Children.Add(_tally);
        _collapsed = Panel(new ScrollViewer { Content = collapsedBody, VerticalScrollBarVisibility = ScrollBarVisibility.Hidden, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled },
            new Thickness(0, GraphicsRailLook.PanelPadding - 4, 0, GraphicsRailLook.PanelPadding - 4));
        Grid.SetColumn(_expanded, 1); Grid.SetColumn(_collapsed, 1);
        _root.Children.Add(_expanded); _root.Children.Add(_collapsed);
        Content = _root;

        _strip.StatusReported += ShowStatus;
        _strip.EditTextRequested += _playout.SelectRow;
        _playout.StatusReported += ShowStatus;
        // DATA's Publish / Load first commit the text typed in EDIT (unset, they refuse rather than publish stale text).
        _data.FlushRowText = async () => { await _playout.FlushRowTextAsync(); return null; };
        // Every cued row's Menu-key menu offers Remove cue where the row lives: BRANDING switches, DATA cards, FOR THIS SHOT's names line.
        _branding.AttachRowMenu = _playout.AttachRowMenu; _data.AttachRowMenu = _playout.AttachRowMenu; _shot.AttachRowMenu = _playout.AttachRowMenu;
        _grip.PointerPressed += OnGripPressed;
        _grip.PointerMoved += OnGripMoved;
        _grip.PointerReleased += OnGripReleased;
        _grip.PointerCaptureLost += (_, _) => EndDrag(commit: true);
        ApplyLayout();
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    private static Border Section(string header, string note, UIElement body)
    {
        var stack = new StackPanel { Spacing = GraphicsRailLook.HeaderGap };
        stack.Children.Add(GraphicsRailLook.SectionHeader(header, note));
        stack.Children.Add(body);
        return GraphicsRailLook.Section(stack);
    }

    private static Border Panel(UIElement child, Thickness padding) => new()
    {
        Background = StudioBrushes.Panel, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8),
        Padding = padding, Child = child
    };

    private static Button IconButton(string glyph, string name, string tip)
    {
        var button = new Button { Content = new FontIcon { Glyph = glyph, FontSize = 12 }, Padding = new Thickness(0), Width = 28, Height = 28, CornerRadius = new CornerRadius(GraphicsRailLook.ControlRadius),
            Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent), BorderThickness = new Thickness(0), Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, name);
        ToolTipService.SetToolTip(button, tip);
        return button;
    }

    // ---- lifecycle ------------------------------------------------------------------------
    /// <summary>Studio cleared (StudioWorkspace.PrepareForShutdown sets the view model to null before Unloaded):
    /// detach at once so no handler or timer outlives the shutdown path (winui-crash-class-0xc000027b.md).</summary>
    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }
    internal bool IsAttachedForProbe => _attached is not null;

    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach();
        _attached = Studio; _attached.PropertyChanged += OnStudioProperty;
        _attached.GraphicsThumbnailChanged += OnThumbnailChanged;
        _library = _attached.GraphicsLibrary; _library.Changed += OnLibraryChanged;
        BindTileBehavior(_attached);
        foreach (var tile in _tiles.Values) tile.Behavior = _tileBehavior;
        _strip.Studio = _attached; _shot.Studio = _attached; _branding.Studio = _attached; _data.Studio = _attached; _playout.Studio = _attached;
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, () => { RenderFooter(); RefreshTiles(); }); _refusals.Attach(_attached.GraphicsPlayout);
        _tallySignature = ""; ApplyLayout(); RefreshTally(); RefreshSections(); RefreshBlocked();
    }

    private void Detach()
    {
        if (_attached is not null) { _attached.PropertyChanged -= OnStudioProperty; _attached.GraphicsThumbnailChanged -= OnThumbnailChanged; }
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        _attached = null; _library = null; _refusals?.Detach();
        // Clearing the children's Studio detaches their handlers and stops the ON AIR tick and the key preview lease.
        _strip.Studio = null; _shot.Studio = null; _branding.Studio = null; _data.Studio = null; _playout.Studio = null;
        _tileBehavior.Invoke = null; _tileBehavior.SaveField = null; _tileBehavior.CuedInstanceIds = null; _tileBehavior.PendingIntent = null; _tileBehavior.OnProgram = null;
        foreach (var tile in _tiles.Values) tile.Behavior = null;
        StopTick();
        EndDrag(commit: false);
    }

    /// <summary>The tiles' host duties (4.6 carry-over): every gesture on the operator path, after EDIT's typed text is committed; the inline
    /// edit saves through EDIT's save path; Remove cue sends the row's real cued ids; a press while the row is pending sends nothing.</summary>
    private void BindTileBehavior(StudioViewModel studio)
    {
        _tileBehavior.Invoke = async (id, args) =>
        {
            if (_attached is not { } s) return ControlInvokeResult.Fail("The rail is not attached.");
            await _playout.FlushRowTextAsync();
            return await GraphicsPlayoutActions.InvokeFromOperatorAsync(s, XamlRoot, id, args);
        };
        _tileBehavior.SaveField = (rowId, field, text) => _playout.SaveFieldAsync(rowId, field, text);
        _tileBehavior.CuedInstanceIds = rowId => _attached is { } s
            ? s.GraphicsStrip.OnPreview.Where(i => i.RowId == rowId && !i.WithScene).Select(i => i.InstanceId).Distinct(StringComparer.Ordinal).ToArray() : [];
        _tileBehavior.PendingIntent = rowId => _attached?.GraphicsPlayout is not { } playout ? ""
            : playout.ShowsPending(rowId).Count > 0 ? GraphicsRailTileBehavior.PendingShow : playout.IsRowPending(rowId) ? GraphicsRailTileBehavior.PendingOther : "";
        _tileBehavior.OnProgram = rowId => _attached?.GraphicsStrip.OnProgram.Any(i => i.RowId == rowId) == true;
    }

    private void OnLibraryChanged(object? sender, EventArgs e) { RefreshSections(); RefreshTally(); }
    private void OnThumbnailChanged(string rowId) { if (_tiles.ContainsKey(rowId)) RefreshTiles(); }

    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        switch (e.PropertyName)
        {
            case nameof(StudioViewModel.ShowGraphicsPanel):
            case nameof(StudioViewModel.GraphicsRailWidth):
                if (!_dragging) ApplyLayout(); break;
            case nameof(StudioViewModel.GraphicsStrip): RefreshTally(); RefreshTiles(); break;
            case nameof(StudioViewModel.GraphicsPlayoutBusy): RefreshTiles(); break;
            case nameof(StudioViewModel.GuestEntries): RefreshSections(); break;
            case nameof(StudioViewModel.GraphicsRailBlockedReason): RefreshBlocked(); break;
            case nameof(StudioViewModel.GraphicsPlayoutStatus):
                RefreshTiles();
                if (_attached is { GraphicsPlayoutStatus.Length: > 0 } s) ShowStatus(s.GraphicsPlayoutStatus); break;
        }
    }

    private bool Expanded => _attached?.ShowGraphicsPanel ?? true;

    private void ApplyLayout()
    {
        var expanded = Expanded;
        _expanded.Visibility = expanded ? Visibility.Visible : Visibility.Collapsed;
        _collapsed.Visibility = expanded ? Visibility.Collapsed : Visibility.Visible;
        _grip.Visibility = expanded ? Visibility.Visible : Visibility.Collapsed;
        Width = expanded ? GraphicsRailLayout.ClampWidth(_attached?.GraphicsRailWidth) : CollapsedWidth;
        SyncTick();
    }

    // ---- sections -------------------------------------------------------------------------
    /// <summary>Which sections show (FOR THIS SHOT with a Tile names or Guest row; BRANDING and DATA when they have rows), the SHOW tile set
    /// and the empty-show card. Then the tiles' state.</summary>
    private void RefreshSections()
    {
        if (_attached is not { } studio) return;
        var rows = studio.GraphicsPlayout.Playlist;
        SetVisible(_shotSection, rows.Any(r => r.Kind is GraphicsPlaylistRow.TileNames or GraphicsPlaylistRow.Guest));
        SetVisible(_brandingSection, GraphicsRailSwitchModel.SwitchRows(rows).Count > 0);
        SetVisible(_dataSection, GraphicsRailDataBehavior.CardRows(rows).Count > 0);
        var busy = studio.GraphicsLibrary.Busy;
        _addButton.IsEnabled = !busy;
        if (!GraphicsWorkspaceLibrary.HasOperatorRows(rows))
        {
            // An empty show (W6 D1: the automatic Tile names row does not count): the starter card (Add your first graphic) under SHOW;
            // rebuilt only when the library's busy state flips.
            if (_showEmpty.Content is null || _emptyBusy != busy) { _showEmpty.Content = _playout.RailEmptyState(busy); _emptyBusy = busy; }
            SetVisible(_showEmpty, true);
        }
        else
        {
            if (_showEmpty.Content is not null) _showEmpty.Content = null;
            SetVisible(_showEmpty, false);
        }
        SyncTiles(GraphicsShowStepper.ShowRows(rows));
        RefreshTiles();
    }

    /// <summary>Keyed tile set: a tile that stays is the same element; new rows get a tile, gone rows lose theirs. Only order and placement move.</summary>
    private void SyncTiles(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var ids = rows.Select(r => r.Id).ToArray();
        if (ids.SequenceEqual(_tileOrder)) return;
        foreach (var gone in _tileOrder.Except(ids, StringComparer.Ordinal).ToArray())
            if (_tiles.Remove(gone, out var tile)) { tile.Behavior = null; _tileGrid.Children.Remove(tile); }
        foreach (var id in ids)
        {
            if (_tiles.ContainsKey(id)) continue;
            var tile = new GraphicsRailTile { Behavior = _attached is null ? null : _tileBehavior };
            _playout.AttachRowMenu(tile, () => tile.RowId);
            _tiles[id] = tile; _tileGrid.Children.Add(tile);
        }
        _tileOrder.Clear(); _tileOrder.AddRange(ids);
        PlaceTiles();
    }

    private void PlaceTiles()
    {
        var columns = Math.Max(1, _columns);
        if (_tileGrid.ColumnDefinitions.Count != columns)
        {
            _tileGrid.ColumnDefinitions.Clear();
            for (var c = 0; c < columns; c++) _tileGrid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        }
        var rowCount = (_tileOrder.Count + columns - 1) / columns;
        while (_tileGrid.RowDefinitions.Count < rowCount) _tileGrid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        while (_tileGrid.RowDefinitions.Count > rowCount) _tileGrid.RowDefinitions.RemoveAt(_tileGrid.RowDefinitions.Count - 1);
        for (var i = 0; i < _tileOrder.Count; i++)
        {
            var tile = _tiles[_tileOrder[i]];
            if (Grid.GetRow(tile) != i / columns) Grid.SetRow(tile, i / columns);
            if (Grid.GetColumn(tile) != i % columns) Grid.SetColumn(tile, i % columns);
        }
        SetVisible(_tileGrid, _tileOrder.Count > 0);
    }

    /// <summary>Writes every tile's row, tally, picture and inline field in place (a state change rebuilds nothing; GraphicsRailTile.Bind).</summary>
    private void RefreshTiles()
    {
        if (_attached is not { } studio || _tiles.Count == 0) { SyncTick(); return; }
        var playout = studio.GraphicsPlayout;
        var state = studio.GraphicsWorkspace.State;
        var thumbnails = studio.GraphicsThumbnails;
        var now = DateTimeOffset.UtcNow;
        var sceneNames = studio.GraphicsTieSceneNames;
        string? LiveName(string sceneId) => sceneNames.TryGetValue(sceneId, out var name) ? name : null;
        foreach (var id in _tileOrder)
        {
            if (playout.Row(id) is not { } row || !_tiles.TryGetValue(id, out var tile)) continue;
            // The slot / tie note the old row card carried ("will replace …", "hidden until the next cut …") and the purple scene badge.
            var hint = GraphicsPlayoutActions.ResolveEntry(studio, id, null) is { } entry ? playout.HintOf(entry) : "";
            // A tied graphic the next cut brings (P3 tie preview) says so on its tile now that cued graphics have no ON AIR pill (round 0c).
            if (GraphicsRailSections.AirOf(studio.GraphicsStrip, i => i.RowId == id) is { Kind: GraphicsTileTallyKind.Cued, Tied: true } && playout.TiePreviewSceneId.Length > 0)
            {
                var scene = sceneNames.TryGetValue(playout.TiePreviewSceneId, out var sceneName) ? sceneName : playout.TiePreviewSceneId;
                hint = hint.Length > 0 ? GraphicsOperateWords.WithScene(scene) + " · " + hint : GraphicsOperateWords.WithScene(scene);
            }
            var tie = row.SceneTies is { } ties ? GraphicsSceneTieRules.BadgeText(ties, LiveName) : "";
            tile.Bind(row, GraphicsRailSections.TallyOf(playout, state, row, now), thumbnails.Bytes(id), thumbnails.IsSample(id), _playout.TileFields(row), hint, tie);
        }
        SyncTick();
    }

    // ---- 1 Hz tick: time on air and "hides in" on the tiles and DATA cards ------------------
    private bool AnythingTimed => _attached is { } studio && studio.GraphicsStrip.OnProgram.Count + studio.GraphicsStrip.Held.Count > 0;

    private void SyncTick()
    {
        if (_attached is not null && Expanded && AnythingTimed)
        {
            if (_tick is not null) return;
            _tick = DispatcherQueue.CreateTimer();
            _tick.Interval = TimeSpan.FromSeconds(1);
            _tick.Tick += OnTick;
            _tick.Start();
        }
        else StopTick();
    }

    private void OnTick(DispatcherQueueTimer sender, object args)
    {
        if (_attached is null) { StopTick(); return; }
        RefreshTiles(); _data.Refresh(); _branding.Refresh();
    }

    private void StopTick()
    {
        if (_tick is null) return;
        _tick.Stop(); _tick.Tick -= OnTick; _tick = null;
    }

    // ---- blocked (core reconnecting) and footer -------------------------------------------
    private void RefreshBlocked()
    {
        var reason = _attached?.GraphicsRailBlockedReason ?? "";
        var blocked = reason.Length > 0;
        foreach (var part in new Microsoft.UI.Xaml.Controls.Control[] { _strip, _shot, _branding, _data, _playout, _addButton }) part.IsEnabled = !blocked;
        _tileGrid.IsHitTestVisible = !blocked;
        foreach (var tile in _tiles.Values) tile.IsEnabled = !blocked;
        foreach (var part in new UIElement[] { _strip, _shotSection, _showSection, _brandingSection, _dataSection, _playout }) part.Opacity = blocked ? 0.5 : 1;
        RenderFooter();
    }

    private void ShowStatus(string text) { _lastStatus = text; RenderFooter(); }

    private void RenderFooter()
    {
        var reason = _attached?.GraphicsRailBlockedReason ?? "";
        // The newest refusal (6 s) outranks the last status line; the core-reconnecting reason outranks both.
        var line = reason.Length > 0 ? reason : _attached?.GraphicsPlayout.NewestRefusal() ?? _lastStatus;
        // A raw core code never reaches the operator (W4 fix round 0): it becomes a plain sentence.
        _footer.Text = GraphicsCoreReasons.IsCode(line) ? GraphicsCoreReasons.Describe(line) : line;
        _footer.Foreground = reason.Length > 0 ? StudioBrushes.Pending : StudioBrushes.Muted;
        ToolTipService.SetToolTip(_footer, _footer.Text.Length > 0 ? _footer.Text : null);
    }

    private static void SetVisible(UIElement element, bool visible) { var wanted = visible ? Visibility.Visible : Visibility.Collapsed; if (element.Visibility != wanted) element.Visibility = wanted; }

    // ---- collapsed tally ------------------------------------------------------------------
    /// <summary>One entry per row (Tile names' plates and a Guest row's people are one), on air first, then cued; a row on air that has edits not on
    /// Program wears an amber ring (the same "changed" signal the tile's strip gives).</summary>
    private void RefreshTally()
    {
        if (_attached is not { } studio) return;
        var strip = studio.GraphicsStrip;
        var playout = studio.GraphicsPlayout;
        var cuedItems = strip.OnPreview.Where(i => i.Stays || strip.OnProgram.All(p => p.InstanceId != i.InstanceId)).ToArray();
        static string KeyOf(GraphicsStripItem item) => item.RowId.Length > 0 ? "row:" + item.RowId : "id:" + item.InstanceId;
        var air = strip.OnProgram.GroupBy(KeyOf, StringComparer.Ordinal).Select(g => (Item: g.First(), Air: true, Changed: g.First().RowId.Length > 0 && playout.RowDirtyOnAir(g.First().RowId))).ToArray();
        var airKeys = air.Select(a => KeyOf(a.Item)).ToHashSet(StringComparer.Ordinal);
        var cued = cuedItems.GroupBy(KeyOf, StringComparer.Ordinal).Where(g => !airKeys.Contains(g.Key)).Select(g => (Item: g.First(), Air: false, Changed: false)).ToArray();
        string NameOf(GraphicsStripItem item) => item.RowId.Length > 0 && playout.Row(item.RowId) is { } row ? row.Name : item.Label;
        var entries = air.Concat(cued).ToArray();
        var signature = string.Join('|', entries.Select(e => (e.Air ? "p:" : "c:") + KeyOf(e.Item) + ":" + e.Item.InstanceId + ":" + NameOf(e.Item) + (e.Changed ? ":changed" : "")));
        if (signature == _tallySignature) return;
        _tallySignature = signature;
        _tally.Children.Clear(); _tallyIds.Clear();
        foreach (var entry in entries) _tally.Children.Add(TallyDot(entry.Item, NameOf(entry.Item), entry.Air, entry.Changed));
    }

    private Border TallyDot(GraphicsStripItem item, string name, bool onAir, bool changed)
    {
        _tallyIds.Add(item.InstanceId);
        var initials = string.Concat(name.Split([' ', '·', '-'], StringSplitOptions.RemoveEmptyEntries).Take(2).Select(w => char.ToUpperInvariant(w[0])));
        var dot = new Border
        {
            Tag = item.InstanceId, Width = 28, Height = 28, CornerRadius = new CornerRadius(14),
            Background = onAir ? StudioBrushes.Air : StudioBrushes.PreviewTint, BorderBrush = changed ? StudioBrushes.Pending : onAir ? StudioBrushes.Air : StudioBrushes.Preview, BorderThickness = new Thickness(changed ? 2.5 : onAir ? 0 : 1.5),
            Child = new TextBlock { Text = initials.Length == 0 ? "•" : initials, FontSize = 10, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
                Foreground = onAir ? new SolidColorBrush(Microsoft.UI.Colors.White) : StudioBrushes.Preview, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }
        };
        var label = (onAir ? "On air: " : "Cued: ") + name + (changed ? " (changed, not updated)" : "");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(dot, label);
        ToolTipService.SetToolTip(dot, label);
        return dot;
    }

    // ---- resize grip ----------------------------------------------------------------------
    private void OnGripPressed(object sender, PointerRoutedEventArgs e)
    {
        if (_attached is null || !Expanded) return;
        _dragging = _grip.CapturePointer(e.Pointer);
        _dragStartX = e.GetCurrentPoint(null).Position.X;
        _dragStartWidth = ActualWidth;
        e.Handled = true;
    }

    private void OnGripMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!_dragging) return;
        // The rail is docked right: dragging the grip left widens it. Live width only; persisted on release.
        Width = GraphicsRailLayout.ClampWidth(_dragStartWidth - (e.GetCurrentPoint(null).Position.X - _dragStartX));
        e.Handled = true;
    }

    private void OnGripReleased(object sender, PointerRoutedEventArgs e)
    {
        _grip.ReleasePointerCapture(e.Pointer);
        EndDrag(commit: true);
        e.Handled = true;
    }

    private void EndDrag(bool commit)
    {
        if (!_dragging) return;
        _dragging = false;
        if (commit && _attached is { } studio) studio.GraphicsRailWidth = GraphicsRailLayout.ClampWidth(Width);
        ApplyLayout();
    }

    // ---- probe hooks ----------------------------------------------------------------------
    internal void SelectRowForProbe(string rowKey) => _playout.SelectRow(rowKey);
    /// <summary>The visible section headers, top to bottom.</summary>
    internal IReadOnlyList<string> SectionHeadersForProbe
    {
        get
        {
            UpdateLayout();
            return Descendants(this).OfType<TextBlock>().Where(t => t.Tag as string == "section-header" && IsShown(t, this))
                .Select(t => (t.Text, Y: t.TransformToVisual(this).TransformPoint(new(0, 0)).Y)).OrderBy(h => h.Y).Select(h => h.Text).ToArray();
        }
    }
    internal bool IsCollapsedForProbe => !Expanded;
    internal IReadOnlyList<string> TallyForProbe => _collapsed.Visibility == Visibility.Visible ? _tallyIds.ToArray() : [];
    internal string FooterTextForProbe => _footer.Text;
    internal string KeyPreviewWordsForProbe => _strip.WordsForProbe;
    internal string SelectedLayoutIdForProbe => _playout.SelectedLayoutId;
    internal ButtonBase CollapseButtonForProbe => _collapseButton;
    internal ButtonBase MenuButtonForProbe => _menuButton;
    internal ToggleMenuFlyoutItem StepMenuItemForProbe => _stepItem;
    /// <summary>The SHOW tiles in order, and one by row id.</summary>
    internal IReadOnlyList<GraphicsRailTile> TilesForProbe => [.. _tileOrder.Select(id => _tiles[id])];
    internal GraphicsRailTile? TileForProbe(string rowId) => _tiles.GetValueOrDefault(rowId);
    internal int TileColumnsForProbe => _columns;
    /// <summary>The ON AIR section's 1 Hz tick is running.</summary>
    internal bool TickRunningForProbe => _strip.TickRunningForProbe;
    /// <summary>The rail, its ON AIR section, its other sections and its playlist all hold a view model subscription.</summary>
    internal bool AnyAttachedForProbe => IsAttachedForProbe || _strip.IsAttachedForProbe || _shot.IsAttachedForProbe || _branding.IsAttachedForProbe || _data.IsAttachedForProbe
        || _playout.IsAttachedForProbe || _tick is not null || _tiles.Values.Any(t => t.Behavior is not null);

    private static bool IsShown(FrameworkElement element, DependencyObject stop)
    {
        for (DependencyObject? p = element; p is not null && !ReferenceEquals(p, stop); p = VisualTreeHelper.GetParent(p))
            if (p is FrameworkElement { Visibility: Visibility.Collapsed }) return false;
        return true;
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = VisualTreeHelper.GetChild(root, i); yield return child;
            foreach (var descendant in Descendants(child)) yield return descendant;
        }
    }
}

/// <summary>The rail's left-edge drag handle: a thin hit target with the west-east resize cursor.</summary>
internal sealed class RailResizeGrip : Grid
{
    public RailResizeGrip()
    {
        Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
        Children.Add(new Rectangle { Width = 2, RadiusX = 1, RadiusY = 1, Margin = new Thickness(0, 24, 0, 24), Fill = StudioBrushes.Border, HorizontalAlignment = HorizontalAlignment.Center });
        ProtectedCursor = InputSystemCursor.Create(InputSystemCursorShape.SizeWestEast);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(this, "Resize graphics rail");
        ToolTipService.SetToolTip(this, "Drag to resize the graphics rail");
    }
}
