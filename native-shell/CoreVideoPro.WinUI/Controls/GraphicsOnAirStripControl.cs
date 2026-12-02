using GraphicsPlaylistEntry = CoreVideoPro.MediaCore.Models.GraphicsPlaylistEntry;
using GraphicsPlaylistRow = CoreVideoPro.MediaCore.Models.GraphicsPlaylistRow;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The Studio rail's ON AIR section (issue #1076, P1 spec 6.1). Bound ONLY to
/// <see cref="StudioViewModel.GraphicsStrip"/>, which is native instance truth; a button press never
/// changes a chip here, only the next native snapshot does. The old horizontal strip left the Graphics
/// tab with Task 5 (Manage has no Show / Hide / Cue; ON AIR lives here). One full-width chip per
/// instance, on air first. An on-air chip shows its label, current text, time on air (m:ss) and
/// "hides in Ns" when an auto-hide is armed, an amber Update when its row has edits not on air, plus Hide; a cued chip shows Show and ✕ (Remove cue).
/// A 1 Hz tick rewrites only the two time strings, never the chip list (stutter anti-goal).</summary>
public sealed class GraphicsOnAirStripControl : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsOnAirStripControl), new PropertyMetadata(null, (d, e) => ((GraphicsOnAirStripControl)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    /// <summary>A refusal or status line; the rail shows it in its footer.</summary>
    internal event Action<string>? StatusReported;
    /// <summary>The chip menu's Edit text: the host selects the row in the rail's EDIT section.</summary>
    internal event Action<string>? EditTextRequested;

    private StudioViewModel? _attached;
    private readonly TextBlock _status = Muted("");
    private readonly StackPanel _verticalRoot = new() { Spacing = GraphicsRailLook.HeaderGap };
    private readonly StackPanel _chips = new() { Spacing = GraphicsRailLook.CardGap };
    private readonly StackPanel _verticalAuto = new() { Spacing = GraphicsRailLook.CardGap };
    private readonly TextBlock _verticalEmpty = Muted("Nothing on air or cued");
    private readonly TextBlock _verticalCount = Muted("");
    private readonly Button _verticalClearAll;
    private readonly List<(GraphicsStripItem Item, TextBlock OnAir, TextBlock HidesIn)> _timed = [];
    /// <summary>One chip as built, keyed by its structure (P1 final review I3): pending, refusal and the Update button's enabled
    /// state are written in place, so a state refresh never rebuilds a chip under keyboard focus.</summary>
    private sealed class ChipView
    {
        public required string Key { get; init; }
        /// <summary>The chip's identity across refreshes: the instance id, or for a grouped Tile names chip its row and state, so a person
        /// joining or leaving never makes a new chip.</summary>
        public required string Id { get; init; }
        public required Border Chip { get; init; }
        public required GraphicsStripItem Item { get; set; }
        /// <summary>A grouped Tile names chip's title (rewritten in place when the count changes), its people list and the plates it stands for.</summary>
        public TextBlock? Title { get; set; }
        public StackPanel? People { get; set; }
        public Dictionary<string, TextBlock> PersonLines { get; } = new(StringComparer.Ordinal);
        public IReadOnlyList<GraphicsStripItem> Members { get; set; } = [];
        public bool Armed { get; set; }
        public string PeopleSignature { get; set; } = ""; 
        public required TextBlock Refusal { get; init; }
        public List<Button> Gated { get; } = [];
        public Button? Update { get; set; }
        public TextBlock? Since { get; set; }
        public TextBlock? Hides { get; set; }
        /// <summary>A cued chip's "will replace ..." hint (P2), written in place by the refresh; null on other chips.</summary>
        public TextBlock? Hint { get; set; }
        public GraphicsPlaylistEntry? HintEntry { get; set; }
        /// <summary>P3: a tied graphic's "with Interview" line on a Preview chip the next cut brings; written in place, null on other chips.</summary>
        public TextBlock? With { get; set; }
    }
    private readonly Dictionary<string, ChipView> _chipViews = new(StringComparer.Ordinal);
    /// <summary>One chip to draw: the strip item (for a Tile names group, its first plate carrying the count), where it is shown, and the plates it stands for.</summary>
    private sealed record Entry(GraphicsStripItem Item, bool OnAir, string Text, bool Group, bool Armed, string Place, IReadOnlyList<GraphicsStripItem> Members);

    private string _armedKey = "";
    /// <summary>A tied graphic that stays on air through the next cut has two chips (ON AIR and its Preview "with ..." chip): the id alone is not unique.</summary>
    private static string ViewKey(GraphicsStripItem item) => (item.Stays ? "stay:" : "") + item.InstanceId;
    /// <summary>The identity of a chip: a grouped Tile names chip is its row plus where it sits (on air, held, cued or armed).</summary>
    private static string ChipId(GraphicsStripItem item, bool group, string place) => group ? GraphicsTileNamesChip.ChipKey(item) + ":" + place : ViewKey(item);
    /// <summary>Chips built since the control was created (the probe reads it to prove a state refresh rebuilt nothing).</summary>
    internal int ChipBuildsForProbe { get; private set; }
    private DispatcherQueueTimer? _tick;
    private GraphicsRefusalWatcher? _refusals;
    private string _signature = "", _mirroredStatus = "";

    public GraphicsOnAirStripControl()
    {
        var header = new Grid { ColumnSpacing = 8 };
        header.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        header.Children.Add(SectionHeader(GraphicsOperateWords.OnAirHeader, StudioBrushes.Air));
        Grid.SetColumn(_verticalCount, 1); header.Children.Add(_verticalCount);
        _verticalClearAll = GraphicsRailLook.Button(GraphicsOperateWords.ClearAll); _verticalClearAll.Click += async (_, _) => await InvokeFromOperator(GraphicsPlayoutActions.PlayOutAll);
        ToolTipService.SetToolTip(_verticalClearAll, "Hide every graphic on Program");
        Grid.SetColumn(_verticalClearAll, 2); header.Children.Add(_verticalClearAll);
        _verticalRoot.Children.Add(header); _verticalRoot.Children.Add(_chips); _verticalRoot.Children.Add(_verticalEmpty); _verticalRoot.Children.Add(_verticalAuto);

        ApplyOrientation();
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    /// <summary>A section header the rail reads in order (tag "section-header").</summary>
    internal static TextBlock SectionHeader(string title, Brush accent) => new() { Text = title, Tag = "section-header", FontSize = 10, CharacterSpacing = 160, Foreground = accent,
        FontFamily = StudioBrushes.Mono, VerticalAlignment = VerticalAlignment.Center, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };

    private void ApplyOrientation() { Content = _verticalRoot; _signature = ""; Refresh(); UpdateTick(); }

    /// <summary>Studio cleared (StudioWorkspace.PrepareForShutdown sets the view model to null before Unloaded):
    /// detach at once so no handler or timer outlives the shutdown path (winui-crash-class-0xc000027b.md).</summary>
    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }
    internal bool IsAttachedForProbe => _attached is not null;

    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio; _attached.PropertyChanged += OnStudioProperty; _signature = "";
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, Refresh); _refusals.Attach(_attached.GraphicsPlayout);
        Refresh(); UpdateTick();
    }
    private void Detach()
    {
        if (_attached is not null) _attached.PropertyChanged -= OnStudioProperty;
        _attached = null; _refusals?.Detach();
        UpdateTick();
    }
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.GraphicsPlayoutStatus)
            or nameof(StudioViewModel.GuestEntries)) Refresh();
    }

    private async Task Invoke(string actionId, params object?[] args)
    {
        if (_attached is not { } studio) return;
        var result = await GraphicsPlayoutActions.InvokeAsync(studio, actionId, args);
        if (!result.Ok) Report(result.Error ?? "Refused.");
        Refresh();
    }

    /// <summary>Clear all from the button: asks first (<see cref="GraphicsConfirm"/>); the control API never does.</summary>
    private async Task InvokeFromOperator(string actionId)
    {
        if (_attached is not { } studio) return;
        var result = await GraphicsPlayoutActions.InvokeFromOperatorAsync(studio, XamlRoot, actionId);
        if (!result.Ok) Report(result.Error ?? "Refused.");
        Refresh();
    }

    private void Report(string text)
    {
        _status.Text = text; ToolTipService.SetToolTip(_status, text);
        StatusReported?.Invoke(text);
    }

    public void Refresh()
    {
        if (_attached is not { } studio) return;
        RefreshVertical(studio);
    }

    private Border ArmedChip(GraphicsStripState strip)
    {
        var chip = ChipShell(StudioBrushes.Pending);
        var body = (StackPanel)chip.Child;
        body.Children.Add(new TextBlock { Text = "Armed · " + strip.AutomationMode, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Pending, VerticalAlignment = VerticalAlignment.Center });
        var disarm = GraphicsRailLook.Button("Disarm"); // idempotent; never gated on playout work
        disarm.Click += async (_, _) => { if (_attached is { } s) { var ok = await s.GraphicsWorkspace.AutomationControlAsync("disarm"); if (!ok) Report(s.GraphicsWorkspace.Status); } };
        body.Children.Add(disarm);
        ToolTipService.SetToolTip(chip, strip.Auto.Count == 0 ? "A native automation rule is armed." : "Armed rule targets: " + string.Join(", ", strip.Auto.Select(a => a.Label)));
        return chip;
    }

    // ---- vertical (rail ON AIR section) -------------------------------------------------
    private void RefreshVertical(StudioViewModel studio)
    {
        var strip = studio.GraphicsStrip;
        var playout = studio.GraphicsPlayout;
        _verticalClearAll.IsEnabled = strip.OnProgram.Count + strip.Held.Count + strip.Armed.Count > 0 && !strip.OnProgram.Concat(strip.Held).Concat(strip.Armed).Any(i => playout.IsPending(i.InstanceId));
        if (studio.GraphicsPlayoutStatus.Length > 0 && studio.GraphicsPlayoutStatus != _status.Text) { _mirroredStatus = studio.GraphicsPlayoutStatus; Report(studio.GraphicsPlayoutStatus); }
        else if (studio.GraphicsPlayoutStatus.Length == 0 && _mirroredStatus.Length > 0 && _status.Text == _mirroredStatus) { _mirroredStatus = ""; Report(""); }
        // P4 Task 9: the plates of one Tile names row are ONE chip ("Tile names · 4 people"), keyed by the row.
        Func<string, GraphicsPlaylistRow?> rowOf = playout.Row;
        Entry[] Entries(IEnumerable<GraphicsStripItem> source, bool air, string place, bool armedGroup = false)
        {
            var items = source.ToArray();
            return [.. GraphicsTileNamesChip.Group(items, rowOf).Select(i => GraphicsTileNamesChip.IsPlate(i, rowOf)
                ? new Entry(armedGroup ? i with { Label = GraphicsTileNamesChip.Text(0, armed: true) } : i, air, "", true, armedGroup, place, [.. items.Where(m => m.RowId == i.RowId)])
                : new Entry(i, air, CurrentText(studio, i), false, false, place, []))];
        }
        var onAir = Entries(strip.OnProgram, true, "air");
        // Held chips (P2) follow the on-air ones: off air, but still the operator's to Hide. They count as presented, not as cued.
        var held = Entries(strip.Held, true, "held");
        var cued = Entries(strip.OnPreview.Where(i => (i.Stays || strip.OnProgram.All(p => p.InstanceId != i.InstanceId)) && strip.Held.All(h => h.InstanceId != i.InstanceId)), false, "cue");
        // Armed (ruling 5): a group that is up with nothing drawn. Not on air, not counted as on air; a red outline only.
        var armed = Entries(strip.Armed.Where(i => strip.OnProgram.All(p => p.RowId != i.RowId)), false, "armed", armedGroup: true);
        // A chip's key is its structure. Times are not in it: the tick rewrites them in place. Whether a time exists (and the
        // armed deadline itself) is, so a newly armed auto-hide adds its line. Pending and refusals are written in place.
        if (_signature.Length == 0) { _chipViews.Clear(); _armedKey = ""; }
        _signature = "v";
        var focused = XamlRoot is null ? null : Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(XamlRoot) as UIElement;
        var focusedChip = focused is null ? null : _chipViews.Values.FirstOrDefault(v => v.Gated.Contains(focused) || ReferenceEquals(v.Update, focused) || ReferenceEquals(v.Chip, focused));
        IReadOnlyDictionary<string, string>? tieNames = null; // read once per refresh, only if a "with ..." chip exists
        var desired = new List<ChipView>();
        foreach (var (item, air, text, group, isArmed, place, members) in onAir.Concat(held).Concat(cued).Concat(armed))
        {
            var dirty = air && (group ? playout.RowDirtyOnAir(item.RowId) : IsDirty(playout, item));
            var id = ChipId(item, group, place);
            // A grouped chip's key leaves out everything that changes with who is drawn (label, count, plates, revision): those are
            // written in place below, so a person joining or leaving never rebuilds the chip under keyboard focus.
            var key = group ? $"g:{place}:{item.RowId}:{item.Owner}:{dirty}:{item.Held}:{item.HeldBy}:{item.AutoOutArmed}"
                : $"{air}:{item.InstanceId}:{item.Label}:{text}:{item.Owner}:{item.RowId}:{item.SourceId}:{item.CuePending}:{item.OnAirSinceUtc?.Ticks}:{item.AutoOutDeadlineUtc?.Ticks}:{dirty}:{item.Revision}:{item.Visibility}:{item.AutoOutArmed}:{item.Held}:{item.HeldBy}:{item.WithScene}";
            if (_chipViews.TryGetValue(id, out var view) && view.Key == key) { view.Item = item; view.Members = members; }
            else view = RailChip(item, air, text, playout, key, id, group, isArmed, members);
            desired.Add(view);
        }
        _chipViews.Clear(); foreach (var view in desired) _chipViews[view.Id] = view;
        var wanted = desired.Select(v => (UIElement)v.Chip).ToList();
        for (var i = _chips.Children.Count - 1; i >= 0; i--) if (!wanted.Contains(_chips.Children[i])) _chips.Children.RemoveAt(i);
        for (var i = 0; i < wanted.Count; i++)
        {
            var at = _chips.Children.IndexOf(wanted[i]);
            if (at == i) continue;
            if (at < 0) _chips.Children.Insert(i, wanted[i]); else _chips.Children.Move((uint)at, (uint)i);
        }
        _timed.Clear();
        foreach (var view in desired)
        {
            if (view.Since is { } since && view.Hides is { } hides) _timed.Add((view.Item, since, hides));
            var pending = view.Title is not null ? playout.IsRowPending(view.Item.RowId) : playout.IsPending(view.Item.InstanceId);
            if (view.Title is { } title) SyncGroupChip(view, title, playout);
            foreach (var button in view.Gated) Gate(button, pending);
            if (view.Update is { } update) Gate(update, playout.IsRowPending(view.Item.RowId));
            if (view.Hint is { } hint && view.HintEntry is { } entry)
            {
                // Set only when the words changed: a strip tick never relayouts the chip.
                var words = playout.HintOf(entry);
                if (hint.Text != words) { hint.Text = words; ToolTipService.SetToolTip(hint, words.Length == 0 ? null : words); }
                var want = words.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
                if (hint.Visibility != want) hint.Visibility = want;
            }
            if (view.With is { } with)
            {
                // Set only when the words changed: a Preview scene rename or change never rebuilds the chip.
                tieNames ??= studio.GraphicsTieSceneNames;
                var scene = tieNames.TryGetValue(playout.TiePreviewSceneId, out var sceneName) ? sceneName : playout.TiePreviewSceneId;
                var words = scene.Length == 0 ? "" : GraphicsOperateWords.WithScene(scene);
                if (with.Text != words) { with.Text = words; ToolTipService.SetToolTip(with, words.Length == 0 ? null : words + (view.Item.Stays ? ": this graphic stays on air through the next Take." : ": the next Take brings this graphic with the scene.")); }
            }
            var refusal = RefusalOf(playout, view.Item);
            if (view.Refusal.Text != refusal) view.Refusal.Text = refusal;
            view.Refusal.Visibility = refusal.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        }
        // Focus that sat on a chip that is still here, but lost it while the chip moved, goes back to the same element; focus on a
        // chip that left (hidden or taken) moves to the first remaining chip rather than to the window root.
        if (focused is not null && focusedChip is not null && focused.FocusState == FocusState.Unfocused)
        {
            if (_chipViews.ContainsValue(focusedChip)) focused.Focus(FocusState.Programmatic);
            else if (desired.FirstOrDefault()?.Gated.FirstOrDefault(b => b.IsEnabled) is { } next) next.Focus(FocusState.Programmatic);
        }
        _verticalEmpty.Visibility = onAir.Length + held.Length + cued.Length + armed.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
        // Armed is counted apart from on air: the tally and this count read drawn plates only (ruling 5).
        var count = onAir.Length + held.Length + cued.Length + armed.Length == 0 ? "" : $"{onAir.Length} on air" + (held.Length > 0 ? $" · {held.Length} held" : "") + (cued.Length > 0 ? $" · {cued.Length} cued" : "") + (armed.Length > 0 ? $" · {armed.Length} armed" : "");
        if (_verticalCount.Text != count) _verticalCount.Text = count;
        var armedKey = strip.AutomationArmed ? strip.AutomationMode + "|" + string.Join(",", strip.Auto.Select(a => a.Label)) : "";
        if (armedKey != _armedKey)
        {
            _armedKey = armedKey; _verticalAuto.Children.Clear();
            if (strip.AutomationArmed) _verticalAuto.Children.Add(ArmedChip(strip));
        }
        UpdateTimes();
        UpdateTick();
    }

    /// <summary>A pending chip button is disabled, except the one holding focus, which stays focusable but inert (dimmed, status
    /// "Still changing"), so a keyboard operator's focus is never thrown away mid-operation.</summary>
    private static void Gate(Button button, bool pending)
    {
        var keepFocus = pending && button.FocusState != FocusState.Unfocused;
        button.IsEnabled = !pending || keepFocus;
        button.Opacity = pending ? 0.5 : 1;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetItemStatus(button, pending ? StillChanging : "");
    }
    private const string StillChanging = "Still changing";
    private static bool Inert(Button button) => Microsoft.UI.Xaml.Automation.AutomationProperties.GetItemStatus(button) == StillChanging;

    /// <summary>The row's current text: a guest's or names-list line's title, else the row's title field.</summary>
    internal static string CurrentText(StudioViewModel studio, GraphicsStripItem item)
    {
        if (item.RowId.Length == 0 || studio.GraphicsPlayout.Row(item.RowId) is not { } row) return "";
        if (item.SourceId.Length > 0)
            return (studio.GuestEntries.FirstOrDefault(e => e.RowId == row.Id && e.SourceId == item.SourceId)
                ?? GraphicsPlayoutService.VariantEntries(row).FirstOrDefault(e => e.SourceId == item.SourceId))?.Title ?? "";
        if (row.Kind == CoreVideoPro.MediaCore.Models.GraphicsPlaylistRow.Caption) return GraphicsPlayoutService.CaptionOf(row).Text;
        return new[] { "title", "subtitle", "label" }.Where(row.Fields.ContainsKey).Select(k => GraphicsRowFields.Text(row, k)).FirstOrDefault(t => t.Length > 0) ?? "";
    }

    /// <summary>The inline refusal for a chip's row (or its own instance for a Design instance), "" when none.</summary>
    private static string RefusalOf(GraphicsPlayoutService playout, GraphicsStripItem item) => playout.Refusal(playout.RowOf(item.InstanceId)?.Id ?? item.InstanceId) ?? "";

    /// <summary>The chip's amber Update state: a playlist instance on Program whose row has edits not on air
    /// (<see cref="GraphicsPlayoutService.InstanceDirtyOnAir"/>, native truth).</summary>
    internal static bool IsDirty(GraphicsPlayoutService playout, GraphicsStripItem item) =>
        item.Owner is "playlist" or GraphicsPlayoutService.AutoOwner or GraphicsPlayoutService.WebOwner or GraphicsPlayoutService.CaptionOwner && item.RowId.Length > 0 && playout.InstanceDirtyOnAir(item.InstanceId);

    /// <summary>Update: the row's edits go to Program without replaying the entrance. A refusal shows on the row.</summary>
    private async Task UpdateRow(string rowId)
    {
        if (_attached is not { } studio) return;
        var result = await studio.GraphicsPlayout.UpdateRowOnAirAsync(rowId);
        if (!result.Accepted) Report(result.Reason);
        Refresh();
    }

    private IReadOnlyList<GraphicsMenuItem> ChipMenuItems(GraphicsStripItem item)
    {
        if (_attached is not { } studio) return [];
        var playout = studio.GraphicsPlayout;
        var live = studio.GraphicsStrip.OnProgram.FirstOrDefault(i => i.InstanceId == item.InstanceId) ?? item;
        var row = live.RowId.Length > 0 ? playout.Row(live.RowId) : null;
        // This strip lives in the rail, so Edit text… selects the row in the rail's EDIT section (inRail). A Tile names chip is the group's.
        var group = row is { Kind: CoreVideoPro.MediaCore.Models.GraphicsPlaylistRow.TileNames };
        return GraphicsRowMenuBuilder.BuildChipItems(row, group ? playout.RowDirtyOnAir(row!.Id) : IsDirty(playout, live), live.AutoOutArmed, live.InstanceId, inRail: true,
            designId: row is null ? null : studio.GraphicsDesignForRow(row)?.DesignId, tileNamesGroup: group);
    }

    /// <summary>Runs a chip menu item through the shared <see cref="ContextMenuDispatcher"/>: Hide and Update go to their control
    /// actions; Edit text, the builder fallback of Edit design and Stop auto-hide are local to the rail.</summary>
    private async Task RunChipMenuAsync(GraphicsStripItem item, GraphicsMenuItem menuItem, FrameworkElement owner)
    {
        if (_attached is not { } studio) return;
        var local = new Dictionary<string, Func<IReadOnlyList<object?>, Task>>(StringComparer.Ordinal)
        {
            [GraphicsRowMenuBuilder.EditText] = _ => { EditTextRequested?.Invoke(item.RowId); return Task.CompletedTask; },
            [GraphicsRowMenuBuilder.EditDesign] = _ => { studio.OpenGraphicInDesign(item.RowId); return Task.CompletedTask; },
            [GraphicsRowMenuBuilder.StopAutoHide] = _ => { studio.GraphicsPlayout.StopAutoHide(item.InstanceId); Refresh(); return Task.CompletedTask; },
        };
        await ContextMenuDispatcher.InvokeAsync(studio, XamlRoot, menuItem, local, report: Report, focusOrigin: owner);
        if (ContextMenuDispatcher.RouteOf(menuItem.ActionId) == ContextMenuRoute.Playout) Refresh();
    }

    private ChipView RailChip(GraphicsStripItem item, bool onAir, string text, GraphicsPlayoutService playout, string key, string id, bool group, bool isArmed, IReadOnlyList<GraphicsStripItem> members)
    {
        ChipBuildsForProbe++;
        var held = item.Held.Length > 0;
        // Held (P2): waiting for a slot is pending (amber, not on air); suspended is dim. Never the red of Program. An armed Tile names group
        // (P4) is up but not on air: the red outline only, a hollow dot.
        var accent = held ? (item.Held == "waiting" ? StudioBrushes.Pending : StudioBrushes.Dim) : onAir || isArmed ? StudioBrushes.Air : StudioBrushes.Preview;
        // The Scenes column's tally language: on air is a red border on the red card fill, cued a green border on the green fill.
        // Held and armed keep the plain card (held is not on Program; armed is the red outline only, nothing drawn).
        var fill = held || isArmed ? StudioBrushes.Surface : onAir ? StudioBrushes.AirTint : StudioBrushes.PreviewTint;
        var chip = new Border { Tag = item.InstanceId, Background = fill, BorderBrush = accent, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(GraphicsRailLook.CardRadius),
            Padding = new Thickness(GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY, GraphicsRailLook.CardPadY, GraphicsRailLook.CardPadY), MinHeight = 44 };
        if (held) chip.Opacity = 0.75;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(chip, (held ? "Held: " : isArmed ? "Armed: " : onAir ? "On air: " : "Cued: ") + item.Label);
        var grid = new Grid { ColumnSpacing = GraphicsRailLook.HeadSpacing };
        foreach (var width in new[] { GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto }) grid.ColumnDefinitions.Add(new() { Width = width });
        grid.Children.Add(isArmed ? new Ellipse { Width = 8, Height = 8, Stroke = accent, StrokeThickness = 1.5, VerticalAlignment = VerticalAlignment.Center }
            : new Ellipse { Width = 8, Height = 8, Fill = accent, VerticalAlignment = VerticalAlignment.Center });
        var lines = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        var titleBlock = new TextBlock { Text = item.Label, FontSize = GraphicsRailLook.NameSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis };
        lines.Children.Add(titleBlock);
        var detail = new List<string>();
        if (text.Length > 0) detail.Add(text);
        if (item.Owner != "playlist") detail.Add(item.Owner);
        if (item.CuePending) detail.Add("preparing");
        if (detail.Count > 0) lines.Children.Add(GraphicsRailLook.Secondary(string.Join(" · ", detail)));
        if (held)
        {
            // The core's scene hold ("@scene") arrives already worded: "hidden in this scene", not "hidden under ...".
            var why = item.Held == "waiting" ? (item.HeldBy.Length > 0 ? GraphicsOperateWords.WaitingFor(item.HeldBy) : "waiting for a slot")
                : item.HeldBy == GraphicsOperateWords.HiddenInThisScene ? item.HeldBy
                : item.HeldBy.Length > 0 ? GraphicsOperateWords.HiddenUnder(item.HeldBy) : "hidden";
            lines.Children.Add(new TextBlock { Text = why, Tag = "held-reason", FontSize = 11, Foreground = item.Held == "waiting" ? StudioBrushes.Pending : StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
        }
        var refusalLine = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Tag = "refusal", Visibility = Visibility.Collapsed };
        TextBlock? withLine = null;
        if (!onAir && item.WithScene)
        {
            withLine = new TextBlock { Tag = "with-scene", FontSize = 11, Foreground = StudioBrushes.Preview, TextTrimming = TextTrimming.CharacterEllipsis };
            lines.Children.Add(withLine);
        }
        lines.Children.Add(refusalLine);
        var view = new ChipView { Key = key, Id = id, Chip = chip, Item = item, Refusal = refusalLine, With = withLine, Members = members, Armed = isArmed };
        if (group) { view.Title = titleBlock; GroupPeople(view, lines); }
        if (!onAir && !group && item.Owner == "playlist" && item.RowId.Length > 0)
        {
            // A cued chip says what its Show would replace or hide (P2); the refresh writes the words in place.
            view.Hint = new TextBlock { Tag = "slot-hint", FontSize = 11, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis, Visibility = Visibility.Collapsed };
            view.HintEntry = new GraphicsPlaylistEntry(item.RowId, item.SourceId, item.Label, "");
            lines.Children.Add(view.Hint);
        }
        Grid.SetColumn(lines, 1); grid.Children.Add(lines);
        if (onAir)
        {
            var times = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Right };
            var since = new TextBlock { FontSize = 12, FontFamily = StudioBrushes.Mono, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = held ? (item.Held == "waiting" ? StudioBrushes.Pending : StudioBrushes.Muted) : StudioBrushes.AirText, HorizontalAlignment = HorizontalAlignment.Right };
            var hides = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Muted, HorizontalAlignment = HorizontalAlignment.Right, Visibility = Visibility.Collapsed };
            ToolTipService.SetToolTip(since, held ? "Held off air: not on Program right now" : "Time on air, as this app observed it");
            times.Children.Add(since); times.Children.Add(hides);
            view.Since = since; view.Hides = hides;
            Grid.SetColumn(times, 2); grid.Children.Add(times);
        }
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        if (onAir)
        {
            if (IsDirty(playout, item))
            {
                var update = GraphicsRailLook.Fill(GraphicsRailLook.Button(GraphicsOperateWords.Update), StudioBrushes.Pending); view.Update = update;
                update.Tag = "update";
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(update, GraphicsOperateWords.Update + " " + item.Label);
                ToolTipService.SetToolTip(update, "This row has edits not on air. Update puts them on Program without replaying the entrance.");
                update.Click += async (_, _) => { if (!Inert(update)) await UpdateRow(item.RowId); };
                buttons.Children.Add(update);
            }
            var hide = GraphicsRailLook.Button(GraphicsOperateWords.Hide); view.Gated.Add(hide);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(hide, GraphicsOperateWords.Hide + " " + (group ? "tile names" : item.Label));
            // A grouped chip's Hide is the group's, read from the chip as it is now (never the plate it was built from).
            if (group) hide.Click += async (_, _) => { if (!Inert(hide)) await Invoke(GraphicsPlayoutActions.RowToggle, view.Item.RowId, "", GraphicsRowToggle.DirectionHide); };
            else hide.Click += async (_, _) => { if (!Inert(hide)) await Invoke(GraphicsPlayoutActions.PlayOut, item.InstanceId); };
            buttons.Children.Add(hide);
        }
        else if (isArmed)
        {
            // Armed: a press hides it (a toggle treats armed as up), so the chip's one button is Hide.
            var hide = GraphicsRailLook.Button(GraphicsOperateWords.Hide); view.Gated.Add(hide);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(hide, GraphicsOperateWords.Hide + " tile names");
            ToolTipService.SetToolTip(hide, "Take the tile names down. Nothing is drawn yet: nobody is on screen to name (no multi-up tile and no solo shot).");
            hide.Click += async (_, _) => { if (!Inert(hide)) await Invoke(GraphicsPlayoutActions.RowToggle, view.Item.RowId, "", GraphicsRowToggle.DirectionHide); };
            buttons.Children.Add(hide);
        }
        else
        {
            if (item.Owner == "playlist" && item.RowId.Length > 0 && !item.Stays)
            {
                var show = GraphicsRailLook.Button(GraphicsOperateWords.Show); view.Gated.Add(show);
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(show, GraphicsOperateWords.Show + " " + item.Label);
                object?[] target = item.SourceId.Length == 0 || group ? [item.RowId] : [item.RowId, item.SourceId];
                show.Click += async (_, _) => { if (!Inert(show)) await Invoke(GraphicsPlayoutActions.PlayIn, target); };
                buttons.Children.Add(show);
            }
            // A tie preview is the core's own (no operator cue behind it), so there is no cue to remove.
            if (!item.WithScene)
            {
                var remove = GraphicsRailLook.IconButton("✕"); view.Gated.Add(remove);
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(remove, GraphicsOperateWords.RemoveCue + " " + item.Label);
                ToolTipService.SetToolTip(remove, GraphicsOperateWords.RemoveCue);
                // A grouped chip removes the cue of every plate it stands for, as it is now.
                if (group) remove.Click += async (_, _) => { if (Inert(remove)) return; foreach (var member in view.Members.ToArray()) await Invoke(GraphicsPlayoutActions.PreviewRemove, member.InstanceId); };
                else remove.Click += async (_, _) => { if (!Inert(remove)) await Invoke(GraphicsPlayoutActions.PreviewRemove, item.InstanceId); };
                buttons.Children.Add(remove);
            }
        }
        Grid.SetColumn(buttons, 3); grid.Children.Add(buttons);
        chip.Child = grid;
        if (onAir) ContextMenuRenderer.Attach(chip, () => ChipMenuItems(view.Item), menuItem => RunChipMenuAsync(view.Item, menuItem, chip));
        ToolTipService.SetToolTip(lines, group
            ? (isArmed ? "Tile names are up but nothing is drawn: nobody is on screen to name on Program (no multi-up tile and no solo shot). Not on air." : "One name plate per person on screen: a compact plate per tile, or the full plate in a solo shot. Hide takes them all down.")
            : $"{item.Label} · {item.InstanceId} · r{item.Revision} · {item.Visibility}" + (item.AutoOutArmed ? " · hides automatically" : ""));
        return view;
    }

    /// <summary>The grouped chip's expandable people list (names only: the people list with Fix name… is the row's, under SHOW GRAPHICS).</summary>
    private static void GroupPeople(ChipView view, StackPanel lines)
    {
        var list = new StackPanel { Spacing = 2, Padding = new Thickness(0, 2, 0, 0) };
        var expander = new Expander { Tag = "tile-names-chip-people", Header = new TextBlock { Text = "People", FontSize = 11, Foreground = StudioBrushes.Muted }, Content = list,
            HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Left, Padding = new Thickness(8, 4, 8, 6), MinHeight = 0 };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(expander, "People with tile names");
        view.People = list; lines.Children.Add(expander);
    }

    /// <summary>Writes a grouped chip's title and people in place: only the text that changed, and a person's line is added or removed, never the chip.</summary>
    private void SyncGroupChip(ChipView view, TextBlock title, GraphicsPlayoutService playout)
    {
        var label = view.Item.Label;
        if (title.Text != label) title.Text = label;
        if (view.People is not { } list) return;
        var names = playout.PlatesOf(view.Item.RowId).ToDictionary(p => p.SourceId, p => p.Name, StringComparer.Ordinal);
        var ordered = view.Members.Select(m => (m.SourceId, Name: names.TryGetValue(m.SourceId, out var n) && n.Length > 0 ? n : m.SourceId)).ToArray();
        var signature = string.Join('|', ordered.Select(o => o.SourceId + "=" + o.Name));
        if (signature == view.PeopleSignature) return;
        view.PeopleSignature = signature;
        var keep = ordered.Select(o => o.SourceId).ToHashSet(StringComparer.Ordinal);
        foreach (var gone in view.PersonLines.Keys.Where(k => !keep.Contains(k)).ToArray()) { list.Children.Remove(view.PersonLines[gone]); view.PersonLines.Remove(gone); }
        for (var i = 0; i < ordered.Length; i++)
        {
            if (!view.PersonLines.TryGetValue(ordered[i].SourceId, out var line))
            {
                line = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis };
                view.PersonLines[ordered[i].SourceId] = line; list.Children.Insert(Math.Min(i, list.Children.Count), line);
            }
            if (line.Text != ordered[i].Name) line.Text = ordered[i].Name;
        }
    }

    /// <summary>Rewrites only the time strings (Text set only when it changed; nothing else is touched).</summary>
    private void UpdateTimes()
    {
        var now = DateTime.UtcNow;
        foreach (var (item, onAir, hides) in _timed)
        {
            var since = GraphicsRailText.AirTime(item, now);
            if (onAir.Text != since) onAir.Text = since;
            var left = GraphicsRailText.HidesIn(item.AutoOutDeadlineUtc, now);
            if (hides.Text != left) { hides.Text = left; hides.Visibility = left.Length == 0 ? Visibility.Collapsed : Visibility.Visible; }
        }
    }

    internal bool TickRunningForProbe => _tick is not null;

    /// <summary>The 1 Hz chip tick runs only while the vertical form is attached and has a time to show;
    /// Detach (Unloaded, or Studio set to null by the view model clear at shutdown) stops it.</summary>
    private void UpdateTick()
    {
        var want = _attached is not null && _timed.Count > 0;
        if (want && _tick is null && DispatcherQueue is { } queue)
        {
            _tick = queue.CreateTimer();
            _tick.Interval = TimeSpan.FromSeconds(1);
            _tick.Tick += (_, _) => UpdateTimes();
            _tick.Start();
        }
        else if (!want && _tick is not null) { _tick.Stop(); _tick = null; }
    }

    private static Border ChipShell(Brush accent) => new() {
        Background = StudioBrushes.Surface, BorderBrush = accent, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(GraphicsRailLook.CardRadius),
        Padding = new Thickness(GraphicsRailLook.CardPadX, 4, 4, 4), VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Left,
        Child = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 } };

    private static TextBlock Muted(string text) => new() { Text = text, FontSize = 11, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
}

