using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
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
        /// <summary>The Tile names row's own instance: its state is the group's (drawn, armed, cued), and Hide is the group's.</summary>
        public bool TileRow { get; init; }
        public Ellipse? Dot { get; set; }
        public Button? Cue { get; set; }
        public Button? Primary { get; set; }
        public Button? Remove { get; set; }
        public Grid? Line { get; set; }
        public string LineKey { get; init; } = "";
        public AirState? Shown { get; set; }
        /// <summary>The rail's one-line "will replace ..." hint under this instance (P2); written in place, collapsed when empty.</summary>
        public TextBlock? Hint { get; set; }
        public GraphicsPlaylistEntry? Entry { get; set; }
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
        /// <summary>The rail's slot badge ("LT"); null outside the rail. Written in place from the row's effective slot.</summary>
        public Border? Badge { get; set; }
        public TextBlock? BadgeText { get; set; }
        /// <summary>The rail's purple scene badge ("Interview", "not in Slides"; P3) after the slot badge; written in place only when its text changes.</summary>
        public Border? TieBadge { get; set; }
        public TextBlock? TieBadgeText { get; set; }
        /// <summary>Manage's "Scenes" column button (P3): shows the row's badge text or "All scenes" and opens the tie picker.</summary>
        public Button? ScenesButton { get; set; }
        /// <summary>The row's 64x36 thumbnail (rail and Manage; null elsewhere), the key it shows now, and the key a decode is running for.
        /// The Image is written in place and only when that key changes; the host never changes size, so the row never jumps.</summary>
        public Image? Thumb { get; set; }
        public TextBlock? ThumbGlyph { get; set; }
        public string ThumbKey { get; set; } = "";
        public string ThumbLoading { get; set; } = "";
        /// <summary>Manage's slot picker and Stack instead (P2); null outside Manage and on rows that claim no slot. A refresh writes them
        /// in place under <see cref="Syncing"/>, so it never rebuilds the picker under focus or echoes a save.</summary>
        public ComboBox? SlotBox { get; set; }
        public CheckBox? StackBox { get; set; }
        public string AutomaticShown { get; set; } = "";
        public bool Syncing { get; set; }
        /// <summary>Focusable parts by a role that is stable across a rebuild, so focus can follow a rebuilt card.</summary>
        public Dictionary<string, UIElement> Focusables { get; } = new(StringComparer.Ordinal);
        /// <summary>A Tile names row's people list (P4 Task 9); null on every other row. Written in place by source id.</summary>
        public TilePeopleView? People { get; set; }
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
        // W6 D1: the starter card shows while the show has no operator-made rows; the automatic Tile names row ("Name people on screen")
        // does not count, and its card is listed under the starter card.
        var starter = !GraphicsWorkspaceLibrary.HasOperatorRows(rows);
        var global = $"{Mode}|{starter && libraryBusy}";
        if (global != _listSignature) { _listSignature = global; _rowViews.Clear(); _emptyState = null; }
        if (rows.Count == 0)
        {
            _rowViews.Clear();
            _emptyState ??= EmptyState(libraryBusy);
            if (_list.Children.Count != 1 || !ReferenceEquals(_list.Children[0], _emptyState)) { _list.Children.Clear(); _list.Children.Add(_emptyState); }
            return;
        }
        if (starter) _emptyState ??= EmptyState(libraryBusy); else _emptyState = null;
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
        var wanted = (_emptyState is null ? [] : new List<UIElement> { _emptyState }).Concat(desired.Select(v => (UIElement)v.Card)).ToList();
        var same = _list.Children.Count == wanted.Count;
        for (var i = 0; same && i < wanted.Count; i++) same = ReferenceEquals(_list.Children[i], wanted[i]);
        if (!same)
        {
            // Structural change: keep every unchanged card element, move only what moved, insert only what is new.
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
        // The rail tallies a single-graphic row like a Scenes card: red fill and border on air, green when cued. Selection (white)
        // outranks the tally border; the fill keeps the tally. A guest or names row tallies per line (its dots), not as a card.
        var tally = IsRail && !view.Multi && view.Instances.Count == 1 ? (view.Instances[0].TileRow ? TileRowState(row.Id) : StateOf(view.Instances[0].InstanceId)) : AirState.Off;
        var border = selected ? StudioBrushes.Text : tally == AirState.Program ? StudioBrushes.Air : tally is AirState.Preview or AirState.TiePreview ? StudioBrushes.Preview : StudioBrushes.Border;
        if (!ReferenceEquals(view.Card.BorderBrush, border)) view.Card.BorderBrush = border;
        if (IsRail)
        {
            var fill = tally == AirState.Program ? StudioBrushes.AirTint : tally is AirState.Preview or AirState.TiePreview ? StudioBrushes.PreviewTint : StudioBrushes.Surface;
            if (!ReferenceEquals(view.Card.Background, fill)) view.Card.Background = fill;
        }
        foreach (var instance in view.Instances)
        {
            var state = instance.TileRow ? TileRowState(row.Id) : StateOf(instance.InstanceId);
            if (instance.Dot is { } dot && instance.Shown != state)
            {
                dot.Fill = DotBrush(state);
                // Armed is a hollow red dot: up, but not on air.
                dot.Stroke = state == AirState.Armed ? StudioBrushes.Air : null; dot.StrokeThickness = state == AirState.Armed ? 1.5 : 0;
                ToolTipService.SetToolTip(dot, state == AirState.Armed ? "Armed: the tile names are up but nothing is drawn yet (nobody on screen to name: no multi-up tile and no solo shot). Not on air." : null);
            }
            ApplyButtons(instance, state, playout.IsPending(instance.InstanceId));
            instance.Shown = state;
            if (instance.Line is { } line)
            {
                var background = _selectedKey == instance.LineKey ? StudioBrushes.SurfaceRaised : Transparent;
                if (!ReferenceEquals(line.Background, background)) line.Background = background;
            }
        }
        var refusal = GraphicsRailSections.TallyOf(playout, _attached?.GraphicsWorkspace.State, row, DateTimeOffset.UtcNow).Refusal;
        if (view.Refusal.Text != refusal) view.Refusal.Text = refusal;
        view.Refusal.Visibility = refusal.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        if (IsRail) UpdateSlotHints(view, row, playout);
        if (view.Thumb is not null) ShowThumbnail(view, row.Id, clearWhenGone: false);
        if (view.People is not null) SyncTilePeople(view, row, playout);
        if (view.SlotBox is not null) SyncSlotControls(view, row, playout);
        if (view.ScenesButton is { } scenes)
        {
            var words = TieWords(row);
            if (!Equals(scenes.Content, words))
            {
                scenes.Content = words;
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(scenes, GraphicsOperateWords.Scenes + " " + row.Name + ": " + words);
                ToolTipService.SetToolTip(scenes, "Scenes: " + words + ". Choose where this graphic shows. Ties apply from the next cut.");
            }
        }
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
            var text = GraphicsRailDataBehavior.CountdownReadout(instance, settings);
            if (readout.Text != text) readout.Text = text;
            var enabled = GraphicsRailDataBehavior.CountdownEnabled(instance, playout.IsPending(id));
            foreach (var chip in view.ClockChips) chip.IsEnabled = enabled;
        }
    }

    // ---- P2 slots: the rail badge and hint, Manage's slot column ---------------------------------------------------
    /// <summary>The slot choices a row picker offers after Automatic: every slot but Tile names (those rows are fixed), Free last.</summary>
    private static readonly string[] SlotChoices = [.. GraphicsSlots.All.Where(slot => slot != GraphicsSlots.TileNames)];
    private const string TileNamesKind = "tileNames";

    /// <summary>Writes the rail's slot badge and each instance's hint. Text and visibility are set only when they changed, so a strip
    /// tick (every on-air change, once a second while times run) relayouts nothing (P2 spec: no relayout on a strip tick).</summary>
    private void UpdateSlotHints(RowView view, GraphicsPlaylistRow row, GraphicsPlayoutService playout)
    {
        if (view.Badge is { } badge && view.BadgeText is { } badgeText)
        {
            var effective = playout.EffectiveSlot(row);
            var shortLabel = GraphicsSlots.ShortLabel(effective);
            if (badgeText.Text != shortLabel)
            {
                badgeText.Text = shortLabel;
                ToolTipService.SetToolTip(badge, shortLabel.Length == 0 ? null : "Slot: " + GraphicsSlots.Label(effective) + ". A new graphic in this slot replaces the old one.");
            }
            var wanted = shortLabel.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            if (badge.Visibility != wanted) badge.Visibility = wanted;
        }
        if (view.TieBadge is { } tie && view.TieBadgeText is { } tieText)
        {
            var words = row.SceneTies is { } ties ? GraphicsSceneTieRules.BadgeText(ties, TieLiveName) : "";
            if (tieText.Text != words)
            {
                tieText.Text = words;
                ToolTipService.SetToolTip(tie, words.Length == 0 ? null : words + ": " + (row.SceneTies!.Mode == GraphicsSceneTies.Except ? "shows in every scene except these. " : "shows only in these scenes. ") + "Set in Graphics, Manage.");
            }
            var wantedTie = words.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            if (tie.Visibility != wantedTie) tie.Visibility = wantedTie;
        }
        foreach (var instance in view.Instances)
        {
            if (instance.Hint is not { } hint || instance.Entry is not { } entry) continue;
            var words = playout.HintOf(entry);
            if (hint.Text != words) { hint.Text = words; ToolTipService.SetToolTip(hint, words.Length == 0 ? null : words); }
            var wanted = words.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            if (hint.Visibility != wanted) hint.Visibility = wanted;
        }
    }

    /// <summary>The rail's slot badge: the short slot label beside the row name (none for Free). Collapsed until the refresh gives it text.</summary>
    private static (Border Badge, TextBlock Text) SlotBadge()
    {
        var text = new TextBlock { FontSize = 9, FontFamily = StudioBrushes.Mono, CharacterSpacing = 120, Foreground = StudioBrushes.Muted };
        var badge = new Border { Tag = "slot-badge", Background = StudioBrushes.Field, BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(4),
            Padding = new Thickness(5, 1, 5, 1), VerticalAlignment = VerticalAlignment.Center, Visibility = Visibility.Collapsed, Child = text };
        return (badge, text);
    }

    /// <summary>The scene badge (P3): purple text on the shared badge border. Collapsed until the refresh gives it text.</summary>
    private static (Border Badge, TextBlock Text) SceneTieBadge()
    {
        var badge = StudioBrushes.Badge("");
        badge.Tag = "scene-badge"; badge.Visibility = Visibility.Collapsed;
        var text = (TextBlock)badge.Child; text.Foreground = StudioBrushes.SceneTie;
        // The text column is narrow: no letter spacing so "Interview +2" fits, and an ellipsis (with the full words in the tooltip) when it cannot.
        text.CharacterSpacing = 0; text.TextTrimming = TextTrimming.CharacterEllipsis;
        return (badge, text);
    }

    /// <summary>Scene names for one refresh (read once per Refresh, not once per row).</summary>
    private IReadOnlyDictionary<string, string> _tieNames = new Dictionary<string, string>();
    private string? TieLiveName(string sceneId) => _tieNames.TryGetValue(sceneId, out var name) ? name : null;
    /// <summary>The Manage Scenes button's words: the row's badge text, or "All scenes".</summary>
    private string TieWords(GraphicsPlaylistRow row) => row.SceneTies is { } ties ? GraphicsSceneTieRules.BadgeText(ties, TieLiveName) : GraphicsOperateWords.AllScenes;

    /// <summary>Manage's conflicts line under the header: one line per pair of "only in" rows that share a scene and a slot family.
    /// Text and visibility are written only when they change.</summary>
    private readonly TextBlock _tieConflicts = new() { Tag = "tie-conflicts", FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
    private const char NL = (char)10;
    private void SyncTieConflicts(StudioViewModel studio, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (!IsManage) return;
        var lowerThird = (studio.GraphicsLibrary.Document.SlotSettings ?? new GraphicsSlotSettings()).LowerThirdSuspendsTileNames;
        var text = string.Join(NL, GraphicsSceneTieRules.Conflicts(rows, studio.GraphicsPlayout.EffectiveSlot, lowerThird));
        if (_tieConflicts.Text != text) _tieConflicts.Text = text;
        var wanted = text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        if (_tieConflicts.Visibility != wanted) _tieConflicts.Visibility = wanted;
    }

    /// <summary>Manage's Scenes column (P3): one button that opens <see cref="GraphicsSceneTiePicker"/> in a flyout. The picker is built from
    /// the row as saved when it opens, so a stale card never edits old ties.</summary>
    private Button ScenesColumn(RowView view, GraphicsPlaylistRow row)
    {
        var button = StudioBrushes.GhostButton(GraphicsOperateWords.AllScenes);
        button.FontSize = 11; button.MinWidth = 110; button.MinHeight = 28; button.Tag = "scenes-button"; button.VerticalAlignment = VerticalAlignment.Center;
        view.ScenesButton = button; view.Focusables["scenes"] = button;
        button.Click += (_, _) => OpenTiePicker(button, row.Id);
        return button;
    }

    private Flyout? _tieFlyout;
    internal GraphicsSceneTiePicker? OpenPickerForProbe { get; private set; }
    internal Button? ScenesButtonForProbe(string rowId) => _rowViews.TryGetValue(rowId, out var view) ? view.ScenesButton : null;
    internal string TieConflictsForProbe => _tieConflicts.Visibility == Visibility.Visible ? _tieConflicts.Text : "";
    private void OpenTiePicker(FrameworkElement anchor, string rowId)
    {
        if (_attached is not { } studio || studio.GraphicsPlayout.Row(rowId) is not { } row) return;
        var flyout = new Flyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedLeft };
        var picker = new GraphicsSceneTiePicker(row, studio.GraphicsTieScenes, ties => SaveTiesAsync(rowId, ties), () => flyout.Hide());
        flyout.Content = picker;
        flyout.Closed += (_, _) => { if (ReferenceEquals(_tieFlyout, flyout)) { _tieFlyout = null; OpenPickerForProbe = null; } };
        _tieFlyout = flyout; OpenPickerForProbe = picker;
        flyout.ShowAt(anchor);
    }

    /// <summary>Save, then arm the core with hidden instances. Program is never touched. A save that fails is the picker's error; a save the
    /// core could not arm stays saved and says so on the status line and the row (the lasting "Not armed" note).</summary>
    private async Task<string?> SaveTiesAsync(string rowId, GraphicsSceneTies? ties)
    {
        if (_attached is not { } studio) return "The show is not available.";
        var tileBefore = studio.GraphicsPlayout.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        if (!await studio.GraphicsLibrary.SaveRowTiesAsync(rowId, ties)) return studio.GraphicsLibrary.Status;
        // Owner defect 2026-12-02: a Tile names tie change for the scene on Program takes effect at once (and is logged); a refusal is shown.
        if (studio.GraphicsPlayout.Row(rowId)?.Kind == GraphicsPlaylistRow.TileNames && await studio.AfterTileNamesTiesEditAsync(tileBefore, "Manage scene ties") is { } live)
        {
            _status.Text = live.Reason;
            Refresh();
            return null;
        }
        var armed = await studio.GraphicsPlayout.ArmTiedRowsAsync();
        var reply = StudioControlSurface.TiesArmReply(armed, rowId, studio.GraphicsPlayout.NotArmedRowIds().Select(id => (id, studio.GraphicsPlayout.Row(id)?.Name ?? id)).ToArray(),
            studio.GraphicsPlayout.SavedRowArmFailure(rowId));
        _status.Text = reply.Ok ? StudioControlSurface.TiesSavedNote : reply.Error ?? "";
        Refresh();
        return null;
    }

    /// <summary>One-line hint under a row or guest line (rail only): "will replace ...", "hides ... until it ends", "stays hidden under ...".</summary>
    private static TextBlock HintLine(Thickness margin) => new() { Tag = "slot-hint", FontSize = 10, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis,
        Margin = margin, Visibility = Visibility.Collapsed };

    /// <summary>Manage's slot column for <paramref name="row"/>: a picker (Automatic naming the family default, then every slot but Tile names)
    /// and a Stack instead check box; a fixed disabled "Free" for a Web page or Caption row and "Tile names" for a Tile names row.</summary>
    private FrameworkElement SlotColumn(RowView view, GraphicsPlaylistRow row)
    {
        if (row.IsNonInstance || row.Kind == TileNamesKind)
        {
            var fixedLabel = row.Kind == TileNamesKind ? GraphicsSlots.Label(GraphicsSlots.TileNames) : GraphicsOperateWords.SlotFreeFixed;
            var fixedText = new TextBlock { Text = fixedLabel, FontSize = 11, Foreground = StudioBrushes.Dim, VerticalAlignment = VerticalAlignment.Center, Tag = "slot-fixed" };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(fixedText, "Slot " + row.Name + ": " + fixedLabel);
            ToolTipService.SetToolTip(fixedText, row.Kind == TileNamesKind ? "Tile names rows always use the Tile names slot." : "This row claims no slot.");
            return fixedText;
        }
        var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
        var box = new ComboBox { MinWidth = 190, FontSize = 12, Tag = "slot-picker", VerticalAlignment = VerticalAlignment.Center };
        view.AutomaticShown = GraphicsOperateWords.Automatic(GraphicsSlots.Label(_attached?.GraphicsPlayout.DefaultSlot(row) ?? GraphicsSlots.Free));
        box.Items.Add(view.AutomaticShown);
        foreach (var slot in SlotChoices) box.Items.Add(GraphicsSlots.Label(slot));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, "Slot " + row.Name);
        ToolTipService.SetToolTip(box, "The slot this graphic claims on Program. Showing another graphic in the same slot replaces this one. Saved now; Program is unchanged.");
        var stack = new CheckBox { Content = GraphicsOperateWords.StackInstead, FontSize = 12, MinWidth = 0, Tag = "slot-stack", VerticalAlignment = VerticalAlignment.Center };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(stack, GraphicsOperateWords.StackInstead + " " + row.Name);
        ToolTipService.SetToolTip(stack, "Show this graphic on top of whatever is in its slot instead of replacing it.");
        view.SlotBox = box; view.StackBox = stack;
        view.Focusables["slot"] = box; view.Focusables["stack"] = stack;
        box.SelectionChanged += (_, _) =>
        {
            if (view.Syncing || box.SelectedIndex < 0) return;
            var choice = box.SelectedIndex == 0 ? null : SlotChoices[box.SelectedIndex - 1];
            _ = ContextMenuDispatcher.RunGuardedAsync(() => SaveRowSlotAsync(row.Id, saved => (choice, saved.Stack)), text => _status.Text = text);
        };
        stack.Click += (_, _) =>
        {
            if (view.Syncing) return;
            var wanted = stack.IsChecked == true;
            _ = ContextMenuDispatcher.RunGuardedAsync(() => SaveRowSlotAsync(row.Id, saved => (saved.Slot, wanted)), text => _status.Text = text);
        };
        panel.Children.Add(box); panel.Children.Add(stack);
        return panel;
    }

    /// <summary>One slot or settings save at a time: a choice made while the previous one is still saving is applied on top of it, never
    /// from the stale row the operator saw (a Stack click right after a slot pick keeps both).</summary>
    private readonly SemaphoreSlim _slotSaves = new(1, 1);
    /// <summary>Slot and settings saves started and not finished. While any is, a refresh leaves the pickers alone: writing the saved
    /// values back would undo a choice that is still waiting its turn.</summary>
    private int _slotSavesPending;

    /// <summary>Saves the row's slot choice and Stack instead, from <paramref name="choose"/> applied to the row as saved now (null slot =
    /// Automatic). Program and Preview are unchanged.</summary>
    private async Task SaveRowSlotAsync(string rowId, Func<GraphicsPlaylistRow, (string? Slot, bool Stack)> choose)
    {
        _slotSavesPending++;
        await _slotSaves.WaitAsync();
        try
        {
            if (_attached is not { } studio) return;
            await studio.GraphicsLibrary.LoadAsync();
            if (studio.GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == rowId) is not { } row) { _status.Text = "That playlist row no longer exists."; return; }
            var (slot, stack) = choose(row);
            if (!await studio.GraphicsLibrary.SaveRowSlotAsync(rowId, slot, stack)) _status.Text = studio.GraphicsLibrary.Status;
        }
        finally { _slotSaves.Release(); _slotSavesPending--; }
        Refresh(); // a refusal puts the pickers back on what is saved
    }

    /// <summary>Writes the saved slot, Stack instead and the family default's name into the picker. Under <see cref="RowView.Syncing"/>:
    /// the writes raise SelectionChanged events that must not save again.</summary>
    private void SyncSlotControls(RowView view, GraphicsPlaylistRow row, GraphicsPlayoutService playout)
    {
        if (view.SlotBox is not { } box || view.StackBox is not { } stack || _slotSavesPending > 0) return;
        view.Syncing = true;
        try
        {
            var automatic = GraphicsOperateWords.Automatic(GraphicsSlots.Label(playout.DefaultSlot(row)));
            if (view.AutomaticShown != automatic) { box.Items[0] = automatic; view.AutomaticShown = automatic; box.SelectedIndex = -1; }
            var index = row.Slot is null ? 0 : Math.Max(0, Array.IndexOf(SlotChoices, row.Slot)) + 1;
            if (box.SelectedIndex != index) box.SelectedIndex = index;
            if (stack.IsChecked != row.Stack) stack.IsChecked = row.Stack;
        }
        finally { view.Syncing = false; }
    }

    /// <summary>The row's Cue, Show/Hide and Remove cue (✕) buttons, built once. <see cref="ApplyButtons"/> shows the right ones:
    /// Cue + Show when off, Show + ✕ when cued, Hide when on Program. Show becomes Hide on the same button, so the key the operator
    /// just pressed keeps focus. The rail labels Remove cue as ✕ (named "Remove cue" for assistive tech and the tooltip).</summary>
    private StackPanel ActionButtons(RowView view, InstanceView instance)
    {
        var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        Button Make(string label, string role)
        {
            var button = IsRail ? (label == "✕" ? GraphicsRailLook.IconButton(label) : GraphicsRailLook.Button(label)) : StudioBrushes.ChipButton(label);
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
            if (instance.Primary.Tag is AirState.Program or AirState.Armed)
            {
                // A Tile names row hides as a group (an armed one too: a press hides it); every other row hides its own instance.
                if (instance.TileRow) await Invoke(GraphicsPlayoutActions.RowToggle, instance.Target[0], "", GraphicsRowToggle.DirectionHide);
                else await Invoke(GraphicsPlayoutActions.PlayOut, instance.InstanceId);
            }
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
        SetVisible(view.Cue, state is AirState.Off or AirState.TiePreview && !view.NoCue, primary);
        SetVisible(view.Remove, state == AirState.Preview, primary);
        var label = state is AirState.Program or AirState.Armed ? GraphicsOperateWords.Hide : GraphicsOperateWords.Show;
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

public sealed partial class GraphicsPlayoutControl
{
    // ---- P2 Task 10: row thumbnails ---------------------------------------------------------------------------------
    /// <summary>The thumbnail's size in the rail and Manage (spec 6.1 puts it between the F-key badge and the name).</summary>
    internal const double ThumbWidth = 64, ThumbHeight = 36;

    /// <summary>The fixed 64x36 box and its Image. A row the core renders no thumbnail for (Web page, Caption, Tile names) keeps a short
    /// kind label in it; every other row is an empty box until its picture is ready. No fake picture, ever.</summary>
    private static FrameworkElement ThumbnailHost(GraphicsPlaylistRow row, RowView view)
    {
        var glyph = row.Kind switch { GraphicsPlaylistRow.WebPage => "WEB", GraphicsPlaylistRow.Caption => "CC", GraphicsPlaylistRow.TileNames => "TILES", _ => "" };
        // A framed picture slot (a hairline on the inset well), so an empty slot reads as a slot and not as a hole in the card.
        var host = new Grid { Width = ThumbWidth, Height = ThumbHeight, Background = StudioBrushes.Field, VerticalAlignment = VerticalAlignment.Center, Tag = "row-thumbnail-host", CornerRadius = new CornerRadius(4) };
        view.ThumbGlyph = new TextBlock { Text = glyph, FontSize = 9, FontFamily = StudioBrushes.Mono, CharacterSpacing = 120, Foreground = StudioBrushes.Muted, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
            Visibility = glyph.Length == 0 ? Visibility.Collapsed : Visibility.Visible };
        view.Thumb = new Image { Width = ThumbWidth, Height = ThumbHeight, Stretch = Stretch.Uniform, Tag = "row-thumbnail" };
        // Decoration of the row, not a control: out of the accessibility tree and never a tab stop.
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAccessibilityView(view.Thumb, Microsoft.UI.Xaml.Automation.Peers.AccessibilityView.Raw);
        host.Children.Add(view.ThumbGlyph); host.Children.Add(view.Thumb);
        host.Children.Add(new Border { BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(4), IsHitTestVisible = false });
        return host;
    }

    private void OnThumbnailChanged(string rowId)
    {
        if (_rowViews.TryGetValue(rowId, out var view) && view.Thumb is not null) ShowThumbnail(view, rowId, clearWhenGone: true);
    }

    /// <summary>Writes only this row's Image.Source, and only when the key it should show differs from the one it shows. A refresh
    /// never clears a picture (the next one replaces it); the "thumbnail changed" event does, when the core says the picture is gone.</summary>
    private void ShowThumbnail(RowView view, string rowId, bool clearWhenGone)
    {
        if (_attached?.GraphicsThumbnails is not { } thumbnails || view.Thumb is not { } image) return;
        var key = thumbnails.KeyOf(rowId);
        if (key is null)
        {
            if (clearWhenGone && view.ThumbKey.Length > 0)
            {
                image.Source = null; view.ThumbKey = ""; view.ThumbLoading = "";
                if (view.ThumbGlyph is { } glyph && glyph.Text.Length > 0) glyph.Visibility = Visibility.Visible;
            }
            return;
        }
        if (key == view.ThumbKey || key == view.ThumbLoading) return;
        if (GraphicsThumbnailImageCache.Shared.TryGet(key) is { } cached) { Apply(view, image, key, cached); return; }
        if (thumbnails.Bytes(rowId) is not { } png) return;
        view.ThumbLoading = key;
        _ = LoadThumbnailAsync(view, rowId, key, png);
    }

    private async Task LoadThumbnailAsync(RowView view, string rowId, string key, byte[] png)
    {
        try
        {
            var bitmap = await GraphicsThumbnailImageCache.Shared.GetAsync(key, png);
            // Still the same card, and still the picture the core means for this row?
            if (view.ThumbLoading == key) view.ThumbLoading = "";
            if (bitmap is null || view.Thumb is not { } image || !_rowViews.TryGetValue(rowId, out var current) || !ReferenceEquals(current, view)) return;
            if (_attached?.GraphicsThumbnails.KeyOf(rowId) != key) return;
            Apply(view, image, key, bitmap);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { view.ThumbLoading = ""; }
    }

    private static void Apply(RowView view, Image image, string key, Microsoft.UI.Xaml.Media.Imaging.BitmapImage bitmap)
    {
        image.Source = bitmap; view.ThumbKey = key; view.ThumbLoading = "";
        if (view.ThumbGlyph is { } glyph) glyph.Visibility = Visibility.Collapsed;
    }
}
