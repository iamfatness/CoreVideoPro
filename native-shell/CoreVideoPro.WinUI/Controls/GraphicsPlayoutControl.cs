using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>How <see cref="GraphicsPlayoutControl"/> lays itself out.</summary>
public enum GraphicsPlayoutMode
{
    /// <summary>Graphics tab: playlist and shot layouts beside the inspector column.</summary>
    Full,
    /// <summary>Studio graphics rail (P1, spec 6.1): one column, SHOW GRAPHICS then SHOT LAYOUTS then EDIT,
    /// with no inner scroller (the rail scrolls) and no inspector column. Rows carry a 64x36 core-rendered thumbnail (P2).</summary>
    Rail,
    /// <summary>Graphics tab Manage mode (P1 Task 5): the Full form (rows beside the full inspector) with no Show / Hide /
    /// Cue / transport buttons; each row gets move up, move down and remove instead. The Studio rail runs the show.</summary>
    Manage,
}

/// <summary>The graphics playlist (issue #1076): one row per <see cref="GraphicsPlaylistRow"/>,
/// the Guest row expanded into its roster entries, with Cue / Show / Hide / Remove cue per item.
/// <see cref="Mode"/> picks the Graphics tab form (inspector column) or the Studio rail form
/// (sections stacked; EDIT under the playlist). Row state comes from the native strip,
/// never from the button that was pressed.</summary>
public sealed partial class GraphicsPlayoutControl : UserControl, IEditRevealSurface
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsPlayoutControl), new PropertyMetadata(null, (d, e) => ((GraphicsPlayoutControl)d).OnStudioChanged(e.NewValue)));
    public static readonly DependencyProperty ModeProperty = DependencyProperty.Register(nameof(Mode), typeof(GraphicsPlayoutMode),
        typeof(GraphicsPlayoutControl), new PropertyMetadata(GraphicsPlayoutMode.Full, (d, _) => ((GraphicsPlayoutControl)d).ApplyMode()));
    /// <summary>Back-compat for XAML that still says Compact="True": maps to <see cref="GraphicsPlayoutMode.Rail"/>.</summary>
    public static readonly DependencyProperty CompactProperty = DependencyProperty.Register(nameof(Compact), typeof(bool),
        typeof(GraphicsPlayoutControl), new PropertyMetadata(false, (d, e) => ((GraphicsPlayoutControl)d).Mode = (bool)e.NewValue ? GraphicsPlayoutMode.Rail : GraphicsPlayoutMode.Full));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }
    public GraphicsPlayoutMode Mode { get => (GraphicsPlayoutMode)GetValue(ModeProperty); set => SetValue(ModeProperty, value); }
    public bool Compact { get => (bool)GetValue(CompactProperty); set => SetValue(CompactProperty, value); }
    private bool IsRail => Mode == GraphicsPlayoutMode.Rail;
    private bool IsManage => Mode == GraphicsPlayoutMode.Manage;
    private GraphicsRefusalWatcher? _refusals;
    private Action? _releaseForm;
    private Border? _railInspectorHost;

    /// <summary>A refusal or status line (the rail shows it in its footer; Full shows it under the list).</summary>
    internal event Action<string>? StatusReported;

    private const string DocsBase = "https://github.com/iamfatness/CoreVideoPro/blob/main/docs/reference/graphics-playout.md";
    private static readonly string[] HotkeyChoices = ["None", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"];
    private static readonly string[] LayoutHotkeyChoices = ["None", .. Enumerable.Range(1, 11).Select(n => ShotLayout.HotkeyPrefix + n)];
    private static readonly JsonSerializerOptions LayoutJson = new(JsonSerializerDefaults.Web);
    private static readonly (string Label, int Ms)[] PlayOutChoices = [("Manual", 0), ("8 s", 8000), ("15 s", 15000)];

    private StudioViewModel? _attached;
    private GraphicsWorkspaceLibrary? _library;
    private readonly Grid _header = new() { ColumnSpacing = 12 };
    private const string AddStarterGraphics = "＋ Add starter graphics";
    private readonly StackPanel _list = new() { Spacing = 8 };
    private readonly StackPanel _layouts = new() { Spacing = 6 };
    private string _layoutsSignature = "", _selectedLayoutId = "", _lastPreparedLayoutId = "";
    private readonly StackPanel _inspector = new() { Spacing = 10 };
    private readonly TextBlock _status = new() { FontSize = 11, TextWrapping = TextWrapping.Wrap };
    private readonly Button _add;
    private readonly Button _socialReview = StudioBrushes.GhostButton("Social review…");
    private readonly Button _addWeb = StudioBrushes.GhostButton("＋ Web page"), _addCaption = StudioBrushes.GhostButton("＋ Caption"),
        _addTileNames = StudioBrushes.GhostButton("＋ Tile names"),
        // Task 8.3: Manage offers the Q&A question row always (Mukana connected or not) and the Data crawl import.
        _addQuestion = StudioBrushes.GhostButton(GraphicsManageAdd.QuestionLabel), _addCrawl = StudioBrushes.GhostButton(GraphicsManageAdd.CrawlLabel);
    private string _selectedKey = "", _listSignature = "", _inspectorSignature = "", _mirroredStatus = "";
    private bool _loading;
    /// <summary>Row variable text typed but not yet saved, and saves still running (re-review m1): Show, Cue and Take wait for them.</summary>
    private readonly GraphicsRowTextCommits _rowText = new();
    private readonly List<(string RowId, string Key, TextBox Box)> _fieldBoxes = [];
    /// <summary>Every EDIT text box by field key (title line included), for the amber "edits not on air" outline.</summary>
    private readonly List<(string RowId, string Key, TextBox Box)> _dirtyTargets = [];
    private TextBlock? _editsNote;
    /// <summary>The core's default cap for a string variable with no maxLength (native GraphicsTemplate.cpp).</summary>
    private const int CoreStringLimit = 512;

    public GraphicsPlayoutControl()
    {
        _add = StudioBrushes.GhostButton(AddStarterGraphics);
        _add.Click += async (_, _) => await AddGraphicAsync();
        _header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        _header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        _header.Children.Add(new Border
        {
            MinHeight = _add.MinHeight,
            VerticalAlignment = VerticalAlignment.Top,
            Child = GraphicsOnAirStripControl.SectionHeader(GraphicsOperateWords.ShowGraphicsHeader, StudioBrushes.Muted)
        });
        _socialReview.Click += async (_, _) => await OpenSocialReviewAsync();
        var headerActions = new RailWrapPanel { HorizontalSpacing = 8, VerticalSpacing = 6 };
        _addCaption.Click += async (_, _) => await AddCaptionRowAsync();
        _addTileNames.Click += async (_, _) => await AddTileNamesRowAsync();
        ToolTipService.SetToolTip(_addTileNames, "Add the Tile names row: one name plate per person on Program, solo or multi-up.");
        _addQuestion.Click += async (_, _) => await AddQuestionRowAsync();
        _addCrawl.Click += (_, _) => OpenCrawlImport();
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_addQuestion, "Add Q&A question");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_addCrawl, "Add data crawl");
        ToolTipService.SetToolTip(_addCrawl, GraphicsManageAdd.CrawlTip);
        ToolTipService.SetToolTip(_addCaption, "Add the Caption row: text pushed to the caption track. One per show.");
        ToolTipService.SetToolTip(_addWeb, "Add a web page (a browser source) as a downstream key you can Show and Hide like any other row.");
        _addWeb.Flyout = new Flyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight };
        ((Flyout)_addWeb.Flyout).Opening += (_, _) => ((Flyout)_addWeb.Flyout).Content = BuildWebPageFlyout();
        foreach (var action in new[] { _add, _addWeb, _addCaption, _addTileNames, _addQuestion, _addCrawl, _socialReview })
            headerActions.Children.Add(action);
        Grid.SetColumn(headerActions, 1);
        _header.Children.Add(headerActions);
        BuildSlotSettings();
        _status.Foreground = StudioBrushes.Muted;
        _status.RegisterPropertyChangedCallback(TextBlock.TextProperty, (_, _) => StatusReported?.Invoke(_status.Text));
        ApplyMode();
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    /// <summary>Re-parents the parts (header, layouts, list, status, inspector) into the form <see cref="Mode"/> asks for.
    /// Runs on a mode change only, never on a refresh.</summary>
    private void ApplyMode()
    {
        // FrameworkElement.Parent is null for ScrollViewer content, so release the previous form explicitly.
        _releaseForm?.Invoke(); _releaseForm = null;
        if (IsRail)
        {
            // W4 (Direction A): the rail draws no row list. The Studio rail (GraphicsRailControl) owns ON AIR, FOR THIS SHOT, the SHOW tiles,
            // BRANDING and DATA; this control is its SHOT LAYOUTS and EDIT. EDIT is collapsed until a row is selected (row menu Edit text…,
            // an ON AIR chip's edit) and its Done closes it again.
            var stack = new StackPanel { Spacing = GraphicsRailLook.SectionGap };
            _layouts.Spacing = GraphicsRailLook.HeaderGap;
            var layoutsHost = GraphicsRailLook.Section(_layouts);
            stack.Children.Add(layoutsHost);
            var inspectorHost = GraphicsRailLook.Section(_inspector);
            inspectorHost.Visibility = Visibility.Collapsed;
            stack.Children.Add(inspectorHost);
            _railInspectorHost = inspectorHost;
            _socialReview.Visibility = Visibility.Collapsed; _addWeb.Visibility = Visibility.Collapsed; _addCaption.Visibility = Visibility.Collapsed; _addTileNames.Visibility = Visibility.Collapsed;
            _addQuestion.Visibility = Visibility.Collapsed; _addCrawl.Visibility = Visibility.Collapsed;
            _releaseForm = () => { stack.Children.Clear(); layoutsHost.Child = null; inspectorHost.Child = null; _railInspectorHost = null; };
            Content = stack;
        }
        else
        {
            var root = new Grid { ColumnSpacing = 12 };
            root.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            root.ColumnDefinitions.Add(new() { Width = new GridLength(300) });
            var left = new Grid { RowSpacing = 8 };
            left.RowDefinitions.Add(new() { Height = GridLength.Auto }); left.RowDefinitions.Add(new() { Height = GridLength.Auto });
            left.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) }); left.RowDefinitions.Add(new() { Height = GridLength.Auto });
            // Manage puts the show's slot settings under the header (P2).
            var headerHost = new StackPanel { Spacing = 8 };
            headerHost.Children.Add(_header);
            if (IsManage) { headerHost.Children.Add(_slotSettings); headerHost.Children.Add(_tieConflicts); headerHost.Children.Add(MigrationNoticeBar()); headerHost.Children.Add(LayoutReferencesBar()); headerHost.Children.Add(SceneTieOfferBar()); headerHost.Children.Add(ShowFileBar()); }
            left.Children.Add(headerHost);
            // Shot layouts sit under the Preview/Program strip, above the playlist.
            Grid.SetRow(_layouts, 1); left.Children.Add(_layouts);
            var scroll = new ScrollViewer { Content = _list, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
            Grid.SetRow(scroll, 2); left.Children.Add(scroll);
            Grid.SetRow(_status, 3); left.Children.Add(_status);
            root.Children.Add(left);
            var inspectorPanel = new Border { Background = StudioBrushes.Panel, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8), Padding = new Thickness(12),
                Child = new ScrollViewer { Content = _inspector, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled } };
            Grid.SetColumn(inspectorPanel, 1); root.Children.Add(inspectorPanel);
            _socialReview.Visibility = Visibility.Visible; _addWeb.Visibility = IsManage ? Visibility.Visible : Visibility.Collapsed; _addCaption.Visibility = IsManage ? Visibility.Visible : Visibility.Collapsed;
            _addTileNames.Visibility = IsManage ? Visibility.Visible : Visibility.Collapsed;
            _addQuestion.Visibility = IsManage ? Visibility.Visible : Visibility.Collapsed; _addCrawl.Visibility = IsManage ? Visibility.Visible : Visibility.Collapsed;
            _releaseForm = () => { headerHost.Children.Clear(); left.Children.Clear(); scroll.Content = null; ((ScrollViewer)inspectorPanel.Child).Content = null; };
            Content = root;
        }
        _listSignature = ""; _layoutsSignature = ""; _inspectorSignature = ""; Refresh();
        if (IsLoaded) SyncEditRegistration();
    }

    // ---- P6 edit links -------------------------------------------------------------------
    private EditNavigationService? _editNavigation;
    public CoreVideoPro.Control.EditTargetKind Kind => CoreVideoPro.Control.EditTargetKind.GraphicRow;

    /// <summary>Only the Graphics → Manage form is the configuration surface an edit link lands on; the Studio rail
    /// and the Full form never register. Called on Loaded, on a mode change and on Detach.</summary>
    private void SyncEditRegistration()
    {
        var wanted = IsManage && _attached is not null ? _attached.EditNavigation : null;
        if (ReferenceEquals(wanted, _editNavigation)) return;
        _editNavigation?.Unregister(this);
        _editNavigation = wanted;
        _editNavigation?.Register(this);
    }

    /// <summary>The selected key and whether the inspector holds content for it; used by the edit probe.</summary>
    internal string SelectedKeyForProbe => _selectedKey;
    internal bool InspectorVisibleForProbe => _inspector.Children.Count > 0 && _inspector.ActualHeight > 0 && _inspector.Visibility == Visibility.Visible;
    internal FrameworkElement? RowCardForProbe(string rowId) => _list.Children.OfType<FrameworkElement>().FirstOrDefault(c => c.Tag is string t && t == rowId);

    /// <summary>Select the row as a click on its card does (the inspector follows), then scroll to it and focus it.</summary>
    public async Task<string?> RevealAsync(string rowId)
    {
        string Refusal() => $"No graphics row '{rowId}'.";
        if (_attached is not { } studio || !studio.GraphicsLibrary.Document.Playlist.Any(r => r.Id == rowId)) return Refusal();
        Select(rowId);
        // The card exists once Refresh has run and layout measured it: wait low-priority dispatcher ticks, bounded by time.
        var clock = System.Diagnostics.Stopwatch.StartNew();
        FrameworkElement? card;
        while ((card = RowCardForProbe(rowId)) is null || card.ActualHeight <= 0)
        {
            if (clock.ElapsedMilliseconds > 500) return $"Graphics row '{rowId}' did not reach the Manage list.";
            var tick = new TaskCompletionSource();
            if (!DispatcherQueue.TryEnqueue(Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, () => tick.TrySetResult())) return Refusal();
            await tick.Task;
            UpdateLayout();
        }
        card.StartBringIntoView();
        // Focus the card itself (a tab stop with the row's name and context menu), never its first control: in Manage that is ▲/▼ or
        // ✕ Remove, and a stray Enter or Space after the jump would reorder the playlist or open Remove (final review triage T4 #3).
        card.Focus(FocusState.Programmatic);
        return null;
    }

    // ---- lifecycle -----------------------------------------------------------------------
    /// <summary>Studio cleared (StudioWorkspace.PrepareForShutdown sets the view model to null before Unloaded):
    /// detach at once so no handler or timer outlives the shutdown path (winui-crash-class-0xc000027b.md).</summary>
    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }
    internal bool IsAttachedForProbe => _attached is not null;

    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio; _attached.PropertyChanged += OnStudioProperty; _attached.GraphicsThumbnailChanged += OnThumbnailChanged;
        _library = Studio.GraphicsLibrary; _library.Changed += OnLibraryChanged; _ = _library.LoadAsync();
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, Refresh); _refusals.Attach(Studio.GraphicsPlayout);
        _listSignature = ""; _inspectorSignature = ""; _layoutsSignature = ""; Refresh();
        SyncEditRegistration();
    }
    private void Detach()
    {
        _editNavigation?.Unregister(this); _editNavigation = null;
        if (_attached is not null) { _attached.PropertyChanged -= OnStudioProperty; _attached.GraphicsThumbnailChanged -= OnThumbnailChanged; }
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        _attached = null; _library = null; _refusals?.Detach();
    }
    private void OnLibraryChanged(object? sender, EventArgs e) => Refresh();
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.GuestEntries) or nameof(StudioViewModel.GraphicsPlayoutStatus)
            or nameof(StudioViewModel.GraphicsPlayoutBusy) or nameof(StudioViewModel.GraphicsLayoutTakePending) or nameof(StudioViewModel.GraphicsProgramSubjectSourceId) or nameof(StudioViewModel.PreviewSceneId)
            or nameof(StudioViewModel.TileNamesMigrationNotice)) Refresh();
    }

    // ---- actions -------------------------------------------------------------------------
    private async Task Invoke(string actionId, params object?[] args)
    {
        if (_attached is not { } studio) return;
        try
        {
            await _rowText.BeforeAirAsync(); // Flush edits before Show, Cue or Take reads the row.
            var result = await GraphicsPlayoutActions.InvokeAsync(studio, actionId, args);
            Refresh();
            if (!result.Ok) _status.Text = result.Error ?? "Refused.";
        }
        catch (Exception ex) when (ex is InvalidOperationException or IOException or OperationCanceledException)
        {
            _status.Text = ex.Message;
        }
    }
    private async Task OpenSocialReviewAsync()
    {
        if (_attached is not { } studio || XamlRoot is not { } root) return;
        _socialReview.IsEnabled = false;
        try { await new GraphicsSocialReviewDialog(root, studio.GraphicsSocialReview).ShowAsync(); }
        catch (Exception error) when (error is InvalidOperationException or System.Runtime.InteropServices.COMException)
        { _status.Text = "Close the open dialog before opening Social review."; }
        finally { _socialReview.IsEnabled = true; }
    }

    private async Task AddGraphicAsync()
    {
        if (_attached is not { } studio) return;
        // W6 D1: a show whose only row is the automatic Tile names row is an empty show here.
        if (!GraphicsWorkspaceLibrary.HasOperatorRows(studio.GraphicsPlayout.Playlist)) await Invoke(GraphicsPlayoutActions.PlaylistDefault, GraphicsShowStarters.All[0].Id);
        else { studio.GraphicsMode = StudioViewModel.GraphicsModeDesign; studio.ActiveTab = StudioTab.Overlays; }
    }
    private async Task SaveRowAsync(string rowId, Func<GraphicsPlaylistRow, GraphicsPlaylistRow> update)
    {
        if (_attached is not { } studio) return;
        var rows = studio.GraphicsPlayout.Playlist.Select(r => r.Id == rowId ? update(r) : r).ToArray();
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows)) { _status.Text = studio.GraphicsLibrary.Status; Refresh(); return; }
        // An edit shows on Preview now (a cued copy of this row is updated and re-cued); Program waits for Update (Task 6).
        var refreshed = await studio.GraphicsPlayout.RefreshRowCueAsync(rowId);
        if (!refreshed.Accepted) _status.Text = refreshed.Reason;
        Refresh();
    }
    private static GraphicsPlaylistRow WithField(GraphicsPlaylistRow row, string key, string value) => GraphicsRowFields.WithText(row, key, value);
    private static string? TitleFieldKey(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.Guest ? "title" :
        new[] { "title", "subtitle", "label" }.FirstOrDefault(row.Fields.ContainsKey);
    private static string FieldText(GraphicsPlaylistRow row, string key) => GraphicsRowFields.Text(row, key);
    /// <summary>The row's extra text variables (e.g. a design's <c>location</c>) typed here, per spec §4.</summary>
    private IReadOnlyList<GraphicsRowTypeableField> TypeableFields(GraphicsPlaylistRow row) => _attached is not { } studio ? [] :
        GraphicsRowFields.Typeable(row, studio.GraphicsWorkspace.State, studio.GraphicsLibrary.Document.Templates, row.Kind == GraphicsPlaylistRow.Guest ? null : TitleFieldKey(row));

    // ---- state ---------------------------------------------------------------------------
    /// <summary><see cref="Armed"/> (P4, ruling 5): a Tile names group that is up with nothing drawn (a one-up, no multi-up scene). It is its own
    /// rail state, never on air: a hollow red dot, and a press still hides it.</summary>
    private enum AirState { Off, Preview, Program, TiePreview, Armed }
    private AirState StateOf(string instanceId) => AirStateOf(GraphicsRailSections.AirOf(_attached?.GraphicsStrip ?? GraphicsStripState.Empty, i => i.InstanceId == instanceId));
    /// <summary>The state of a Tile names row from the strip: its plates drawn (Program), up but undrawn (Armed), or cued. Never from the row's own id.</summary>
    private AirState TileRowState(string rowId) => AirStateOf(GraphicsRailSections.AirOf(_attached?.GraphicsStrip ?? GraphicsStripState.Empty, i => i.RowId == rowId, rowId));
    /// <summary>The rail's dot states from the shared projection. A tied cue ("with &lt;scene&gt;", P3) has no operator cue behind it: the same Preview dot,
    /// but no Remove cue is offered. Held shows no dot, as before.</summary>
    private static AirState AirStateOf((GraphicsTileTallyKind Kind, bool Tied) air) => air.Kind switch
    {
        GraphicsTileTallyKind.OnAir => AirState.Program,
        GraphicsTileTallyKind.Armed => AirState.Armed,
        GraphicsTileTallyKind.Cued => air.Tied ? AirState.TiePreview : AirState.Preview,
        _ => AirState.Off,
    };
    private static Brush DotBrush(AirState state) => state switch { AirState.Program => StudioBrushes.Air, AirState.Armed => Transparent, AirState.Preview or AirState.TiePreview => StudioBrushes.Preview, _ => StudioBrushes.Dim };
    private static string Caption(GraphicsPlaylistRow row) => row.Kind switch {
        GraphicsPlaylistRow.Guest => row.FollowSources ? "Guest · names from Sources" : "Guest",
        GraphicsPlaylistRow.Title => row.HasVariants ? $"Names list · {row.Variants.Count} · hotkey steps through" : "Title", GraphicsPlaylistRow.Logo => "Logo", GraphicsPlaylistRow.LiveBug => "Live bug",
        GraphicsPlaylistRow.Sponsor => row.TemplateId.Length == 0 && row.Image is null ? "Sponsor card · no image yet" : "Sponsor card",
        GraphicsPlaylistRow.WebPage => "Web page · downstream key", GraphicsPlaylistRow.Caption => "Caption",
        GraphicsPlaylistRow.TileNames => "Tile names", _ => row.Kind };

    /// <summary>True while any instance of the row is on Program or Preview (Manage refuses to remove it then).</summary>
    private bool RowIsAir(string rowId)
    {
        var strip = _attached?.GraphicsStrip ?? GraphicsStripState.Empty;
        return strip.OnProgram.Concat(strip.OnPreview).Any(i => i.RowId == rowId);
    }

    // ---- rendering -----------------------------------------------------------------------
    public void Refresh()
    {
        if (_attached is not { } studio) return;
        var rows = studio.GraphicsPlayout.Playlist; var entries = studio.GuestEntries; var libraryBusy = studio.GraphicsLibrary.Busy;
        // The mirrored service status clears when the service stops saying it (a Tile names fact that is no longer true); a refusal text set
        // here by a local action is left alone.
        if (studio.GraphicsPlayoutStatus.Length > 0) { _status.Text = studio.GraphicsPlayoutStatus; _mirroredStatus = _status.Text; }
        else if (_mirroredStatus.Length > 0 && _status.Text == _mirroredStatus) { _status.Text = ""; _mirroredStatus = ""; }
        _add.IsEnabled = !libraryBusy; // a playlist save is the only thing Add conflicts with
        _addWeb.IsEnabled = !libraryBusy; _addCaption.IsEnabled = !libraryBusy && rows.All(r => r.Kind != GraphicsPlaylistRow.Caption);
        _addTileNames.IsEnabled = !libraryBusy && rows.All(r => r.Kind != GraphicsPlaylistRow.TileNames);
        _addQuestion.IsEnabled = GraphicsManageAdd.QuestionEnabled(rows, libraryBusy); _addCrawl.IsEnabled = !libraryBusy;
        var questionTip = _addQuestion.IsEnabled || libraryBusy ? GraphicsManageAdd.QuestionTip(studio.UsesQuestionFeed) : GraphicsManageAdd.QuestionExists;
        if (ToolTipService.GetToolTip(_addQuestion) as string != questionTip) ToolTipService.SetToolTip(_addQuestion, questionTip); // written only when it changes
        SyncMigrationNotice(studio); SyncLayoutReferences(studio); SyncSceneTieOffer(studio);
        var hasOperatorRows = GraphicsWorkspaceLibrary.HasOperatorRows(rows);
        _add.Content = hasOperatorRows ? "＋ Add graphic ↗" : AddStarterGraphics;
        var addTip = hasOperatorRows ? "Open Design to add a graphic." : "Add the five starter graphics to this show.";
        if (ToolTipService.GetToolTip(_add) as string != addTip) ToolTipService.SetToolTip(_add, addTip);
        var subject = studio.GraphicsProgramSubjectSourceId ?? "";
        var playout = studio.GraphicsPlayout;
        _tieNames = studio.GraphicsTieSceneNames;
        SyncTieConflicts(studio, rows);
        if (!IsRail) RefreshList(studio, rows, entries, subject, libraryBusy);
        RefreshLayouts(studio, rows, libraryBusy); RefreshInspector(rows, entries); SyncRailEdit(rows); ApplyDirtyMarks(playout); SyncSlotSettings(studio);
    }

    /// <summary>The EDIT tooltip (P1 Task 6): Preview follows an edit at once; Program waits for Update.</summary>
    internal const string EditsTip = "Edits show on Preview now; press Update to put them on air.";

    /// <summary>Amber "edits not on air" (spec 6.1 EDIT): the header note while the selected row has edits that
    /// are not on Program, and an amber outline on each field whose Program value differs. Read from native truth
    /// on every refresh, so it never rebuilds the boxes being typed in.</summary>
    private void ApplyDirtyMarks(GraphicsPlayoutService playout)
    {
        var rowId = _selectedKey.Split('|')[0];
        var dirty = rowId.Length > 0 && playout.RowDirtyOnAir(rowId);
        // A design change since airing cannot go out on Update (it needs a Show, with its entrance): say so instead.
        var designChanged = !dirty && rowId.Length > 0 && playout.RowDesignChangedOnAir(rowId);
        // Review fix round 2: a Tile names title waiting for the next Show keeps the note up (never "up to date").
        var pending = !dirty && !designChanged && rowId.Length > 0 ? playout.RowPendingNote(rowId) : "";
        if (_editsNote is { } note)
        {
            var text = pending.Length > 0 ? pending : !designChanged ? GraphicsOperateWords.EditsNotOnAir
                : playout.Playlist.FirstOrDefault(r => r.Id == rowId)?.Kind == GraphicsPlaylistRow.TileNames ? GraphicsOperateWords.TileNamesLookShowAgain
                : GraphicsOperateWords.DesignChangedShowAgain;
            if (note.Text != text) note.Text = text;
            note.Visibility = dirty || designChanged || pending.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }
        var fields = dirty || designChanged ? playout.DirtyFieldsOnAir(rowId) : [];
        foreach (var (boxRow, key, box) in _dirtyTargets)
        {
            if (boxRow == rowId && fields.Contains(key))
            {
                box.BorderBrush = StudioBrushes.Pending;
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetHelpText(box, GraphicsOperateWords.EditsNotOnAir);
            }
            else
            {
                box.ClearValue(Microsoft.UI.Xaml.Controls.Control.BorderBrushProperty);
                box.ClearValue(Microsoft.UI.Xaml.Automation.AutomationProperties.HelpTextProperty);
            }
        }
    }

    // ---- shot layouts (#1076 slice 2) ---------------------------------------------------
    private static string SceneName(StudioViewModel studio, string sceneId) =>
        sceneId.Length == 0 ? "" : studio.Scenes.FirstOrDefault(s => s.Id == sceneId)?.Name ?? sceneId + " (missing)";
    private static string LayoutSummary(StudioViewModel studio, ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var scene = layout.SceneId.Length == 0 ? "No scene change" : SceneName(studio, layout.SceneId);
        var names = layout.RowIds.Select(id => rows.FirstOrDefault(r => r.Id == id)?.Name ?? id + " (missing)").ToArray();
        var graphics = names.Length == 0 ? (layout.PlayOutOthers ? "plays everything out" : "no graphics") : string.Join(", ", names) + (layout.PlayOutOthers ? " · hides the rest" : "");
        return scene + " · " + graphics;
    }

    private void RefreshLayouts(StudioViewModel studio, IReadOnlyList<GraphicsPlaylistRow> rows, bool libraryBusy)
    {
        if (_layoutEditorOpen) return;
        var playout = studio.GraphicsPlayout;
        var progress = playout.LayoutProgress;
        var layouts = playout.Layouts;
        var preview = studio.PreviewSceneId ?? "";
        // Layout Cue/Take conflict only with their own rows' operations and a layout already preparing, never with another row's.
        var layoutPendingSignature = playout.LayoutPreparing + ":" + string.Join(',', layouts.SelectMany(l => l.RowIds).Distinct().Where(playout.IsRowPending));
        var progressSignature = progress is null ? "" : JsonSerializer.Serialize(progress);
        // A layout prepared by any path (Shift+F hotkey, API, Companion, automation) becomes the selection, so the
        // outline and Cue/Take follow what the next Take airs (re-review round 1, Important 2).
        var preparedId = playout.PreparedLayout?.Layout.Id;
        _selectedLayoutId = GraphicsLayoutSelection.FollowPrepared(_selectedLayoutId, _lastPreparedLayoutId, preparedId);
        _lastPreparedLayoutId = preparedId ?? "";
        var signature = $"{Mode}|{libraryBusy}|{layoutPendingSignature}|{_selectedLayoutId}|{preparedId}|{preview}|{rows.Count}|{studio.GraphicsLayoutTakePending}|{progressSignature}|" + string.Join('|', layouts.Select(l => $"{l.Id}:{l.Name}:{l.SceneId}:{string.Join(',', l.RowIds)}:{l.Hotkey}{(l.PlayOutOthers ? 1 : 0)}:{l.RowSettings.Count}:{LayoutSummary(studio, l, rows)}"));
        if (signature == _layoutsSignature) return;
        _layoutsSignature = signature; _layouts.Children.Clear();
        var header = new Grid { ColumnSpacing = 8 };
        header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        header.Children.Add(GraphicsOnAirStripControl.SectionHeader(GraphicsOperateWords.ShotLayoutsHeader, StudioBrushes.Muted));
        // Actions for the selected layout sit on their own line so the header fits the rail's width.
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        Button Chip(string label) => IsRail ? GraphicsRailLook.Button(label) : StudioBrushes.ChipButton(label);
        if (rows.Count == 0) {
            // First open: the layouts appear once the default playlist exists (its presets install with it).
            var note = new TextBlock { Text = "Appear once you have graphics.", FontSize = 11, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
            Grid.SetColumn(note, 1); header.Children.Add(note); _layouts.Children.Add(header); return;
        }
        // What is outlined is what Cue and Take act on: the selected card wins over a prepared layout
        // (review Task 4, Important 1). Acting on another layout cancels the prepared one first.
        var choice = GraphicsLayoutSelection.Resolve(layouts, _selectedLayoutId, playout.PreparedLayout?.Layout, studio.GraphicsLayoutTakePending);
        var selected = choice.Target;
        var selectedBusy = playout.LayoutPreparing || selected?.RowIds.Any(playout.IsRowPending) == true;
        var replaces = choice.ReplacesPrepared ? $" Cancels the prepared {playout.PreparedLayout?.Layout.Name} first." : "";
        var stubReason = selected is null ? null : playout.LayoutBlockedReason(selected);
        if (selected is not null && !IsManage)
        {
            // A card click only selects (spec 6.1); Cue is the explicit step that changes Preview.
            var cue = Chip(GraphicsOperateWords.Cue);
            cue.IsEnabled = !selectedBusy && !choice.Blocked && stubReason is null;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(cue, "Cue shot layout " + selected.Name);
            ToolTipService.SetToolTip(cue, stubReason ?? (choice.Blocked ? GraphicsLayoutSelection.BlockedReason : $"Cue {selected.Name}: its scene to Preview and its graphics staged. The next Take carries both." + replaces));
            cue.Click += async (_, _) => await ActOnLayoutAsync(GraphicsPlayoutActions.LayoutCue, selected.Id);
            actions.Children.Add(cue);
        }
        if (selected is not null && choice.TakeOffered && !IsManage)
        {
            var guarded = selected.RowSettings.Count > 0;
            var label = guarded ? GraphicsOperateWords.Take : GraphicsOperateWords.CueAndTake;
            var take = Chip(label);
            take.IsEnabled = !selectedBusy && !choice.Blocked && stubReason is null;
            if (stubReason is not null) ToolTipService.SetToolTip(take, stubReason);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(take, label + " shot layout " + selected.Name);
            if (stubReason is null && replaces.Length > 0) ToolTipService.SetToolTip(take, choice.Blocked ? GraphicsLayoutSelection.BlockedReason : label + " " + selected.Name + "." + replaces);
            take.Click += async (_, _) => await ActOnLayoutAsync(GraphicsPlayoutActions.LayoutTake, selected.Id);
            actions.Children.Add(take);
        }
        if (progress is not null)
        {
            var cancel = Chip("Cancel layout");
            cancel.IsEnabled = !studio.GraphicsLayoutTakePending;
            cancel.Click += async (_, _) =>
            {
                try { await playout.CancelLayoutAsync(); }
                catch (Exception ex) when (ex is InvalidOperationException or IOException or OperationCanceledException) { _status.Text = ex.Message; }
            };
            actions.Children.Add(cancel);
        }
        var edit = Chip("Edit layouts"); edit.IsEnabled = !libraryBusy;
        ToolTipService.SetToolTip(edit, "Pick a scene, tick the graphics and set a Shift+F key for each layout. Program and Preview are unchanged.");
        edit.Click += async (_, _) => await OpenLayoutEditorAsync(edit, studio, rows);
        Grid.SetColumn(edit, 1); header.Children.Add(edit);
        _layouts.Children.Add(header);
        if (actions.Children.Count > 0) _layouts.Children.Add(actions);
        if (progress is not null) AddLayoutProgress(studio, progress);
        if (layouts.Count == 0) {
            _layouts.Children.Add(new TextBlock { Text = "No shot layouts yet. Edit layouts to make one: a scene plus the graphics that ride the Take with it.", FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
            return;
        }
        if (IsRail)
        {
            // The rail lists layouts top to bottom at its own width: no horizontal scroller running off the panel edge.
            var list = new StackPanel { Spacing = GraphicsRailLook.CardGap };
            foreach (var layout in layouts) list.Children.Add(LayoutButton(studio, layout, rows, layout.Id == selected?.Id, layout.SceneId.Length > 0 && layout.SceneId == preview));
            _layouts.Children.Add(list);
            return;
        }
        var strip = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        foreach (var layout in layouts) strip.Children.Add(LayoutButton(studio, layout, rows, layout.Id == selected?.Id, layout.SceneId.Length > 0 && layout.SceneId == preview));
        _layouts.Children.Add(new ScrollViewer { Content = strip, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled, HorizontalScrollMode = ScrollMode.Auto });
    }

    /// <summary>Cue or take <paramref name="layoutId"/>; a different prepared layout is cancelled first
    /// (the core refuses a second prepared layout), so the button always acts on the outlined card.</summary>
    private async Task ActOnLayoutAsync(string actionId, string layoutId)
    {
        if (_attached is not { } studio) return;
        if (await GraphicsLayoutCueGuard.CancelOtherPreparedAsync(layoutId, studio.GraphicsPlayout.PreparedLayout?.Layout, studio.GraphicsLayoutTakePending,
                () => studio.GraphicsPlayout.CancelLayoutAsync()) is { } refusal) { _status.Text = refusal; return; }
        await Invoke(actionId, layoutId);
    }

    /// <summary>One layout button: name + hotkey badge, one-line "scene · rows" summary. Click = select
    /// only (spec 6.1: no cue on first click); the header then offers Cue and Cue and Take for it.</summary>
    private Button LayoutButton(StudioViewModel studio, ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows, bool selected, bool onPreview)
    {
        var body = IsRail ? new StackPanel { Spacing = 2 } : new StackPanel { Spacing = 2, MinWidth = 150, MaxWidth = 240 };
        var title = new Grid { ColumnSpacing = 8 };
        title.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); title.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        var name = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        name.Children.Add(new TextBlock { Text = layout.Name, FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis });
        if (onPreview) name.Children.Add(StudioBrushes.Badge("on preview"));
        title.Children.Add(name);
        if (layout.Hotkey.Length > 0) { var badge = StudioBrushes.Badge(layout.Hotkey); Grid.SetColumn(badge, 1); title.Children.Add(badge); }
        body.Children.Add(title);
        body.Children.Add(new TextBlock { Text = LayoutSummary(studio, layout, rows), FontSize = IsRail ? GraphicsRailLook.SecondarySize : 10, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
        var button = new Button { Content = body, Padding = new Thickness(10, 7, 10, 7), HorizontalContentAlignment = HorizontalAlignment.Stretch, Background = StudioBrushes.Panel,
            BorderBrush = selected ? StudioBrushes.Text : StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8) };
        if (IsRail)
        {
            // Rail cards match the row cards: the lifted card fill, the full rail width, the same padding.
            button.Background = StudioBrushes.Surface; button.HorizontalAlignment = HorizontalAlignment.Stretch;
            button.Padding = new Thickness(GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY, GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY);
        }
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, "Shot layout " + layout.Name);
        ToolTipService.SetToolTip(button, $"Select {layout.Name}: {LayoutSummary(studio, layout, rows)}. Cue stages it; Cue and Take airs the picture and the graphics together.");
        button.Click += (_, _) => { if (_selectedLayoutId == layout.Id) return; _selectedLayoutId = layout.Id; _layoutsSignature = ""; Refresh(); };
        ContextMenuRenderer.Attach(button, () => LayoutMenuItems(layout.Id), item => RunLayoutMenuAsync(layout.Id, item, button));
        return button;
    }

    /// <summary>The right-click / Menu-key items for a layout card, from the live state (Cued = the prepared layout).</summary>
    private IReadOnlyList<GraphicsMenuItem> LayoutMenuItems(string layoutId)
    {
        if (_attached is not { } studio || studio.GraphicsPlayout.Layouts.All(l => l.Id != layoutId)) return [];
        var prepared = studio.GraphicsPlayout.PreparedLayout?.Layout;
        return ShotLayoutMenuBuilder.BuildItems(new(layoutId, prepared?.Id == layoutId, studio.GraphicsLayoutTakePending,
            BlockedByPending: studio.GraphicsLayoutTakePending && prepared is not null && prepared.Id != layoutId,
            BlockedReason: studio.GraphicsPlayout.LayoutBlockedReason(studio.GraphicsPlayout.Layout(layoutId)!)));
    }

    /// <summary>Runs a layout menu item through the shared dispatcher. Cue and Cue and Take select the card, then take the same path
    /// as the buttons (<see cref="ActOnLayoutAsync"/>'s guards: refused while a guarded Take is pending, a different prepared layout is
    /// cancelled first); Edit layout… opens the editor on that layout.</summary>
    private async Task RunLayoutMenuAsync(string layoutId, GraphicsMenuItem item, FrameworkElement owner)
    {
        if (_attached is not { } studio) return;
        var local = new Dictionary<string, Func<IReadOnlyList<object?>, Task>>(StringComparer.Ordinal)
        {
            [ShotLayoutMenuBuilder.Edit] = _ => OpenLayoutEditorAsync(owner, studio, studio.GraphicsPlayout.Playlist.ToList(), layoutId),
        };
        await ContextMenuDispatcher.InvokeAsync(studio, XamlRoot, item, local, BeforeLayoutActionAsync, text => _status.Text = text, owner);
        // Clear the selection only once the remove went through.
        if (item.ActionId == GraphicsPlayoutActions.LayoutRemove && studio.GraphicsPlayout.Layouts.All(l => l.Id != layoutId) && _selectedLayoutId == layoutId) _selectedLayoutId = "";
        if (ContextMenuDispatcher.RouteOf(item.ActionId) == ContextMenuRoute.Playout) Refresh();

        async Task<bool> BeforeLayoutActionAsync(GraphicsMenuItem chosen)
        {
            if (chosen.ActionId == GraphicsPlayoutActions.LayoutRemove)
            {
                if (studio.GraphicsLayoutTakePending) { _status.Text = GraphicsLayoutSelection.BlockedReason; return false; }
                if (studio.GraphicsPlayout.PreparedLayout?.Layout.Id == layoutId) { _status.Text = ShotLayoutMenuBuilder.CuedReason; return false; }
                return true;
            }
            if (chosen.ActionId is not (GraphicsPlayoutActions.LayoutCue or GraphicsPlayoutActions.LayoutTake)) return true;
            _selectedLayoutId = layoutId; _layoutsSignature = "";
            if (await GraphicsLayoutCueGuard.CancelOtherPreparedAsync(layoutId, studio.GraphicsPlayout.PreparedLayout?.Layout, studio.GraphicsLayoutTakePending,
                    () => studio.GraphicsPlayout.CancelLayoutAsync()) is { } refusal) { _status.Text = refusal; return false; }
            return true;
        }
    }

    /// <summary>Edit layouts dialog: choose a layout (or New), name it, pick the scene, tick the
    /// rows, set the Shift+F key and whether it hides other graphics. Save goes through
    /// graphics.layout.set, Remove through graphics.layout.remove.</summary>
    private bool _layoutEditorOpen;

    private async Task OpenLayoutEditorAsync(FrameworkElement anchor, StudioViewModel studio, IReadOnlyList<GraphicsPlaylistRow> rows, string? layoutId = null)
    {
        if (_layoutEditorOpen) return;
        if (layoutId is not null) _selectedLayoutId = layoutId;
        var dialog = new ContentDialog { XamlRoot = anchor.XamlRoot, Title = "Edit Shot Layout", CloseButtonText = "Close" };
        var panel = new StackPanel { Spacing = 10 };
        var footer = new StackPanel { Spacing = 6, Margin = new Thickness(0, 8, 0, 0) };
        var editor = new Grid { MinWidth = 340, MaxWidth = 430, MaxHeight = 460 };
        editor.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        editor.RowDefinitions.Add(new() { Height = GridLength.Auto });
        editor.Children.Add(new ScrollViewer { Content = panel, VerticalScrollBarVisibility = ScrollBarVisibility.Auto });
        Grid.SetRow(footer, 1);
        editor.Children.Add(footer);
        dialog.Content = editor;
        var layouts = studio.GraphicsPlayout.Layouts;
        var picker = new ComboBox { Header = "Layout", ItemsSource = layouts.Select(l => l.Name).Append("New layout").ToArray(), HorizontalAlignment = HorizontalAlignment.Stretch,
            SelectedIndex = Math.Max(0, layouts.ToList().FindIndex(l => l.Id == _selectedLayoutId)) };
        if (layouts.Count == 0) picker.SelectedIndex = 0;
        var form = new StackPanel { Spacing = 10 };
        void Build()
        {
            form.Children.Clear();
            footer.Children.Clear();
            var existing = picker.SelectedIndex >= 0 && picker.SelectedIndex < layouts.Count ? layouts[picker.SelectedIndex] : null;
            var scenes = studio.Scenes.ToArray();
            var name = new TextBox { Header = "Name", Text = existing?.Name ?? "", MaxLength = 128, PlaceholderText = "Open, Two-up, Panel..." };
            var scene = new ComboBox { Header = "Scene to Preview", ItemsSource = scenes.Select(s => s.Name).Prepend("No scene change").ToArray(), HorizontalAlignment = HorizontalAlignment.Stretch,
                SelectedIndex = existing is null ? 0 : Math.Max(0, Array.FindIndex(scenes, s => s.Id == existing.SceneId) + 1) };
            if (existing is { SceneId.Length: > 0 } && scenes.All(s => s.Id != existing.SceneId))
                form.Children.Add(new TextBlock { Text = $"Scene '{existing.SceneId}' is no longer in this show; this layout is refused until you pick another.", FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap });
            // Graphics the layout names that are gone: said before Save (Save drops them, because only existing rows have ticks).
            if (GraphicsLayoutReferences.EditorNote(existing, rows) is { Length: > 0 } missingNote)
                form.Children.Add(new TextBlock { Text = missingNote, Tag = "layout-missing-graphics", FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap });
            var details = new Grid { ColumnSpacing = 8 };
            details.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            details.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            details.Children.Add(name);
            Grid.SetColumn(scene, 1);
            details.Children.Add(scene);
            form.Children.Add(details);
            form.Children.Add(new TextBlock { Text = "Graphics that ride the Take", FontSize = 12, Foreground = StudioBrushes.Text });
            var ticks = rows.Select(r => new CheckBox { Content = r.Name, Tag = r.Id, IsChecked = existing?.RowIds.Contains(r.Id) == true }).ToArray();
            var rowEditors = new Dictionary<string, Func<ShotLayoutRowSettings?>>(StringComparer.Ordinal);
            for (var index = 0; index < rows.Count; index++)
            {
                var row = rows[index];
                form.Children.Add(ticks[index]);
                rowEditors.Add(row.Id, AddLayoutRowEditor(form, ticks[index], studio, row, existing?.RowSettings.GetValueOrDefault(row.Id)));
            }
            var hotkey = new ComboBox { Header = "Hotkey", ItemsSource = LayoutHotkeyChoices, SelectedIndex = Math.Max(0, Array.IndexOf(LayoutHotkeyChoices, existing?.Hotkey ?? "")), HorizontalAlignment = HorizontalAlignment.Stretch };
            form.Children.Add(hotkey);
            var others = new ToggleSwitch { Header = "Other graphics", IsOn = existing?.PlayOutOthers == true, OnContent = "Play out Program graphics not in this layout", OffContent = "Leave other Program graphics alone" };
            form.Children.Add(others);
            // P3: what the scene's tied graphics do on this layout's Take (riders win; PlayOutOthers keeps ties off).
            var hint = new TextBlock { Tag = "layout-hint", FontSize = 11, Foreground = StudioBrushes.SceneTie, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
            void SyncHint()
            {
                var draft = new ShotLayout { SceneId = scene.SelectedIndex > 0 ? scenes[scene.SelectedIndex - 1].Id : "",
                    RowIds = ticks.Where(tick => tick.IsChecked == true).Select(tick => (string)tick.Tag).ToArray(), PlayOutOthers = others.IsOn };
                var text = GraphicsSceneTieRules.LayoutHint(draft, rows, id => scenes.FirstOrDefault(s => s.Id == id)?.Name ?? id, studio.GraphicsPlayout.EffectiveSlot,
                    (studio.GraphicsLibrary.Document.SlotSettings ?? new GraphicsSlotSettings()).LowerThirdSuspendsTileNames);
                if (hint.Text != text) hint.Text = text;
                var wanted = text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
                if (hint.Visibility != wanted) hint.Visibility = wanted;
            }
            scene.SelectionChanged += (_, _) => SyncHint(); others.Toggled += (_, _) => SyncHint();
            foreach (var tick in ticks) { tick.Checked += (_, _) => SyncHint(); tick.Unchecked += (_, _) => SyncHint(); }
            SyncHint();
            form.Children.Add(hint);
            var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            var error = new TextBlock { Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
            void ShowError(string message)
            {
                error.Text = message;
                error.Visibility = message.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            }
            var save = StudioBrushes.AccentButton(existing is null ? "Add layout" : "Save layout");
            save.Click += async (_, _) =>
            {
                save.IsEnabled = false;
                ShowError("");
                try
                {
                    var trimmed = name.Text.Trim();
                    if (trimmed.Length == 0) throw new InvalidDataException("Give the layout a name.");
                    var id = existing?.Id ?? Slug(trimmed, layouts.Select(l => l.Id));
                    var settings = new Dictionary<string, ShotLayoutRowSettings>(StringComparer.Ordinal);
                    foreach (var (rowId, read) in rowEditors)
                        if (read() is { } selectedSettings) settings.Add(rowId, selectedSettings);
                    var layout = new ShotLayout
                    {
                        Id = id, Name = trimmed, SceneId = scene.SelectedIndex > 0 ? scenes[scene.SelectedIndex - 1].Id : "",
                        RowIds = ticks.Where(tick => tick.IsChecked == true).Select(tick => (string)tick.Tag).ToArray(),
                        Hotkey = hotkey.SelectedIndex > 0 ? LayoutHotkeyChoices[hotkey.SelectedIndex] : "",
                        PlayOutOthers = others.IsOn, RowSettings = settings
                    };
                    var result = await GraphicsPlayoutActions.InvokeAsync(studio, GraphicsPlayoutActions.LayoutSet,
                        [JsonSerializer.Serialize(layout, LayoutJson)]);
                    if (!result.Ok) { ShowError(result.Error ?? "Could not save the layout."); return; }
                    if (GraphicsLayoutReferences.SavedNote(existing, layout, rows) is { Length: > 0 } removed) _status.Text = removed;
                    _selectedLayoutId = id;
                    dialog.Hide();
                }
                catch (Exception ex) when (ex is InvalidDataException or InvalidOperationException or IOException or OperationCanceledException)
                {
                    ShowError(ex.Message);
                }
                finally { save.IsEnabled = true; }
            };
            buttons.Children.Add(save);
            if (existing is not null)
            {
                var remove = StudioBrushes.GhostButton("Remove layout");
                remove.Click += async (_, _) =>
                {
                    if (_selectedLayoutId == existing.Id) _selectedLayoutId = "";
                    await Invoke(GraphicsPlayoutActions.LayoutRemove, existing.Id);
                    dialog.Hide();
                };
                buttons.Children.Add(remove);
            }
            footer.Children.Add(error);
            footer.Children.Add(buttons);
            form.Children.Add(new TextBlock { Text = "Shift+F1..F11 cue a layout; Ctrl+Shift+F12 clears all (it asks first when something is on Program). Cue selects the scene to Preview and stages the graphics; Take carries both.", FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
        }
        picker.SelectionChanged += (_, _) => Build();
        panel.Children.Add(picker); panel.Children.Add(form);
        Build();
        _layoutEditorOpen = true;
        if (anchor is Microsoft.UI.Xaml.Controls.Control anchorControl) anchorControl.IsEnabled = false;
        try { await dialog.ShowAsync(); }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException) { _status.Text = ex.Message; }
        finally
        {
            _layoutEditorOpen = false;
            if (anchor is Microsoft.UI.Xaml.Controls.Control anchorControl2) anchorControl2.IsEnabled = !studio.GraphicsLibrary.Busy;
            Refresh();
        }
    }

    private static string Slug(string name, IEnumerable<string> taken)
    {
        var chars = name.ToLowerInvariant().Select(c => c is >= 'a' and <= 'z' or >= '0' and <= '9' ? c : '-').ToArray();
        var slug = string.Join('-', new string(chars).Split('-', StringSplitOptions.RemoveEmptyEntries));
        if (slug.Length == 0 || slug[0] is < 'a' or > 'z') slug = "layout" + (slug.Length == 0 ? "" : "-" + slug);
        if (slug.Length > 40) slug = slug[..40].TrimEnd('-');
        var set = taken.ToHashSet(StringComparer.Ordinal); var candidate = slug; var n = 2;
        while (set.Contains(candidate)) candidate = slug + "-" + n++;
        return candidate;
    }

    /// <summary>Builds one row card (structure only). <see cref="UpdateRowView"/> then writes its state.</summary>
    private RowView RowCard(GraphicsPlaylistRow row, IReadOnlyList<GraphicsPlaylistEntry> guests, string key)
    {
        CardBuildsForProbe++;
        var subject = _attached?.GraphicsProgramSubjectSourceId ?? "";
        var multi = row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants;
        var card = new Border { Background = IsRail ? StudioBrushes.Surface : StudioBrushes.Panel, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8),
            Padding = new Thickness(GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY, GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY) };
        var view = new RowView { Key = key, RowId = row.Id, Card = card, Multi = multi };
        view.Focusables["card"] = card;
        var body = new StackPanel { Spacing = 6 }; card.Child = body;
        var head = new Grid { ColumnSpacing = GraphicsRailLook.HeadSpacing };
        // The rail and Manage put a 64x36 thumbnail between the F-key badge and the name (P2 Task 10, spec 6.1); Manage adds a slot
        // column (P2) before the buttons; the buttons are always the last column.
        var shift = IsRail || IsManage ? 1 : 0;
        var columns = new List<GridLength> { GridLength.Auto };
        if (IsManage) columns.Add(GridLength.Auto);
        columns.AddRange(IsRail ? [new GridLength(1, GridUnitType.Star), GridLength.Auto] : [new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto]);
        if (IsManage) { columns.Add(GridLength.Auto); columns.Add(GridLength.Auto); } // the slot column, then the Scenes column (P3)
        foreach (var width in columns) head.ColumnDefinitions.Add(new() { Width = width });
        var buttonColumn = columns.Count - 1;
        // The rail draws one picture tile (thumbnail, F-key tag, tally dot) in the first column; the text is column 1, the buttons column 2.
        Grid? tile = null;
        if (IsRail) { tile = GraphicsRailLook.Tile(ThumbnailHost(row, view), row.Hotkey); head.Children.Add(tile); }
        else
        {
            head.Children.Add(StudioBrushes.HotkeyBadge(row.Hotkey));
            if (shift == 1) { var thumb = ThumbnailHost(row, view); Grid.SetColumn(thumb, 1); head.Children.Add(thumb); }
        }
        var textColumn = IsRail ? 1 : 1 + shift;
        var text = new StackPanel { Spacing = IsRail ? 2 : 1, VerticalAlignment = VerticalAlignment.Center };
        var nameBlock = new TextBlock { Text = row.Name, FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis };
        if (IsRail)
        {
            // The slot badge sits right of the name (P2); the refresh gives it text and shows it, so a Free row has none. The left-aligned
            // grid sizes the name to its text and trims it (never clips it) when the name and the badge do not both fit.
            var nameLine = new Grid { ColumnSpacing = 6, HorizontalAlignment = HorizontalAlignment.Left };
            nameLine.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); nameLine.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            nameLine.Children.Add(nameBlock);
            var (badge, badgeText) = SlotBadge();
            view.Badge = badge; view.BadgeText = badgeText;
            Grid.SetColumn(badge, 1); nameLine.Children.Add(badge);
            text.Children.Add(nameLine);
            // The purple scene badge (P3) sits on its own line right under the name and slot badge: the 380 px rail clips a third badge in the
            // name line. It is collapsed (no height) until the refresh gives it text.
            var (tieBadge, tieText) = SceneTieBadge();
            view.TieBadge = tieBadge; view.TieBadgeText = tieText; tieBadge.HorizontalAlignment = HorizontalAlignment.Left;
            text.Children.Add(tieBadge);
        }
        else text.Children.Add(nameBlock);
        var line = IsRail && CurrentText(row) is { Length: > 0 } current ? current : Caption(row);
        text.Children.Add(new TextBlock { Text = line + (row.PlayOutAfterMs > 0 ? $" · out after {row.PlayOutAfterMs / 1000} s" : ""), FontSize = IsRail ? GraphicsRailLook.SecondarySize : 10, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
        card.Tag = row.Id;
        Grid.SetColumn(text, textColumn); head.Children.Add(text);
        if (!multi) {
            var instance = new InstanceView { InstanceId = GraphicsPlayoutService.InstanceIdFor(row.Id, ""), Target = [row.Id], NoCue = row.Kind == GraphicsPlaylistRow.Caption, TileRow = row.Kind == GraphicsPlaylistRow.TileNames };
            view.Instances.Add(instance);
            if (!IsManage)
            {
                instance.Dot = new Ellipse { Width = IsRail ? 8 : 9, Height = IsRail ? 8 : 9, Fill = StudioBrushes.Dim, VerticalAlignment = VerticalAlignment.Center };
                if (tile is not null) GraphicsRailLook.AddDot(tile, instance.Dot);
                else { Grid.SetColumn(instance.Dot, 2 + shift); head.Children.Add(instance.Dot); }
            }
            FrameworkElement actions = IsManage ? ManageButtons(row, view) : ActionButtons(view, instance); Grid.SetColumn(actions, buttonColumn); head.Children.Add(actions);
            if (IsRail) instance.Entry = GraphicsPlayoutService.EntryFor(row);
        } else {
            var unit = row.HasVariants ? "name" : "guest";
            var count = new TextBlock { Text = guests.Count == 0 ? (row.HasVariants ? "empty list" : "no sources") : guests.Count == 1 ? "1 " + unit : guests.Count + " " + unit + "s", FontSize = IsRail ? GraphicsRailLook.SecondarySize : 10, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
            Grid.SetColumn(count, IsRail ? buttonColumn : 2 + shift); head.Children.Add(count);
            if (IsManage) { var manage = ManageButtons(row, view); Grid.SetColumn(manage, buttonColumn); head.Children.Add(manage); }
        }
        if (IsManage)
        {
            var slotColumn = SlotColumn(view, row); Grid.SetColumn(slotColumn, 3 + shift); head.Children.Add(slotColumn);
            var scenesColumn = ScenesColumn(view, row); Grid.SetColumn(scenesColumn, 4 + shift); head.Children.Add(scenesColumn);
        }
        body.Children.Add(head);
        // A row's hint (rail): what its Show would replace or hide. A Guest or names row puts one under each guest line instead.
        if (IsRail && !multi && view.Instances.Count == 1)
        {
            view.Instances[0].Hint = HintLine(new Thickness(GraphicsRailLook.TextInset, 0, 0, 0));
            body.Children.Add(view.Instances[0].Hint!);
        }
        // P4 Task 9: a Tile names row lists its people (name, origin, flags, tile state, Fix name…, Hide tile name) in an expander.
        if (row.Kind == GraphicsPlaylistRow.TileNames) body.Children.Add(TilePeopleExpander(view, row));
        // The refusal line is always present and written in place (collapsed while there is none).
        view.Refusal = new TextBlock { Tag = "refusal", FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(IsRail ? GraphicsRailLook.TextInset : 46, 0, 0, 0), Visibility = Visibility.Collapsed };
        body.Children.Add(view.Refusal);
        // P1 Task 12: the Q&A question row carries its approval queue in the rail. It never shows a question by itself.
        if (IsRail && row.Feed == GraphicsPlaylistRow.QuestionFeed && _attached is not null) body.Children.Add(QuestionQueue(row));
        if (row.Clock is { Mode: "countdown" } && !IsManage) {
            // Countdown transport in every form (the old compact panel dropped it). The rail puts the readout
            // above the buttons so the row fits its width.
            // The readout text and the chips' enabled state are written in place by UpdateRowView.
            var transport = new StackPanel { Orientation = IsRail ? Orientation.Vertical : Orientation.Horizontal, Spacing = 6, Margin = new Thickness(IsRail ? GraphicsRailLook.GroupInset : 46, 0, 0, 0) };
            view.ClockReadout = new TextBlock { FontSize = IsRail ? 12 : 11, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
            transport.Children.Add(view.ClockReadout);
            var buttons = IsRail ? new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 } : transport;
            foreach (var (label, action) in GraphicsRailDataBehavior.CountdownActions) {
                var chip = IsRail ? GraphicsRailLook.Button(label) : StudioBrushes.ChipButton(label); chip.IsEnabled = false;
                chip.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PlaylistClock, row.Id, action);
                buttons.Children.Add(chip); view.ClockChips.Add(chip); view.Focusables["clock:" + action] = chip;
            }
            if (IsRail) transport.Children.Add(buttons);
            body.Children.Add(transport);
        }
        if (multi) {
            if (guests.Count == 0 && row.Kind == GraphicsPlaylistRow.Guest) body.Children.Add(new TextBlock { Text = "No sources in the show yet. Assign a source on the Sources page and it appears here.", FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(IsRail ? GraphicsRailLook.TextInset : 46, 0, 0, 0) });
            foreach (var guest in guests) body.Children.Add(GuestEntry(view, row, guest, guest.SourceId == subject));
        }
        card.Tapped += (_, _) => Select(row.Id);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(card, row.Name);
        // Spec 6.6 "Graphic row (rail, Manage)": the same row menu, items and guards in the rail and in Graphics -> Manage (final review I4).
        // Attach makes the card a tab stop, so it is also the safe focus target of an Edit... jump (RevealAsync).
        ContextMenuRenderer.Attach(card, () => RowMenuItems(row.Id), item => RunRowMenuAsync(row.Id, item, card));
        return view;
    }

    /// <summary>The right-click / Menu-key items for a row, from the live strip (a stale card never offers what is no longer true).</summary>
    private IReadOnlyList<GraphicsMenuItem> RowMenuItems(string rowId)
    {
        if (_attached is not { } studio || studio.GraphicsPlayout.Row(rowId) is not { } row) return [];
        var strip = studio.GraphicsStrip;
        // Fix round 2 (N2): "cued" is an operator cue (one Remove cue can remove); a row the core cues only by its scene tie gets a disabled
        // Remove cue that says why, never an enabled item that does nothing.
        var cued = GraphicsRailCues.CuedIds(strip, rowId).Count > 0;
        var tied = !cued && strip.OnPreview.Any(i => i.RowId == rowId && i.WithScene);
        return GraphicsRowMenuBuilder.BuildItems(row, studio.GraphicsPlayout.ToggleUp(rowId).Count > 0, cued, studio.GraphicsPlayout.RowDirtyOnAir(rowId),
            studio.GraphicsDesignForRow(row)?.DesignId, studio.GraphicsPlayout.DefaultSlot(row), studio.GraphicsTieScenes, tiedPreview: tied, canRehearse: studio.CanRehearseRow(row));
    }

    /// <summary>Runs a row menu item through the shared <see cref="ContextMenuDispatcher"/>. Edit text, the builder fallback of Edit
    /// design, Duplicate and Remove are this rail's local handlers; Show / Hide / Cue / Update on air / Hotkey go to their control
    /// actions through the operator path (hiding several graphics of one row asks first, same as the hotkey).</summary>
    private async Task RunRowMenuAsync(string rowId, GraphicsMenuItem item, FrameworkElement owner)
    {
        if (_attached is not { } studio || studio.GraphicsPlayout.Row(rowId) is not { } row) return;
        var local = new Dictionary<string, Func<IReadOnlyList<object?>, Task>>(StringComparer.Ordinal)
        {
            [GraphicsRowMenuBuilder.EditText] = _ => { Select(row.Id); return Task.CompletedTask; },
            [GraphicsRowMenuBuilder.EditDesign] = _ => { studio.OpenGraphicInDesign(row.Id); return Task.CompletedTask; },
            [GraphicsRowMenuBuilder.Rehearse] = async _ => {
                await FlushRowTextAsync();
                Select(row.Id);
                if (await studio.OpenRowRehearsalAsync(row.Id) is { } refusal) _status.Text = refusal;
            },
            [GraphicsRowMenuBuilder.Duplicate] = _ => DuplicateRowAsync(row),
            [GraphicsRowMenuBuilder.Export] = _ => ExportWithPickerAsync(row.Id),
            [GraphicsRowMenuBuilder.Remove] = _ => RemoveRowAsync(row),
            [GraphicsRowMenuBuilder.RemoveCue] = async _ =>
            {
                var failure = await GraphicsRailCues.RemoveAsync((id, args) => GraphicsPlayoutActions.InvokeFromOperatorAsync(studio, XamlRoot, id, args), GraphicsRailCues.CuedIds(studio.GraphicsStrip, row.Id));
                if (failure.Length > 0) _status.Text = failure;
                Refresh();
            },
        };
        await ContextMenuDispatcher.InvokeAsync(studio, XamlRoot, item, local, BeforeRowActionAsync, text => _status.Text = text, owner);
        if (ContextMenuDispatcher.RouteOf(item.ActionId) == ContextMenuRoute.Playout) Refresh();

        async Task<bool> BeforeRowActionAsync(GraphicsMenuItem chosen)
        {
            if (ContextMenuDispatcher.RouteOf(chosen.ActionId) != ContextMenuRoute.Playout) return true;
            if (chosen.ActionId == GraphicsPlayoutActions.RowToggle)
            {
                // The label was drawn when the menu opened; the row may have changed since. Never invert it.
                var onAir = studio.GraphicsPlayout.ToggleUp(row.Id).Select(i => i.SourceId).ToArray(); // Held counts as up: toggle on held = Hide (P2); armed Tile names too (P4).
                if (GraphicsRowToggle.Contradicts(GraphicsRowToggle.Plan(row, onAir, "", null), chosen.Argument))
                { _status.Text = chosen.Argument == GraphicsRowToggle.DirectionShow ? $"{row.Name} is already on Program." : $"{row.Name} is not on Program."; return false; }
            }
            await _rowText.BeforeAirAsync(); // Flush edits before Show, Cue, Update or a hotkey save reads the row.
            return true;
        }
    }

    /// <summary>Duplicate: a copy right after the row, named "... copy", with no hotkey (a hotkey belongs to one row) and no feed.</summary>
    private async Task DuplicateRowAsync(GraphicsPlaylistRow row)
    {
        if (_attached is not { } studio) return;
        // A Web page, Caption or Tile names row is the only thing that can drive its graphic (P1 final review I1); the rule and the copy
        // are GraphicsPlaylistRules.Duplicate, which the edit round-trip tests drive for every kind.
        var (rows, _, refusal) = GraphicsPlaylistRules.Duplicate(studio.GraphicsPlayout.Playlist, row.Id);
        if (refusal is not null || rows is null) { _status.Text = refusal ?? ""; return; }
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows)) _status.Text = studio.GraphicsLibrary.Status;
        Refresh();
    }

    private FrameworkElement GuestEntry(RowView view, GraphicsPlaylistRow row, GraphicsPlaylistEntry entry, bool isSubject)
    {
        var key = row.Id + "|" + entry.SourceId;
        var line = new Grid { ColumnSpacing = 10, Margin = new Thickness(IsRail ? GraphicsRailLook.GroupInset : 46, 0, 0, 0), Padding = new Thickness(8, 5, 8, 5), CornerRadius = new CornerRadius(6), Background = Transparent };
        var instance = new InstanceView { InstanceId = GraphicsPlayoutService.InstanceIdFor(entry), Target = [row.Id, entry.SourceId], Line = line, LineKey = key };
        view.Instances.Add(instance);
        foreach (var width in new[] { GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto }) line.ColumnDefinitions.Add(new() { Width = width });
        instance.Dot = new Ellipse { Width = IsRail ? 8 : 9, Height = IsRail ? 8 : 9, Fill = StudioBrushes.Dim, VerticalAlignment = VerticalAlignment.Center };
        line.Children.Add(instance.Dot);
        var text = new StackPanel { Spacing = 0, VerticalAlignment = VerticalAlignment.Center };
        var name = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        name.Children.Add(new TextBlock { Text = entry.Label.Length > 0 ? entry.Label : entry.SourceId, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis });
        if (isSubject) name.Children.Add(StudioBrushes.Badge("on program"));
        text.Children.Add(name);
        if (entry.Title.Length > 0) text.Children.Add(new TextBlock { Text = entry.Title, FontSize = IsRail ? GraphicsRailLook.SecondarySize : 10, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
        if (IsRail) { instance.Entry = entry; instance.Hint = HintLine(new Thickness(0)); text.Children.Add(instance.Hint); }
        Grid.SetColumn(text, 1); line.Children.Add(text);
        if (!IsManage) { var actions = ActionButtons(view, instance); Grid.SetColumn(actions, 2); line.Children.Add(actions); }
        line.Tapped += (_, e) => { Select(key); e.Handled = true; };
        ToolTipService.SetToolTip(line, entry.SourceId);
        return line;
    }

    /// <summary>Manage's row buttons: move up, move down, remove. No Show / Hide / Cue here; the Studio rail runs the show.</summary>
    private StackPanel ManageButtons(GraphicsPlaylistRow row, RowView view)
    {
        var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, VerticalAlignment = VerticalAlignment.Center };
        var rows = _attached?.GraphicsPlayout.Playlist ?? [];
        var index = rows.ToList().FindIndex(r => r.Id == row.Id);
        Button Make(string glyph, string name, bool enabled, string tip, Func<Task> click)
        {
            var button = StudioBrushes.ChipButton(glyph); button.IsEnabled = enabled;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, name + " " + row.Name); ToolTipService.SetToolTip(button, tip);
            button.Click += async (_, _) => await click(); panel.Children.Add(button); return button;
        }
        Make("▲", GraphicsOperateWords.MoveUp, index > 0, GraphicsOperateWords.MoveUp, () => MoveRowAsync(row.Id, -1));
        Make("▼", GraphicsOperateWords.MoveDown, index >= 0 && index < rows.Count - 1, GraphicsOperateWords.MoveDown, () => MoveRowAsync(row.Id, +1));
        var onAir = RowIsAir(row.Id);
        view.ManageRemove = Make("✕", GraphicsOperateWords.RemoveGraphic, !onAir, onAir ? "On air: hide it first" : GraphicsOperateWords.RemoveGraphic, () => RemoveRowAsync(row));
        foreach (var child in panel.Children.OfType<Button>()) view.Focusables["manage:" + Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(child)] = child;
        return panel;
    }
    private async Task MoveRowAsync(string rowId, int delta)
    {
        if (_attached is not { } studio) return;
        var rows = studio.GraphicsPlayout.Playlist.ToList();
        var index = rows.FindIndex(r => r.Id == rowId); var target = index + delta;
        if (index < 0 || target < 0 || target >= rows.Count) return;
        (rows[index], rows[target]) = (rows[target], rows[index]);
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows)) _status.Text = studio.GraphicsLibrary.Status;
        Refresh();
    }
    private async Task RemoveRowAsync(GraphicsPlaylistRow row)
    {
        if (_attached is not { } studio) return;
        if (RowIsAir(row.Id)) { _status.Text = $"On air: hide it first. {row.Name} is on Program or cued."; return; }
        if (XamlRoot is not { } root) return;
        var layouts = studio.GraphicsPlayout.Layouts.Where(l => l.RowIds.Contains(row.Id, StringComparer.Ordinal)).Select(l => l.Name).ToArray();
        var fromLayouts = layouts.Length == 0 ? "" : $" It also leaves shot layout{(layouts.Length == 1 ? "" : "s")} {string.Join(", ", layouts)}.";
        var answer = await GraphicsConfirm.AskAsync(root, $"Remove {row.Name}?",
            $"This deletes the \"{row.Name}\" row with its text, names list, source mappings and hotkey.{fromLayouts} It cannot be undone.", GraphicsOperateWords.RemoveGraphic.Replace(" graphic", ""));
        if (answer == GraphicsConfirmAnswer.Blocked) { _status.Text = GraphicsConfirm.BlockedReason("remove " + row.Name); return; }
        if (answer != GraphicsConfirmAnswer.Confirmed) return;
        if (RowIsAir(row.Id)) { _status.Text = $"On air: hide it first. {row.Name} is on Program or cued."; return; } // went to air while the dialog was open
        if (_selectedKey == row.Id || _selectedKey.StartsWith(row.Id + "|", StringComparison.Ordinal)) _selectedKey = "";
        // One write takes the row out of the playlist and every shot layout, and logs it.
        await studio.GraphicsLibrary.RemovePlaylistRowAsync(row.Id);
        _status.Text = studio.GraphicsLibrary.Status;
        Refresh();
    }

    // Selection is written into the existing cards (UpdateRowView): no card is rebuilt under focus.
    private void Select(string key) { if (_selectedKey == key) return; _selectedKey = key; Refresh(); }
    /// <summary>Select a row (or <c>row|source</c> entry) as a tap on its card would; used by the layout probe.</summary>
    internal void SelectRow(string key) => Select(key);
    /// <summary>The selected shot layout id ("" when none); used by the layout probe.</summary>
    internal string SelectedLayoutId => _selectedLayoutId;

    /// <summary>The row's current text (its title, subtitle or label field), "" when it has none.</summary>
    private static string CurrentText(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.Caption ? GraphicsPlayoutService.CaptionOf(row).Text
        : row.Kind != GraphicsPlaylistRow.Guest && TitleFieldKey(row) is { } key ? FieldText(row, key) : "";

    // ---- empty state ---------------------------------------------------------------------
    private FrameworkElement EmptyState(bool libraryBusy)
    {
        var host = new Grid { MinHeight = IsRail ? 200 : 260 };
        host.Children.Add(new Rectangle { Stroke = StudioBrushes.Border, StrokeThickness = 1.5, StrokeDashArray = [4, 3], RadiusX = 10, RadiusY = 10, Fill = StudioBrushes.Panel });
        var body = new StackPanel { Spacing = 12, Padding = new Thickness(IsRail ? 16 : 28), MaxWidth = 720, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        body.Children.Add(new TextBlock { Text = "Your graphics will live here", FontSize = IsRail ? 15 : 18, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, HorizontalAlignment = HorizontalAlignment.Center, TextAlignment = TextAlignment.Center });
        body.Children.Add(new TextBlock { Text = "Lower thirds, a title, your logo, a LIVE bug and a sponsor card, each on its own F-key. Nothing goes on air until you say so.", FontSize = 12, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center });
        var add = StudioBrushes.AccentButton(AddStarterGraphics); add.HorizontalAlignment = HorizontalAlignment.Center; add.IsEnabled = !libraryBusy;
        add.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PlaylistDefault, GraphicsShowStarters.All[0].Id); body.Children.Add(add);
        var verbs = new Grid { ColumnSpacing = 12, Margin = new Thickness(0, 6, 0, 0) };
        var steps = new[] { ("1", "Add", "Pick a graphic; it joins the playlist with a hotkey."), ("2", "Show / Cue", "Show puts it on air now; Cue stages it to ride the next Take."), ("3", "Hide", "Hide takes it off, or let it hide itself after 8 or 15 seconds.") };
        if (IsRail) { verbs.RowSpacing = 8; for (var i = 0; i < steps.Length; i++) verbs.RowDefinitions.Add(new() { Height = GridLength.Auto }); }
        else for (var i = 0; i < steps.Length; i++) verbs.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        for (var i = 0; i < steps.Length; i++) {
            var step = new Grid { ColumnSpacing = 8 };
            step.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            step.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            step.Children.Add(new Border { Width = 22, Height = 22, VerticalAlignment = VerticalAlignment.Top, CornerRadius = new CornerRadius(11), Background = StudioBrushes.SurfaceRaised, BorderBrush = StudioBrushes.Accent, BorderThickness = new Thickness(1),
                Child = new TextBlock { Text = steps[i].Item1, FontSize = 11, FontFamily = new FontFamily("Consolas"), Foreground = StudioBrushes.Accent, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center } });
            var copy = new StackPanel { Spacing = 1 };
            copy.Children.Add(new TextBlock { Text = steps[i].Item2, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text });
            copy.Children.Add(new TextBlock { Text = steps[i].Item3, FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
            Grid.SetColumn(copy, 1);
            step.Children.Add(copy);
            if (IsRail) Grid.SetRow(step, i); else Grid.SetColumn(step, i);
            verbs.Children.Add(step);
        }
        body.Children.Add(verbs);
        var links = new StackPanel { Orientation = IsRail ? Orientation.Vertical : Orientation.Horizontal, Spacing = IsRail ? 0 : 14, HorizontalAlignment = HorizontalAlignment.Center };
        foreach (var (label, anchor) in new[] { ("Add a graphic", "add-a-graphic"), ("Show vs Cue", "play-in-vs-to-preview"), ("Hotkeys F1–F12", "hotkeys"), ("Guest names from Sources", "guest-names-from-sources") })
            links.Children.Add(new HyperlinkButton { Content = label, NavigateUri = new Uri(DocsBase + "#" + anchor), FontSize = 11, Padding = new Thickness(4, 2, 4, 2), Foreground = StudioBrushes.Accent });
        body.Children.Add(links);
        host.Children.Add(body);
        return host;
    }

    // ---- inspector -----------------------------------------------------------------------
    private void RefreshInspector(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<GraphicsPlaylistEntry> entries)
    {
        var rowId = _selectedKey.Split('|')[0]; var sourceId = _selectedKey.Contains('|') ? _selectedKey[(rowId.Length + 1)..] : "";
        var row = rows.FirstOrDefault(r => r.Id == rowId);
        var entry = row is null ? null : sourceId.Length == 0 ? null : entries.FirstOrDefault(e => e.RowId == rowId && e.SourceId == sourceId);
        var schema = row is null ? [] : OperatorSchema(row);
        var published = row is not null && UsePublishedForm(row, schema);
        var typeable = row is null || published ? [] : TypeableFields(row);
        var columns = _library?.Document.SourceColumns ?? [];
        var mappedFields = row is not null && _attached is { } studio
            ? GraphicsRowFields.TemplateFieldsOf(row, studio.GraphicsWorkspace.State, studio.GraphicsLibrary.Document.Templates).Where(GraphicsMappedValues.Eligible).ToArray()
            : [];
        var signature = row is null ? "no-row" : $"{row.Id}:{row.Kind}:{row.TemplateId}:{row.TemplateVersion}:{row.Name}:{row.Hotkey}:{row.PlayOutAfterMs}:{row.FollowSources}:{row.HasVariants}:{row.BrowserSourceId}:{TitleFieldKey(row)}:{(!published && TitleFieldKey(row) is { } k ? FieldText(row, k) : "")}:{entry?.SourceId}:{entry?.Label}:{entry?.Title}:" +
            string.Join('\u001f', typeable.Select(f => $"{f.Id}={f.Label}={f.MaxLength}"));
        if (published && row is not null)
            signature += "|published:" + string.Join('|', schema.Select(f => $"{f.Id}:{GraphicsOperatorFields.Visible(f)}:{GraphicsOperatorFields.Label(f, row.Feed == GraphicsPlaylistRow.QuestionFeed)}:{FieldSource(row, f.Id)}"));
        if (row is not null && mappedFields.Length > 0)
            signature += string.Join('|', columns.Select(c => $"{c.Id}:{c.Label}")) +
                string.Join('|', mappedFields.Select(f => $"{f.Id}:{row.SourceMappings.GetValueOrDefault(f.Id)}"));
        if (row?.DataBinding is { } data)
            signature += $"|data:{data.SourceId}:{data.Revision}:{_library?.Document.DataSources.FirstOrDefault(source => source.Id == data.SourceId)?.Revision}";
        if (row?.DataBinding is { Remote: true } remote)
        {
            var feed = _library?.Document.Feeds.FirstOrDefault(item => item.Id == remote.SourceId);
            var live = _attached?.GraphicsPlayout.DataOnProgram(row.Id);
            signature += $"|feed:{feed?.Generation}:{remote.LiveFollow}:{live?.ProgramRevision}:{live?.Revision}:{live?.Preparation}";
        }
        if (row?.DataBinding is { Crawl: not null } crawlBinding)
        {
            var live = _attached?.GraphicsPlayout.CrawlOnProgram(row.Id);
            signature += $"|crawl:{crawlBinding.LiveFollow}:{live?.CrawlPlayback}:{live?.ProgramRevision}:{live?.CrawlPendingRevision}:{live?.Preparation}:{live?.Warning}";
        }
        // Variable values are not in the signature: a commit (Enter / LostFocus) must not rebuild the inspector under the
        // box being typed in. Boxes without focus show the row's current value instead.
        if (signature == _inspectorSignature) {
            if (row is not null) _publishedForm?.SetValues(OperatorValues(row, entry));
            if (row is not null) foreach (var (boxRow, key, box) in _fieldBoxes)
                if (boxRow == row.Id && box.FocusState == FocusState.Unfocused && box.Text != FieldText(row, key)) { _loading = true; try { box.Text = FieldText(row, key); } finally { _loading = false; } }
            return;
        }
        _ = _rowText.Flush(); // text typed in a box about to be removed still lands on its row
        _publishedForm = null;
        _inspectorSignature = signature; _inspector.Children.Clear(); _fieldBoxes.Clear(); _dirtyTargets.Clear(); _editsNote = null; _loading = true;
        try {
            var editHeader = new Grid { ColumnSpacing = 8 };
            editHeader.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); editHeader.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            editHeader.Children.Add(GraphicsOnAirStripControl.SectionHeader(GraphicsOperateWords.EditHeader, StudioBrushes.Muted));
            _editsNote = new TextBlock { Text = GraphicsOperateWords.EditsNotOnAir, Tag = "edits-not-on-air", FontSize = 11, Foreground = StudioBrushes.Pending, VerticalAlignment = VerticalAlignment.Center,
                HorizontalAlignment = HorizontalAlignment.Right, Visibility = Visibility.Collapsed };
            ToolTipService.SetToolTip(_editsNote, "Program still shows the old text. Press Update on the ON AIR chip to put the edits on air.");
            Grid.SetColumn(_editsNote, 1); editHeader.Children.Add(_editsNote);
            _inspector.Children.Add(editHeader);
            if (IsRail && row is not null) {
                // The rail's EDIT closes again with Done (the tile's ✎ edits text in place; this is the full quick-field form).
                var done = GraphicsRailLook.Button("Done"); done.Tag = "rail-edit-done";
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(done, "Close EDIT");
                done.Click += async (_, _) => { await _rowText.BeforeAirAsync(); Select(""); };
                editHeader.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
                Grid.SetColumn(done, 2); editHeader.Children.Add(done);
            }
            if (row is null) { _inspector.Children.Add(new TextBlock { Text = "Select a row or a guest to edit its text, timing and hotkey.", FontSize = 12, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap }); return; }
            var id = row.Id;
            _inspector.Children.Add(new TextBlock { Text = entry is null ? row.Name : entry.Label, FontSize = IsRail ? 14 : 16, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap });
            _inspector.Children.Add(new TextBlock { Text = entry is null ? Caption(row) : "Guest · " + entry.SourceId, FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });

            // The rail's EDIT is quick fields only (spec 6.1): the row's text variables, Hides after and Hotkey.
            // Naming, mappings, the names list, design and the rest are the full inspector, in Manage.
            var full = !IsRail;
            if (full) {
                var name = new TextBox { Header = "Name", Text = row.Name, MaxLength = 128 };
                ToolTipService.SetToolTip(name, "The playlist row name shown on chips and in the list.");
                void CommitName() { if (!_loading && name.Text.Trim() is { Length: > 0 } value && value != row.Name) _ = SaveRowAsync(id, r => r with { Name = value }); }
                name.LostFocus += (_, _) => CommitName(); name.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) CommitName(); };
                _inspector.Children.Add(name);
            }

            if (published) {
                _publishedForm = MakePublishedForm(row, entry, schema);
                _inspector.Children.Add(_publishedForm);
                foreach (var (key, box) in _publishedForm.TextInputs) _dirtyTargets.Add((id, key, box));
            } else if (row.Kind == GraphicsPlaylistRow.Guest && row.FollowSources) {
                var sourced = new TextBox { Header = "Title line", Text = entry?.Title ?? "", IsReadOnly = true, PlaceholderText = "From the Sources page" };
                _dirtyTargets.Add((id, "title", sourced)); _inspector.Children.Add(sourced);
            } else if (TitleFieldKey(row) is { } key) {
                var title = new TextBox { Header = "Title line", Text = FieldText(row, key), MaxLength = 512 };
                void CommitTitle() { if (!_loading && title.Text != FieldText(row, key)) _ = SaveRowAsync(id, r => WithField(r, key, title.Text)); }
                title.LostFocus += (_, _) => CommitTitle(); title.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) CommitTitle(); };
                ToolTipService.SetToolTip(title, EditsTip);
                _dirtyTargets.Add((id, key, title)); _inspector.Children.Add(title);
            }
            if (row.IsNonInstance) AddNonInstanceFields(row, id);
            // Extra variables of the row's template (a design's location, say): typed here, kept on the row,
            // sent on Show. A Guest row following Sources still gets them: playout overlays only name/title.
            foreach (var field in typeable) {
                var key = field.Id;
                var box = new TextBox { Header = field.Label, Text = FieldText(row, key), MaxLength = field.MaxLength is int cap and > 0 ? Math.Min(cap, 4096) : CoreStringLimit, PlaceholderText = "Typed for this row" };
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, "Row variable " + key);
                ToolTipService.SetToolTip(box, $"The {key} variable of this graphic. {EditsTip}");
                // Commits only on Enter or LostFocus; while typing, the text is pending so Show / Cue / Take can commit it first.
                Task Save() => _attached?.GraphicsPlayout.Row(id) is { } current && box.Text != FieldText(current, key) ? SaveRowAsync(id, r => WithField(r, key, box.Text)) : Task.CompletedTask;
                void CommitField() { if (!_loading) _ = _rowText.Commit(Save); }
                box.TextChanged += (_, _) => { if (!_loading && box.FocusState != FocusState.Unfocused) _rowText.Track(id + "|" + key, Save); };
                box.LostFocus += (_, _) => CommitField(); box.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) CommitField(); };
                _fieldBoxes.Add((id, key, box)); _dirtyTargets.Add((id, key, box));
                _inspector.Children.Add(box);
            }

            if (row.Kind == GraphicsPlaylistRow.Guest && row.FollowSources) {
                var edit = StudioBrushes.GhostButton("Edit names in Sources →"); edit.HorizontalAlignment = HorizontalAlignment.Stretch;
                edit.Click += (_, _) => { if (_attached is { } s) s.ActiveTab = StudioTab.Inputs; }; _inspector.Children.Add(edit);
            }
            if (full && row.Kind == GraphicsPlaylistRow.Guest) {
                var follow = new ToggleSwitch { Header = "From Sources", IsOn = row.FollowSources, OnContent = "Names and titles follow the Sources page", OffContent = "Uses this row's own text" };
                follow.Toggled += (_, _) => { if (!_loading && follow.IsOn != row.FollowSources) _ = SaveRowAsync(id, r => r with { FollowSources = follow.IsOn }); };
                _inspector.Children.Add(follow);
            }

            if (full && columns.Count > 0 && row.FollowSources && !row.HasVariants)
                foreach (var field in mappedFields)
                {
                    var ids = new[] { "" }.Concat(columns.Select(column => column.Id)).ToArray();
                    var picker = new ComboBox
                    {
                        Header = $"{GraphicsTemplateEditor.HumanizeId(field.Id)} source",
                        HorizontalAlignment = HorizontalAlignment.Stretch,
                        ItemsSource = new[] { "Use row value" }.Concat(columns.Select(column => column.Label)).ToArray(),
                        SelectedIndex = Math.Max(0, Array.IndexOf(ids, row.SourceMappings.GetValueOrDefault(field.Id, "")))
                    };
                    picker.SelectionChanged += async (_, _) =>
                    {
                        if (_loading || picker.SelectedIndex < 0) return;
                        var column = ids[picker.SelectedIndex];
                        try
                        {
                            await SaveRowAsync(id, current =>
                            {
                                var mappings = current.SourceMappings.ToDictionary(StringComparer.Ordinal);
                                if (column.Length == 0) mappings.Remove(field.Id);
                                else mappings[field.Id] = column;
                                return current with { SourceMappings = mappings };
                            });
                        }
                        catch (Exception ex) when (ex is not OutOfMemoryException) { _status.Text = ex.Message; }
                    };
                    _inspector.Children.Add(picker);
                }

            if (full && (row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants))
                _inspector.Children.Add(NamesListEditor(row, mappedFields.Select(field => field.Id).ToArray()));

            if (row.DataBinding is { } dataBinding && _library is { } library)
                _inspector.Children.Add(GraphicsRailData.DataActions(DataHost, row, dataBinding, library));

            if (row.Kind == GraphicsPlaylistRow.TileNames) AddTileNamesFields(row, id);
            if (!row.IsNonInstance && row.Kind != GraphicsPlaylistRow.TileNames) {
            var playOut = new ComboBox { Header = "Hides after", ItemsSource = PlayOutChoices.Select(c => c.Label).ToArray(), SelectedIndex = Math.Max(0, Array.FindIndex(PlayOutChoices, c => c.Ms == row.PlayOutAfterMs)), HorizontalAlignment = HorizontalAlignment.Stretch };
            playOut.SelectionChanged += (_, _) => { if (!_loading && playOut.SelectedIndex >= 0 && PlayOutChoices[playOut.SelectedIndex].Ms != row.PlayOutAfterMs) _ = SaveRowAsync(id, r => r with { PlayOutAfterMs = PlayOutChoices[playOut.SelectedIndex].Ms }); };
            _inspector.Children.Add(playOut);
            }

            var hotkey = new ComboBox { Header = "Hotkey", ItemsSource = HotkeyChoices, SelectedIndex = Math.Max(0, Array.IndexOf(HotkeyChoices, row.Hotkey)), HorizontalAlignment = HorizontalAlignment.Stretch };
            hotkey.SelectionChanged += async (_, _) => { if (_loading || hotkey.SelectedIndex < 0) return; var next = hotkey.SelectedIndex == 0 ? "" : HotkeyChoices[hotkey.SelectedIndex]; if (next != row.Hotkey) await Invoke(GraphicsPlayoutActions.HotkeySet, id, next); };
            _inspector.Children.Add(hotkey);
            if (!row.IsNonInstance) {
                var design = StudioBrushes.GhostButton("Open in Design"); design.HorizontalAlignment = HorizontalAlignment.Stretch;
                ToolTipService.SetToolTip(design, $"Edit the look used by {row.Name}.");
                design.Click += async (_, _) => await OpenSelectedRowInDesignAsync();
                _inspector.Children.Add(design);
            }
            if (IsRail) {
                var more = StudioBrushes.GhostButton("More in Manage →"); more.HorizontalAlignment = HorizontalAlignment.Stretch;
                ToolTipService.SetToolTip(more, "The full row inspector: name, names list, source columns and design.");
                more.Click += async (_, _) => {
                    await FlushRowTextAsync();
                    if (_attached is not { } studio) return;
                    var result = await studio.EditNavigation.OpenAsync(new(CoreVideoPro.Control.EditTargetKind.GraphicRow, id), more);
                    if (!result.Ok) _status.Text = result.Error;
                };
                _inspector.Children.Add(more);
                return;
            }
            _inspector.Children.Add(new TextBlock { Text = "Hotkeys work on the Studio and Graphics tabs when no text box has focus. Ctrl+Shift+F12 clears all (it asks first when something is on Program).", FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });

            if (row.IsNonInstance) return; // no design of its own to open (a Tile names row opens its template)
            if (row.TemplateId.Length == 0 && row.Image is null)
                _inspector.Children.Add(new TextBlock { Text = "This row has no graphic yet. Open it in Design and import a full-canvas image to give it one.", FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap });
        } finally { _loading = false; if (IsRail) GraphicsRailLook.StyleForm(_inspector); }
    }
}
