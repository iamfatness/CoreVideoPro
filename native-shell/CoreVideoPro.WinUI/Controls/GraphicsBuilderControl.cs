using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Design mode's default surface (#1076 slice 3, titler spec "basic designer"): make a
/// graphic in four steps without the looks library, private cues or the Designer. 1 pick what
/// you are making, 2 pick a look, 3 fill it in while the native preview updates, 4 save it to the
/// playlist with an F-key. Everything here edits the workspace session's PRIVATE draft; nothing
/// reaches Program or Preview until the operator shows the row from Operate.</summary>
public sealed partial class GraphicsBuilderControl : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsBuilderControl), new PropertyMetadata(null, (d, _) => ((GraphicsBuilderControl)d).Attach()));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    private static readonly string[] HotkeyChoices = ["None", .. Enumerable.Range(1, 12).Select(n => "F" + n)];
    private static readonly (string Label, int Ms)[] PlayOutChoices = [("Stays until Hide", 0), ("8 seconds", 8000), ("15 seconds", 15000)];

    private string? _pendingRowId;
    private readonly TextBlock _rowLoadingNote = Note("");
    private readonly StackPanel _rowLoading = new() { Spacing = 12, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, Visibility = Visibility.Collapsed };
    private readonly Grid _root = new() { ColumnSpacing = 16, RowSpacing = 12 };
    private readonly TextBlock _title = new() { Text = "Build a graphic", FontSize = 18, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center };
    private readonly StackPanel _header = new() { Orientation = Orientation.Horizontal, Spacing = 10 };
    private readonly StackPanel _yours = new() { Orientation = Orientation.Horizontal, Spacing = 6 };
    private readonly StackPanel _shelf = new() { Spacing = 14, MinWidth = 260 };
    private readonly StackPanel _kinds = new() { Spacing = 6 };
    private readonly StackPanel _looks = new() { Spacing = 8 };
    private readonly TextBlock _looksNote = Note("");
    private readonly Grid _center = new() { RowSpacing = 8 };
    private readonly GraphicsAuthoringCanvas _canvas = new() { WholeGraphic = true };
    private readonly TextBlock _previewLine = Note("Private preview. Nothing here is on air until you Show it from the Studio rail.");
    private readonly StackPanel _form = new() { Spacing = 10, MinWidth = 280 };
    private readonly StackPanel _fields = new() { Spacing = 8 };
    private readonly StackPanel _colors = new() { Spacing = 6 };
    private readonly ComboBox _typeface = new() { Header = "Typeface", ItemsSource = GraphicsBuilder.TypefaceChoices.ToArray(), IsEditable = false, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly Slider _nameSize = new() { Header = "Name size", Minimum = 16, Maximum = 120, StepFrequency = 2, Value = 42 };
    private readonly Slider _titleSize = new() { Header = "Second line size", Minimum = 12, Maximum = 80, StepFrequency = 2, Value = 28 };
    private readonly StackPanel _typeBlock = new() { Spacing = 6 };
    private readonly ComboBox _anchor = new() { Header = "Position", ItemsSource = GraphicsBuilder.AnchorChoices.Select(a => a.Label).ToArray(), HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly Slider _scale = new() { Header = "On-air scale", Minimum = 50, Maximum = 150, StepFrequency = 5, TickFrequency = 25, Value = 100 };
    private readonly Button _resetPlacement = StudioBrushes.ChipButton("Template default");
    private readonly ComboBox _clockMode = new() { Header = "Clock", ItemsSource = new[] { "Time of day", "Countdown" }, SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly NumberBox _clockMinutes = new() { Header = "Countdown (minutes)", Value = 5, Minimum = 0.25, Maximum = 1440, SmallChange = 0.5, SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Compact, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly ComboBox _clockFormat = new() { Header = "Show", ItemsSource = new[] { "Hours : minutes : seconds", "Hours : minutes", "Minutes : seconds" }, SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly ComboBox _clockFinish = new() { Header = "At zero", ItemsSource = new[] { "Hold at 0:00", "Hide the graphic" }, SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly StackPanel _clockBlock = new() { Spacing = 8 };
    private readonly ComboBox _motion = new() { Header = "Motion", ItemsSource = GraphicsBuilder.MotionPresets.Select(m => m.Label).ToArray(), SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly ComboBox _speed = new() { Header = "Speed", ItemsSource = GraphicsBuilder.MotionSpeeds.Select(m => m.Label).ToArray(), SelectedIndex = 1, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly TextBox _name = new() { Header = "Name in the playlist", MaxLength = 128, PlaceholderText = "Guest name" };
    private readonly ComboBox _hotkey = new() { Header = "Hotkey", ItemsSource = HotkeyChoices, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly ComboBox _playOut = new() { Header = "Hides after", ItemsSource = PlayOutChoices.Select(c => c.Label).ToArray(), SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly ToggleSwitch _follow = new() { Header = "Names from Sources", OnContent = "Follows whoever is on Program", OffContent = "Uses the text you type here" };
    private readonly TextBox _names = new() { Header = "Names list (optional)", AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, MinHeight = 72, MaxHeight = 180, PlaceholderText = "One per line: Name, Title\nAda Lovelace, Analyst\nAlan Turing, Mathematician" };
    private readonly Button _importCsv = StudioBrushes.GhostButton("Import CSV…");
    private readonly TextBlock _namesNote = Note("");
    /// <summary>On a Q&amp;A question or Headline row: why there is no names list and no Names from Sources (GraphicsBuilder.FeedNote).</summary>
    private readonly TextBlock _feedNote = Note("");
    private readonly StackPanel _namesBlock = new() { Spacing = 6 };
    private readonly Button _save = StudioBrushes.AccentButton("Save to show");
    private readonly Grid _placementRow = new() { ColumnSpacing = 8, Margin = new Thickness(0, 6, 0, 0) };
    private readonly StackPanel _placementNote = new() { Orientation = Orientation.Horizontal, Spacing = 8 };
    private readonly Button _discard = StudioBrushes.GhostButton("Start over");
    private readonly Button _operate = StudioBrushes.GhostButton("Open in Manage →");
    private readonly TextBlock _status = Note("");
    private readonly Button _sponsorPick = StudioBrushes.GhostButton("Choose image…");
    private readonly TextBlock _sponsorFile = Note("PNG or JPG, 1920×1080 works best.");

    private GraphicsWorkspaceSession? _session; private StudioViewModel? _attached; private GraphicsWorkspaceLibrary? _library;
    private ColorGradeEditorViewModel? _editor; private IDisposable? _previewOwner; private bool _suspended = true;
    private string _kindId = GraphicsBuilder.Kinds[0].Id, _editingRowId = "", _formSignature = "", _looksSignature = "", _thumbnailEpoch = "";
    /// <summary>Task 8.1 fix round 1 (M5): the look a Tile names row with none of its own opened on (it follows the show); saving that look
    /// keeps it following the show (<see cref="GraphicsTileNamesLook.EditorSave"/>).</summary>
    private (string TemplateId, int TemplateVersion)? _followedLook;
    private string _sponsorPath = ""; private bool _loading, _dirty, _saving, _narrow;
    private readonly DispatcherTimer _debounce = new() { Interval = TimeSpan.FromMilliseconds(350) };
    private Action? _pendingCommit;
    private readonly Button _editLayers = StudioBrushes.GhostButton("Shape & layers");

    public GraphicsBuilderControl()
    {
        _hiddenRefresh = new(this, () => _suspended, CatchUpAfterHidden);
        _root.RowDefinitions.Add(new() { Height = GridLength.Auto }); _root.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        _root.ColumnDefinitions.Add(new() { Width = new GridLength(300) }); _root.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); _root.ColumnDefinitions.Add(new() { Width = new GridLength(340) });

        var title = _title;
        AutomationProperties.SetName(_editLayers, "Edit look layers");
        ToolTipService.SetToolTip(_editLayers, "Change the graphic width, height, or individual layers in the private draft.");
        _editLayers.Click += (_, _) => {
            if (_attached is not { } studio || !_editLayers.IsEnabled) return;
            FlushFieldEdit();
            if (_session?.Draft?.Declarative == false && EditableQuestionLook() is { } questionLook &&
                Rows.FirstOrDefault(r => r.Id == _editingRowId) is { } questionRow)
                _session.BrowseRow(questionLook, questionRow);
            if (_session?.TemplateDocument is not null) studio.OpenBuilderDraftInDesigner(_editingRowId);
        };
        var advanced = StudioBrushes.GhostButton("Cues & automation"); advanced.Click += (_, _) => { if (_attached is { } s) s.GraphicsDesignAdvanced = true; };
        AutomationProperties.SetName(advanced, "Cues & automation");
        ToolTipService.SetToolTip(advanced, "Show templates, saved cues and styles, package import and export, automation and the existing overlay controls.");
        var headerButtons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
        headerButtons.Children.Add(advanced);
        var yoursLabel = new TextBlock { Text = "YOUR GRAPHICS", FontSize = 10, CharacterSpacing = 160, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(14, 0, 0, 0) };
        var yoursScroll = new ScrollViewer { Content = _yours, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalAlignment = VerticalAlignment.Center };
        var headerGrid = new Grid { ColumnSpacing = 10 };
        headerGrid.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); headerGrid.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); headerGrid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); headerGrid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        headerGrid.Children.Add(title); Grid.SetColumn(yoursLabel, 1); headerGrid.Children.Add(yoursLabel); Grid.SetColumn(yoursScroll, 2); headerGrid.Children.Add(yoursScroll); Grid.SetColumn(headerButtons, 3); headerGrid.Children.Add(headerButtons);
        var header = new StackPanel { Spacing = 8 }; header.Children.Add(headerGrid); header.Children.Add(BuildDesignsBar());
        Grid.SetColumnSpan(header, 3); _root.Children.Add(header);

        // 1 + 2: what and look
        _shelf.Children.Add(Step("1", "WHAT ARE YOU MAKING"));
        foreach (var kind in GraphicsBuilder.Kinds) _kinds.Children.Add(KindTile(kind));
        // The Tile names editor's own tile: shown (selected) only while the Tile names row is open; never a way to make a second one.
        _tileNamesTile = KindTile(GraphicsBuilder.TileNamesKind); _tileNamesTile.Visibility = Visibility.Collapsed; _kinds.Children.Add(_tileNamesTile);
        _shelf.Children.Add(_kinds);
        // Tile names (W3): Design tile names… opens the plates in the Designer; the looks below are "Start from a look".
        _shelf.Children.Add(BuildTileNamesDesignEntry());
        _lookStep = Step("2", "PICK A STYLE"); _shelf.Children.Add(_lookStep);
        _shelf.Children.Add(_startFromLookNote);
        // Graphics styles slice 11: the style strip (installed packs + Classic) above that style's live cards.
        _shelf.Children.Add(_styles);
        _shelf.Children.Add(_looks); _shelf.Children.Add(_looksNote);
        var shelfScroll = new ScrollViewer { Content = _shelf, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        Grid.SetRow(shelfScroll, 1); _root.Children.Add(shelfScroll);

        // 3: preview
        _center.RowDefinitions.Add(new() { Height = GridLength.Auto });
        _center.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        _center.RowDefinitions.Add(new() { Height = GridLength.Auto });
        _center.Children.Add(PreviewHeader());
        var frame = new Border { Background = StudioBrushes.Field, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8), Padding = new Thickness(6), Child = _canvas };
        Grid.SetRow(frame, 1); _center.Children.Add(frame);
        Grid.SetRow(_previewLine, 2); _center.Children.Add(_previewLine);
        Grid.SetRow(_center, 1); Grid.SetColumn(_center, 1); _root.Children.Add(_center);

        // 4 + 5: fill in and save
        _form.Children.Add(Step("4", "FILL IT IN"));
        _form.Children.Add(_fields); _form.Children.Add(_elements); _form.Children.Add(_colors);
        var clockRow = new Grid { ColumnSpacing = 8 }; clockRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); clockRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        clockRow.Children.Add(_clockMode); Grid.SetColumn(_clockMinutes, 1); clockRow.Children.Add(_clockMinutes);
        var clockRow2 = new Grid { ColumnSpacing = 8 }; clockRow2.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); clockRow2.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        clockRow2.Children.Add(_clockFormat); Grid.SetColumn(_clockFinish, 1); clockRow2.Children.Add(_clockFinish);
        _clockBlock.Children.Add(clockRow); _clockBlock.Children.Add(clockRow2); _clockBlock.Children.Add(Note("A countdown starts from the Studio graphics rail (Start / Pause / Reset on the row) once the graphic is cued or shown."));
        _form.Children.Add(_clockBlock);
        _typeBlock.Children.Add(new TextBlock { Text = "TEXT", FontSize = 10, CharacterSpacing = 160, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted, Margin = new Thickness(0, 6, 0, 0) });
        _typeBlock.Children.Add(_typeface);
        var sizes = new Grid { ColumnSpacing = 8 }; sizes.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); sizes.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        sizes.Children.Add(_nameSize); Grid.SetColumn(_titleSize, 1); sizes.Children.Add(_titleSize); _typeBlock.Children.Add(sizes);
        _form.Children.Add(_typeBlock);
        _placementRow.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) }); _placementRow.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
        _placementRow.Children.Add(_anchor); Grid.SetColumn(_scale, 1); _placementRow.Children.Add(_scale); _form.Children.Add(_placementRow);
        _placementNote.Children.Add(_resetPlacement); _placementNote.Children.Add(Note("Drag the preview to nudge.")); _form.Children.Add(_placementNote);
        // A style pack look: Position Left/Centre/Right, Safe area and Size instead of the nine anchors (spec 5).
        _form.Children.Add(BuildPackPlacement());
        _form.Children.Add(BuildTilePlacement());
        ToolTipService.SetToolTip(_anchor, "Which corner or edge the graphic hangs from. Drag the preview to fine-tune.");
        var motionRow = new Grid { ColumnSpacing = 8, Margin = new Thickness(0, 6, 0, 0) }; motionRow.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) }); motionRow.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
        motionRow.Children.Add(_motion); Grid.SetColumn(_speed, 1); motionRow.Children.Add(_speed); _form.Children.Add(motionRow);
        ToolTipService.SetToolTip(_motion, "How the graphic comes in and goes out on air. Shown on Program when you Show it; the preview here is still.");
        _form.Children.Add(Step("5", "SAVE TO PLAYLIST"));
        _form.Children.Add(_name); _form.Children.Add(_follow); _form.Children.Add(_feedNote);
        _namesBlock.Children.Add(_names); var namesRow = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 }; namesRow.Children.Add(_addSpeaker); namesRow.Children.Add(_importCsv); _namesBlock.Children.Add(namesRow); _namesBlock.Children.Add(_speakers); _namesBlock.Children.Add(_namesNote);
        ToolTipService.SetToolTip(_names, "A names list makes this one row play several people in turn: each line is one lower third; the hotkey steps to the next line. Leave empty for a single graphic.");
        _form.Children.Add(_namesBlock);
        var timing = new Grid { ColumnSpacing = 8 }; timing.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); timing.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        timing.Children.Add(_hotkey); Grid.SetColumn(_playOut, 1); timing.Children.Add(_playOut); _form.Children.Add(timing);
        // Save to show | Save & Cue side by side (spec 5), Start over under them so the row fits the 300 px inspector.
        var actions = new Grid { ColumnSpacing = 8, RowSpacing = 6 };
        actions.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); actions.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        actions.RowDefinitions.Add(new() { Height = GridLength.Auto }); actions.RowDefinitions.Add(new() { Height = GridLength.Auto });
        _save.HorizontalAlignment = _saveCue.HorizontalAlignment = HorizontalAlignment.Stretch;
        actions.Children.Add(_save); Grid.SetColumn(_saveCue, 1); actions.Children.Add(_saveCue);
        Grid.SetRow(_discard, 1); _discard.HorizontalAlignment = HorizontalAlignment.Left; actions.Children.Add(_discard);
        _form.Children.Add(_status); _operate.Visibility = Visibility.Collapsed; _form.Children.Add(_operate);
        var formScroll = new ScrollViewer { Content = _form, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        var inspector = new Grid { RowSpacing = 8 };
        inspector.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        inspector.RowDefinitions.Add(new() { Height = GridLength.Auto });
        inspector.Children.Add(formScroll);
        Grid.SetRow(actions, 1); inspector.Children.Add(actions);
        Grid.SetRow(inspector, 1); Grid.SetColumn(inspector, 2); _root.Children.Add(inspector);

        _save.Click += async (_, _) => await SaveAsync();
        _saveCue.Click += async (_, _) => await SaveAsync(cue: true);
        WirePackControls();
        _discard.Click += (_, _) => StartNew();
        _operate.Click += (_, _) => { if (_attached is { } s) s.GraphicsMode = StudioViewModel.GraphicsModeManage; };
        _follow.Toggled += (_, _) => { if (!_loading) { _dirty = true; RefreshSaveButton(); } };
        _clockMode.SelectionChanged += (_, _) => { if (!_loading) { _dirty = true; _clockMinutes.IsEnabled = _clockFinish.IsEnabled = _clockMode.SelectedIndex == 1; RefreshSaveButton(); } };
        foreach (var box in new ComboBox[] { _clockFormat, _clockFinish }) box.SelectionChanged += (_, _) => { if (!_loading) { _dirty = true; RefreshSaveButton(); } };
        _clockMinutes.ValueChanged += (_, _) => { if (!_loading) { _dirty = true; RefreshSaveButton(); } };
        _typeface.SelectionChanged += (_, _) => { if (!_loading && _typeface.SelectedIndex >= 0 && _session?.Draft is { } d) { _session.SetStyle(d.Style with { FontFamily = GraphicsBuilder.TypefaceChoices[_typeface.SelectedIndex] }); _dirty = true; RefreshSaveButton(); } };
        _nameSize.ValueChanged += (_, _) => { if (!_loading && _session?.Draft is { } d && Math.Abs(d.Style.NameSize - _nameSize.Value) >= 1) { _session.SetStyle(d.Style with { NameSize = Math.Round(_nameSize.Value) }); _dirty = true; RefreshSaveButton(); } };
        _titleSize.ValueChanged += (_, _) => { if (!_loading && _session?.Draft is { } d && Math.Abs(d.Style.TitleSize - _titleSize.Value) >= 1) { _session.SetStyle(d.Style with { TitleSize = Math.Round(_titleSize.Value) }); _dirty = true; RefreshSaveButton(); } };
        _canvas.GestureEnded += (_, _) => SnapToSafeArea();
        _anchor.SelectionChanged += (_, _) => { if (!_loading && _anchor.SelectedIndex >= 0 && _session?.Draft is not null && EffectivePlacement() is { } p) { _session.SetPlacement(p with { Anchor = GraphicsBuilder.AnchorChoices[_anchor.SelectedIndex].Id }); SnapToSafeArea(); _dirty = true; RefreshSaveButton(); } };
        _scale.ValueChanged += (_, _) => { if (!_loading && _session?.Draft is not null && EffectivePlacement() is { } p) { _session.SetPlacement(p with { Scale = Math.Round(_scale.Value / 100, 2) }); SnapToSafeArea(); _dirty = true; RefreshSaveButton(); } };
        _resetPlacement.Click += (_, _) => { if (_session?.Draft is not null) { _session.SetPlacement(_session.Template?.DefaultPlacement); SnapToSafeArea(); _dirty = true; RefreshPlacementControls(); RefreshSaveButton(); } };
        _motion.SelectionChanged += (_, _) => { if (!_loading) { _dirty = true; _speed.IsEnabled = SelectedMotionPreset != "cut" || PackMotionList; RefreshSaveButton(); } };
        _speed.SelectionChanged += (_, _) => { if (!_loading) { _dirty = true; RefreshSaveButton(); } };
        _name.TextChanged += (_, _) => { if (!_loading) { _dirty = true; RefreshSaveButton(); } };
        _sponsorPick.Click += async (_, _) => await PickSponsorAsync();
        _names.TextChanged += (_, _) => { if (!_loading) { _dirty = true; RefreshNamesNote(); RefreshSaveButton(); } };
        _importCsv.Click += async (_, _) => await ImportCsvAsync();
        _debounce.Tick += (_, _) => FlushFieldEdit();

        var back = StudioBrushes.GhostButton("Back to Manage");
        back.Click += (_, _) => {
            if (_attached is not { } studio) return;
            SetPendingRow(null); studio.RequestedLayerRowId = null; studio.GraphicsDesignRowId = "";
            studio.GraphicsMode = StudioViewModel.GraphicsModeManage;
        };
        _rowLoading.Children.Add(_rowLoadingNote); _rowLoading.Children.Add(back);
        var surfaces = new Grid(); surfaces.Children.Add(_root); surfaces.Children.Add(_rowLoading);
        Content = surfaces; Padding = new Thickness(0, 4, 0, 0);
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
        SizeChanged += (_, e) => Reflow(e.NewSize.Width);
    }

    // ---- Data crawl… asked for from Manage (Task 8.3) -----------------------------------------
    private static StudioViewModel? _pendingCrawlFor;
    private static event Action? CrawlRequested;
    /// <summary>Manage's "＋ Data crawl…": the builder of this Studio opens its Data crawl… import as soon as it can (now when it is attached,
    /// else when Design attaches it).</summary>
    internal static void RequestCrawlImport(StudioViewModel studio) { _pendingCrawlFor = studio; CrawlRequested?.Invoke(); }
    private void OnCrawlRequested() => DispatcherQueue?.TryEnqueue(OpenPendingCrawl);
    private void OpenPendingCrawl()
    {
        if (_attached is null || !ReferenceEquals(_pendingCrawlFor, _attached) || XamlRoot is null) return;
        _pendingCrawlFor = null;
        _ = ShowCrawlDialogAsync();
    }

    // ---- lifecycle -------------------------------------------------------------------------
    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach();
        _attached = Studio; _session = Studio.GraphicsWorkspace; _library = Studio.GraphicsLibrary;
        _canvas.Session = _session;
        _session.Changed += OnSessionChanged; _session.PreviewChanged += OnPreviewChanged;
        _library.Changed += OnLibraryChanged; _attached.PropertyChanged += OnStudioProperty;
        _editor = new("preview:lower-third", "Graphics builder preview", new() { Lut = "none" }) { LiveEditing = false };
        _editor.PropertyChanged += OnEditorProperty;
        _ = _library.LoadAsync();
        if (_attached.GraphicsDesignNotice.Length > 0) { _designStatus.Text = _attached.GraphicsDesignNotice; _attached.GraphicsDesignNotice = ""; }
        if (_attached.GraphicsDesignRowId.Length > 0) LoadRow(_attached.GraphicsDesignRowId); else if (_session.Draft is null) StartNew(); else RefreshAll();
        UpdatePreviewLease();
        CrawlRequested += OnCrawlRequested;
        OpenPendingCrawl();
    }
    private void Detach()
    {
        CrawlRequested -= OnCrawlRequested;
        if (_session is not null) { _session.Changed -= OnSessionChanged; _session.PreviewChanged -= OnPreviewChanged; }
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        if (_attached is not null) _attached.PropertyChanged -= OnStudioProperty;
        if (_editor is not null) _editor.PropertyChanged -= OnEditorProperty;
        _previewOwner?.Dispose(); _previewOwner = null; _canvas.Session = null;
        _session = null; _library = null; _attached = null; _editor = null;
    }
    /// <summary>The page holds the private preview only while this is the visible Design surface.</summary>
    public void SuspendPreview() { _suspended = true; UpdatePreviewLease(); }
    public void ResumePreview() { _suspended = false; UpdatePreviewLease(); RequestThumbnails(); }
    private void UpdatePreviewLease()
    {
        if (_editor is null) return;
        if (_session?.Preview is not { } draft) { _previewOwner?.Dispose(); _previewOwner = null; _editor.SetNativeUnavailable("Pick a look to preview."); return; }
        if (_session.PreviewValidation is { Length: > 0 } invalid) { _previewOwner?.Dispose(); _previewOwner = null; _editor.SetNativeUnavailable(invalid); return; }
        if (!_suspended && _attached?.IsOverlaysTab == true) {
            // The core renders the private draft onto preview:lower-third; the lease pulls that surface into the canvas.
            // Play in / Play out / loop (slice 11) ride the same private preview lease as the Designer's.
            _editor.SetLowerThirdPreview(new(null, Graphics: draft.ForPreview(_session.PreviewPlay, _session.Palette)), continuous: _canvas.InGesture || _session.PreviewPlay is not null);
            _previewOwner ??= _attached.CreateAppearancePreview(_editor);
        } else { _previewOwner?.Dispose(); _previewOwner = null; }
    }
    private void OnEditorProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (_editor is not null && e.PropertyName == nameof(ColorGradeEditorViewModel.NativeSurface)) _canvas.SurfaceState = _editor.NativeSurface;
    }
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(StudioViewModel.GraphicsDesignRowId) && _attached is { GraphicsDesignRowId.Length: > 0 } s) LoadRow(s.GraphicsDesignRowId);
        else if (e.PropertyName == nameof(StudioViewModel.GraphicsDesignNotice) && _attached is { GraphicsDesignNotice.Length: > 0 } n) { _designStatus.Text = n.GraphicsDesignNotice; n.GraphicsDesignNotice = ""; RefreshDesigns(); }
        else if (e.PropertyName is nameof(StudioViewModel.ActiveTab) or nameof(StudioViewModel.IsOverlaysTab)) UpdatePreviewLease();
    }
    private void OnSessionChanged(object? sender, EventArgs e) { RetryPendingRow(); if (_hiddenRefresh.Defer()) return; RefreshAll(); RequestThumbnails(); UpdatePreviewLease(); }
    // A palette change raises PreviewChanged: the cards re-render in the new palette (slice 11).
    private void OnPreviewChanged(object? sender, EventArgs e) { if (_hiddenRefresh.Defer()) return; RefreshForm(); RefreshLooks(); RequestThumbnails(); UpdatePreviewLease(); RefreshTransport(); }
    // While the Designer or the Cues & automation workspace is the visible surface this control is collapsed and suspended:
    // its cards, form and private preview are not on screen, so session edits (a Designer drag sends one per pointer move)
    // only mark it stale. Shown again, it refreshes once.
    private GraphicsHiddenRefresh _hiddenRefresh = null!;
    private void CatchUpAfterHidden() { if (_session is null) return; RefreshAll(); RefreshTransport(); RequestThumbnails(); UpdatePreviewLease(); }
    private void OnLibraryChanged(object? sender, EventArgs e) { RetryPendingRow(); RefreshYours(); RefreshDesigns(); }
    private void RequestThumbnails()
    {
        // Keyed on the core epoch and the show palette: the cards are drawn in the palette, never static art.
        var palette = CurrentPalette();
        var key = (_session?.State?.CoreEpoch ?? "") + "|" + (palette is null ? "" : string.Join(",", palette.OrderBy(p => p.Key, StringComparer.Ordinal).Select(p => p.Key + "=" + p.Value)));
        if (_suspended || _session is not { Busy: false, State.CoreEpoch.Length: > 0 } || _thumbnailEpoch == key) return;
        _thumbnailEpoch = key; _ = ListCatalogAsync(_session, palette);
    }

    // ---- flows -----------------------------------------------------------------------------
    private GraphicsBuilderKind Kind => GraphicsBuilder.Kind(_kindId) ?? GraphicsBuilder.Kinds[0];
    private IReadOnlyList<GraphicsPlaylistRow> Rows => _attached?.GraphicsPlayout.Playlist ?? [];

    private void StartNew()
    {
        _editingRowId = ""; _sponsorPath = ""; _dirty = false; _operate.Visibility = Visibility.Collapsed; _status.Text = "";
        if (_attached is { } s && s.GraphicsDesignRowId.Length > 0) s.GraphicsDesignRowId = "";
        _loading = true;
        try { _name.Text = ""; _names.Text = ""; _follow.IsOn = Kind.Family == "lower-third"; _playOut.SelectedIndex = Kind.Family == "lower-third" ? 1 : 0; _hotkey.SelectedIndex = Math.Max(0, Array.IndexOf(HotkeyChoices, GraphicsBuilder.NextFreeHotkey(Rows))); SetMotion(null); SetClock(null); }
        finally { _loading = false; }
        // Slice 11: a new graphic starts on the first installed pack's look (else the first classic look).
        if (GraphicsBuilder.DefaultLookFor(Kind, _session?.State) is { } look && _session is { Busy: false }) { _session.Browse(look); _styleId = GraphicsBuilder.StyleOf(look); }
        SyncMotionItems(); _loading = true; try { SetMotion(null); } finally { _loading = false; }
        _formSignature = ""; RefreshAll();
    }

    private void RetryPendingRow()
    {
        if (_pendingRowId is { } id && _attached?.IsGraphicsBuilderVisible == true) LoadRow(id);
    }

    private void SetPendingRow(string? rowId, string message = "")
    {
        _pendingRowId = rowId;
        _rowLoadingNote.Text = message;
        _rowLoading.Visibility = rowId is null ? Visibility.Collapsed : Visibility.Visible;
        _root.Visibility = rowId is null ? Visibility.Visible : Visibility.Collapsed;
    }

    private void LoadRow(string rowId)
    {
        if (_session is null) return;
        if (Rows.FirstOrDefault(r => r.Id == rowId) is not { } row) {
            SetPendingRow(rowId, _library?.Loaded == true ? "This graphic is no longer in the playlist." : "Loading the selected graphic…");
            return;
        }
        var kind = GraphicsBuilder.KindOf(row, _session.State);
        var (lookId, lookVersion) = GraphicsTileNamesLook.EditorLook(row, _session.State?.TemplateSummary ?? [], Rows);
        var template = _session.State?.Templates.FirstOrDefault(t => t.TemplateId == lookId && t.TemplateVersion == lookVersion);
        if (kind.Id != GraphicsBuilder.SponsorKindId && (_session.Busy || template is null)) {
            var missing = !_session.Busy && _session.State is { TemplatesComplete: true } && template is null;
            SetPendingRow(rowId, missing ? $"{row.Name} uses an unavailable template ({lookId}, version {lookVersion})." : $"Loading the look for {row.Name}…");
            return;
        }
        // BrowseRow notifies synchronously. Consume the pending request before it does.
        SetPendingRow(null);
        _kindId = kind.Id; _editingRowId = row.Id; _sponsorPath = row.ImagePath ?? ""; _dirty = false; _operate.Visibility = Visibility.Collapsed; _status.Text = "";
        _loading = true;
        try {
            _name.Text = row.Name; _follow.IsOn = row.FollowSources; _names.Text = GraphicsBuilder.NamesListText(row.Variants);
            _playOut.SelectedIndex = Math.Max(0, Array.FindIndex(PlayOutChoices, c => c.Ms == row.PlayOutAfterMs));
            _hotkey.SelectedIndex = Math.Max(0, Array.IndexOf(HotkeyChoices, row.Hotkey));
            SetMotion(row.Motion); SetClock(row.Clock);
        } finally { _loading = false; }
        _followedLook = row.Kind == GraphicsPlaylistRow.TileNames && row.TemplateId.Length == 0 ? (lookId, lookVersion) : null;
        if (kind.Id != GraphicsBuilder.SponsorKindId && template is not null) {
            // A Tile names row carries no text of its own: the private preview shows a sample person, at the plate's place and size.
            var tileRow = kind.Id == GraphicsBuilder.TileNamesKind.Id;
            var fields = tileRow ? TileSample() : GraphicsBuilder.FieldsElement(row);
            var placement = tileRow ? GraphicsTileNamesLook.Normalize(row.Placement ?? template.DefaultPlacement) : row.Placement ?? template.DefaultPlacement;
            _session.BrowseRow(template, row, fields, placement);
            _styleId = GraphicsBuilder.StyleOf(template);
        }
        SyncMotionItems(); _loading = true; try { SetMotion(row.Motion, row.MotionSpeed); } finally { _loading = false; }
        if (_attached is { } studio && studio.GraphicsDesignRowId == rowId) studio.GraphicsDesignRowId = "";
        _formSignature = ""; _looksSignature = ""; RefreshAll();
        if (_attached is { } owner && owner.RequestedLayerRowId == rowId) {
            owner.RequestedLayerRowId = null;
            if (row.Kind != GraphicsPlaylistRow.TileNames && template?.Runtime == "declarative" &&
                _session.BrowseRowId == rowId && _session.TemplateDocument is not null)
                owner.OpenBuilderDraftInDesigner(rowId);
        }
    }

    private void ChooseKind(GraphicsBuilderKind kind)
    {
        if (_kindId == kind.Id) return;
        _kindId = kind.Id; _editingRowId = ""; _dirty = false; _operate.Visibility = Visibility.Collapsed; _status.Text = "";
        _loading = true; try { _follow.IsOn = kind.Family == "lower-third"; _names.Text = ""; _playOut.SelectedIndex = kind.Family == "lower-third" ? 1 : 0; } finally { _loading = false; }
        // Stay in the chosen style when it has this kind; otherwise its default look.
        var pack = GraphicsBuilder.PacksFor(kind, _session?.State).FirstOrDefault(p => p.Id == _styleId);
        var look = pack is not null ? GraphicsBuilder.FirstLookOf(pack, kind) : GraphicsBuilder.DefaultLookFor(kind, _session?.State);
        if (look is not null && _session is { Busy: false }) {
            _session.Browse(look); _styleId = GraphicsBuilder.StyleOf(look);
            if (look.Family == "clock") SetClock(GraphicsBuilder.DefaultClock(look));
        }
        SyncMotionItems(); _loading = true; try { SetMotion(null); } finally { _loading = false; }
        _formSignature = ""; _looksSignature = ""; RefreshAll();
    }

    private void ChooseLook(NativeGraphicsTemplate template)
    {
        if (_session is not { Busy: false }) return;
        var typed = _session.Draft?.Fields;
        // Tile names: another pack's look keeps the plate's place, size and colour overrides (the compact plate follows the same pack).
        var keptPlacement = TileMode ? _session.Draft?.Placement : null; var keptColours = TileMode ? _session.Draft?.BrandOverrides : null;
        _session.Browse(template); _styleId = GraphicsBuilder.StyleOf(template);
        if (_editingRowId.Length == 0 && template.Family == "clock") SetClock(GraphicsBuilder.DefaultClock(template));
        if (TileMode && _session.Draft is { } fresh)
            _session.Edit(fresh with { Placement = GraphicsTileNamesLook.Normalize(keptPlacement ?? template.DefaultPlacement), BrandOverrides = fresh.Declarative ? keptColours : fresh.BrandOverrides });
        // Moving between looks keeps the name and title already typed (spec 5: one set of fields, many styles).
        if (typed is { ValueKind: JsonValueKind.Object } values && _session.Draft is { } browsed && _session.Template is { } now)
            _session.Edit(browsed with { Fields = GraphicsBuilder.CarryFields(values, now, browsed.Fields) });
        SyncMotionItems(); _dirty = true; _formSignature = ""; RefreshAll();
    }

    private async Task PickSponsorAsync()
    {
        try {
            var picker = new Windows.Storage.Pickers.FileOpenPicker();
            foreach (var ext in new[] { ".png", ".jpg", ".jpeg" }) picker.FileTypeFilter.Add(ext);
            WinRT.Interop.InitializeWithWindow.Initialize(picker, App.MainWindowHandle);
            var file = await picker.PickSingleFileAsync();
            if (file is null) return;
            _sponsorPath = file.Path; _dirty = true; if (_name.Text.Trim().Length == 0) _name.Text = System.IO.Path.GetFileNameWithoutExtension(file.Path);
            RefreshLooks(); RefreshSaveButton();
        } catch (Exception ex) when (ex is not OutOfMemoryException) { _status.Text = "Could not open the image picker: " + ex.Message; }
    }

    private async Task SaveAsync(bool cue = false)
    {
        if (_saving || _attached is not { } studio || _library is null) return;
        _saving = true; RefreshSaveButton();
        try {
            var rows = Rows; var existing = rows.FirstOrDefault(r => r.Id == _editingRowId);
            var hotkey = _hotkey.SelectedIndex <= 0 ? "" : HotkeyChoices[_hotkey.SelectedIndex];
            var playOut = PlayOutChoices[Math.Max(0, _playOut.SelectedIndex)].Ms;
            GraphicsPlaylistRow row; bool ok;
            if (Kind.Id == GraphicsBuilder.SponsorKindId) {
                if (_sponsorPath.Length == 0 && existing?.Image is null) { _status.Text = "Choose an image first."; return; }
                row = GraphicsBuilder.SponsorRow(rows, existing, _name.Text, hotkey, playOut, SelectedMotion);
                ok = await _library.SavePlaylistAsync(GraphicsBuilder.Upsert(rows, row));
                if (ok && _sponsorPath.Length > 0 && _sponsorPath != existing?.ImagePath) ok = await _library.AssignPlaylistImageAsync(row.Id, _sponsorPath);
            } else {
                if (_session?.Draft is not { } draft || _session.Template is not { } template) { _status.Text = "Pick a look first."; return; }
                // A Tile names row only takes a tile name style; any other look is refused, never converted (owner bug 2026-11-30).
                if (GraphicsTileNamesEdits.TemplateRefusal(existing, template) is { } tileRefusal) { _status.Text = tileRefusal; return; }
                var variants = Kind.Family == "lower-third" ? GraphicsBuilder.ParseNamesList(_names.Text, existing?.Variants, NamesVariableIds()) : [];
                // Safe area on: the saved placement is inside graphics-safe whatever the drag did (spec 5). Never for a plate (it sits in a tile).
                if ((existing is null || !Equals(existing.Placement ?? template.DefaultPlacement, draft.Placement)) && !TileMode && template.Pack is not null && _safeArea.IsChecked == true && GraphicsBuilder.SnapsToSafeArea(template) && draft.Placement is { IsValid: true } placed) {
                    var (w, h) = GraphicsBuilder.BoundsOf(template);
                    draft = draft with { Placement = GraphicsBuilder.ClampToSafeArea(placed, w, h) };
                }
                row = GraphicsBuilder.RowFrom(Kind, template, draft, _name.Text, hotkey, playOut, _follow.IsOn, rows, existing, SelectedMotion, variants, Kind.Family == "clock" ? SelectedClock : null, SelectedSpeed);
                if (TileMode) {
                    // W3 carry-over a: colours, place, size and motion keep the designed pair's compact pin; a picked look is Start from a look.
                    row = GraphicsTileNamesLook.EditorSave(existing, row, template, existing?.Id == _editingRowId ? _followedLook : null);
                    // W3 carry-over b: 16 full + 16 compact plates at this size must fit the 64 MiB plate budget, measured for designed plates
                    // (an unmeasured plate is refused), refused here before anything is saved.
                    if (GraphicsTileNamesLook.EditorBudgetRefusal(row, _session.State, GraphicsTileNamesLook.Normalize(draft.Placement ?? template.DefaultPlacement).Scale) is { } budget) { _status.Text = budget; return; }
                }
                ok = await _library.SavePlaylistAsync(GraphicsBuilder.Upsert(rows, row));
            }
            if (!ok) { _status.Text = _library.Status; return; }
            _editingRowId = row.Id; _dirty = false;
            _status.Text = row.Kind == GraphicsPlaylistRow.TileNames ? GraphicsTileNamesLook.SavedNote
                : $"Saved. \"{row.Name}\" is in the playlist{(row.Hotkey.Length > 0 ? " on " + row.Hotkey : "")}. Show it from the Studio rail when you want it on air.";
            if (cue) _status.Text = await CueSavedRowAsync(studio, row);
            _operate.Visibility = Visibility.Visible;
            RefreshYours(); RefreshSaveButton(); RefreshTileNamesDesignEntry();
        } finally { _saving = false; RefreshSaveButton(); }
    }

    // ---- rendering -------------------------------------------------------------------------
    private void RefreshAll() { RefreshKinds(); RefreshLooks(); RefreshForm(); RefreshYours(); RefreshDesigns(); RefreshSaveButton(); }

    private void RefreshKinds()
    {
        _tileNamesTile.Visibility = TileMode ? Visibility.Visible : Visibility.Collapsed;
        _title.Text = TileMode ? "Edit tile names" : "Build a graphic";
        RefreshTileNamesDesignEntry();
        foreach (var child in _kinds.Children.OfType<Button>()) {
            var selected = child.Tag is GraphicsBuilderKind k && k.Id == _kindId;
            child.BorderBrush = selected ? StudioBrushes.Accent : StudioBrushes.Border; child.BorderThickness = new Thickness(selected ? 2 : 1);
            child.Background = selected ? StudioBrushes.SurfaceRaised : StudioBrushes.Panel;
        }
    }

    private void RefreshLooks()
    {
        var kind = Kind; var state = _session?.State;
        // Slice 11: the strip lists installed packs (+ Classic); the cards are the chosen style's looks.
        var packs = GraphicsBuilder.PacksFor(kind, state);
        var classic = GraphicsBuilder.ClassicTemplatesFor(kind, state);
        // A look chosen anywhere else (a row reopened, Your designs, the probe) brings its style with it.
        var lookKey = _session?.Template is { } shown ? shown.TemplateId + ":" + shown.TemplateVersion : "";
        if (lookKey != _styleTemplateKey) { _styleTemplateKey = lookKey; if (_session?.Template is { } t) _styleId = GraphicsBuilder.StyleOf(t); }
        if (packs.All(p => p.Id != _styleId) && (_styleId != GraphicsBuilder.ClassicStyleId || classic.Count == 0))
            _styleId = GraphicsBuilder.StyleOf(_session?.Template) is var own && (packs.Any(p => p.Id == own) || own == GraphicsBuilder.ClassicStyleId && classic.Count > 0) ? own
                : packs.Count > 0 ? packs[0].Id : GraphicsBuilder.ClassicStyleId;
        RefreshStyles(kind, packs, classic.Count > 0);
        // The Tile names editor lists every pack's tile name look at once (one each): no style strip, nothing else.
        if (TileMode) _styles.Visibility = Visibility.Collapsed;
        var templates = TileMode ? GraphicsTileNamesLook.Looks(state) : packs.FirstOrDefault(p => p.Id == _styleId)?.Templates ?? classic;
        var current = _session?.Draft; var selected = current is null ? "" : current.TemplateId + ":" + current.TemplateVersion;
        var palette = CurrentPalette();
        var signature = kind.Id + "|" + _styleId + "|" + selected + "|" + _sponsorPath + "|" + string.Join(",", templates.Select(t => t.TemplateId + ":" + t.TemplateVersion + ":" + t.Thumbnail?.State + ":" + GraphicsBuilder.ThumbnailCurrent(t, state, palette) + ":" + (t.Thumbnail?.PngBase64.Length ?? 0)));
        if (signature == _looksSignature) return; _looksSignature = signature;
        _looks.Children.Clear();
        if (kind.Id == GraphicsBuilder.SponsorKindId) {
            _looks.Children.Add(_sponsorPick);
            _sponsorFile.Text = _sponsorPath.Length > 0 ? System.IO.Path.GetFileName(_sponsorPath) : "PNG or JPG, 1920×1080 works best.";
            _looks.Children.Add(_sponsorFile); _looksNote.Text = "A sponsor card is your own full-frame image; no template needed.";
            return;
        }
        foreach (var template in templates) {
            var isSelected = template.TemplateId + ":" + template.TemplateVersion == selected;
            var card = new Button { Content = new GraphicsTemplateCard(template, compact: false, GraphicsBuilder.ThumbnailCurrent(template, state, palette)), Padding = new Thickness(6), CornerRadius = new CornerRadius(8),
                Background = isSelected ? StudioBrushes.SurfaceRaised : StudioBrushes.Panel, BorderBrush = isSelected ? StudioBrushes.Accent : StudioBrushes.Border, BorderThickness = new Thickness(isSelected ? 2 : 1),
                HorizontalContentAlignment = HorizontalAlignment.Stretch, HorizontalAlignment = HorizontalAlignment.Stretch };
            card.Click += (_, _) => ChooseLook(template);
            _looks.Children.Add(card);
        }
        _looksNote.Text = TileMode ? (templates.Count == 0 ? (state is null ? "Waiting for native graphics." : "No tile name looks are installed: the style packs did not load.") : GraphicsTileNamesLook.LooksNote)
            : templates.Count == 0 ? (state is null ? "Waiting for native graphics." : $"No {kind.Label.ToLowerInvariant()} looks are installed. Import a package in Cues & automation.")
            : _styleId == GraphicsBuilder.ClassicStyleId ? "Looks come from the installed templates. Your colors apply to any of them."
            : "Every card is drawn by the core in your show palette. Change a colour and they redraw.";
        if (state?.TemplatePacks?.Where(p => p.State == "invalid").ToArray() is { Length: > 0 } invalid)
            _looksNote.Text += " Not loaded: " + string.Join("; ", invalid.Select(p => $"{(p.Name.Length > 0 ? p.Name : p.Id)} ({p.Detail})")) + ".";
    }

    private void RefreshForm()
    {
        var kind = Kind; var draft = _session?.Draft; var template = _session?.Template;
        var signature = kind.Id + "|" + _editingRowId + "|" + (template is null ? "" : template.TemplateId + ":" + template.TemplateVersion) + "|" + GraphicsWorkspaceSession.SupportsLogo(template) + "|" + (draft?.Image?.AssetId ?? "");
        // A feed row's text is the show engine's: no names list or Names from Sources to type into and lose (review round 1).
        var editing = Rows.FirstOrDefault(r => r.Id == _editingRowId);
        var lowerThird = GraphicsBuilder.OffersNamesAndSources(TileMode ? GraphicsBuilder.TileNamesKind : kind, editing);
        _feedNote.Text = GraphicsBuilder.FeedNote(editing) ?? "";
        _feedNote.Visibility = _feedNote.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        _follow.Visibility = lowerThird ? Visibility.Visible : Visibility.Collapsed;
        _namesBlock.Visibility = lowerThird ? Visibility.Visible : Visibility.Collapsed; RefreshNamesNote();
        // Plates stay until Hide and are cued from the rail's Tile names row: no Hides after, no Save & Cue here.
        _playOut.Visibility = _saveCue.Visibility = TileMode ? Visibility.Collapsed : Visibility.Visible;
        Grid.SetColumnSpan(_save, TileMode ? 2 : 1);
        _clockBlock.Visibility = kind.Family == "clock" ? Visibility.Visible : Visibility.Collapsed;
        RefreshPlacementControls(); RefreshTypographyControls(); SyncMotionItems(); RefreshPackControls();
        // A style pack look draws with its own fonts and sizes; the Tile names editor says so instead of offering controls that do nothing.
        _typeBlock.Visibility = kind.Id == GraphicsBuilder.SponsorKindId || TileMode ? Visibility.Collapsed : Visibility.Visible;
        if (signature == _formSignature) { RefreshColorSwatches(); return; }
        _formSignature = signature; _fields.Children.Clear(); _colors.Children.Clear(); _colorRefresh.Clear(); _loading = true;
        try {
            if (kind.Id == GraphicsBuilder.SponsorKindId) { _fields.Children.Add(Note("Nothing to fill in: the image is the graphic. Give it a name and a hotkey below.")); return; }
            if (draft is null || template is null) { _fields.Children.Add(Note(TileMode ? "Pick a tile name look." : "Pick a look to fill it in.")); return; }
            if (TileMode) { _fields.Children.Add(Note(GraphicsTileNamesLook.NamesNote)); _fields.Children.Add(Note(GraphicsTileNamesLook.TextNote)); }
            IReadOnlyList<NativeGraphicsTemplateField> fields = TileMode ? [] : template.Fields.Count > 0 ? template.Fields : [new() { Id = "name", Type = "string", MaxLength = 256 }, new() { Id = "title", Type = "string", MaxLength = 512 }];
            foreach (var field in fields) {
                if (field.Id == "time" && template.Family is "clock" or "countdown") { _fields.Children.Add(Note("The time is live on air; set the clock mode from Graphics → Manage once this is in the playlist.")); continue; }
                if (field.Type == "image" && field.Id == "logo" && GraphicsWorkspaceSession.SupportsLogo(template)) continue;
                var value = draft.Fields.ValueKind == JsonValueKind.Object && draft.Fields.TryGetProperty(field.Id, out var v) ? v : field.Default ?? JsonSerializer.SerializeToElement("");
                _fields.Children.Add(FieldControl(field, value));
            }
            if (GraphicsWorkspaceSession.SupportsLogo(template)) {
                var logoRow = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
                var pick = StudioBrushes.GhostButton(draft.Image is null ? "Choose logo…" : "Replace logo…"); pick.Click += async (_, _) => await PickLogoAsync();
                logoRow.Children.Add(pick);
                if (draft.Image is not null) { var clear = StudioBrushes.GhostButton("Remove"); clear.Click += (_, _) => { _session?.SetLogo(null); _dirty = true; }; logoRow.Children.Add(clear); }
                _fields.Children.Add(new TextBlock { Text = "Logo", FontSize = 12, Foreground = StudioBrushes.Text }); _fields.Children.Add(logoRow);
                if (_attached?.Overlays.BrandKit.LogoAssetPath is { Length: > 0 } brandLogo && draft.Image is null) {
                    var useBrand = StudioBrushes.ChipButton("Use the brand kit logo"); useBrand.Click += async (_, _) => await ImportLogoAsync(brandLogo); _fields.Children.Add(useBrand);
                }
            }
            _colors.Children.Add(new TextBlock { Text = "COLORS", FontSize = 10, CharacterSpacing = 160, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted, Margin = new Thickness(0, 6, 0, 0) });
            var swatches = new Grid { ColumnSpacing = 8, RowSpacing = 6 };
            swatches.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); swatches.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            swatches.RowDefinitions.Add(new() { Height = GridLength.Auto }); swatches.RowDefinitions.Add(new() { Height = GridLength.Auto });
            // A style pack look shows the colour roles it actually draws with (spec 5 "colours by role"); others the four classic roles.
            var cells = template.Pack is not null && GraphicsBuilder.ColourRoles(template) is { Count: > 0 } roles
                ? roles.Select(r => Swatch(r.Label, r.Token, s => s.AccentColor, (s, _) => s)).ToArray()
                : new[] { Swatch("Accent", GraphicsPalette.Accent, s => s.AccentColor, (s, c) => s with { AccentColor = c }), Swatch("Background", GraphicsPalette.Primary, s => s.BackgroundColor, (s, c) => s with { BackgroundColor = c }),
                Swatch("Name", GraphicsPalette.OnPrimary, s => s.NameColor, (s, c) => s with { NameColor = c }), Swatch("Second line", GraphicsPalette.OnPrimaryMuted, s => s.TitleColor, (s, c) => s with { TitleColor = c }) };
            for (var i = swatches.RowDefinitions.Count; i < (cells.Length + 1) / 2; i++) swatches.RowDefinitions.Add(new() { Height = GridLength.Auto });
            for (var i = 0; i < cells.Length; i++) { cells[i].HorizontalAlignment = HorizontalAlignment.Stretch; Grid.SetColumn(cells[i], i % 2); Grid.SetRow(cells[i], i / 2); swatches.Children.Add(cells[i]); }
            _colors.Children.Add(swatches);
            // Declarative looks follow the show palette; a swatch here is a per-graphic override (graphics styles slice 1).
            // Compatibility looks still draw from their own appearance and keep the brand kit shortcut.
            if (draft.Declarative) {
                var follow = StudioBrushes.ChipButton("Use show palette"); follow.Click += (_, _) => { _session?.ClearBrandOverrides(); _dirty = true; RefreshColorSwatches(); RefreshSaveButton(); };
                ToolTipService.SetToolTip(follow, "Drop this graphic's own colours so it follows Graphics → Design → Palette");
                _colors.Children.Add(follow);
            } else {
                var brand = StudioBrushes.ChipButton("Use brand kit colors"); brand.Click += (_, _) => ApplyBrandKit(); _colors.Children.Add(brand);
            }
        } finally { _loading = false; }
    }

    private FrameworkElement FieldControl(NativeGraphicsTemplateField field, JsonElement value)
    {
        var label = Label(field);
        if (field.Choices.Count > 0) {
            var choices = field.Choices;
            var box = new ComboBox { Header = label, ItemsSource = choices.Select(c => c.ValueKind == JsonValueKind.String ? c.GetString() : c.GetRawText()).ToArray(), SelectedIndex = choices.ToList().FindIndex(c => JsonElement.DeepEquals(c, value)), HorizontalAlignment = HorizontalAlignment.Stretch };
            box.SelectionChanged += (_, _) => { if (!_loading && box.SelectedIndex >= 0) Set(field.Id, choices[box.SelectedIndex]); };
            return box;
        }
        switch (field.Type) {
            case "boolean": {
                var toggle = new ToggleSwitch { Header = label, IsOn = value.ValueKind == JsonValueKind.True };
                toggle.Toggled += (_, _) => { if (!_loading) Set(field.Id, JsonSerializer.SerializeToElement(toggle.IsOn)); };
                return toggle;
            }
            case "number": {
                var number = new NumberBox { Header = label, Value = value.ValueKind == JsonValueKind.Number ? value.GetDouble() : double.NaN, Minimum = field.Minimum ?? double.MinValue, Maximum = field.Maximum ?? double.MaxValue, SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Compact, HorizontalAlignment = HorizontalAlignment.Stretch };
                number.ValueChanged += (_, _) => { if (!_loading && !double.IsNaN(number.Value)) Set(field.Id, JsonSerializer.SerializeToElement(number.Value)); };
                return number;
            }
            case "color": {
                var current = value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : "";
                return SwatchButton(label, current, field.MaxLength != 7, hex => Set(field.Id, JsonSerializer.SerializeToElement(hex)));
            }
            case "image": {
                var ids = new List<string>(); if (!field.Required) ids.Add("");
                if (_session?.Template?.Definition is { } definition && definition.TryGetProperty("assets", out var assets) && assets.ValueKind == JsonValueKind.Array)
                    foreach (var asset in assets.EnumerateArray()) if (asset.TryGetProperty("id", out var id) && id.GetString() is { } s) ids.Add(s);
                var image = new ComboBox { Header = label, ItemsSource = ids.Select(id => id.Length == 0 ? "None" : id).ToArray(), SelectedIndex = ids.IndexOf(value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : ""), HorizontalAlignment = HorizontalAlignment.Stretch };
                image.SelectionChanged += (_, _) => { if (!_loading && image.SelectedIndex >= 0) Set(field.Id, JsonSerializer.SerializeToElement(ids[image.SelectedIndex])); };
                return image;
            }
            default: {
                var text = value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined ? "" : value.GetRawText();
                var box = new TextBox { Header = label, Text = text, MaxLength = field.MaxLength is > 0 and <= 4096 ? field.MaxLength.Value : 512, AcceptsReturn = field.MaxLength is > 160, TextWrapping = TextWrapping.Wrap };
                box.TextChanged += (_, _) => { if (_loading) return; var next = box.Text; _pendingCommit = () => Set(field.Id, JsonSerializer.SerializeToElement(next)); _debounce.Stop(); _debounce.Start(); };
                box.LostFocus += (_, _) => FlushFieldEdit();
                return box;
            }
        }
    }

    private void FlushFieldEdit()
    {
        _debounce.Stop();
        var commit = _pendingCommit;
        _pendingCommit = null;
        commit?.Invoke();
    }

    private void Set(string field, JsonElement value) { if (_session is { Busy: false }) { _session.SetField(field, value); _dirty = true; RefreshSaveButton(); } }

    /// <summary>One COLORS role as a <see cref="CvColorField"/>. A declarative draft shows its resolved palette
    /// colour linked to the role's token; editing asks "whole show" (saves the palette) or "detach just this"
    /// (a per-graphic override). A compatibility look edits its opaque appearance colour.</summary>
    private FrameworkElement Swatch(string label, string token, Func<LowerThirdAppearance, string> read, Func<LowerThirdAppearance, string, LowerThirdAppearance> update)
    {
        var field = new CvColorField { Header = label, HorizontalAlignment = HorizontalAlignment.Stretch };
        void Show() {
            if (_session?.Draft is not { } d) return;
            var resolved = d.PaletteWire(_session.Palette);
            if (d.Declarative && resolved is not null && resolved.TryGetValue(token, out var value)) {
                field.AllowAlpha = true; field.Tokens = [(token, token)];
                var linked = d.BrandOverrides?.ContainsKey(token) != true;
                field.SetValue(linked ? token : value, value);
            } else { field.AllowAlpha = false; field.Tokens = []; field.SetValue(read(d.Style)); }
            field.CheckContext = CheckFor(token, d, resolved);
        }
        field.Committed += async (_, commit) => {
            if (_session?.Draft is not { } d) return;
            if (!d.Declarative) _session.SetStyle(update(d.Style, commit.Value));
            else if (commit.WholeShow && commit.Token is { } shown && _attached is { } studio) {
                try {
                    if (await studio.GraphicsLibrary.SavePaletteAsync(studio.GraphicsLibrary.EffectivePalette.With(shown, commit.Value)))
                        await studio.GraphicsPlayout.RefreshPaletteAsync();
                    _status.Text = studio.GraphicsLibrary.Status;
                } catch (Exception ex) when (ex is InvalidOperationException or IOException) { _status.Text = "The palette was not saved: " + ex.Message; }
            }
            else if (commit.Token is not null) _session.SetBrandOverride(token, null);
            else _session.SetBrandOverride(token, commit.Value);
            _dirty = true; RefreshSaveButton(); Show();
        };
        _colorRefresh.Add(Show); Show();
        return field;
    }
    /// <summary>What each role is checked against (spec 4.2): the two text roles against the plate at their own size,
    /// the plate as a large area under its name text.</summary>
    private static GraphicsColorCheckContext CheckFor(string token, NativeGraphicsDraft draft, IReadOnlyDictionary<string, string>? resolved)
    {
        string Plate() => resolved?.GetValueOrDefault(GraphicsPalette.Primary) ?? draft.Style.BackgroundColor;
        return token switch {
            GraphicsPalette.OnPrimary => new() { TextOnPlate = Plate(), TextSizePx = draft.Style.NameSize },
            GraphicsPalette.OnPrimaryMuted => new() { TextOnPlate = Plate(), TextSizePx = draft.Style.TitleSize },
            GraphicsPalette.Primary => new() { LargeArea = true, TextOnThis = resolved?.GetValueOrDefault(GraphicsPalette.OnPrimary) ?? draft.Style.NameColor },
            _ => GraphicsColorCheckContext.None
        };
    }
    private readonly List<Action> _colorRefresh = [];
    private void RefreshColorSwatches() { foreach (var refresh in _colorRefresh) refresh(); }
    private static CvColorField SwatchButton(string label, string hex, bool alpha, Action<string> commit)
    {
        var field = new CvColorField { Header = label, AllowAlpha = alpha, HorizontalAlignment = HorizontalAlignment.Stretch };
        field.SetValue(hex);
        field.Committed += (_, c) => commit(c.Value);
        return field;
    }
    private void ApplyBrandKit()
    {
        if (_session?.Draft is not { } draft || _attached is null) return;
        var kit = _attached.Overlays.BrandKit;
        _session.SetStyle(draft.Style with { AccentColor = kit.AccentColor, BackgroundColor = kit.BackgroundColor, TitleColor = kit.BrandColor });
        _dirty = true; RefreshColorSwatches(); RefreshSaveButton();
    }
    private async Task PickLogoAsync()
    {
        try {
            var picker = new Windows.Storage.Pickers.FileOpenPicker();
            picker.FileTypeFilter.Add(".png"); picker.FileTypeFilter.Add(".jpg"); picker.FileTypeFilter.Add(".jpeg"); picker.FileTypeFilter.Add(".svg");
            WinRT.Interop.InitializeWithWindow.Initialize(picker, App.MainWindowHandle);
            var file = await picker.PickSingleFileAsync();
            if (file is not null) await ImportLogoAsync(file.Path);
        } catch (Exception ex) when (ex is not OutOfMemoryException) { _status.Text = "Could not open the logo picker: " + ex.Message; }
    }
    private async Task ImportLogoAsync(string path)
    {
        if (_session is null) return;
        var ok = await _session.ImportLogoAsync(path);
        _status.Text = ok ? "Logo added to this graphic." : _session.ImportStatus;
        if (ok) { _dirty = true; _formSignature = ""; RefreshForm(); RefreshSaveButton(); }
    }

    private void RefreshYours()
    {
        _yours.Children.Clear();
        foreach (var row in Rows) {
            var chip = StudioBrushes.ChipButton(row.Name);
            if (row.Id == _editingRowId) { chip.BorderBrush = StudioBrushes.Accent; chip.BorderThickness = new Thickness(2); }
            ToolTipService.SetToolTip(chip, $"Edit \"{row.Name}\"{(row.Hotkey.Length > 0 ? " (" + row.Hotkey + ")" : "")}");
            chip.Click += (_, _) => LoadRow(row.Id);
            _yours.Children.Add(chip);
        }
        var fresh = StudioBrushes.ChipButton("＋ New"); fresh.Click += (_, _) => StartNew(); _yours.Children.Add(fresh);
        // Hotkey labels say who already owns a key.
        var owners = GraphicsBuilder.HotkeyOwners(Rows, _editingRowId);
        var index = _hotkey.SelectedIndex; _loading = true;
        try { _hotkey.ItemsSource = HotkeyChoices.Select(k => owners.TryGetValue(k, out var who) ? $"{k} · {who}" : k).ToArray(); _hotkey.SelectedIndex = index; } finally { _loading = false; }
    }

    private NativeGraphicsTemplate? EditableQuestionLook()
    {
        if (_session is not { Draft.Declarative: false, State: { } state } ||
            Rows.FirstOrDefault(r => r.Id == _editingRowId)?.Feed != GraphicsPlaylistRow.QuestionFeed) return null;
        var looks = state.Templates.Where(t => t.Runtime == "declarative" && t.Pack?.Id is { } pack &&
            t.TemplateId == pack + "-qa-question").ToArray();
        var preferred = GraphicsTileNames.ShowPack(Rows, state.TemplateSummary);
        return looks.OrderByDescending(t => t.Pack?.Id == preferred).ThenByDescending(t => t.Pack?.Id == "studio-hour")
            .ThenBy(t => t.TemplateId, StringComparer.Ordinal).ThenByDescending(t => t.TemplateVersion).FirstOrDefault();
    }

    private void RefreshSaveButton()
    {
        _editLayers.Visibility = TileMode || Kind.Id == GraphicsBuilder.SponsorKindId ? Visibility.Collapsed : Visibility.Visible;
        var alternative = EditableQuestionLook();
        _editLayers.Content = alternative is null ? "Shape & layers" : $"Use {alternative.Name}…";
        ToolTipService.SetToolTip(_editLayers, alternative is null ? "Edit this graphic’s frame and layers."
            : "This classic template has no editable layers. Open an editable question look with this row’s text and placement. Save to apply it.");
        _editLayers.IsEnabled = !_saving && _session is { Busy: false } && (_session is { Draft.Declarative: true, TemplateDocument: not null } || alternative is not null);
        var editing = _editingRowId.Length > 0;
        _save.Content = _saving ? "Saving…" : editing ? "Save changes" : "Save to show";
        _save.IsEnabled = !_saving && (_dirty || !editing) && (Kind.Id == GraphicsBuilder.SponsorKindId ? _sponsorPath.Length > 0 || editing : _session?.Draft is not null);
        // Save & Cue stays available on an unchanged saved row: it then only cues it on Preview.
        _saveCue.IsEnabled = !_saving && (Kind.Id == GraphicsBuilder.SponsorKindId ? _sponsorPath.Length > 0 || editing : _session?.Draft is not null);
        _discard.Content = editing ? "New graphic" : "Start over";
        _previewLine.Text = _session?.PreviewValidation is { Length: > 0 } problem ? problem : _session?.Status is { Length: > 0 } s && s.StartsWith("Waiting", StringComparison.Ordinal) ? s : "Private preview. Nothing here is on air until you Show it from the Studio rail.";
    }

    private void Reflow(double width)
    {
        var narrow = width < 1000;
        if (!narrow)
        {
            _root.ColumnDefinitions[0].Width = new GridLength(width < 1500 ? 264 : 300);
            _root.ColumnDefinitions[2].Width = new GridLength(width < 1500 ? 300 : 340);
        }
        if (narrow == _narrow) return;
        _narrow = narrow;
        _center.RowDefinitions[1].Height = narrow ? new GridLength(254) : new GridLength(1, GridUnitType.Star);
        if (narrow) {
            _root.ColumnDefinitions[0].Width = new GridLength(1, GridUnitType.Star); _root.ColumnDefinitions[1].Width = new GridLength(0); _root.ColumnDefinitions[2].Width = new GridLength(0);
            for (var i = _root.RowDefinitions.Count; i < 4; i++) _root.RowDefinitions.Add(new() { Height = GridLength.Auto });
            foreach (var child in _root.Children.OfType<FrameworkElement>()) { if (Grid.GetRow(child) == 0 && Grid.GetColumnSpan(child) == 3) continue; var col = Grid.GetColumn(child); Grid.SetColumn(child, 0); Grid.SetRow(child, 1 + col); }
        } else {
            _root.ColumnDefinitions[1].Width = new GridLength(1, GridUnitType.Star);
            foreach (var child in _root.Children.OfType<FrameworkElement>()) { if (Grid.GetRow(child) == 0 && Grid.GetColumnSpan(child) == 3) continue; var row = Grid.GetRow(child); Grid.SetRow(child, 1); Grid.SetColumn(child, row - 1); }
        }
    }

    private string[] NamesVariableIds() => _session?.Template?.Fields.Where(GraphicsMappedValues.Eligible).Select(field => field.Id).ToArray() ?? [];

    private void RefreshNamesNote()
    {
        var parsed = GraphicsBuilder.ParseNamesList(_names.Text, variableIds: NamesVariableIds());
        if (parsed.Count == 0) { _namesNote.Text = "Empty: this row is one graphic. Add lines to play several people from one hotkey."; _follow.IsEnabled = true; return; }
        _namesNote.Text = $"{parsed.Count} name{(parsed.Count == 1 ? "" : "s")}. Each line is its own lower third under this row; {(_hotkey.SelectedIndex > 0 ? HotkeyChoices[_hotkey.SelectedIndex] : "the hotkey")} steps to the next one. Names from Sources is off for a list.";
        _follow.IsOn = false; _follow.IsEnabled = false;
    }
    private async Task ImportCsvAsync()
    {
        try {
            var picker = new Windows.Storage.Pickers.FileOpenPicker();
            picker.FileTypeFilter.Add(".csv"); picker.FileTypeFilter.Add(".txt"); picker.FileTypeFilter.Add(".tsv");
            WinRT.Interop.InitializeWithWindow.Initialize(picker, App.MainWindowHandle);
            var file = await picker.PickSingleFileAsync();
            if (file is null) return;
            var text = await System.IO.File.ReadAllTextAsync(file.Path);
            var parsed = GraphicsBuilder.ParseNamesList(text, variableIds: NamesVariableIds());
            if (parsed.Count == 0) { _status.Text = "No names found. Expected Name, Title and optional columns headed by variable IDs."; return; }
            _names.Text = GraphicsBuilder.NamesListText(parsed); _dirty = true; RefreshNamesNote(); RefreshSaveButton();
            _status.Text = $"Imported {parsed.Count} name{(parsed.Count == 1 ? "" : "s")} from {System.IO.Path.GetFileName(file.Path)}.";
        } catch (Exception ex) when (ex is not OutOfMemoryException) { _status.Text = "Could not read that file: " + ex.Message; }
    }

    private NativeGraphicsClockConfiguration SelectedClock => new() {
        Mode = _clockMode.SelectedIndex == 1 ? "countdown" : "wall", Zone = "local",
        Format = _clockMode.SelectedIndex == 1 && _clockFormat.SelectedIndex == 2 ? "ms" : _clockFormat.SelectedIndex == 1 ? "hm" : "hms", Finish = _clockFinish.SelectedIndex == 1 ? "hide" : "hold-zero",
        DurationSeconds = (int)Math.Clamp(Math.Round((double.IsNaN(_clockMinutes.Value) ? 5 : _clockMinutes.Value) * 60), 1, 86400) };
    private void SetClock(NativeGraphicsClockConfiguration? clock)
    {
        var c = clock ?? new NativeGraphicsClockConfiguration();
        _clockMode.SelectedIndex = c.Mode == "countdown" ? 1 : 0; _clockFormat.SelectedIndex = c.Format == "ms" ? 2 : c.Format == "hm" ? 1 : 0; _clockFinish.SelectedIndex = c.Finish == "hide" ? 1 : 0;
        _clockMinutes.Value = Math.Round(c.DurationSeconds / 60.0, 2); _clockMinutes.IsEnabled = _clockFinish.IsEnabled = c.Mode == "countdown";
    }

    private void RefreshTypographyControls()
    {
        if (_session?.Draft?.Style is not { } style) return;
        var wasLoading = _loading; _loading = true;
        try {
            var index = GraphicsBuilder.TypefaceChoices.ToList().IndexOf(style.FontFamily);
            if (index >= 0 && _typeface.SelectedIndex != index) _typeface.SelectedIndex = index;
            else if (index < 0 && _typeface.SelectedIndex != -1) _typeface.SelectedIndex = -1; // a package font: shown as unset, left untouched
            if (Math.Abs(_nameSize.Value - style.NameSize) >= 1) _nameSize.Value = Math.Clamp(style.NameSize, _nameSize.Minimum, _nameSize.Maximum);
            if (Math.Abs(_titleSize.Value - style.TitleSize) >= 1) _titleSize.Value = Math.Clamp(style.TitleSize, _titleSize.Minimum, _titleSize.Maximum);
        } finally { _loading = wasLoading; }
    }

    /// <summary>Compatibility lower thirds carry no template placement; the canvas derives one from
    /// the style's anchor and safe offsets, and the Position/Size controls start from the same place.</summary>
    private NativeGraphicsPlacement? EffectivePlacement()
    {
        if (_session?.Draft is not { } draft) return null;
        if (draft.Placement is not null) return draft.Placement;
        if (_session.Template?.DefaultPlacement is { } templateDefault) return templateDefault;
        var style = draft.Style;
        return new() { Anchor = style.Anchor, X = style.SafeOffsetX * 1920 * (style.Anchor.Contains("right", StringComparison.Ordinal) ? -1 : 1),
            Y = style.SafeOffsetY * 1080 * (style.Anchor.Contains("upper", StringComparison.Ordinal) ? 1 : -1), Scale = 1 };
    }
    private void RefreshPlacementControls()
    {
        var p = EffectivePlacement();
        var sponsor = Kind.Id == GraphicsBuilder.SponsorKindId;
        _anchor.IsEnabled = _scale.IsEnabled = _resetPlacement.IsEnabled = p is not null && !sponsor;
        if (p is null) return;
        var wasLoading = _loading; _loading = true;
        try {
            var index = GraphicsBuilder.AnchorChoices.ToList().FindIndex(a => a.Id == p.Anchor); if (_anchor.SelectedIndex != index) _anchor.SelectedIndex = index;
            var pct = Math.Clamp(Math.Round(p.Scale * 100 / 5) * 5, 50, 150); if (Math.Abs(_scale.Value - pct) >= 1) _scale.Value = pct;
        } finally { _loading = wasLoading; }
    }

    /// <summary>A graphic that plays a pack's motion style lists "&lt;Pack&gt; motion" first (its own layered motion, row Motion null) and speeds
    /// as multipliers that apply to it too (slice 11, #1420 Task 13); Fade, Cut and Slide play whole.</summary>
    private string SelectedMotionPreset => PackMotionList
        ? (_motion.SelectedIndex <= 0 ? PackMotionId : GraphicsBuilder.MotionPresets[Math.Min(_motion.SelectedIndex - 1, GraphicsBuilder.MotionPresets.Count - 1)].Id)
        : GraphicsBuilder.MotionPresets[Math.Max(0, _motion.SelectedIndex)].Id;
    private NativeGraphicsAnimations? SelectedMotion => PackMotionList
        ? GraphicsBuilder.PackListMotion(SelectedMotionPreset, _heldMotion)
        : GraphicsBuilder.MotionFor(SelectedMotionPreset, GraphicsBuilder.MotionSpeeds[Math.Max(0, _speed.SelectedIndex)].Ms);
    private double? SelectedSpeed => PackMotionList ? GraphicsBuilder.SpeedChoices[Math.Clamp(_speed.SelectedIndex, 0, GraphicsBuilder.SpeedChoices.Count - 1)].Speed : null;
    /// <summary>The motion the pack list was last set to (a loaded row's, or one carried across a list swap): kept exactly while its preset
    /// stays picked (<see cref="GraphicsBuilder.PackListMotion"/>).</summary>
    private NativeGraphicsAnimations? _heldMotion;
    private void SetMotion(NativeGraphicsAnimations? motion, double? speed = null)
    {
        _heldMotion = motion;
        if (PackMotionList) {
            var preset = motion is null ? PackMotionId : GraphicsBuilder.MotionPresetOf(motion).PresetId;
            _motion.SelectedIndex = preset == PackMotionId ? 0 : 1 + Math.Max(0, GraphicsBuilder.MotionPresets.ToList().FindIndex(m => m.Id == preset));
            var index = GraphicsBuilder.SpeedChoices.ToList().FindIndex(c => Math.Abs(c.Speed - (speed ?? 1)) < .001);
            _speed.SelectedIndex = index >= 0 ? index : 2;
            _speed.IsEnabled = preset != "cut";
            return;
        }
        var (presetId, ms) = GraphicsBuilder.MotionPresetOf(motion);
        _motion.SelectedIndex = Math.Max(0, GraphicsBuilder.MotionPresets.ToList().FindIndex(m => m.Id == presetId));
        var at = GraphicsBuilder.MotionSpeeds.ToList().FindIndex(m => m.Ms == ms); _speed.SelectedIndex = at >= 0 ? at : 1;
        _speed.IsEnabled = presetId != "cut";
    }

    // ---- your designs (Graphics Designer slice 1) -------------------------------------------
    private readonly StackPanel _designChips = new() { Orientation = Orientation.Horizontal, Spacing = 6 };
    private readonly TextBlock _designsEmpty = new() { Text = "No designs yet. New design starts one from blank or from a look.", FontSize = 14, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock _designStatus = new() { FontSize = 14, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap };
    private readonly Button _newDesign = StudioBrushes.AccentButton("New design"), _openDesign = StudioBrushes.GhostButton("Open design"),
        _duplicateDesign = StudioBrushes.GhostButton("Duplicate"), _deleteDesign = StudioBrushes.GhostButton("Delete");
    private string _selectedDesignId = "", _designsSignature = "";
    private bool _designBusy;

    private FrameworkElement BuildDesignsBar()
    {
        var label = new TextBlock { Text = "YOUR DESIGNS", FontSize = 12, CharacterSpacing = 160, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
        var chips = new ScrollViewer { Content = _designChips, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalAlignment = VerticalAlignment.Center };
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        foreach (var button in new[] { _newDesign, _openDesign, _duplicateDesign, _deleteDesign }) { button.FontSize = 14; actions.Children.Add(button); }
        var dataMenu = new MenuFlyout();
        void AddDataCommand(string label, Func<Task> open)
        {
            var item = new MenuFlyoutItem { Text = label };
            item.Click += async (_, _) => await open();
            dataMenu.Items.Add(item);
        }
        AddDataCommand("Data table…", () => ShowDataTableDialogAsync());
        AddDataCommand("Data crawl…", () => ShowCrawlDialogAsync());
        AddDataCommand("Remote feeds…", ShowRemoteFeedsAsync);
        var data = StudioBrushes.GhostButton("Data sources");
        data.Flyout = dataMenu;
        actions.Children.Add(data);
        AutomationProperties.SetName(_openDesign, "Open design"); AutomationProperties.SetName(_duplicateDesign, "Duplicate design");
        AutomationProperties.SetName(_deleteDesign, "Delete design"); AutomationProperties.SetName(_newDesign, "New design");
        ToolTipService.SetToolTip(_openDesign, "Open the selected design in the editor as a private draft. Program is unchanged.");
        ToolTipService.SetToolTip(_newDesign, "Create a graphic, countdown or sports scoreboard, or copy an existing look.");
        var confirm = StudioBrushes.AccentButton("Delete design"); AutomationProperties.SetName(confirm, "Confirm delete design");
        var confirmText = new TextBlock { FontSize = 14, TextWrapping = TextWrapping.Wrap, MaxWidth = 320, Foreground = StudioBrushes.Text };
        var confirmBody = new StackPanel { Spacing = 10 }; confirmBody.Children.Add(confirmText); confirmBody.Children.Add(confirm);
        var flyout = new Flyout { Content = confirmBody };
        flyout.Opening += (_, _) => confirmText.Text = SelectedDesign is { } d ? $"Delete \"{d.Name}\"? This cannot be undone. A design the playlist uses is kept." : "Choose a design first.";
        _deleteDesign.Flyout = flyout;
        confirm.Click += async (_, _) => { flyout.Hide(); await RunDesignAsync(async studio => SelectedDesign is { } d ? await studio.DeleteGraphicsDesignAsync(d.DesignId) : null); };
        _openDesign.Click += async (_, _) => await RunDesignAsync(async studio => SelectedDesign is { } d ? await studio.OpenGraphicsDesignInDesignerAsync(d) : null);
        _duplicateDesign.Click += async (_, _) => await RunDesignAsync(async studio => {
            if (SelectedDesign is not { } d) return null;
            var copy = await studio.DuplicateGraphicsDesignAsync(d);
            if (copy is { Ok: true, Design: { } made }) _selectedDesignId = made.DesignId;
            return copy;
        });
        _newDesign.Click += async (_, _) => await ShowStartDialogAsync();

        var grid = new Grid { ColumnSpacing = 10, RowSpacing = 4 };
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto }); grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.Children.Add(label);
        var listHost = new Grid(); listHost.Children.Add(chips); listHost.Children.Add(_designsEmpty); Grid.SetColumn(listHost, 1); grid.Children.Add(listHost);
        Grid.SetColumn(actions, 2); grid.Children.Add(actions);
        Grid.SetRow(_designStatus, 1); Grid.SetColumnSpan(_designStatus, 3); grid.Children.Add(_designStatus);
        return new Border { Child = grid, Padding = new Thickness(10, 8, 10, 8), CornerRadius = new CornerRadius(8), Background = StudioBrushes.Panel, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1) };
    }

    private GraphicsDesign? SelectedDesign => _library?.Document.Designs.FirstOrDefault(d => d.DesignId == _selectedDesignId);

    private void RefreshDesigns()
    {
        var designs = _library?.Document.Designs ?? [];
        if (designs.All(d => d.DesignId != _selectedDesignId)) _selectedDesignId = designs.FirstOrDefault()?.DesignId ?? "";
        // Chips are rebuilt only when the designs change, never on selection, so a double-click lands on the same chip.
        var signature = string.Join("|", designs.Select(d => d.DesignId + ":" + d.Name + ":" + d.TemplateVersion));
        if (signature != _designsSignature) {
            _designsSignature = signature; _designChips.Children.Clear();
            foreach (var design in designs) {
                var chip = StudioBrushes.GhostButton(design.Name); chip.FontSize = 14; chip.Tag = design.DesignId;
                AutomationProperties.SetName(chip, "Design " + design.Name);
                ToolTipService.SetToolTip(chip, $"{design.Name} · {design.Family} · version {design.TemplateVersion}. Double-click or Open design to edit.");
                chip.Click += (_, _) => { _selectedDesignId = design.DesignId; RefreshDesigns(); };
                chip.DoubleTapped += async (_, _) => { _selectedDesignId = design.DesignId; await RunDesignAsync(async studio => await studio.OpenGraphicsDesignInDesignerAsync(design)); };
                _designChips.Children.Add(chip);
            }
        }
        foreach (var chip in _designChips.Children.OfType<Button>()) {
            var selected = chip.Tag as string == _selectedDesignId;
            chip.BorderBrush = selected ? StudioBrushes.Accent : StudioBrushes.Border; chip.BorderThickness = new Thickness(selected ? 2 : 1);
        }
        _designsEmpty.Visibility = designs.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        _openDesign.IsEnabled = _duplicateDesign.IsEnabled = _deleteDesign.IsEnabled = !_designBusy && SelectedDesign is not null;
        _newDesign.IsEnabled = !_designBusy && _attached is not null;
        _designStatus.Visibility = _designStatus.Text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
    }

    /// <summary>One design operation at a time; its message (success or refusal) lands in the status line.</summary>
    private async Task RunDesignAsync(Func<StudioViewModel, Task<GraphicsDesignResult?>> operation)
    {
        if (_designBusy || _attached is not { } studio) return;
        _designBusy = true; _designStatus.Text = "Working…"; RefreshDesigns();
        try { _designStatus.Text = (await operation(studio))?.Message ?? "Choose a design first."; }
        catch (Exception ex) when (ex is not OutOfMemoryException) { _designStatus.Text = "The design operation failed: " + ex.Message; }
        finally { _designBusy = false; _designsSignature = ""; RefreshDesigns(); }
    }

    private async Task ShowStartDialogAsync()
    {
        if (_designBusy || _attached is not { } studio || XamlRoot is null) return;
        try {
            var dialog = new GraphicsDesignStartDialog(studio) { XamlRoot = XamlRoot, RequestedTheme = ActualTheme };
            await dialog.ShowAsync();
            if (dialog.Result is { } result) _designStatus.Text = result.Message;
        } catch (Exception ex) when (ex is not OutOfMemoryException) { _designStatus.Text = "Could not open New design: " + ex.Message; }
        _designsSignature = ""; RefreshDesigns();
    }

    // ---- bits ------------------------------------------------------------------------------
    private Button KindTile(GraphicsBuilderKind kind)
    {
        // Slice 11: one line per kind (the blurb is the tooltip) so the style strip under it is in view at 1360×768.
        var body = new TextBlock { Text = kind.Label, FontSize = 14, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text };
        var tile = new Button { Content = body, Tag = kind, HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Padding = new Thickness(12, 6, 12, 6), CornerRadius = new CornerRadius(8), Background = StudioBrushes.Panel, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1) };
        ToolTipService.SetToolTip(tile, kind.Blurb); AutomationProperties.SetHelpText(tile, kind.Blurb);
        tile.Click += (_, _) => ChooseKind(kind);
        return tile;
    }
    private static StackPanel Step(string number, string text)
    {
        var step = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        step.Children.Add(new Border { Width = 22, Height = 22, CornerRadius = new CornerRadius(11), Background = StudioBrushes.SurfaceRaised, BorderBrush = StudioBrushes.Accent, BorderThickness = new Thickness(1),
            Child = new TextBlock { Text = number, FontSize = 11, FontFamily = new FontFamily("Consolas"), Foreground = StudioBrushes.Accent, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center } });
        step.Children.Add(new TextBlock { Text = text, FontSize = 11, CharacterSpacing = 160, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center });
        return step;
    }
    private static TextBlock Note(string text) => new() { Text = text, FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap };
    private static string Label(NativeGraphicsTemplateField field)
    {
        var words = field.Id.Replace('-', ' ').Replace('_', ' ');
        return words.Length == 0 ? "Text" : char.ToUpperInvariant(words[0]) + words[1..];
    }
}
