using System.Security.Cryptography;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.System;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>What the tile does for a key press while it has focus.</summary>
internal enum GraphicsRailTileKey { None, Toggle, Cue, Edit }

/// <summary>The tile's behaviour without any XAML (so it runs headless in tests): which gesture does what, the operator-path calls, the
/// inline edit's commit rules and the words the tile and its automation name say. Every action goes through the same operator path
/// the rail's buttons and hotkeys use (<c>GraphicsPlayoutActions.InvokeFromOperatorAsync</c>); a save goes through the host's
/// EDIT save path. Nothing here sends a Program-targeted command except an explicit Show / Hide / Update gesture.</summary>
internal sealed class GraphicsRailTileBehavior
{
    /// <summary>Runs an action id with its args on the operator path (the host binds <c>InvokeFromOperatorAsync(studio, root, ...)</c>).</summary>
    public Func<string, object?[], Task<ControlInvokeResult>>? Invoke { get; set; }
    /// <summary>The host's EDIT save path: (rowId, fieldId, text). Saving updates the row and its cued copy; Program waits for Update.</summary>
    public Func<string, string, string, Task>? SaveField { get; set; }

    public static GraphicsRailTileKey KeyFor(VirtualKey key, bool ctrl) => key switch
    {
        VirtualKey.Enter or VirtualKey.Space when !ctrl => GraphicsRailTileKey.Toggle,
        VirtualKey.F when ctrl => GraphicsRailTileKey.Cue,
        VirtualKey.F2 => GraphicsRailTileKey.Edit,
        _ => GraphicsRailTileKey.None,
    };

    /// <summary>A click: Show / Hide, or Cue with Ctrl.</summary>
    public Task ClickAsync(string rowId, bool ctrl) => ctrl ? CueAsync(rowId) : ToggleAsync(rowId);
    public Task ToggleAsync(string rowId) => Run(GraphicsPlayoutActions.RowToggle, rowId);
    public Task CueAsync(string rowId) => Run(GraphicsPlayoutActions.ToPreview, rowId);
    public Task UpdateAsync(string rowId) => Run(GraphicsPlayoutActions.RowUpdate, rowId);
    public Task RemoveCueAsync(string rowId) => Run(GraphicsPlayoutActions.PreviewRemove, GraphicsPlayoutService.InstanceIdFor(rowId, ""));

    private async Task Run(string actionId, string arg) { if (Invoke is { } invoke) await invoke(actionId, [arg]); }

    /// <summary>The first typeable field is the one the tile edits inline; null when the row has none (the pencil is then hidden).</summary>
    public static GraphicsRowTypeableField? FirstEditable(IReadOnlyList<GraphicsRowTypeableField>? typeable) => typeable is { Count: > 0 } ? typeable[0] : null;

    /// <summary>Enter on the inline box: saves when the text changed (trimmed to the field's limit), else does nothing. Returns whether a save ran.</summary>
    public async Task<bool> CommitEditAsync(string rowId, GraphicsRowTypeableField field, string current, string typed)
    {
        var text = field.MaxLength is { } max && typed.Length > max ? typed[..max] : typed;
        if (text == current || SaveField is not { } save) return false;
        await save(rowId, field.Id, text);
        return true;
    }

    /// <summary>The state in words, for the tile's line and its automation name.</summary>
    public static string StateWords(GraphicsTileTally tally)
    {
        var words = tally.Kind switch
        {
            GraphicsTileTallyKind.OnAir => "on air",
            GraphicsTileTallyKind.Cued => "cued",
            GraphicsTileTallyKind.Armed => "armed",
            GraphicsTileTallyKind.Held => "held",
            _ => "off air",
        };
        if (tally.Changed) words += ", changed";
        if (tally.Pending) words += ", working";
        return words;
    }

    public static string AutomationName(GraphicsPlaylistRow row, GraphicsTileTally tally, string hotkey) =>
        $"{row.Name}, {StateWords(tally)}, {(hotkey.Length == 0 ? "no hotkey" : hotkey)}";

