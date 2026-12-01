using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>The Studio graphics rail (P1, spec 6.1): docked right, expanded by default, resizable
/// (300..560, <see cref="GraphicsRailLayout.ClampWidth"/>) and collapsible to a 44 px ON AIR tally
/// column so live graphics are never invisible. Expanded, one vertical scroller holds four sections:
/// ON AIR (<see cref="GraphicsRailOnAir"/>: the leased live key preview over the <see cref="GraphicsOnAirStripControl"/>), then SHOW GRAPHICS, SHOT LAYOUTS
/// and EDIT (<see cref="GraphicsPlayoutControl"/> in <see cref="GraphicsPlayoutMode.Rail"/>). A footer
/// carries the latest refusal or status. While the core is reconnecting
/// (<see cref="StudioViewModel.GraphicsRailBlockedReason"/>) every graphics control is disabled,
/// the rows stay listed and the footer names the reason.
/// Each child keeps its own signature-diffed refresh, so a strip change never relayouts the playlist;
/// this control only re-renders the tally when the strip's on-air set changes.</summary>
public sealed class GraphicsRailControl : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsRailControl), new PropertyMetadata(null, (d, e) => ((GraphicsRailControl)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    internal const double CollapsedWidth = 44;
    private const double GripWidth = 6;

    private StudioViewModel? _attached;
    private readonly GraphicsRailOnAir _strip = new();
    private readonly GraphicsPlayoutControl _playout = new() { Mode = GraphicsPlayoutMode.Rail };
    private readonly Grid _root = new();
    private readonly RailResizeGrip _grip = new() { Width = GripWidth };
    private readonly Border _expanded, _collapsed;
    private readonly TextBlock _footer = new() { FontSize = 11, TextWrapping = TextWrapping.Wrap, MaxLines = 3, TextTrimming = TextTrimming.CharacterEllipsis, LineHeight = 16 };
    private readonly Button _collapseButton, _expandButton;
    private readonly StackPanel _tally = new() { Spacing = 6, HorizontalAlignment = HorizontalAlignment.Center };
    private readonly List<string> _tallyIds = [];
    private string _tallySignature = "", _lastStatus = "";
    private GraphicsRefusalWatcher? _refusals;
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
        var title = new Grid { ColumnSpacing = 8, Margin = new Thickness(0, 0, GraphicsRailLook.PanelPadding - 4, GraphicsRailLook.PanelPadding) };
        title.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); title.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        title.Children.Add(new TextBlock { Text = "Graphics", FontSize = 14, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center });
        _collapseButton = IconButton("", "Collapse graphics rail", "Collapse to the ON AIR tally column (the Graphics button above expands it again)");
        _collapseButton.Click += (_, _) => { if (_attached is { } s) s.ShowGraphicsPanel = false; };
        Grid.SetColumn(_collapseButton, 1); title.Children.Add(_collapseButton);
        // The right pad is the scrollbar's gutter, so content sits centred in the panel whether or not the bar shows.
        var sections = new StackPanel { Spacing = GraphicsRailLook.SectionGap, Padding = new Thickness(0, 0, GraphicsRailLook.PanelPadding - 4, GraphicsRailLook.PanelPadding) };
        sections.Children.Add(_strip); sections.Children.Add(_playout);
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
        _expandButton = IconButton("", "Expand graphics rail", "Expand the graphics rail");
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
        _grip.PointerPressed += OnGripPressed;
        _grip.PointerMoved += OnGripMoved;
        _grip.PointerReleased += OnGripReleased;
        _grip.PointerCaptureLost += (_, _) => EndDrag(commit: true);
        ApplyLayout();
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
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
        _strip.Studio = _attached; _playout.Studio = _attached;
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, RenderFooter); _refusals.Attach(_attached.GraphicsPlayout);
        _tallySignature = ""; ApplyLayout(); RefreshTally(); RefreshBlocked();
    }

    private void Detach()
    {
        if (_attached is not null) _attached.PropertyChanged -= OnStudioProperty;
        _attached = null; _refusals?.Detach();
        // Clearing the children's Studio detaches their handlers and stops the ON AIR tick.
        _strip.Studio = null; _playout.Studio = null;
        EndDrag(commit: false);
    }

    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        switch (e.PropertyName)
        {
            case nameof(StudioViewModel.ShowGraphicsPanel):
            case nameof(StudioViewModel.GraphicsRailWidth):
                if (!_dragging) ApplyLayout(); break;
            case nameof(StudioViewModel.GraphicsStrip): RefreshTally(); break;
            case nameof(StudioViewModel.GraphicsRailBlockedReason): RefreshBlocked(); break;
            case nameof(StudioViewModel.GraphicsPlayoutStatus):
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
    }

    // ---- blocked (core reconnecting) and footer -------------------------------------------
    private void RefreshBlocked()
    {
        var reason = _attached?.GraphicsRailBlockedReason ?? "";
        var blocked = reason.Length > 0;
        _strip.IsEnabled = !blocked; _playout.IsEnabled = !blocked;
        _strip.Opacity = _playout.Opacity = blocked ? 0.5 : 1;
        RenderFooter();
    }

    private void ShowStatus(string text) { _lastStatus = text; RenderFooter(); }

    private void RenderFooter()
    {
        var reason = _attached?.GraphicsRailBlockedReason ?? "";
        // The newest refusal (6 s) outranks the last status line; the core-reconnecting reason outranks both.
        _footer.Text = reason.Length > 0 ? reason : _attached?.GraphicsPlayout.NewestRefusal() ?? _lastStatus;
        _footer.Foreground = reason.Length > 0 ? StudioBrushes.Pending : StudioBrushes.Muted;
        ToolTipService.SetToolTip(_footer, _footer.Text.Length > 0 ? _footer.Text : null);
    }

    // ---- collapsed tally ------------------------------------------------------------------
    private void RefreshTally()
    {
        if (_attached is not { } studio) return;
        var strip = studio.GraphicsStrip;
        var cued = strip.OnPreview.Where(i => i.Stays || strip.OnProgram.All(p => p.InstanceId != i.InstanceId)).ToArray();
        var signature = string.Join('|', strip.OnProgram.Select(i => "p:" + i.InstanceId + ":" + i.Label)) + "#" + string.Join('|', cued.Select(i => "c:" + (i.Stays ? "stay:" : "") + i.InstanceId + ":" + i.Label));
        if (signature == _tallySignature) return;
        _tallySignature = signature;
        _tally.Children.Clear(); _tallyIds.Clear();
        foreach (var item in strip.OnProgram) _tally.Children.Add(TallyDot(item, onAir: true));
        foreach (var item in cued) _tally.Children.Add(TallyDot(item, onAir: false));
    }

    private Border TallyDot(GraphicsStripItem item, bool onAir)
    {
        _tallyIds.Add(item.InstanceId);
        var initials = string.Concat(item.Label.Split([' ', '·', '-'], StringSplitOptions.RemoveEmptyEntries).Take(2).Select(w => char.ToUpperInvariant(w[0])));
        var dot = new Border
        {
            Tag = item.InstanceId, Width = 28, Height = 28, CornerRadius = new CornerRadius(14),
            Background = onAir ? StudioBrushes.Air : StudioBrushes.PreviewTint, BorderBrush = onAir ? StudioBrushes.Air : StudioBrushes.Preview, BorderThickness = new Thickness(onAir ? 0 : 1.5),
            Child = new TextBlock { Text = initials.Length == 0 ? "•" : initials, FontSize = 10, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
                Foreground = onAir ? new SolidColorBrush(Microsoft.UI.Colors.White) : StudioBrushes.Preview, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }
        };
        var label = (onAir ? "On air: " : "Cued: ") + item.Label;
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
    internal string SelectedLayoutIdForProbe => _playout.SelectedLayoutId;
    internal ButtonBase CollapseButtonForProbe => _collapseButton;
    /// <summary>The ON AIR section's 1 Hz tick is running.</summary>
    internal bool TickRunningForProbe => _strip.TickRunningForProbe;
    /// <summary>The rail, its ON AIR section and its playlist all hold a view model subscription.</summary>
    internal bool AnyAttachedForProbe => IsAttachedForProbe || _strip.IsAttachedForProbe || _playout.IsAttachedForProbe;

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
