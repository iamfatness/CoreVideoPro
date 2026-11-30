using GraphicsPlaylistEntry = CoreVideoPro.MediaCore.Models.GraphicsPlaylistEntry;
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
    private readonly StackPanel _verticalRoot = new() { Spacing = 6 };
    private readonly StackPanel _chips = new() { Spacing = 6 };
    private readonly StackPanel _verticalAuto = new() { Spacing = 6 };
    private readonly TextBlock _verticalEmpty = Muted("Nothing on air or cued");
    private readonly TextBlock _verticalCount = Muted("");
    private readonly Button _verticalClearAll;
    private readonly List<(GraphicsStripItem Item, TextBlock OnAir, TextBlock HidesIn)> _timed = [];
    /// <summary>One chip as built, keyed by its structure (P1 final review I3): pending, refusal and the Update button's enabled
    /// state are written in place, so a state refresh never rebuilds a chip under keyboard focus.</summary>
    private sealed class ChipView
    {
        public required string Key { get; init; }
        public required Border Chip { get; init; }
        public required GraphicsStripItem Item { get; init; }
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

    private string _armedKey = "";
    /// <summary>A tied graphic that stays on air through the next cut has two chips (ON AIR and its Preview "with ..." chip): the id alone is not unique.</summary>
    private static string ViewKey(GraphicsStripItem item) => (item.Stays ? "stay:" : "") + item.InstanceId;
    /// <summary>Chips built since the control was created (the probe reads it to prove a state refresh rebuilt nothing).</summary>
    internal int ChipBuildsForProbe { get; private set; }
    private DispatcherQueueTimer? _tick;
    private GraphicsRefusalWatcher? _refusals;
    private string _signature = "";

    public GraphicsOnAirStripControl()
    {
        var header = new Grid { ColumnSpacing = 8 };
        header.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        header.Children.Add(SectionHeader(GraphicsOperateWords.OnAirHeader, StudioBrushes.Air));
        Grid.SetColumn(_verticalCount, 1); header.Children.Add(_verticalCount);
        _verticalClearAll = StudioBrushes.ChipButton(GraphicsOperateWords.ClearAll); _verticalClearAll.Click += async (_, _) => await InvokeFromOperator(GraphicsPlayoutActions.PlayOutAll);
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
        var disarm = StudioBrushes.ChipButton("Disarm"); // idempotent; never gated on playout work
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
        _verticalClearAll.IsEnabled = strip.OnProgram.Count + strip.Held.Count > 0 && !strip.OnProgram.Concat(strip.Held).Any(i => playout.IsPending(i.InstanceId));
        if (studio.GraphicsPlayoutStatus.Length > 0 && studio.GraphicsPlayoutStatus != _status.Text) Report(studio.GraphicsPlayoutStatus);
        var onAir = strip.OnProgram.Select(i => (Item: i, OnAir: true, Text: CurrentText(studio, i))).ToArray();
        // Held chips (P2) follow the on-air ones: off air, but still the operator's to Hide. They count as presented, not as cued.
        var held = strip.Held.Select(i => (Item: i, OnAir: true, Text: CurrentText(studio, i))).ToArray();
        var cued = strip.OnPreview.Where(i => (i.Stays || strip.OnProgram.All(p => p.InstanceId != i.InstanceId)) && strip.Held.All(h => h.InstanceId != i.InstanceId)).Select(i => (Item: i, OnAir: false, Text: CurrentText(studio, i))).ToArray();
        // A chip's key is its structure. Times are not in it: the tick rewrites them in place. Whether a time exists (and the
        // armed deadline itself) is, so a newly armed auto-hide adds its line. Pending and refusals are written in place.
        if (_signature.Length == 0) { _chipViews.Clear(); _armedKey = ""; }
        _signature = "v";
        var focused = XamlRoot is null ? null : Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(XamlRoot) as UIElement;
        var focusedChip = focused is null ? null : _chipViews.Values.FirstOrDefault(v => v.Gated.Contains(focused) || ReferenceEquals(v.Update, focused) || ReferenceEquals(v.Chip, focused));
        IReadOnlyDictionary<string, string>? tieNames = null; // read once per refresh, only if a "with ..." chip exists
        var desired = new List<ChipView>();
        foreach (var (item, air, text) in onAir.Concat(held).Concat(cued))
        {
            var dirty = air && IsDirty(playout, item);
            var key = $"{air}:{item.InstanceId}:{item.Label}:{text}:{item.Owner}:{item.RowId}:{item.SourceId}:{item.CuePending}:{item.OnAirSinceUtc?.Ticks}:{item.AutoOutDeadlineUtc?.Ticks}:{dirty}:{item.Revision}:{item.Visibility}:{item.AutoOutArmed}:{item.Held}:{item.HeldBy}:{item.WithScene}";
            desired.Add(_chipViews.TryGetValue(ViewKey(item), out var view) && view.Key == key ? view : RailChip(item, air, text, playout, key));
        }
        _chipViews.Clear(); foreach (var view in desired) _chipViews[ViewKey(view.Item)] = view;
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
            var pending = playout.IsPending(view.Item.InstanceId);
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
        _verticalEmpty.Visibility = onAir.Length + held.Length + cued.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
        var count = onAir.Length + held.Length + cued.Length == 0 ? "" : $"{onAir.Length} on air" + (held.Length > 0 ? $" · {held.Length} held" : "") + (cued.Length > 0 ? $" · {cued.Length} cued" : "");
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
        // This strip lives in the rail, so Edit text… selects the row in the rail's EDIT section (inRail).
        return GraphicsRowMenuBuilder.BuildChipItems(row, IsDirty(playout, live), live.AutoOutArmed, live.InstanceId, inRail: true,
            designId: row is null ? null : studio.GraphicsDesignForRow(row)?.DesignId);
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

    private ChipView RailChip(GraphicsStripItem item, bool onAir, string text, GraphicsPlayoutService playout, string key)
    {
        ChipBuildsForProbe++;
        var held = item.Held.Length > 0;
        // Held (P2): waiting for a slot is pending (amber, not on air); suspended is dim. Never the red of Program.
        var accent = held ? (item.Held == "waiting" ? StudioBrushes.Pending : StudioBrushes.Dim) : onAir ? StudioBrushes.Air : StudioBrushes.Preview;
        var chip = new Border { Tag = item.InstanceId, Background = StudioBrushes.SurfaceRaised, BorderBrush = accent, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8),
            Padding = new Thickness(10, 6, 6, 6) };
        if (held) chip.Opacity = 0.75;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(chip, (held ? "Held: " : onAir ? "On air: " : "Cued: ") + item.Label);
        var grid = new Grid { ColumnSpacing = 8 };
        foreach (var width in new[] { GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto }) grid.ColumnDefinitions.Add(new() { Width = width });
        grid.Children.Add(new Ellipse { Width = 8, Height = 8, Fill = accent, VerticalAlignment = VerticalAlignment.Center });
        var lines = new StackPanel { Spacing = 1, VerticalAlignment = VerticalAlignment.Center };
        lines.Children.Add(new TextBlock { Text = item.Label, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis });
        var detail = new List<string>();
        if (text.Length > 0) detail.Add(text);
        if (item.Owner != "playlist") detail.Add(item.Owner);
        if (item.CuePending) detail.Add("preparing");
        if (detail.Count > 0) lines.Children.Add(new TextBlock { Text = string.Join(" · ", detail), FontSize = 11, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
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
        var view = new ChipView { Key = key, Chip = chip, Item = item, Refusal = refusalLine, With = withLine };
        if (!onAir && item.Owner == "playlist" && item.RowId.Length > 0)
        {
            // A cued chip says what its Show would replace or hide (P2); the refresh writes the words in place.
            view.Hint = new TextBlock { Tag = "slot-hint", FontSize = 10, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis, Visibility = Visibility.Collapsed };
            view.HintEntry = new GraphicsPlaylistEntry(item.RowId, item.SourceId, item.Label, "");
            lines.Children.Add(view.Hint);
        }
        Grid.SetColumn(lines, 1); grid.Children.Add(lines);
        if (onAir)
        {
            var times = new StackPanel { Spacing = 1, VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Right };
            var since = new TextBlock { FontSize = 11, FontFamily = StudioBrushes.Mono, Foreground = held ? (item.Held == "waiting" ? StudioBrushes.Pending : StudioBrushes.Muted) : StudioBrushes.Air, HorizontalAlignment = HorizontalAlignment.Right };
            var hides = new TextBlock { FontSize = 10, Foreground = StudioBrushes.Muted, HorizontalAlignment = HorizontalAlignment.Right, Visibility = Visibility.Collapsed };
            ToolTipService.SetToolTip(since, held ? "Held off air: not on Program right now" : "Time on air, as this app observed it");
            times.Children.Add(since); times.Children.Add(hides);
            view.Since = since; view.Hides = hides;
            Grid.SetColumn(times, 2); grid.Children.Add(times);
        }
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, VerticalAlignment = VerticalAlignment.Center };
        if (onAir)
        {
            if (IsDirty(playout, item))
            {
                var update = StudioBrushes.ChipButton(GraphicsOperateWords.Update); view.Update = update;
                update.Background = StudioBrushes.Pending; update.Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x1A, 0x12, 0x02)); update.BorderThickness = new Thickness(0);
                update.Tag = "update";
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(update, GraphicsOperateWords.Update + " " + item.Label);
                ToolTipService.SetToolTip(update, "This row has edits not on air. Update puts them on Program without replaying the entrance.");
                update.Click += async (_, _) => { if (!Inert(update)) await UpdateRow(item.RowId); };
                buttons.Children.Add(update);
            }
            var hide = StudioBrushes.ChipButton(GraphicsOperateWords.Hide); view.Gated.Add(hide);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(hide, GraphicsOperateWords.Hide + " " + item.Label);
            hide.Click += async (_, _) => { if (!Inert(hide)) await Invoke(GraphicsPlayoutActions.PlayOut, item.InstanceId); };
            buttons.Children.Add(hide);
        }
        else
        {
            if (item.Owner == "playlist" && item.RowId.Length > 0 && !item.Stays)
            {
                var show = StudioBrushes.ChipButton(GraphicsOperateWords.Show); view.Gated.Add(show);
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(show, GraphicsOperateWords.Show + " " + item.Label);
                object?[] target = item.SourceId.Length == 0 ? [item.RowId] : [item.RowId, item.SourceId];
                show.Click += async (_, _) => { if (!Inert(show)) await Invoke(GraphicsPlayoutActions.PlayIn, target); };
                buttons.Children.Add(show);
            }
            // A tie preview is the core's own (no operator cue behind it), so there is no cue to remove.
            if (!item.WithScene)
            {
                var remove = StudioBrushes.ChipButton("✕"); view.Gated.Add(remove);
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(remove, GraphicsOperateWords.RemoveCue + " " + item.Label);
                ToolTipService.SetToolTip(remove, GraphicsOperateWords.RemoveCue);
                remove.Click += async (_, _) => { if (!Inert(remove)) await Invoke(GraphicsPlayoutActions.PreviewRemove, item.InstanceId); };
                buttons.Children.Add(remove);
            }
        }
        Grid.SetColumn(buttons, 3); grid.Children.Add(buttons);
        chip.Child = grid;
        if (onAir) ContextMenuRenderer.Attach(chip, () => ChipMenuItems(item), menuItem => RunChipMenuAsync(item, menuItem, chip));
        ToolTipService.SetToolTip(lines, $"{item.Label} · {item.InstanceId} · r{item.Revision} · {item.Visibility}" + (item.AutoOutArmed ? " · hides automatically" : ""));
        return view;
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
        Background = StudioBrushes.SurfaceRaised, BorderBrush = accent, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(14),
        Padding = new Thickness(10, 3, 4, 3), VerticalAlignment = VerticalAlignment.Center,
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