    /// <summary>The line under the name: the core's refusal verbatim, else time on air / "hides in Ns", else the state words.</summary>
    public static string StateLine(GraphicsTileTally tally)
    {
        if (tally.Refusal.Length > 0) return tally.Refusal;
        if (tally.Kind is GraphicsTileTallyKind.OnAir or GraphicsTileTallyKind.Held && tally.AirTime.Length > 0)
            return tally.HidesIn.Length > 0 ? tally.AirTime + " · " + tally.HidesIn : tally.AirTime;
        return StateWords(tally);
    }

    /// <summary>What forces a rebuild of the tile's elements: the row and its kind, whether it has an inline field. A tally, name, hotkey
    /// or picture change is written in place and never changes this key.</summary>
    public static string StructureKey(GraphicsPlaylistRow row, IReadOnlyList<GraphicsRowTypeableField>? typeable) =>
        $"{row.Id}:{row.Kind}:{FirstEditable(typeable)?.Id}";

    /// <summary>The kind label shown as an honest placeholder when the core has no picture.</summary>
    public static string PlaceholderOf(GraphicsPlaylistRow row) =>
        row.Kind switch { GraphicsPlaylistRow.WebPage => "WEB", GraphicsPlaylistRow.Caption => "CC", GraphicsPlaylistRow.TileNames => "TILES", _ => "" };
}

/// <summary>The rail's picture tile (Direction A): the graphic as its real thumbnail with real text, a red / green / amber tally border, the
/// F-key tag, click = Show / Hide, Ctrl+click or Ctrl+F = Cue, an inline edit over the name strip. Built in code once per
/// <see cref="GraphicsRailTileBehavior.StructureKey"/>; <see cref="Bind"/> writes into the existing elements (winui-crash-class-0xc000027b.md:
/// keyed in-place updates, UI thread only). The row menu (right-click, Menu key) is the host's: it attaches the existing row menu builder
/// to this tile with <c>ContextMenuRenderer.Attach</c>. The host sets <see cref="Behavior"/> and sets it to null on detach (Studio = null).</summary>
internal sealed class GraphicsRailTile : UserControl
{
    private readonly Border _frame = new() { CornerRadius = new CornerRadius(GraphicsRailLook.TileRadius), BorderThickness = new Thickness(GraphicsRailLook.TileTallyThickness), Background = StudioBrushes.Surface };
    private GraphicsRailTileBehavior? _behavior;
    private string _structure = "";
    private GraphicsPlaylistRow _row = new();
    private GraphicsTileTally _tally = new(GraphicsTileTallyKind.None, false, "", "", false, "");
    private GraphicsRowTypeableField? _field;
    private byte[]? _pictureShown;
    private bool _editing;

    // Elements of the current structure.
    private Grid _picture = null!;
    private Image _image = null!;
    private TextBlock _placeholder = null!, _hotkeyText = null!, _time = null!, _name = null!, _state = null!, _sample = null!;
    private Border _hotkeyTag = null!, _timeChip = null!, _sampleChip = null!;
    private Button _remove = null!, _edit = null!, _update = null!;
    private TextBox _editBox = null!;
    private StackPanel _strip = null!;

    public GraphicsRailTile() { IsTabStop = true; UseSystemFocusVisuals = true; Content = _frame; KeyDown += OnKeyDown; Tapped += OnTapped; }

    /// <summary>The host's operator-path and save hooks; null (Studio = null) leaves every gesture inert.</summary>
    public GraphicsRailTileBehavior? Behavior { get => _behavior; set => _behavior = value; }
    public string RowId => _row.Id;
    internal bool IsEditing => _editing;
    /// <summary>The child element objects, for the probe's proof that a state-only change rebuilt nothing.</summary>
    internal IReadOnlyList<object> ElementsForProbe => [_picture, _image, _placeholder, _hotkeyTag, _timeChip, _sampleChip, _remove, _edit, _update, _editBox, _strip, _name, _state];

