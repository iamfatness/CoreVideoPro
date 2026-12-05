using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Graphics Designer slice 2 (spec mockup D1): the screen a design opens in. Header (back to Your designs,
/// Undo, Save, Save to playlist · F-key, status), the layers panel, the native canvas with snapping and sample-text
/// buttons, and the inspector (Layer / Variables). Every edit goes through the workspace session's private draft
/// (one undo step each; slider drags are one gesture). The decisions live in MediaCore
/// (<see cref="GraphicsDesignerModel"/>, <see cref="GraphicsTemplateEditor"/>, <see cref="GraphicsSnap"/>); this
/// control only lays them out. Editing is paused while a save runs.</summary>
public sealed partial class GraphicsDesignerControl : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsDesignerControl), new PropertyMetadata(null, (d, _) => ((GraphicsDesignerControl)d).Attach()));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    private const double WideBreakpoint = 1500;
    private readonly Grid _root = new() { RowSpacing = 6 }, _body = new() { ColumnSpacing = 8 };
    private readonly GraphicsAuthoringCanvas _canvas = new() { SnapToGuides = true };
    private readonly TextBlock _family = new() { FontSize = 11, CharacterSpacing = 120, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis },
        _designName = new() { FontSize = 16, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis },
        _status = new() { FontSize = 12, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap, MaxLines = 2, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
    private readonly Button _back = StudioBrushes.GhostButton("← Your designs"), _undo = StudioBrushes.GhostButton("Undo"),
        _save = StudioBrushes.AccentButton("Save"), _saveToPlaylist = StudioBrushes.GhostButton("Save to playlist"),
        _useForZoom = StudioBrushes.GhostButton("Use for Zoom lower thirds"),
        _saveToTileNames = StudioBrushes.AccentButton("Save to Tile names");
    // Tile names plates (W3): the Full plate / Compact plate tabs, built once, shown only while the draft is a linked plate.
    private readonly Grid _tileTabs = new() { ColumnSpacing = 6, Visibility = Visibility.Collapsed, Margin = new Thickness(0, 0, 0, 2) };
    private readonly Button _tileFull = StudioBrushes.GhostButton("Full plate"), _tileCompact = StudioBrushes.GhostButton("Compact plate");
    private readonly TextBlock _tileNote = new() { FontSize = 12, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, MaxLines = 2, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
    private string? _tileVariant;
    private readonly ToggleButton _compareOriginal = new() {
        Content = "Compare original", FontSize = 12, MinHeight = 28, Padding = new Thickness(7, 3, 7, 3),
        HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Center
    };
    private readonly StackPanel _samples = new() { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
    private readonly List<Button> _sampleButtons = [];

    private GraphicsWorkspaceSession? _session; private StudioViewModel? _attached;
    private NativeGraphicsPreview? _lastPreview;
    private ColorGradeEditorViewModel? _editor; private IDisposable? _previewOwner; private bool _suspended = true;
    private bool _saving, _loading;

    public GraphicsDesignerControl()
    {
        _root.RowDefinitions.Add(new() { Height = GridLength.Auto }); _root.RowDefinitions.Add(new() { Height = GridLength.Auto }); _root.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        _root.Children.Add(BuildHeader());
        var tileTabs = BuildTileTabs(); Grid.SetRow(tileTabs, 1); _root.Children.Add(tileTabs);
        _body.ColumnDefinitions.Add(new() { Width = new GridLength(240) });
        _body.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        _body.ColumnDefinitions.Add(new() { Width = new GridLength(300) });
        _authorLayers = BuildLayersPanel(); _body.Children.Add(_authorLayers);
        _canvas.PickOperatorField = FocusOperatorFieldForLayer;
        var centre = BuildCentre(); Grid.SetColumn(centre, 1); _body.Children.Add(centre);
        _authorInspector = BuildInspector(); Grid.SetColumn(_authorInspector, 2); _body.Children.Add(_authorInspector);
        _operatorPanel = BuildOperatorPanel(); Grid.SetColumn(_operatorPanel, 2); _body.Children.Add(_operatorPanel);
        Grid.SetRow(_body, 2); _root.Children.Add(_body);
        _root.Background = StudioBrushes.Background; _root.Padding = new Thickness(0, 4, 0, 0);
        Content = _root;
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
        SizeChanged += (_, e) => Reflow(e.NewSize.Width);
    }

    private Grid BuildHeader()
    {
        var header = new Grid { ColumnSpacing = 8 };
        foreach (var width in new[] { GridLength.Auto, GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto }) header.ColumnDefinitions.Add(new() { Width = width });
        CompactButton(_back);
        _back.VerticalAlignment = VerticalAlignment.Center; AutomationProperties.SetName(_back, "Back to Your designs");
        ToolTipService.SetToolTip(_back, "Back to Your designs. Unsaved edits stay in this private draft.");
        _back.Click += (_, _) => { _attached?.ReturnFromGraphicsDesigner(); };
        header.Children.Add(_back);
        var title = new StackPanel { Spacing = 0, VerticalAlignment = VerticalAlignment.Center, MaxWidth = 240 }; title.Children.Add(_family); title.Children.Add(_designName);
        Grid.SetColumn(title, 1); header.Children.Add(title);
        AutomationProperties.SetName(_status, "Design status"); Grid.SetColumn(_status, 2); header.Children.Add(_status);
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 5, VerticalAlignment = VerticalAlignment.Center };
        _save.KeyboardAccelerators.Add(new Microsoft.UI.Xaml.Input.KeyboardAccelerator {
            Key = Windows.System.VirtualKey.S, Modifiers = Windows.System.VirtualKeyModifiers.Control, ScopeOwner = this });
        AutomationProperties.SetAutomationId(_operatorTest, "DesignerTestAsOperator");
        _operatorTest.Click += (_, _) => SetOperatorTest(_session?.OperatorTestActive != true);
        CompactButton(_operatorTest);
        actions.Children.Add(_operatorTest);
        foreach (var button in new[] { _undo, _useForZoom, _saveToPlaylist, _save, _saveToTileNames }) { CompactButton(button); _authorCommands.Children.Add(button); }
        actions.Children.Add(_authorCommands);
        _saveToTileNames.Visibility = Visibility.Collapsed;
        AutomationProperties.SetAutomationId(_saveToTileNames, "DesignerSaveToTileNames"); AutomationProperties.SetName(_saveToTileNames, "Save to Tile names");
        ToolTipService.SetToolTip(_saveToTileNames, "Save this plate, then put both plates (full and compact) on the Tile names row. Plates on air keep their look until you Hide and Show them.");
        _saveToTileNames.Click += async (_, _) => await SaveToTileNamesAsync();
        AutomationProperties.SetName(_undo, "Undo"); AutomationProperties.SetName(_save, "Save design"); AutomationProperties.SetName(_saveToPlaylist, "Save to playlist"); AutomationProperties.SetName(_useForZoom, "Use for Zoom lower thirds");
        AutomationProperties.SetAutomationId(_save, "DesignerSaveDesign");
        ToolTipService.SetToolTip(_undo, "Undo the last change to this draft.");
        ToolTipService.SetToolTip(_save, "Store your edits as the design's next version. Program and Preview are unchanged.");
        ToolTipService.SetToolTip(_saveToPlaylist, "Save, then put this design in the playlist on the F-key shown. Show it from the Studio graphics rail.");
        ToolTipService.SetToolTip(_useForZoom, "Save this design to the Guest row used by Studio, lower-third hotkeys and automation.");
        AutomationProperties.SetName(_playPreview, "Play preview");
        _playPreview.Click += (_, _) => PlayMotion("cycle");
        _undo.KeyboardAccelerators.Add(new Microsoft.UI.Xaml.Input.KeyboardAccelerator {
            Key = Windows.System.VirtualKey.Z, Modifiers = Windows.System.VirtualKeyModifiers.Control, ScopeOwner = _canvas });
        _undo.Click += (_, _) => { if (!_saving) _session?.Undo(); };
        _save.Click += async (_, _) => await SaveAsync(toPlaylist: false);
        _saveToPlaylist.Click += async (_, _) => await SaveAsync(toPlaylist: true);
        _useForZoom.Click += async (_, _) => await SaveAsync(toPlaylist: true, zoomLowerThirds: true);
        Grid.SetColumn(actions, 3); header.Children.Add(actions);
        return header;
    }

    /// <summary>The Full plate / Compact plate tabs (W3). Built once; RefreshTileTabs shows them while the draft is a linked Tile names
    /// plate and restyles the selected one in place.</summary>
    private Grid BuildTileTabs()
    {
        foreach (var width in new[] { GridLength.Auto, GridLength.Auto, new GridLength(1, GridUnitType.Star) }) _tileTabs.ColumnDefinitions.Add(new() { Width = width });
        foreach (var (tab, id, name, variant, tip) in new[] {
            (_tileFull, "DesignerTileVariantFull", "Full plate", GraphicsTileNamesDesigns.FullVariant, "The plate in tiles 180 px tall or more, and in a solo shot's lower third."),
            (_tileCompact, "DesignerTileVariantCompact", "Compact plate", GraphicsTileNamesDesigns.CompactVariant, "The plate in tiles under 180 px tall (none under 90 px). It must be at most 58 px tall.") })
        {
            CompactButton(tab); tab.Background = StudioBrushes.Panel; tab.MinWidth = 112;
            AutomationProperties.SetAutomationId(tab, id); AutomationProperties.SetName(tab, name);
            ToolTipService.SetToolTip(tab, tip);
            tab.Click += async (_, _) => await SwitchTileVariantAsync(variant);
        }
        _tileTabs.Children.Add(_tileFull); Grid.SetColumn(_tileCompact, 1); _tileTabs.Children.Add(_tileCompact);
        _tileNote.Text = "Tile names: one plate per person. Each plate needs a text variable called name; title is optional.";
        Grid.SetColumn(_tileNote, 2); _tileTabs.Children.Add(_tileNote);
        return _tileTabs;
    }

    /// <summary>Shows the tabs only for a linked plate and marks the open one (accent text and border; ItemStatus "Selected" for UI
    /// Automation). In tile mode the save action is Save to Tile names; Save, Save to playlist and Use for Zoom lower thirds are hidden,
    /// because a plate reaches the row only through Save to Tile names.</summary>
    private void RefreshTileTabs()
    {
        var variant = _attached?.TileNamesDesignVariant;
        _tileVariant = variant;
        var tile = variant is not null;
        var shown = tile ? Visibility.Visible : Visibility.Collapsed;
        if (_tileTabs.Visibility != shown) _tileTabs.Visibility = shown;
        if (_saveToTileNames.Visibility != shown) _saveToTileNames.Visibility = shown;
        var others = tile ? Visibility.Collapsed : Visibility.Visible;
        if (_save.Visibility != others) _save.Visibility = others;
        if (_saveToPlaylist.Visibility != others) _saveToPlaylist.Visibility = others;
        if (tile) _useForZoom.Visibility = Visibility.Collapsed;
        foreach (var (tab, id) in new[] { (_tileFull, GraphicsTileNamesDesigns.FullVariant), (_tileCompact, GraphicsTileNamesDesigns.CompactVariant) })
        {
            var on = variant == id;
            tab.Foreground = on ? StudioBrushes.Accent : StudioBrushes.Text;
            tab.BorderBrush = on ? StudioBrushes.Accent : StudioBrushes.Border;
            tab.BorderThickness = new Thickness(on ? 2 : 1);
            AutomationProperties.SetItemStatus(tab, on ? "Selected" : "");
            tab.IsEnabled = !_saving;
        }
        _saveToTileNames.Content = _saving ? "Saving…" : "Save to Tile names";
        _saveToTileNames.IsEnabled = !_saving && _session is { Busy: false, Draft.Declarative: true };
    }

    private async Task SwitchTileVariantAsync(string variant)
    {
        if (_attached is not { } studio || _saving || _tileVariant == variant) return;
        CommitPendingText();
        var result = await studio.SwitchTileNamesDesignAsync(variant);
        if (!result.Ok) Say(result.Message);
        RefreshAll();
    }

    /// <summary>Save to Tile names (W3). The status line shows only the final result (coordinator carry-over c): nothing is written to it
    /// while the save runs (the button reads "Saving…"), so an intermediate "No design changes to save." or "Saving…" never flickers
    /// before a refusal.</summary>
    private async Task SaveToTileNamesAsync()
    {
        if (_attached is not { } studio || _saving) return;
        CommitPendingText();
        _saving = true;
        RefreshAll();
        string message;
        try { message = (await studio.SaveTileNamesDesignAsync()).Message; }
        catch (Exception ex) when (ex is not OutOfMemoryException) { message = "Tile names were not changed: " + ex.Message; }
        finally { _saving = false; _rowsSignature = _inspectorSignature = ""; }
        Say(message);
        RefreshAll();
    }

    private Grid BuildCentre()
    {
        var centre = new Grid { RowSpacing = 4 };
        centre.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) }); centre.RowDefinitions.Add(new() { Height = GridLength.Auto });
        centre.RowDefinitions.Add(new() { Height = GridLength.Auto });
        centre.Children.Add(BuildRehearsalMonitor());
        var bar = new Grid { ColumnSpacing = 6 };
        bar.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); bar.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); bar.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        CompactButton(_playPreview);
        bar.Children.Add(_playPreview);
        bar.ColumnDefinitions.Insert(1, new() { Width = GridLength.Auto });
        var sampleLabel = new TextBlock { Text = "Sample:", FontSize = 12, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
        Grid.SetColumn(sampleLabel, 1); bar.Children.Add(sampleLabel);
        foreach (var (id, label) in GraphicsPreviewSamples.Buttons) {
            var button = StudioBrushes.GhostButton(label); CompactButton(button); button.FontWeight = Microsoft.UI.Text.FontWeights.Normal;
            button.Tag = id;
            button.Click += (_, _) => { if (button.Tag is string sample) _session?.SetPreviewSample(sample); };
            _sampleButtons.Add(button); _samples.Children.Add(button);
        }
        Grid.SetColumn(_samples, 2); bar.Children.Add(_samples);
        AutomationProperties.SetAutomationId(_compareOriginal, "DesignerCompareOriginal");
        AutomationProperties.SetName(_compareOriginal, "Compare original on monitor");
        ToolTipService.SetToolTip(_compareOriginal, "Compare the original look on this monitor. Select again to return to your draft.");
        _compareOriginal.Checked += OnCompareChanged;
        _compareOriginal.Unchecked += OnCompareChanged;
        Grid.SetColumn(_compareOriginal, 3); bar.Children.Add(_compareOriginal);
        bar.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        CompactButton(_motionExpand);
        Grid.SetColumn(_motionExpand, 4); bar.Children.Add(_motionExpand);
        Grid.SetRow(bar, 1); centre.Children.Add(bar);
        var motion = BuildMotionStrip();
        Grid.SetRow(motion, 2); centre.Children.Add(motion);
        return centre;
    }

    private void OnCompareChanged(object sender, RoutedEventArgs args)
    {
        if (_loading || _saving || _session is not { Busy: false, Draft: not null } session) return;
        var original = _compareOriginal.IsChecked == true;
        if (original == session.CompareOriginal) return;
        CommitPendingText();
        session.SetCompare(original);
    }

    private static void CompactButton(Button button)
    {
        button.FontSize = 12;
        button.MinHeight = 28;
        button.Padding = new Thickness(7, 3, 7, 3);
    }

    private static Border Panel(UIElement child) => new() { Background = StudioBrushes.Panel, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8), Padding = new Thickness(8), Child = child };
    private static TextBlock Heading(string text) => new() { Text = text, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.Bold, CharacterSpacing = 80, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };

    private void Reflow(double width)
    {
        var wide = width >= WideBreakpoint;
        _body.ColumnDefinitions[0].Width = new GridLength(_session?.OperatorTestActive == true ? 0 : 210);
        _body.ColumnDefinitions[2].Width = new GridLength(wide ? 272 : 254);

    }

    // ---- lifecycle -------------------------------------------------------------------------
    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach();
        _attached = Studio; _session = Studio.GraphicsWorkspace;
        _canvas.Session = _session; _canvas.GestureEnded += OnCanvasGestureEnded; _variables.Library = Studio.GraphicsLibrary; _variables.Session = _session;
        _session.Changed += OnSessionChanged; _session.PreviewChanged += OnPreviewChanged; _session.EditRefused += OnEditRefused;
        _attached.PropertyChanged += OnStudioProperty; _attached.GraphicsDesignOpened += OnDesignOpened;
        _attached.GraphicsLibrary.Changed += OnLibraryChanged;
        _editor = new("preview:lower-third", "Graphics designer preview", new() { Lut = "none" }) { LiveEditing = false };
        _editor.PropertyChanged += OnEditorProperty;
        RefreshAll(); UpdatePreviewLease();
        OpenRequestedRehearsal();
    }
    private void Detach()
    {
        if (_session is not null) { _session.Changed -= OnSessionChanged; _session.PreviewChanged -= OnPreviewChanged; _session.EditRefused -= OnEditRefused; }
        ClosePrivateTest();
        _pending.Clear();
        if (_motionDrag is not null) EndMotionDrag();
        _motionSignature = _motionPanelSignature = "";
        if (_attached is not null) { _attached.PropertyChanged -= OnStudioProperty; _attached.GraphicsDesignOpened -= OnDesignOpened; _attached.GraphicsLibrary.Changed -= OnLibraryChanged; }
        if (_editor is not null) _editor.PropertyChanged -= OnEditorProperty;
        _canvas.GestureEnded -= OnCanvasGestureEnded; _typingPause?.Stop(); _typed = null;
        _previewOwner?.Dispose(); _previewOwner = null; _lastPreview = null; _canvas.Session = null; _variables.Session = null; _variables.Library = null;
        _session = null; _attached = null; _editor = null; _rowsSignature = _inspectorSignature = "";
    }
    /// <summary>The page holds the private preview only while this is the visible Design surface.</summary>
    public void SuspendPreview()
    {
        var wasActive = !_suspended;
        _suspended = true;
        ClosePrivateTest();
        if (wasActive && _session is { } session) {
            if (session.CompareOriginal) session.SetCompare(false);
            if (session.PreviewSample is GraphicsPreviewSamples.WaitingQuestion or GraphicsPreviewSamples.NoAttribution or GraphicsWorkspaceSession.QueueItemSample) session.SetPreviewSample("current");
        }
        UpdatePreviewLease();
    }
    public void ResumePreview() { _suspended = false; UpdatePreviewLease(); RefreshAll(); }
    private void UpdatePreviewLease()
    {
        if (_editor is null) return;
        if (_session?.Preview is not { } draft) { _previewOwner?.Dispose(); _previewOwner = null; _lastPreview = null; _editor.SetNativeUnavailable("Open a design to preview it."); return; }
        if (_session.PreviewValidation is { Length: > 0 } invalid) { _previewOwner?.Dispose(); _previewOwner = null; _lastPreview = null; _editor.SetNativeUnavailable(invalid); return; }
        if (!_suspended && _attached?.IsOverlaysTab == true) {
            // Text being typed in the inspector previews per keystroke before it is committed (TypedPreview).
            var typed = TypedPreview();
            var preview = (typed ?? draft).ForPreview(_session.PreviewPlay, _session.Palette) with { FitCheck = _fitRequest };
            // Authoring observations and the session's paired notifications can repeat the same draft.
            // Reissuing it would reset the native playback clock before a cycle could finish.
            var replace = RehearsalInstances();
            if (_lastPreview is not { } last || !SamePreview(last, preview) ||
                !LowerThirdPreview.SameRehearsal(_editor.LowerThirdPreview?.RehearsalReplace, replace)) {
                _lastPreview = preview;
                // A drag, a nudge burst or typing keeps the last native frame on screen until the next one is ready
                // (the coordinator's mailbox sends only the newest edit); other edits show the preparing state.
                _editor.SetLowerThirdPreview(new(null, Graphics: preview) { RehearsalReplace = replace }, continuous: _canvas.InGesture || typed is not null);
            }
            _previewOwner ??= _attached.CreateAppearancePreview(_editor);
        } else { _previewOwner?.Dispose(); _previewOwner = null; _lastPreview = null; }
        _canvas.ObservePreview(_editor.Revision, _editor.DisplayedGraphicsRevision);
    }

    // ---- typing ------------------------------------------------------------------------------
    // The inspector's Fixed text box: each keystroke previews live (no draft edit, no undo step, no Changed fan-out); the
    // typed text is committed through the box's own commit (today's validation) as one undo step when a word ends, after a
    // pause (GraphicsTypingUndo), and at Enter, focus loss, a layer change or a save as before.
    private (string Layer, string Text, Func<bool> Commit)? _typed;
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _typingPause;
    private NativeGraphicsDraft? TypedPreview() =>
        _typed is { } t && _pending.IsTracking(t.Commit) && _session is { } session
            ? session.PreviewWithTemplateEdit(s => GraphicsDesignerModel.SetShows(s, t.Layer, null, t.Text)) : null;
    private void Typed(string layer, string before, string text, Func<bool> commit)
    {
        _pending.Track(layer, commit); _typed = (layer, text, commit);
        UpdatePreviewLease();
        if (GraphicsTypingUndo.EndsWord(before, text)) { _typingPause?.Stop(); _pending.Flush(); return; }
        if (_typingPause is null && DispatcherQueue is { } queue) {
            _typingPause = queue.CreateTimer(); _typingPause.Interval = GraphicsTypingUndo.Pause; _typingPause.IsRepeating = false;
            _typingPause.Tick += (_, _) => { if (_typed is { } t && _pending.IsTracking(t.Commit)) _pending.Flush(); };
        }
        _typingPause?.Stop(); _typingPause?.Start();
    }
    private static bool SamePreview(NativeGraphicsPreview left, NativeGraphicsPreview right) =>
        left with { Fields = default, Style = default, Palette = null } == right with { Fields = default, Style = default, Palette = null } &&
        JsonElement.DeepEquals(left.Fields, right.Fields) && JsonElement.DeepEquals(left.Style, right.Style) &&
        GraphicsPalette.SameResolved(left.Palette, right.Palette);

    private void OnEditorProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (_editor is not null && e.PropertyName == nameof(ColorGradeEditorViewModel.NativeSurface)) {
            _canvas.SurfaceState = _editor.NativeSurface;
            _canvas.ObservePreview(_editor.Revision, _editor.DisplayedGraphicsRevision);
        }
    }
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.ActiveTab) or nameof(StudioViewModel.IsOverlaysTab)) UpdatePreviewLease();
        else if (e.PropertyName == nameof(StudioViewModel.DesignerPlaylistRowId)) {
            if (!_saving && _attached?.DesignerPlaylistRowName is { } name) Say(RowEditMessage(name));
            RefreshAll();
        }
        else if (e.PropertyName is nameof(StudioViewModel.GraphicsPlayoutStatus) or nameof(StudioViewModel.OhgShow)) SyncQuestionSamples();
        else if (e.PropertyName == nameof(StudioViewModel.IsGraphicsDesignerVisible)) RefreshAll();
    }
    private void OnLibraryChanged(object? sender, EventArgs e)
    {
        RefreshHeader();
        SyncQuestionSamples();
    }

    private void SyncQuestionSamples()
    {
        if (Visible && _attached is { DesignerPlaylistRowId: { } id } studio)
            _session?.RefreshQuestionSamples(studio.GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == id),
                studio.OhgShow is not null, studio.OhgShow is null ? null : studio.GraphicsPlayout.NextQuestion);
    }
    // Changed accompanies every draft edit; PreviewChanged alone (clock text, a removed cue) only needs the lease,
    // so one edit refreshes once.
    private void OnSessionChanged(object? sender, EventArgs e) { RefreshAll(); UpdatePreviewLease(); }
    // The drag deferred the rows and motion rebuilds (RefreshAll); catch them up once.
    private void OnCanvasGestureEnded(object? sender, EventArgs e) => RefreshAll();
    // Every refused edit (the Designer's own, or a canvas drag on a locked layer) lands in the status line.
    private void OnEditRefused(object? sender, string message) { if (Visible) Say(message); }
    private void OnPreviewChanged(object? sender, EventArgs e) { if (_session?.Draft is null) RefreshAll(); RefreshMotionPlayback(); UpdatePreviewLease(); }
    private readonly GraphicsPendingEdit _pending = new();
    private IReadOnlyCollection<string> _rowIds = [];

    /// <summary>Select a layer, first committing text typed into the inspector for the layer being left.</summary>
    private void SelectLayer(string id) { _pending.Flush(); _session?.SelectLayer(id); }
    private static string RowEditMessage(string rowName) => $"Editing “{rowName}”. Save prepares this look for the row's next Show.";
    private bool? _sceneBeforeRehearsal;

    private void ClosePrivateTest()
    {
        _session?.SetOperatorTest(false);
        if (_sceneBeforeRehearsal is { } previous) {
            _sceneBeforeRehearsal = null;
            SetPreviewScene(previous);
        }
    }

    private void OpenRequestedRehearsal()
    {
        if (_attached?.ConsumeRowRehearsal() != true) return;
        _sceneBeforeRehearsal ??= _previewScene.IsChecked == true;
        SetOperatorTest(true);
        SetPreviewScene(true);
    }
    private void OnDesignOpened(object? sender, EventArgs e)
    {
        // A Save re-opens the saved version of the same design: keep the author's tab and status (the
        // selected layer is carried by the workflow). Any other open starts on the Layer tab.
        if (!_saving) {
            Say(_attached?.TileNamesDesignVariant switch {
                GraphicsTileNamesDesigns.FullVariant => "Full plate open. Your edits stay private until you Save to Tile names.",
                GraphicsTileNamesDesigns.CompactVariant => "Compact plate open. Your edits stay private until you Save to Tile names.",
                _ when _attached?.DesignerPlaylistRowName is { } rowName => RowEditMessage(rowName),
                _ when _attached?.GraphicsDesignFor(_session?.Draft) is null => "Editing a private copy. Save creates a design in Your designs.",
                _ => "Design open. Your edits stay private until you Save." });
            SelectTab(layerTab: true);
        }
        OpenRequestedRehearsal();
        RefreshAll();
    }

    // ---- refresh ---------------------------------------------------------------------------
    private bool Visible => _attached?.IsGraphicsDesignerVisible == true;
    private bool CanEdit => !_saving && _session is { Busy: false, Draft.Declarative: true } && _session.TemplateDocument is not null;

    private void RefreshAll()
    {
        if (_session is null || _loading) return;
        // Text typed for a layer that is no longer selected (picked on the canvas) lands on that layer before the rebuild.
        if (_pending.Owner.Length > 0 && _pending.Owner != _session.SelectedLayerId) _pending.Flush();
        // Hidden (the builder or Cues & automation is the visible surface): no Rows/Inspect work per session
        // change; IsGraphicsDesignerVisible turning on refreshes everything.
        if (!Visible) return;
        // A canvas drag edits one layer's geometry per pointer move. Its rows, motion bars and motion panel
        // are keyed on the document hash, which every move changes, so a full refresh would rebuild them at
        // pointer rate. Mid-drag, only the selected layer's inspector numbers follow (from the rows of the
        // last full refresh: a drag never adds, removes or renames a layer); the drag's end refreshes all.
        if (_canvas.InGesture) {
            _loading = true;
            try { RefreshInspector(_rows); } finally { _loading = false; }
            return;
        }
        _loading = true;
        try {
            var rows = CurrentRows();
            // The inspector always shows a layer: keep the selection, else a layer an Undo restored, else the front-most.
            if (Visible && !_saving && !_session.Busy && GraphicsDesignerModel.SelectionAfter(_rowIds, rows, _session.SelectedLayerId) is { } keep && keep != _session.SelectedLayerId)
                _session.SelectLayer(keep);
            _rowIds = rows.Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
            RefreshHeader(); RefreshRows(rows); RefreshInspector(rows); RefreshSamples();
            _compareOriginal.IsEnabled = CanEdit;
            _compareOriginal.IsChecked = _session.CompareOriginal;
            _compareOriginal.Content = _session.CompareOriginal ? "Viewing original" : "Compare original";
            RefreshMotionStrip(); RefreshMotionPanel(rows);
            _canvas.IsEnabled = !_saving;
            if (_variablesScroll.Visibility == Visibility.Visible) _variables.Refresh();
            _variablesScroll.IsEnabled = !_saving;
            RefreshOperatorTest();
        } finally { _loading = false; }
    }

    private void RefreshHeader()
    {
        if (_session is null) return;
        var draft = _session.Draft; var design = _attached?.GraphicsDesignFor(draft);
        var family = _session.Template?.Family ?? design?.Family ?? "";
        _family.Text = (family.Length == 0 ? "GRAPHIC" : family.Replace('-', ' ').ToUpperInvariant()) + " · DRAFT";
        _designName.Text = design?.Name ?? _session.Template?.Name ?? "No design open";
        var rowEditing = _attached?.DesignerPlaylistRowId is not null;
        AutomationProperties.SetName(_save, rowEditing ? "Save to row" : "Save design");
        var returnLabel = _attached?.RehearsalBackLabel;
        _back.Content = "← " + (returnLabel ?? (rowEditing ? "Back to row" : "Your designs"));
        AutomationProperties.SetName(_back, returnLabel ?? (rowEditing ? "Back to row" : "Back to Your designs"));
        var hotkey = design is not null && _attached is { } studio ? studio.GraphicsDesignPlaylistHotkey(design) : "";
        _saveToPlaylist.Content = _saving ? "Saving…" : hotkey.Length > 0 ? "Save to playlist · " + hotkey : "Save to playlist";
        _save.Content = rowEditing ? "Save to row" : design is null ? "Save as new design" : "Save design";
        if (rowEditing && _attached?.DesignerPlaylistRowName is { } rowName) _designName.Text = rowName;
        ToolTipService.SetToolTip(_save, rowEditing ? "Save this look to the open playlist row for its next Show." : "Save the design to this show.");
        ToolTipService.SetToolTip(_back, returnLabel ?? (rowEditing ? "Return to this graphic in the builder." : "Return to Your designs."));
        _save.IsEnabled = _saveToPlaylist.IsEnabled = _useForZoom.IsEnabled = !_saving && _session is { Busy: false, Draft.Declarative: true };
        _useForZoom.Visibility = family == "lower-third" ? Visibility.Visible : Visibility.Collapsed;
        RefreshTileTabs();
        if (rowEditing) {
            _saveToPlaylist.Visibility = Visibility.Collapsed;
            _useForZoom.Visibility = Visibility.Collapsed;
        }
        _undo.IsEnabled = !_saving && _session is { Busy: false, CanUndo: true };
        _back.IsEnabled = !_saving;
        _playPreview.IsEnabled = CanEdit;
        ToolTipService.SetToolTip(_status, _status.Text.Length == 0 ? null : _status.Text);
    }

    private void RefreshSamples()
    {
        if (_session is null) return;
        SyncQuestionSamples();
        var choices = _session.HasQuestionSamples ? GraphicsPreviewSamples.QuestionButtons : GraphicsPreviewSamples.Buttons;
        for (var i = 0; i < choices.Count; i++) {
            var (id, label) = choices[i];
            var button = _sampleButtons[i];
            button.Tag = id;
            button.Content = label;
            AutomationProperties.SetName(button, label);
            AutomationProperties.SetAutomationId(button, id switch {
                GraphicsPreviewSamples.WaitingQuestion => "DesignerSampleLongestWaiting",
                GraphicsPreviewSamples.NoAttribution => "DesignerSampleNoAttribution",
                "current" => "DesignerSampleCurrent",
                "blank" => "DesignerSampleEmptyTitle",
                _ => "DesignerSampleLongestName"
            });
            var unavailable = id == GraphicsPreviewSamples.WaitingQuestion && !_session.HasWaitingSample;
            var help = unavailable ? GraphicsPreviewSamples.NoWaitingQuestion : "";
            AutomationProperties.SetHelpText(button, help);
            ToolTipService.SetToolTip(button, unavailable ? help : null);
            var on = _session.PreviewSample == id;
            button.BorderBrush = on ? StudioBrushes.Accent : StudioBrushes.Border;
            button.Foreground = on ? StudioBrushes.Accent : StudioBrushes.Text;
            button.IsEnabled = !_saving && _session.Draft is not null && !unavailable;
        }
        var tip = _session.HasQuestionSamples
            ? (_session.HasWaitingSample ? "Preview questions on this monitor. Current question returns to your draft." : GraphicsPreviewSamples.NoWaitingQuestion)
            : "Preview this look with sample text. Typical returns to your draft.";
        ToolTipService.SetToolTip(_samples, tip);
    }

    /// <summary>Show a message in the header status line (edit refusals, save results, moves).</summary>
    private void Say(string message) { _status.Text = message; ToolTipService.SetToolTip(_status, message.Length == 0 ? null : message); }

    // ---- edits -----------------------------------------------------------------------------
    /// <summary>One private template edit: the change plus draft values matched to the edited variables (an added clock or
    /// image variable gets its default). A refusal leaves the draft untouched and lands in the status line.</summary>
    private bool Apply(Func<NativeGraphicsScratch, NativeGraphicsScratch> change, string? select = null, string? done = null)
    {
        if (_session is not { } session) return false;
        if (_saving) { Say("Editing is paused while the design saves."); return false; }
        var refusal = session.EditTemplateSynced(change);
        if (refusal.Length > 0) { Say(refusal); return false; }
        if (select is not null) SelectLayer(select);
        if (done is not null) Say(done);
        return true;
    }

    /// <summary>Numbers go through the session so a variable-bound one edits the draft value; a refusal lands in the status line.</summary>
    private void SetNumbers(string id, IReadOnlyDictionary<string, double> values)
    {
        if (_session is not { } session) return;
        if (_saving) { Say("Editing is paused while the design saves."); return; }
        session.SetLayerNumbers(id, values); // a refusal reaches the status line through EditRefused
    }

    private async Task SaveAsync(bool toPlaylist, bool zoomLowerThirds = false)
    {
        if (_attached is not { } studio || _saving) return;
        CommitPendingText();
        _saving = true;
        Say((zoomLowerThirds ? "Saving the design and making it the Zoom lower third…" : toPlaylist ? "Saving the design and adding it to the playlist…" : "Saving the design…") + " Editing is paused until it finishes.");
        RefreshAll();
        try {
            var result = zoomLowerThirds ? await studio.UseGraphicsDesignForZoomLowerThirdsAsync() : toPlaylist ? await studio.SaveGraphicsDesignToPlaylistAsync() : await studio.SaveGraphicsDesignAsync();
            Say(result.Message);
        } catch (Exception ex) when (ex is not OutOfMemoryException) { Say("The design was not saved: " + ex.Message); }
        finally { _saving = false; _rowsSignature = _inspectorSignature = ""; RefreshAll(); }
    }
}