/// <summary>Studio palette for code-built graphics controls: the app's theme resources
/// (StudioTheme.xaml / App.xaml), never literal hex where a token exists.</summary>
internal static class StudioBrushes
{
    public static Brush Background => Lookup("StudioBackgroundBrush", 0x0A, 0x0B, 0x0C);
    public static Brush Panel => Lookup("StudioPanelBrush", 0x10, 0x13, 0x15);
    public static Brush SurfaceRaised => Lookup("StudioSurfaceRaisedBrush", 0x1B, 0x1F, 0x22);
    public static Brush Field => Lookup("StudioFieldBrush", 0x0E, 0x11, 0x12);
    public static Brush Border => Lookup("StudioBorderBrush", 0x30, 0x3B, 0x46);
    public static Brush Accent => Lookup("StudioAccentBrush", 0x22, 0xC8, 0x6E);
    public static Brush Preview => Lookup("StudioLiveBrush", 0x22, 0xC8, 0x6E);   // cued / Preview (green)
    public static Brush Pending => Lookup("StudioProgramBrush", 0xE8, 0xA4, 0x1F); // armed, staged or waiting (amber)
    public static Brush Air => Lookup("StudioAirBrush", 0xE5, 0x43, 0x3F);
    public static Brush Text => Lookup("StudioTextBrush", 0xE9, 0xED, 0xEF);
    public static Brush Muted => Lookup("StudioMutedBrush", 0x8B, 0x94, 0x9B);
    public static Brush Dim => Lookup("StudioDimBrush", 0x5C, 0x65, 0x6B);
    /// <summary>Scene ties (P3): the purple of the rail and Manage scene badges.</summary>
    public static Brush SceneTie => Lookup("StudioSceneTieBrush", 0xA7, 0x8B, 0xFA);
    /// <summary>A card one step up from the panel (rail rows and chips).</summary>
    public static Brush Surface => Lookup("StudioSurfaceBrush", 0x16, 0x19, 0x1B);
    /// <summary>The filled plate of a Studio control (the transport buttons' #1A2229).</summary>
    public static Brush ControlFill => Lookup("StudioControlBrush", 0x1A, 0x22, 0x29);
    /// <summary>Tally fills: the Scenes column's PROGRAM and PREVIEW card colours.</summary>
    public static Brush AirTint => Lookup("StudioAirTintBrush", 0x24, 0x15, 0x18);
    public static Brush PreviewTint => Lookup("StudioLiveTintBrush", 0x12, 0x24, 0x1E);
    /// <summary>Air red for small text on dark fills (time on air): 6:1 where StudioAirBrush is about 4.3:1.</summary>
    public static Brush AirText => Lookup("StudioAirTextBrush", 0xF0, 0x74, 0x70);
    public static FontFamily Mono => Application.Current?.Resources.TryGetValue("StudioMonoFont", out var font) == true && font is FontFamily family ? family : new FontFamily("Consolas");

