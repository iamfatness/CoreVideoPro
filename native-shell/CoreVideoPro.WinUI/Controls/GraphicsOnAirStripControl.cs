using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The graphics On Air strip (issue #1076): ON PROGRAM chips (Hide), cued chips
/// (Remove cue), the armed-automation chip (Disarm), Clear all and Clear cued. Bound
/// ONLY to <see cref="StudioViewModel.GraphicsStrip"/>, which is native instance truth; a
/// button press never changes a chip here, only the next native snapshot does.
/// <see cref="Vertical"/> is the Studio rail's ON AIR section (P1, spec 6.1): one full-width chip per
/// instance, on air first. An on-air chip shows its label, current text, time on air (m:ss) and
/// "hides in Ns" when an auto-hide is armed, plus Hide; a cued chip shows Show and ✕ (Remove cue).
/// A 1 Hz tick rewrites only the two time strings, never the chip list (stutter anti-goal).</summary>
public sealed class GraphicsOnAirStripControl : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsOnAirStripControl), new PropertyMetadata(null, (d, e) => ((GraphicsOnAirStripControl)d).OnStudioChanged(e.NewValue)));
    public static readonly DependencyProperty VerticalProperty = DependencyProperty.Register(nameof(Vertical), typeof(bool),
        typeof(GraphicsOnAirStripControl), new PropertyMetadata(false, (d, _) => ((GraphicsOnAirStripControl)d).ApplyOrientation()));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }
    /// <summary>True in the Studio rail: a vertical ON AIR section instead of the horizontal strip.</summary>
    public bool Vertical { get => (bool)GetValue(VerticalProperty); set => SetValue(VerticalProperty, value); }

    /// <summary>A refusal or status line; the rail shows it in its footer.</summary>
    internal event Action<string>? StatusReported;

    private StudioViewModel? _attached;
    private readonly StackPanel _program = new() { Orientation = Orientation.Horizontal, Spacing = 6 }, _preview = new() { Orientation = Orientation.Horizontal, Spacing = 6 };
    private readonly StackPanel _auto = new() { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock _programEmpty = Muted("No graphics on air"), _previewEmpty = Muted("Nothing staged for the next Take"), _status = Muted("");
    private readonly Button _playOutAll, _clearPreview;
    private readonly Grid _horizontalRoot;
    // Vertical (rail) form.
    private readonly StackPanel _verticalRoot = new() { Spacing = 6 };
    private readonly StackPanel _chips = new() { Spacing = 6 };
    private readonly StackPanel _verticalAuto = new() { Spacing = 6 };
    private readonly TextBlock _verticalEmpty = Muted("Nothing on air or cued");
    private readonly TextBlock _verticalCount = Muted("");
    private readonly Button _verticalClearAll;
    private readonly List<(GraphicsStripItem Item, TextBlock OnAir, TextBlock HidesIn)> _timed = [];
    private DispatcherQueueTimer? _tick;
    private string _signature = "";

    public GraphicsOnAirStripControl()
    {
        var root = new Grid { ColumnSpacing = 12, Padding = new Thickness(10, 6, 10, 6), MinHeight = 44, Background = StudioBrushes.Panel,
            BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8) };
        root.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        root.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        root.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        root.Children.Add(Section(GraphicsOperateWords.OnAirHeader, StudioBrushes.Air, _program, _programEmpty));
        var preview = Section("CUED", StudioBrushes.Preview, _preview, _previewEmpty); Grid.SetColumn(preview, 1); root.Children.Add(preview);
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        actions.Children.Add(_auto);
        _playOutAll = StudioBrushes.GhostButton(GraphicsOperateWords.ClearAll); _playOutAll.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PlayOutAll);
        _clearPreview = StudioBrushes.GhostButton("Clear cued"); _clearPreview.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PreviewClear);
        ToolTipService.SetToolTip(_playOutAll, "Hide every graphic on Program (F12 with Shift)");
        ToolTipService.SetToolTip(_clearPreview, "Clear every cued graphic; nothing rides the next Take");
        actions.Children.Add(_playOutAll); actions.Children.Add(_clearPreview);
        _status.MaxWidth = 220; _status.TextTrimming = TextTrimming.CharacterEllipsis; _status.VerticalAlignment = VerticalAlignment.Center; actions.Children.Add(_status);
        Grid.SetColumn(actions, 2); root.Children.Add(actions);
        _horizontalRoot = root;

        var header = new Grid { ColumnSpacing = 8 };
        header.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        header.Children.Add(SectionHeader(GraphicsOperateWords.OnAirHeader, StudioBrushes.Air));
        Grid.SetColumn(_verticalCount, 1); header.Children.Add(_verticalCount);
        _verticalClearAll = StudioBrushes.ChipButton(GraphicsOperateWords.ClearAll); _verticalClearAll.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PlayOutAll);
        ToolTipService.SetToolTip(_verticalClearAll, "Hide every graphic on Program");
        Grid.SetColumn(_verticalClearAll, 2); header.Children.Add(_verticalClearAll);
        _verticalRoot.Children.Add(header); _verticalRoot.Children.Add(_chips); _verticalRoot.Children.Add(_verticalEmpty); _verticalRoot.Children.Add(_verticalAuto);

        ApplyOrientation();
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    /// <summary>A section header the rail reads in order (tag "section-header").</summary>
    internal static TextBlock SectionHeader(string title, Brush accent) => new() { Text = title, Tag = "section-header", FontSize = 10, CharacterSpacing = 160, Foreground = accent,
        FontFamily = StudioBrushes.Mono, VerticalAlignment = VerticalAlignment.Center, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };

    private void ApplyOrientation()
    {
        Content = Vertical ? _verticalRoot : _horizontalRoot;
        _signature = ""; Refresh(); UpdateTick();
    }

    private static FrameworkElement Section(string title, Brush accent, StackPanel chips, TextBlock empty)
    {
        var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10, VerticalAlignment = VerticalAlignment.Center };
        var label = new TextBlock { Text = title, FontSize = 10, CharacterSpacing = 160, Foreground = accent, FontFamily = StudioBrushes.Mono, VerticalAlignment = VerticalAlignment.Center, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
        panel.Children.Add(label);
        var scroll = new ScrollViewer { Content = chips, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalScrollMode = ScrollMode.Disabled, HorizontalScrollMode = ScrollMode.Enabled, VerticalAlignment = VerticalAlignment.Center };
        panel.Children.Add(scroll); panel.Children.Add(empty);
        return panel;
    }

    /// <summary>Studio cleared (StudioWorkspace.PrepareForShutdown sets the view model to null before Unloaded):
    /// detach at once so no handler or timer outlives the shutdown path (winui-crash-class-0xc000027b.md).</summary>
    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }
    internal bool IsAttachedForProbe => _attached is not null;

    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio; _attached.PropertyChanged += OnStudioProperty; _signature = ""; Refresh(); UpdateTick();
    }
    private void Detach()
    {
        if (_attached is not null) _attached.PropertyChanged -= OnStudioProperty;
        _attached = null;
        UpdateTick();
    }
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.GraphicsPlayoutStatus) or nameof(StudioViewModel.GraphicsPlayoutBusy)
            or nameof(StudioViewModel.GuestEntries)) Refresh();
    }

    private async Task Invoke(string actionId, params object?[] args)
    {
        if (_attached is not { } studio) return;
        var result = await GraphicsPlayoutActions.InvokeAsync(studio, actionId, args);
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
        if (Vertical) { RefreshVertical(studio); return; }
        var strip = studio.GraphicsStrip; var busy = studio.GraphicsPlayoutBusy;
        _playOutAll.IsEnabled = !busy && strip.OnProgram.Count > 0; _clearPreview.IsEnabled = !busy && strip.OnPreview.Count > 0;
        if (studio.GraphicsPlayoutStatus.Length > 0) { _status.Text = studio.GraphicsPlayoutStatus; ToolTipService.SetToolTip(_status, _status.Text); }
        var signature = $"{busy}|{strip.AutomationArmed}:{strip.AutomationMode}|" + string.Join('|', strip.OnProgram.Concat(strip.OnPreview).Select(i => $"{i.InstanceId}:{i.Label}:{i.Owner}:{i.Visibility}:{i.CuePending}")) + "|" + strip.OnProgram.Count + ":" + strip.OnPreview.Count;
        if (signature == _signature) return;
        _signature = signature;
        _program.Children.Clear(); _preview.Children.Clear(); _auto.Children.Clear();
        foreach (var item in strip.OnProgram) _program.Children.Add(Chip(item, StudioBrushes.Air, GraphicsOperateWords.Hide, () => Invoke(GraphicsPlayoutActions.PlayOut, item.InstanceId), busy));
        foreach (var item in strip.OnPreview) _preview.Children.Add(Chip(item, StudioBrushes.Preview, GraphicsOperateWords.RemoveCue, () => Invoke(GraphicsPlayoutActions.PreviewRemove, item.InstanceId), busy));
        _programEmpty.Visibility = strip.OnProgram.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        _previewEmpty.Visibility = strip.OnPreview.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        if (strip.AutomationArmed) _auto.Children.Add(ArmedChip(strip, busy));
    }

    private Border ArmedChip(GraphicsStripState strip, bool busy)
    {
        var chip = ChipShell(StudioBrushes.Pending);
        var body = (StackPanel)chip.Child;
        body.Children.Add(new TextBlock { Text = "Armed · " + strip.AutomationMode, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Pending, VerticalAlignment = VerticalAlignment.Center });
        var disarm = StudioBrushes.ChipButton("Disarm"); disarm.IsEnabled = !busy;
        disarm.Click += async (_, _) => { if (_attached is { } s) { var ok = await s.GraphicsWorkspace.AutomationControlAsync("disarm"); if (!ok) Report(s.GraphicsWorkspace.Status); } };
        body.Children.Add(disarm);
        ToolTipService.SetToolTip(chip, strip.Auto.Count == 0 ? "A native automation rule is armed." : "Armed rule targets: " + string.Join(", ", strip.Auto.Select(a => a.Label)));
        return chip;
    }

    // ---- vertical (rail ON AIR section) -------------------------------------------------
    private void RefreshVertical(StudioViewModel studio)
    {
        var strip = studio.GraphicsStrip; var busy = studio.GraphicsPlayoutBusy;
        _verticalClearAll.IsEnabled = !busy && strip.OnProgram.Count > 0;
        if (studio.GraphicsPlayoutStatus.Length > 0 && studio.GraphicsPlayoutStatus != _status.Text) Report(studio.GraphicsPlayoutStatus);
        var onAir = strip.OnProgram.Select(i => (Item: i, OnAir: true, Text: CurrentText(studio, i))).ToArray();
        var cued = strip.OnPreview.Where(i => strip.OnProgram.All(p => p.InstanceId != i.InstanceId)).Select(i => (Item: i, OnAir: false, Text: CurrentText(studio, i))).ToArray();
        // Times are not in the signature: the tick rewrites them in place. Whether a time exists (and the
        // armed deadline itself) is, so a newly armed auto-hide adds its line.
        var signature = $"v|{busy}|{strip.AutomationArmed}:{strip.AutomationMode}|" + string.Join('|', onAir.Concat(cued).Select(c =>
            $"{c.OnAir}:{c.Item.InstanceId}:{c.Item.Label}:{c.Text}:{c.Item.Owner}:{c.Item.RowId}:{c.Item.SourceId}:{c.Item.CuePending}:{c.Item.OnAirSinceUtc?.Ticks}:{c.Item.AutoOutDeadlineUtc?.Ticks}"));
        if (signature == _signature) return;
        _signature = signature;
        _chips.Children.Clear(); _verticalAuto.Children.Clear(); _timed.Clear();
        foreach (var (item, air, text) in onAir.Concat(cued)) _chips.Children.Add(RailChip(item, air, text, busy));
        _verticalEmpty.Visibility = onAir.Length + cued.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
        _verticalCount.Text = onAir.Length == 0 && cued.Length == 0 ? "" : $"{onAir.Length} on air" + (cued.Length > 0 ? $" · {cued.Length} cued" : "");
        if (strip.AutomationArmed) _verticalAuto.Children.Add(ArmedChip(strip, busy));
        UpdateTimes();
        UpdateTick();
    }

    /// <summary>The row's current text: a guest's or names-list line's title, else the row's title field.</summary>
    internal static string CurrentText(StudioViewModel studio, GraphicsStripItem item)
    {
        if (item.RowId.Length == 0 || studio.GraphicsPlayout.Row(item.RowId) is not { } row) return "";
        if (item.SourceId.Length > 0)
            return (studio.GuestEntries.FirstOrDefault(e => e.RowId == row.Id && e.SourceId == item.SourceId)
                ?? GraphicsPlayoutService.VariantEntries(row).FirstOrDefault(e => e.SourceId == item.SourceId))?.Title ?? "";
        return new[] { "title", "subtitle", "label" }.Where(row.Fields.ContainsKey).Select(k => GraphicsRowFields.Text(row, k)).FirstOrDefault(t => t.Length > 0) ?? "";
    }

    private Border RailChip(GraphicsStripItem item, bool onAir, string text, bool busy)
    {
        var accent = onAir ? StudioBrushes.Air : StudioBrushes.Preview;
        var chip = new Border { Tag = item.InstanceId, Background = StudioBrushes.SurfaceRaised, BorderBrush = accent, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(8),
            Padding = new Thickness(10, 6, 6, 6) };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(chip, (onAir ? "On air: " : "Cued: ") + item.Label);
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
        Grid.SetColumn(lines, 1); grid.Children.Add(lines);
        if (onAir)
        {
            var times = new StackPanel { Spacing = 1, VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Right };
            var since = new TextBlock { FontSize = 11, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Air, HorizontalAlignment = HorizontalAlignment.Right };
            var hides = new TextBlock { FontSize = 10, Foreground = StudioBrushes.Muted, HorizontalAlignment = HorizontalAlignment.Right, Visibility = Visibility.Collapsed };
            ToolTipService.SetToolTip(since, "Time on air, as this app observed it");
            times.Children.Add(since); times.Children.Add(hides);
            _timed.Add((item, since, hides));
            Grid.SetColumn(times, 2); grid.Children.Add(times);
        }
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, VerticalAlignment = VerticalAlignment.Center };
        if (onAir)
        {
            // Task 6 hook: the amber Update button (unpublished row edits) goes here, before Hide.
            var hide = StudioBrushes.ChipButton(GraphicsOperateWords.Hide); hide.IsEnabled = !busy;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(hide, GraphicsOperateWords.Hide + " " + item.Label);
            hide.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PlayOut, item.InstanceId);
            buttons.Children.Add(hide);
        }
        else
        {
            if (item.Owner == "playlist" && item.RowId.Length > 0)
            {
                var show = StudioBrushes.ChipButton(GraphicsOperateWords.Show); show.IsEnabled = !busy;
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(show, GraphicsOperateWords.Show + " " + item.Label);
                object?[] target = item.SourceId.Length == 0 ? [item.RowId] : [item.RowId, item.SourceId];
                show.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PlayIn, target);
                buttons.Children.Add(show);
            }
            var remove = StudioBrushes.ChipButton("✕"); remove.IsEnabled = !busy;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(remove, GraphicsOperateWords.RemoveCue + " " + item.Label);
            ToolTipService.SetToolTip(remove, GraphicsOperateWords.RemoveCue);
            remove.Click += async (_, _) => await Invoke(GraphicsPlayoutActions.PreviewRemove, item.InstanceId);
            buttons.Children.Add(remove);
        }
        Grid.SetColumn(buttons, 3); grid.Children.Add(buttons);
        chip.Child = grid;
        ToolTipService.SetToolTip(lines, $"{item.Label} · {item.InstanceId} · r{item.Revision} · {item.Visibility}" + (item.AutoOutArmed ? " · hides automatically" : ""));
        return chip;
    }

    /// <summary>Rewrites only the time strings (Text set only when it changed; nothing else is touched).</summary>
    private void UpdateTimes()
    {
        var now = DateTime.UtcNow;
        foreach (var (item, onAir, hides) in _timed)
        {
            var since = GraphicsRailText.OnAir(item.OnAirSinceUtc, now);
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
        var want = Vertical && _attached is not null && _timed.Count > 0;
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

    private static Border Chip(GraphicsStripItem item, Brush accent, string action, Func<Task> invoke, bool busy)
    {
        var chip = ChipShell(accent); var body = (StackPanel)chip.Child;
        body.Children.Add(new Ellipse { Width = 8, Height = 8, Fill = accent, VerticalAlignment = VerticalAlignment.Center });
        body.Children.Add(new TextBlock { Text = item.Label, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center, MaxWidth = 180, TextTrimming = TextTrimming.CharacterEllipsis });
        if (item.Owner != "playlist") body.Children.Add(StudioBrushes.Badge(item.Owner));
        if (item.CuePending) body.Children.Add(StudioBrushes.Badge("preparing"));
        var button = StudioBrushes.ChipButton(action); button.IsEnabled = !busy; button.Click += async (_, _) => await invoke();
        body.Children.Add(button);
        ToolTipService.SetToolTip(chip, $"{item.Label} · {item.InstanceId} · r{item.Revision} · {item.Visibility}" + (item.AutoOutArmed ? " · hides automatically" : ""));
        return chip;
    }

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
