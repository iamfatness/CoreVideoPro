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

/// <summary>Remove cue where a cued row lives (fix round 1, C1): the tile, the BRANDING switch, the DATA card and FOR THIS SHOT's names line
/// all read the same cued ids and send the same removes, with the same automation name.</summary>
internal static class GraphicsRailCues
{
    /// <summary>The operator cues of a row (a tie preview, the core's own, has none to remove).</summary>
    public static IReadOnlyList<string> CuedIds(GraphicsStripState strip, string rowId) =>
        [.. strip.OnPreview.Where(i => i.RowId == rowId && !i.WithScene).Select(i => i.InstanceId).Distinct(StringComparer.Ordinal)];

    public static string RemoveName(GraphicsPlaylistRow row) => GraphicsOperateWords.RemoveCue + ": " + row.Name;

    /// <summary>Sends a remove per id; every id is tried, and the first failure is the answer ("" when all were accepted).</summary>
    public static async Task<string> RemoveAsync(Func<string, object?[], Task<ControlInvokeResult>>? invoke, IReadOnlyList<string> ids)
    {
        if (invoke is null) return "The rail is not attached.";
        var failure = "";
        foreach (var id in ids)
        {
            try
            {
                var result = await invoke(GraphicsPlayoutActions.PreviewRemove, [id]);
                if (!result.Ok && failure.Length == 0) failure = result.Error ?? "The cue could not be removed.";
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { if (failure.Length == 0) failure = ex.Message; }
        }
        return failure;
    }
}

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
    /// <summary>Returns null on success, else the reason it failed (shown on the tile until the operator acts again).</summary>
    public Func<string, string, string, Task<string?>>? SaveField { get; set; }
    /// <summary>The row's cued instance ids from the playout strip (a person-specific or grouped cue has several), for the cue's remove button.</summary>
    public Func<string, IReadOnlyList<string>>? CuedInstanceIds { get; set; }
    /// <summary>What is already in flight on the row (a hotkey, Companion, the menu or this tile started it): <see cref="PendingShow"/> while a
    /// Show is pending, <see cref="PendingOther"/> for any other change (a Hide, an Update, a cue), "" when nothing is. Only a repeat of the same
    /// intent is blocked: a toggle during a pending Show goes out as is and means Hide once the Show settles (P1, the same as the F-key);
    /// anything else while the row is pending sends nothing. The host binds it from the playout (<c>ShowsPending</c> / <c>IsRowPending</c>).</summary>
    public Func<string, string>? PendingIntent { get; set; }
    public const string PendingShow = "show", PendingOther = "other";
    /// <summary>Whether the row is on Program now (the host binds it from the strip): a toggle on an on-air row is a Hide.</summary>
    public Func<string, bool>? OnProgram { get; set; }

    // Final review I4: a press the tile cannot act on now is never silent; it is queued as the hide-after-show or answered here.
    public const string StillApplyingNotice = "Still applying the last press: press again when it finishes.";
    public const string StillHidingNotice = "Still hiding: press again to show.";
    public const string HiddenPressAgainNotice = "Hidden. Your second press was not sent: press again to show.";
    public const string QueuedNotSentSuffix = " Your second press was not sent.";

    private readonly Dictionary<string, string> _notices = new(StringComparer.Ordinal);
    private readonly HashSet<string> _inFlight = new(StringComparer.Ordinal);
    /// <summary>Rows with a toggle queued behind their own in-flight Show (fix round 1, I1): sent once that Show settles, at most one per row.</summary>
    private readonly HashSet<string> _queued = new(StringComparer.Ordinal);
    public bool IsQueued(string rowId) => _queued.Contains(rowId);
    /// <summary>The last failure for a row (an operator-path refusal or a failed save), "" when none. Kept until that row's next operator action.</summary>
    public string NoticeFor(string rowId) => _notices.TryGetValue(rowId, out var text) ? text : "";
    public void SetNotice(string rowId, string text) { if (text.Length == 0) _notices.Remove(rowId); else _notices[rowId] = text; }