    public void Bind(GraphicsPlaylistRow row, GraphicsTileTally tally, byte[]? picture, bool sample, IReadOnlyList<GraphicsRowTypeableField>? typeable = null)
    {
        var key = GraphicsRailTileBehavior.StructureKey(row, typeable);
        if (key != _structure) { Rebuild(row, typeable); _structure = key; }
        _row = row; _tally = tally;
        WriteState(sample);
        WritePicture(picture);
    }

    private void Rebuild(GraphicsPlaylistRow row, IReadOnlyList<GraphicsRowTypeableField>? typeable)
    {
        _field = GraphicsRailTileBehavior.FirstEditable(typeable);
        _editing = false; _pictureShown = null;
        _picture = new Grid { Background = StudioBrushes.Field, CornerRadius = new CornerRadius(GraphicsRailLook.TileRadius - GraphicsRailLook.TileTallyThickness, GraphicsRailLook.TileRadius - GraphicsRailLook.TileTallyThickness, 0, 0), Tag = "rail-tile-picture", MinHeight = 56 };
        _image = new Image { Stretch = Stretch.Uniform, Tag = "rail-tile-image" };
        _placeholder = new TextBlock { FontSize = GraphicsRailLook.BadgeSize, FontFamily = StudioBrushes.Mono, CharacterSpacing = 120, Foreground = StudioBrushes.Muted, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, IsHitTestVisible = false };
        _hotkeyText = new TextBlock { FontSize = 10, FontFamily = StudioBrushes.Mono, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text };
        _hotkeyTag = Chip(_hotkeyText, HorizontalAlignment.Left, VerticalAlignment.Top, "row-hotkey");
        _time = new TextBlock { FontSize = 10, FontFamily = StudioBrushes.Mono, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.AirText };
        _timeChip = Chip(_time, HorizontalAlignment.Left, VerticalAlignment.Bottom, "rail-tile-time");
        _sample = new TextBlock { Text = "Sample", FontSize = GraphicsRailLook.BadgeSize, Foreground = StudioBrushes.Muted };
        _sampleChip = Chip(_sample, HorizontalAlignment.Right, VerticalAlignment.Bottom, "rail-tile-sample");
        _sampleChip.Visibility = Visibility.Collapsed;
        _remove = GraphicsRailLook.IconButton("✕"); _remove.Tag = "rail-tile-remove-cue"; _remove.Width = 22; _remove.MinHeight = 22; _remove.Height = 22;
        _remove.Click += async (_, _) => { if (_behavior is { } b) await b.RemoveCueAsync(_row.Id); };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_remove, "Remove cue: " + row.Name);
        _edit = GraphicsRailLook.IconButton("✎"); _edit.Tag = "rail-tile-edit"; _edit.Width = 22; _edit.MinHeight = 22; _edit.Height = 22;
        _edit.Click += (_, _) => BeginEdit();
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_edit, "Edit text: " + row.Name);
        _edit.Visibility = _field is null ? Visibility.Collapsed : Visibility.Visible;
        var corner = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(0, 4, 4, 0) };
        corner.Children.Add(_edit); corner.Children.Add(_remove);
        _update = GraphicsRailLook.Fill(GraphicsRailLook.Button(GraphicsOperateWords.Update), StudioBrushes.Pending); _update.Tag = "rail-tile-update";
        _update.MinHeight = 22; _update.Padding = new Thickness(8, 1, 8, 2); _update.FontSize = GraphicsRailLook.SecondarySize; _update.HorizontalAlignment = HorizontalAlignment.Right; _update.VerticalAlignment = VerticalAlignment.Bottom; _update.Margin = new Thickness(0, 0, 4, 4);
        _update.Click += async (_, _) => { if (_behavior is { } b) await b.UpdateAsync(_row.Id); };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_update, "Update on air: " + row.Name);
        foreach (var child in new UIElement[] { _placeholder, _image, _hotkeyTag, _timeChip, _sampleChip, corner, _update }) _picture.Children.Add(child);

        _name = new TextBlock { FontSize = GraphicsRailLook.TileNameSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis };
        _state = new TextBlock { FontSize = GraphicsRailLook.TileStateSize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis };
        _strip = new StackPanel { Padding = new Thickness(8, 5, 8, 6), Tag = "rail-tile-name-strip" };
        _strip.Children.Add(_name); _strip.Children.Add(_state);
        _editBox = new TextBox { FontSize = GraphicsRailLook.TileNameSize, Visibility = Visibility.Collapsed, MinHeight = 28, Margin = new Thickness(4), Tag = "rail-tile-edit-box" };
        if (_field is { } field)
        {
            if (field.MaxLength is { } max) _editBox.MaxLength = max;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_editBox, field.Label + ": " + row.Name);
        }
        _editBox.KeyDown += OnEditKey;
        _editBox.LostFocus += (_, _) => { if (_editing) EndEdit(); }; // leaving the box without Enter cancels: nothing typed is saved silently
        var strip = new Grid();
        strip.Children.Add(_strip); strip.Children.Add(_editBox);
        var layout = new Grid();
        layout.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        layout.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        Grid.SetRow(strip, 1);
        layout.Children.Add(_picture); layout.Children.Add(strip);
        _frame.Child = layout;
        _picture.SizeChanged += (_, e) => { var h = Math.Round(e.NewSize.Width * 9 / 16); if (e.NewSize.Width > 0 && Math.Abs(_picture.Height - h) > 0.5 || double.IsNaN(_picture.Height)) _picture.Height = Math.Max(56, h); };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(this, "rail-tile-" + row.Id);
    }

    private static Border Chip(UIElement child, HorizontalAlignment h, VerticalAlignment v, string tag) => new()
    {
        Tag = tag, Background = new SolidColorBrush(Windows.UI.Color.FromArgb(0xE6, 0x0A, 0x0B, 0x0C)), CornerRadius = new CornerRadius(4), Padding = new Thickness(4, 1, 5, 2),
        HorizontalAlignment = h, VerticalAlignment = v, Margin = new Thickness(4), IsHitTestVisible = false, Child = child,
    };

    private void WriteState(bool sample)
    {
        var hotkey = _row.Hotkey;
        SetText(_name, _row.Name);
        SetText(_hotkeyText, hotkey); SetVisible(_hotkeyTag, hotkey.Length > 0);
        var line = GraphicsRailTileBehavior.StateLine(_tally);
        SetText(_state, line);
        _state.Foreground = _tally.Refusal.Length > 0 ? StudioBrushes.Pending : _tally.Kind == GraphicsTileTallyKind.OnAir ? StudioBrushes.AirText : StudioBrushes.Muted;
        var onProgram = _tally.Kind is GraphicsTileTallyKind.OnAir or GraphicsTileTallyKind.Held && _tally.AirTime.Length > 0;
        SetText(_time, _tally.HidesIn.Length > 0 ? _tally.AirTime + " · " + _tally.HidesIn : _tally.AirTime); SetVisible(_timeChip, onProgram);
        SetVisible(_sampleChip, sample);
        SetVisible(_update, _tally.Changed);
        SetVisible(_remove, _tally.Kind == GraphicsTileTallyKind.Cued);
        var border = GraphicsRailLook.TallyBorder(_tally.Kind);
        if (!ReferenceEquals(_frame.BorderBrush, border)) _frame.BorderBrush = border;
        var name = GraphicsRailTileBehavior.AutomationName(_row, _tally, hotkey);
        if (Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(this) != name) Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(this, name);
        var placeholder = GraphicsRailTileBehavior.PlaceholderOf(_row);
        SetText(_placeholder, _pictureShown is null ? placeholder : "");
        _edit.IsEnabled = _remove.IsEnabled = _update.IsEnabled = !_tally.Pending;
    }

    private static void SetText(TextBlock block, string text) { if (block.Text != text) block.Text = text; }
    private static void SetVisible(UIElement element, bool visible) { var wanted = visible ? Visibility.Visible : Visibility.Collapsed; if (element.Visibility != wanted) element.Visibility = wanted; }

    /// <summary>Writes the picture only when the bytes object changed. No bytes keeps the last picture (the next one replaces it) unless the
    /// row never had one: then the placeholder (WEB / CC / TILES or the empty well) shows, never a blank or an invented picture.</summary>
    private void WritePicture(byte[]? picture)
    {
        if (picture is null || ReferenceEquals(picture, _pictureShown)) return;
        var key = "tile:" + Convert.ToHexString(SHA1.HashData(picture));
        var shown = _structure;
        _ = LoadAsync();

        async Task LoadAsync()
        {
            try
            {
                var bitmap = await GraphicsThumbnailImageCache.Shared.GetAsync(key, picture);
                if (bitmap is null || shown != _structure) return;
                _image.Source = bitmap; _pictureShown = picture; _placeholder.Text = "";
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { /* undecodable: the placeholder stays */ }
        }
    }

    // ---- gestures -----------------------------------------------------------------------------------------------------
    private static bool CtrlDown() => Microsoft.UI.Input.InputKeyboardSource.GetKeyStateForCurrentThread(VirtualKey.Control).HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down);

    private void OnTapped(object sender, TappedRoutedEventArgs e)
    {
        if (_editing || InsideInteractive(e.OriginalSource as DependencyObject)) return;
        Focus(FocusState.Pointer);
        if (_behavior is { } b) _ = b.ClickAsync(_row.Id, CtrlDown());
        e.Handled = true;
    }

    private bool InsideInteractive(DependencyObject? node)
    {
        for (; node is not null && !ReferenceEquals(node, this); node = VisualTreeHelper.GetParent(node))
            if (node is ButtonBase or TextBox) return true;
        return false;
    }

    private void OnKeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (_editing || e.OriginalSource is TextBox) return;
        var action = GraphicsRailTileBehavior.KeyFor(e.Key, CtrlDown());
        // Enter and Space on an inner button belong to that button.
        if (action == GraphicsRailTileKey.Toggle && e.OriginalSource is ButtonBase) return;
        switch (action)
        {
            case GraphicsRailTileKey.Toggle: if (_behavior is { } t) _ = t.ToggleAsync(_row.Id); break;
            case GraphicsRailTileKey.Cue: if (_behavior is { } c) _ = c.CueAsync(_row.Id); break;
            case GraphicsRailTileKey.Edit: if (_field is null) return; BeginEdit(); break;
            default: return;
        }
        e.Handled = true;
    }

    // ---- inline edit --------------------------------------------------------------------------------------------------
    private void BeginEdit()
    {
        if (_field is null || _editing) return;
        _editing = true;
        _editBox.Text = GraphicsRowFields.Text(_row, _field.Id);
        _strip.Visibility = Visibility.Collapsed; _editBox.Visibility = Visibility.Visible;
        _editBox.Focus(FocusState.Keyboard); _editBox.SelectAll();
    }

    private void EndEdit()
    {
        _editing = false;
        _editBox.Visibility = Visibility.Collapsed; _strip.Visibility = Visibility.Visible;
    }

    private async void OnEditKey(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == VirtualKey.Escape) { e.Handled = true; EndEdit(); Focus(FocusState.Keyboard); return; }
        if (e.Key != VirtualKey.Enter || _field is not { } field || _behavior is not { } behavior) return;
        e.Handled = true;
        var typed = _editBox.Text; var rowId = _row.Id; var current = GraphicsRowFields.Text(_row, field.Id);
        EndEdit(); Focus(FocusState.Keyboard);
        try { await behavior.CommitEditAsync(rowId, field, current, typed); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { SetText(_state, "Could not save: " + ex.Message); }
    }
}