    private static Brush Lookup(string key, byte r, byte g, byte b) =>
        Application.Current?.Resources.TryGetValue(key, out var value) == true && value is Brush brush ? brush : new SolidColorBrush(Windows.UI.Color.FromArgb(255, r, g, b));

    public static Button GhostButton(string label) => new() { Content = label, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Padding = new Thickness(12, 6, 12, 6), MinHeight = 32,
        CornerRadius = new CornerRadius(8), Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent), Foreground = Text, BorderBrush = Border, BorderThickness = new Thickness(1) };
    public static Button AccentButton(string label) { var b = GhostButton(label); b.Background = Accent; b.Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x06, 0x17, 0x0D)); b.BorderThickness = new Thickness(0); return b; }
    public static Button ChipButton(string label) { var b = GhostButton(label); b.FontSize = 11; b.Padding = new Thickness(8, 2, 8, 2); b.MinHeight = 22; b.CornerRadius = new CornerRadius(10); return b; }
    public static Border Badge(string text) => new() { Background = Field, BorderBrush = Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(4), Padding = new Thickness(5, 1, 5, 1), VerticalAlignment = VerticalAlignment.Center,
        Child = new TextBlock { Text = text, FontSize = 9, FontFamily = Mono, CharacterSpacing = 120, Foreground = Muted } };
    /// <summary>Hotkey badge: Consolas on purpose (the approved canvas), distinct from telemetry mono labels.</summary>
    public static Border HotkeyBadge(string hotkey) => new() { Width = 36, Height = 24, Background = Field, BorderBrush = Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(5), VerticalAlignment = VerticalAlignment.Center,
        Child = new TextBlock { Text = hotkey.Length == 0 ? "—" : hotkey, FontSize = 11, FontFamily = new FontFamily("Consolas"), FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = hotkey.Length == 0 ? Dim : Text, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center } };
}