    public static GraphicsRailTileKey KeyFor(VirtualKey key, bool ctrl) => key switch
    {
        VirtualKey.Enter or VirtualKey.Space when !ctrl => GraphicsRailTileKey.Toggle,
        VirtualKey.F when ctrl => GraphicsRailTileKey.Cue,
        VirtualKey.F2 => GraphicsRailTileKey.Edit,
        _ => GraphicsRailTileKey.None,
    };

    /// <summary>A click: Show / Hide, or Cue with Ctrl.</summary>
    public Task ClickAsync(string rowId, bool ctrl) => ctrl ? CueAsync(rowId) : ToggleAsync(rowId);
    public Task ToggleAsync(string rowId) => Run(GraphicsPlayoutActions.RowToggle, rowId, toggle: true);
    public Task CueAsync(string rowId) => Run(GraphicsPlayoutActions.ToPreview, rowId);
    public Task UpdateAsync(string rowId) => Run(GraphicsPlayoutActions.RowUpdate, rowId);
    /// <summary>Removes every cued instance of the row. The notice is cleared once, before the first id; a later id that succeeds never wipes an
    /// earlier id's failure (the first failure stays as the row's notice).</summary>
    public async Task RemoveCueAsync(string rowId)
    {
        var ids = CuedInstanceIds?.Invoke(rowId) ?? [];
        if (ids.Count == 0 || Invoke is null) return;
        if (Pending(rowId).Length > 0 || _inFlight.Contains(rowId)) { SetNotice(rowId, StillApplyingNotice); return; }
        SetNotice(rowId, "");
        var failure = "";
        foreach (var id in ids)
        {
            await Run(GraphicsPlayoutActions.PreviewRemove, id, rowId, clearNotice: false);
            if (failure.Length == 0) failure = NoticeFor(rowId);
        }
        SetNotice(rowId, failure);
    }

    /// <summary>A held key repeats KeyDown: only the first press of Show / Hide / Cue acts (a repeat would flip Program again and again).</summary>
    public static bool ShouldAct(GraphicsRailTileKey key, bool wasKeyDown) => key != GraphicsRailTileKey.None && !wasKeyDown;

    /// <summary>The automation Toggle state: on while the row is on Program.</summary>
    public static Microsoft.UI.Xaml.Automation.ToggleState ToggleStateOf(GraphicsTileTally tally) =>
        tally.Kind == GraphicsTileTallyKind.OnAir ? Microsoft.UI.Xaml.Automation.ToggleState.On : Microsoft.UI.Xaml.Automation.ToggleState.Off;

    /// <summary>One operator action. A press while the same row's previous action is still in flight is ignored (no second command). A
    /// failure is kept as the row's notice, never thrown away; the next action clears it.</summary>
    private string Pending(string rowId) => PendingIntent?.Invoke(rowId) ?? "";

    private readonly HashSet<string> _inFlightToggle = new(StringComparer.Ordinal);
    /// <summary>Rows whose in-flight toggle is a Hide (the row was on Program at the press).</summary>
    private readonly HashSet<string> _inFlightHide = new(StringComparer.Ordinal);

    private async Task Run(string actionId, string arg, string? rowId = null, bool clearNotice = true, bool toggle = false, object?[]? args = null)
    {
        rowId ??= arg;
        // Only a toggle during a pending Show passes the gate (it hides once the Show settles); every other press on a pending row is a repeat,
        // and the tile says so (final review I4: never a silent drop).
        var pending = Pending(rowId);
        if (Invoke is not { } invoke) return;
        if (pending.Length > 0 && !(toggle && pending == PendingShow)) { SetNotice(rowId, StillApplyingNotice); return; }
        if (!_inFlight.Add(rowId))
        {
            // A toggle while this tile's own Show is still in flight is the F-key's "hide after show": queued, sent once that press settles
            // (also in the moment before the playout has registered the Show). One queued toggle per row. A toggle during the tile's own Hide
            // is not queued: after the Hide a queued Hide would do nothing, and a queued Show could name a different person after a cut. Every
            // press that is not queued says so on the tile.
            if (toggle && _inFlightToggle.Contains(rowId) && !_inFlightHide.Contains(rowId) && _queued.Add(rowId)) return;
            SetNotice(rowId, toggle && _inFlightHide.Contains(rowId) ? StillHidingNotice : StillApplyingNotice);
            return;
        }
        if (toggle)
        {
            _inFlightToggle.Add(rowId);
            if (pending != PendingShow && OnProgram?.Invoke(rowId) == true) _inFlightHide.Add(rowId);
        }
        var accepted = false;
        try
        {
            if (clearNotice) SetNotice(rowId, "");
            var result = await invoke(actionId, args ?? [arg]);
            accepted = result.Ok;
            if (!result.Ok) SetNotice(rowId, result.Error ?? "The action was refused.");
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { SetNotice(rowId, ex.Message); }
        finally
        {
            _inFlight.Remove(rowId); _inFlightToggle.Remove(rowId);
            if (_inFlightHide.Remove(rowId) && accepted && NoticeFor(rowId) == StillHidingNotice) SetNotice(rowId, HiddenPressAgainNotice);
        }
        // Fix round 2 (N1): the queued press is a Hide, never a toggle. After an accepted Show it is sent with DirectionHide and an empty source:
        // the surface hides exactly the instance that Show made (Hide after show) or, when nothing of the row is up any more, does nothing; it can
        // never show anyone, even after a cut. After a refused first press it is not sent, and the tile says so after the refusal.
        if (_queued.Remove(rowId))
        {
            if (accepted)
                await Run(GraphicsPlayoutActions.RowToggle, rowId, clearNotice: false, toggle: true, args: [rowId, "", GraphicsRowToggle.DirectionHide]);
            else SetNotice(rowId, NoticeFor(rowId) + QueuedNotSentSuffix);
        }
    }

    /// <summary>Whether an action for the row is still running (the tile greys its buttons).</summary>
    public bool IsBusy(string rowId) => _inFlight.Contains(rowId);

    /// <summary>The first typeable field is the one the tile edits inline; null when the row has none (the pencil is then hidden).</summary>
    public static GraphicsRowTypeableField? FirstEditable(IReadOnlyList<GraphicsRowTypeableField>? typeable) => typeable is { Count: > 0 } ? typeable[0] : null;

    /// <summary>Enter on the inline box: saves when the text changed (trimmed to the field's limit), else does nothing. Returns whether a save ran.</summary>
    public async Task<bool> CommitEditAsync(string rowId, GraphicsRowTypeableField field, string current, string typed)
    {
        var text = field.MaxLength is { } max && typed.Length > max ? typed[..max] : typed;
        if (text == current || SaveField is not { } save) return false;
        SetNotice(rowId, "");
        try { if (await save(rowId, field.Id, text) is { Length: > 0 } failure) SetNotice(rowId, "Could not save: " + failure); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { SetNotice(rowId, "Could not save: " + ex.Message); }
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

    /// <summary>The line under the name: the operator's last failure (<paramref name="notice"/>), the core's refusal verbatim, else time on air / "hides in Ns", else the state words.
    /// <paramref name="timeOnPicture"/>: the tile prints the time on its picture already, so the line says the state in words instead (never the same time twice).</summary>
    public static string StateLine(GraphicsTileTally tally, string notice = "", bool timeOnPicture = false)
    {
        if (notice.Length > 0) return notice;
        if (tally.Refusal.Length > 0) return tally.Refusal;
        if (!timeOnPicture && tally.Kind is GraphicsTileTallyKind.OnAir or GraphicsTileTallyKind.Held && tally.AirTime.Length > 0)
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

/// <summary>One inline edit: Begin opens it, Escape cancels, Enter or leaving the box commits. Whichever of Enter / blur / Escape comes first
/// ends it; the later signals of the same gesture find it inactive and do nothing, so text is saved at most once and never after Escape.</summary>
internal sealed class GraphicsRailTileEdit(GraphicsRailTileBehavior behavior)
{
    private string _rowId = ""; private GraphicsRowTypeableField? _field; private string _current = "";
    public bool Active { get; private set; }
    public void Begin(string rowId, GraphicsRowTypeableField field, string current) { _rowId = rowId; _field = field; _current = current; Active = true; behavior.SetNotice(rowId, ""); }
    public void Cancel() => Active = false;
    public async Task<bool> CommitAsync(string typed)
    {
        if (!Active || _field is null) return false;
        Active = false;
        return await behavior.CommitEditAsync(_rowId, _field, _current, typed);
    }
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
    private GraphicsRailTileEdit _edit2 = new(new GraphicsRailTileBehavior());
    private bool _editing => _edit2.Active;
    private bool _sampleShown;

    // Elements of the current structure.
    private Grid _picture = null!;
    private Image _image = null!;
    private TextBlock _placeholder = null!, _hotkeyText = null!, _time = null!, _name = null!, _state = null!, _sample = null!, _hint = null!, _tieText = null!;
    private Border _tieBadge = null!;
    private string _hintWords = "", _tieWords = "";
    private Border _hotkeyTag = null!, _timeChip = null!, _sampleChip = null!;
    private Button _remove = null!, _edit = null!, _update = null!;
    private Border _changedBand = null!;
    private TextBox _editBox = null!;
    private StackPanel _strip = null!;

    public GraphicsRailTile() { IsTabStop = true; UseSystemFocusVisuals = true; Content = _frame; KeyDown += OnKeyDown; Tapped += OnTapped; }

    /// <summary>The host's operator-path and save hooks; null (Studio = null) leaves every gesture inert.</summary>
    public GraphicsRailTileBehavior? Behavior { get => _behavior; set { _behavior = value; _edit2 = new GraphicsRailTileEdit(value ?? new GraphicsRailTileBehavior()); } }
    public string RowId => _row.Id;
    internal bool IsEditing => _editing;
    /// <summary>The border brush the tile wears (red on air, green cued, amber armed or held), for the probe's colour check.</summary>
    internal Brush? TallyBrushForProbe => _frame.BorderBrush;
    internal Button UpdateForProbe => _update;
    internal FrameworkElement ChangedBandForProbe => _changedBand;
    /// <summary>The child element objects, for the probe's proof that a state-only change rebuilt nothing.</summary>
    internal IReadOnlyList<object> ElementsForProbe => [_picture, _image, _placeholder, _hotkeyTag, _timeChip, _sampleChip, _remove, _edit, _update, _changedBand, _editBox, _strip, _name, _state, _hint, _tieBadge];

    /// <summary>Writes the tile. <paramref name="hint"/> is the playout's slot / tie note for the row ("will replace Guest name · Ada", "hidden until
    /// the next cut into its scenes"); <paramref name="tieBadge"/> is the row's scene-tie badge words ("Interview", "not in Slides"). Both "" when none.</summary>
    public void Bind(GraphicsPlaylistRow row, GraphicsTileTally tally, byte[]? picture, bool sample, IReadOnlyList<GraphicsRowTypeableField>? typeable = null, string hint = "", string tieBadge = "")
    {
        var key = GraphicsRailTileBehavior.StructureKey(row, typeable);
        if (key != _structure) { Rebuild(row, typeable); _structure = key; }
        _row = row; _tally = tally; _sampleShown = sample; _hintWords = hint; _tieWords = tieBadge;
        WriteState(sample);
        WritePicture(picture);
    }

    private void Rebuild(GraphicsPlaylistRow row, IReadOnlyList<GraphicsRowTypeableField>? typeable)
    {
        _field = GraphicsRailTileBehavior.FirstEditable(typeable);
        _edit2.Cancel(); _pictureShown = null;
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
        _remove.Click += async (_, _) => await ActAsync(b => b.RemoveCueAsync(_row.Id));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_remove, "Remove cue: " + row.Name);
        _edit = GraphicsRailLook.IconButton("✎"); _edit.Tag = "rail-tile-edit"; _edit.Width = 22; _edit.MinHeight = 22; _edit.Height = 22;
        _edit.Click += (_, _) => BeginEdit();
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_edit, "Edit text: " + row.Name);
        _edit.Visibility = _field is null ? Visibility.Collapsed : Visibility.Visible;
        var corner = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(0, 4, 4, 0) };
        corner.Children.Add(_edit); corner.Children.Add(_remove);
        _update = GraphicsRailLook.Fill(GraphicsRailLook.Button(GraphicsOperateWords.Update), StudioBrushes.Pending); _update.Tag = "rail-tile-update";
        // V2: the changed state is a strip under the caption ("Changed · Update"), never a button on the picture.
        _update.MinHeight = 20; _update.Height = 20; _update.Padding = new Thickness(6, 0, 6, 1); _update.FontSize = GraphicsRailLook.SecondarySize; _update.HorizontalAlignment = HorizontalAlignment.Left; _update.VerticalAlignment = VerticalAlignment.Center;
        _update.Click += async (_, _) => await ActAsync(b => b.UpdateAsync(_row.Id));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_update, "Update on air: " + row.Name);
        foreach (var child in new UIElement[] { _placeholder, _image, _hotkeyTag, _timeChip, _sampleChip, corner }) _picture.Children.Add(child);
        var changedLine = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, VerticalAlignment = VerticalAlignment.Center };
        changedLine.Children.Add(new TextBlock { Text = "Changed ·", FontSize = GraphicsRailLook.TileStateSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Pending, VerticalAlignment = VerticalAlignment.Center });
        changedLine.Children.Add(_update);
        _changedBand = new Border { Tag = "rail-tile-changed", Background = GraphicsRailLook.ChangedTint, CornerRadius = new CornerRadius(0), Margin = new Thickness(-8, 2, -8, 0), Padding = new Thickness(12, 1, 8, 1), Visibility = Visibility.Collapsed, Child = changedLine };

        _name = new TextBlock { Tag = "rail-tile-name", FontSize = GraphicsRailLook.TileNameSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        _state = new TextBlock { FontSize = GraphicsRailLook.TileStateSize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis };
        _hint = new TextBlock { FontSize = GraphicsRailLook.TileStateSize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis, Tag = "slot-hint", Visibility = Visibility.Collapsed };
        _tieBadge = StudioBrushes.Badge(""); _tieBadge.Tag = "scene-badge"; _tieBadge.Visibility = Visibility.Collapsed; _tieBadge.VerticalAlignment = VerticalAlignment.Center;
        _tieText = (TextBlock)_tieBadge.Child; _tieText.Foreground = StudioBrushes.SceneTie; _tieText.CharacterSpacing = 0; _tieText.TextTrimming = TextTrimming.CharacterEllipsis;
        var nameLine = new Grid { ColumnSpacing = 6 };
        nameLine.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); nameLine.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        nameLine.Children.Add(_name); Grid.SetColumn(_tieBadge, 1); nameLine.Children.Add(_tieBadge);
        _tieBadge.MaxWidth = 90;
        _strip = new StackPanel { Padding = new Thickness(8, 5, 8, 6), Tag = "rail-tile-name-strip" };
        _strip.Children.Add(nameLine); _strip.Children.Add(_state); _strip.Children.Add(_changedBand); _strip.Children.Add(_hint);
        _editBox = new TextBox { FontSize = GraphicsRailLook.TileNameSize, Visibility = Visibility.Collapsed, MinHeight = 28, Margin = new Thickness(4), Tag = "rail-tile-edit-box" };
        if (_field is { } field)
        {
            if (field.MaxLength is { } max) _editBox.MaxLength = max;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_editBox, field.Label + ": " + row.Name);
        }
        _editBox.KeyDown += OnEditKey;
        _editBox.LostFocus += async (_, _) => { if (_editing) await FinishEditAsync(refocus: false); }; // leaving the box commits: typed text is never dropped silently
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
        if (!Equals(ToolTipService.GetToolTip(_name), _row.Name)) ToolTipService.SetToolTip(_name, _row.Name);
        SetText(_hotkeyText, hotkey); SetVisible(_hotkeyTag, hotkey.Length > 0);
        var notice = _behavior?.NoticeFor(_row.Id) ?? "";
        var onProgram = _tally.Kind is GraphicsTileTallyKind.OnAir or GraphicsTileTallyKind.Held && _tally.AirTime.Length > 0;
        var line = GraphicsRailTileBehavior.StateLine(_tally, notice, timeOnPicture: onProgram);
        SetText(_state, line);
        _state.Foreground = notice.Length > 0 || _tally.Refusal.Length > 0 ? StudioBrushes.Pending : _tally.Kind == GraphicsTileTallyKind.OnAir ? StudioBrushes.AirText : StudioBrushes.Muted;
        SetText(_hint, _hintWords); SetVisible(_hint, _hintWords.Length > 0);
        if (_hintWords.Length > 0 && !Equals(ToolTipService.GetToolTip(_hint), _hintWords)) ToolTipService.SetToolTip(_hint, _hintWords);
        SetText(_tieText, _tieWords); SetVisible(_tieBadge, _tieWords.Length > 0);
        if (!Equals(ToolTipService.GetToolTip(_tieBadge), _tieWords)) ToolTipService.SetToolTip(_tieBadge, _tieWords.Length == 0 ? null : "Scenes: " + _tieWords + ". Set in Graphics, Manage.");
        SetText(_time, _tally.HidesIn.Length > 0 ? _tally.AirTime + " · " + _tally.HidesIn : _tally.AirTime); SetVisible(_timeChip, onProgram);
        SetVisible(_sampleChip, sample);
        // The strip takes the state line's place (the tile keeps its height) unless the line carries a failure the operator must read.
        var showChanged = _tally.Changed;
        SetVisible(_changedBand, showChanged);
        SetVisible(_state, !(showChanged && notice.Length == 0 && _tally.Refusal.Length == 0));
        // Remove cue only for an operator cue: a tie preview (the core's own, no cue behind it) has no cued id to remove.
        SetVisible(_remove, _tally.Kind == GraphicsTileTallyKind.Cued && (_behavior?.CuedInstanceIds?.Invoke(_row.Id).Count ?? 1) > 0);
        var border = GraphicsRailLook.TallyBorder(_tally.Kind);
        if (!ReferenceEquals(_frame.BorderBrush, border)) _frame.BorderBrush = border;
        var name = GraphicsRailTileBehavior.AutomationName(_row, _tally, hotkey) + (_tieWords.Length > 0 ? ", scenes " + _tieWords : "") + (_hintWords.Length > 0 ? ", " + _hintWords : "");
        if (Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(this) != name) Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(this, name);
        var placeholder = GraphicsRailTileBehavior.PlaceholderOf(_row);
        SetText(_placeholder, _pictureShown is null ? placeholder : "");
        _edit.IsEnabled = _remove.IsEnabled = _update.IsEnabled = !_tally.Pending && _behavior?.IsBusy(_row.Id) != true;
        var id = _row.Name;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_remove, "Remove cue: " + id);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_edit, "Edit text: " + id);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_update, "Update on air: " + id);
        if (_field is { } field) Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_editBox, field.Label + ": " + id);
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
        _ = ActAsync(b => b.ClickAsync(_row.Id, CtrlDown()));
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
        if (!GraphicsRailTileBehavior.ShouldAct(action, e.KeyStatus.WasKeyDown)) { if (action != GraphicsRailTileKey.None) e.Handled = true; return; }
        // Enter and Space on an inner button belong to that button.
        if (action == GraphicsRailTileKey.Toggle && e.OriginalSource is ButtonBase) return;
        switch (action)
        {
            case GraphicsRailTileKey.Toggle: _ = ActAsync(b => b.ToggleAsync(_row.Id)); break;
            case GraphicsRailTileKey.Cue: _ = ActAsync(b => b.CueAsync(_row.Id)); break;
            case GraphicsRailTileKey.Edit: if (_field is null) return; BeginEdit(); break;
            default: return;
        }
        e.Handled = true;
    }

    // ---- inline edit --------------------------------------------------------------------------------------------------
    /// <summary>Runs a behaviour action and re-writes the line, so a refusal shows at once and the greyed state follows the in-flight action.</summary>
    private async Task ActAsync(Func<GraphicsRailTileBehavior, Task> action)
    {
        if (_behavior is not { } behavior || _editing) return;
        var task = action(behavior);
        WriteState(_sampleShown);
        try { await task; } finally { WriteState(_sampleShown); }
    }

    /// <summary>The main gesture for UI Automation: Show / Hide.</summary>
    internal Task InvokeMainAsync() => ActAsync(b => b.ToggleAsync(_row.Id));
    internal Microsoft.UI.Xaml.Automation.ToggleState ToggleState => GraphicsRailTileBehavior.ToggleStateOf(_tally);

    protected override Microsoft.UI.Xaml.Automation.Peers.AutomationPeer OnCreateAutomationPeer() => new GraphicsRailTileAutomationPeer(this);

    private void BeginEdit()
    {
        if (_field is null || _editing || _behavior is null) return;
        _edit2.Begin(_row.Id, _field, GraphicsRowFields.Text(_row, _field.Id));
        _editBox.Text = GraphicsRowFields.Text(_row, _field.Id);
        _strip.Visibility = Visibility.Collapsed; _editBox.Visibility = Visibility.Visible;
        _editBox.Focus(FocusState.Keyboard); _editBox.SelectAll();
    }

    private void HideEditBox() { _editBox.Visibility = Visibility.Collapsed; _strip.Visibility = Visibility.Visible; }

    private async Task FinishEditAsync(bool refocus)
    {
        var typed = _editBox.Text;
        HideEditBox();
        if (refocus) Focus(FocusState.Keyboard);
        await _edit2.CommitAsync(typed);
        WriteState(_sampleShown);
    }

    private async void OnEditKey(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == VirtualKey.Escape) { e.Handled = true; _edit2.Cancel(); HideEditBox(); Focus(FocusState.Keyboard); return; }
        if (e.Key != VirtualKey.Enter) return;
        e.Handled = true;
        await FinishEditAsync(refocus: true);
    }
}

/// <summary>UI Automation for the tile: Invoke = Show / Hide, Toggle state = on Program, so automation tools and screen readers can drive the
/// main gesture (the owner rules out synthetic input). The name is the tile's AutomationProperties name: row name, state, F-key.</summary>
internal sealed class GraphicsRailTileAutomationPeer(GraphicsRailTile tile) : Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer(tile),
    Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider, Microsoft.UI.Xaml.Automation.Provider.IToggleProvider
{
    protected override Microsoft.UI.Xaml.Automation.Peers.AutomationControlType GetAutomationControlTypeCore() => Microsoft.UI.Xaml.Automation.Peers.AutomationControlType.Button;
    protected override string GetClassNameCore() => nameof(GraphicsRailTile);
    protected override object GetPatternCore(Microsoft.UI.Xaml.Automation.Peers.PatternInterface pattern) =>
        pattern is Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke or Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Toggle ? this : base.GetPatternCore(pattern);
    public void Invoke() => _ = tile.InvokeMainAsync();
    public void Toggle() => _ = tile.InvokeMainAsync();
    public Microsoft.UI.Xaml.Automation.ToggleState ToggleState => tile.ToggleState;
}
