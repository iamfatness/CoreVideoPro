using System;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class StudioWorkspace : UserControl
{
    private readonly DispatcherQueue? _dispatcher = DispatcherQueue.GetForCurrentThread();
    private StudioViewModel? _boundViewModel;
    private readonly ParticipantListRefreshScheduler _participantListRefresh;
    private DispatcherTimer? _headerClockTimer;

    public static readonly DependencyProperty ViewModelProperty =
        DependencyProperty.Register(
            nameof(ViewModel),
            typeof(StudioViewModel),
            typeof(StudioWorkspace),
            new PropertyMetadata(null, OnViewModelChanged));

    public StudioWorkspace()
    {
        InitializeComponent();
        _participantListRefresh = new ParticipantListRefreshScheduler(
            (action, tag) => { if (_dispatcher is not null) UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, action, tag); },
            () => ParticipantListView.ItemsSource = null,
            () => ParticipantListView.ItemsSource = _boundViewModel?.ParticipantListItems);
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
        AttachShiftF10Guard();
        AttachGraphicsHotkeys();
        AttachTransportHotkeys();
        AttachSettingsShortcut();
        AttachSettingsLabelFit();
    }

    // ==== #1076 graphics hotkeys ====
    // F1..F12 toggle the playlist row with that hotkey; Ctrl+F cues it; Shift+F1..F11 cue shot layouts;
    // Ctrl+Shift+F12 clears all. Confirmations (Clear all, multi-instance hide) live in
    // GraphicsPlayoutActions.InvokeFromOperatorAsync. Graphics actions fire only when no text input has
    // focus, but every Shift+F key press is handled regardless (never a context menu, see IsHandled; Shift+F10 is handled window-wide in
    // StudioWorkspace.ShiftF10.cs before any ContextRequested). The router is pure; the focus check lives
    // here in Invoked so typing in any text box never fires a graphic (Handled stays false).
    private void AttachGraphicsHotkeys()
    {
        for (var number = 1; number <= 12; number++)
        {
            foreach (var modifiers in new[] { Windows.System.VirtualKeyModifiers.None, Windows.System.VirtualKeyModifiers.Shift, Windows.System.VirtualKeyModifiers.Control, Windows.System.VirtualKeyModifiers.Control | Windows.System.VirtualKeyModifiers.Shift })
            {
                // Shift+F10 is owned by the window-level PreviewKeyDown (StudioWorkspace.ShiftF10.cs): no accelerator, so it never fires twice.
                if (number == 10 && modifiers == Windows.System.VirtualKeyModifiers.Shift) continue;
                var accelerator = new KeyboardAccelerator { Key = (Windows.System.VirtualKey)((int)Windows.System.VirtualKey.F1 + number - 1), Modifiers = modifiers };
                accelerator.Invoked += OnGraphicsHotkeyInvoked;
                KeyboardAccelerators.Add(accelerator);
            }
        }
        // W4 step key: Ctrl+Space steps through the rail's SHOW tiles, only while the operator has it on (otherwise the press is not handled).
        var step = new KeyboardAccelerator { Key = Windows.System.VirtualKey.Space, Modifiers = Windows.System.VirtualKeyModifiers.Control };
        step.Invoked += OnGraphicsHotkeyInvoked;
        KeyboardAccelerators.Add(step);
    }

    private void OnGraphicsHotkeyInvoked(KeyboardAccelerator sender, KeyboardAcceleratorInvokedEventArgs args)
    {
        var vm = _boundViewModel ?? ViewModel;
        if (vm is null) return;
        var route = ResolveGraphicsHotkey(vm, sender.Key, sender.Modifiers, out var handled);
        if (handled) args.Handled = true;
        if (route is null)
        {
            return;
        }

        _ = GraphicsPlayoutActions.InvokeFromOperatorAsync(vm, XamlRoot, route.ActionId, route.Args.ToArray());
    }

    /// <summary>The body of <see cref="OnGraphicsHotkeyInvoked"/>, shared with the probe seam so the probe judges the real routing:
    /// null route and not handled outside Studio / Graphics; otherwise the router's answer for the current focus.</summary>
    private GraphicsHotkeyRouter.Route? ResolveGraphicsHotkey(StudioViewModel vm, Windows.System.VirtualKey key, Windows.System.VirtualKeyModifiers modifiers, out bool handled)
    {
        handled = false;
        if (vm.ActiveTab is not (CoreVideoPro.WinUI.Models.StudioTab.Studio or CoreVideoPro.WinUI.Models.StudioTab.Overlays)) return null;
        var focused = XamlRoot is null ? null : FocusManager.GetFocusedElement(XamlRoot);
        var typing = focused is TextBox or RichEditBox or AutoSuggestBox or NumberBox or PasswordBox;
        var route = GraphicsHotkeyRouter.TryRoute(key, modifiers, typing, vm.GraphicsPlayout.Playlist, vm.GraphicsPlayout.Layouts, vm.GraphicsRailStepKeyEnabled);
        handled = GraphicsHotkeyRouter.IsHandled(key, modifiers, route);
        return route;
    }

    /// <summary>Probe seam (P6 Task 15): what the hotkey handler would do for this key right now, without running it. The result is
    /// the route (never a menu) and whether the key press is consumed.</summary>
    internal (GraphicsHotkeyRouter.Route? Route, bool Handled) RouteGraphicsHotkeyForProbe(Windows.System.VirtualKey key, Windows.System.VirtualKeyModifiers modifiers)
    {
        var vm = _boundViewModel ?? ViewModel;
        if (vm is null) return (null, false);
        var route = ResolveGraphicsHotkey(vm, key, modifiers, out var handled);
        return (route, handled);
    }

    /// <summary>P6 Back: read the origin BEFORE <c>Back()</c> (it clears the return point), then restore focus once the
    /// tab has laid out. The wait is bounded by elapsed time, not ticks: low-priority ticks can be starved.</summary>
    private async void OnEditBackClicked(object sender, RoutedEventArgs args)
    {
        var vm = _boundViewModel ?? ViewModel;
        if (vm is null) return;
        object? origin = null;
        vm.EditNavigation.ReturnPoint?.Focus?.TryGetTarget(out origin);
        var result = vm.EditNavigation.Back();
        if (!result.Ok) return;
        try
        {
            var clock = System.Diagnostics.Stopwatch.StartNew();
            while (clock.ElapsedMilliseconds < 500)
            {
                await NextTickAsync();
                if (XamlRoot is null) return;
                if (origin is Microsoft.UI.Xaml.Controls.Control c && c.IsLoaded && c.Visibility == Visibility.Visible && c.ActualWidth > 0
                    && c.Focus(FocusState.Programmatic)) return;
            }
            if (XamlRoot is not null) FindActiveSceneButton(vm)?.Focus(FocusState.Programmatic);
        }
        catch (Exception ex) { System.Diagnostics.Debug.WriteLine("Back focus restore failed: " + ex.Message); }
    }

    // The nav bar has no room for "Back to Graphics" at 1360 px (it would push Media under the scroll edge):
    // below 1500 px (was 1400 before the Settings button, #1427) the button keeps its arrow, tooltip and automation name, and drops the visible label.
    private void OnNavTitleBarSizeChanged(object sender, SizeChangedEventArgs args) =>
        EditBackLabel.Visibility = args.NewSize.Width < 1500 ? Visibility.Collapsed : Visibility.Visible;

    private Task NextTickAsync()
    {
        var tcs = new TaskCompletionSource();
        if (_dispatcher is null || !_dispatcher.TryEnqueue(DispatcherQueuePriority.Low, () => tcs.TrySetResult())) return Task.Delay(16);
        return tcs.Task;
    }

    private Button? FindActiveSceneButton(StudioViewModel vm)
    {
        static IEnumerable<DependencyObject> Walk(DependencyObject n)
        {
            for (var i = 0; i < Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChildrenCount(n); i++)
            {
                var c = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChild(n, i);
                yield return c;
                foreach (var d in Walk(c)) yield return d;
            }
        }
        return Walk(this).OfType<Button>().FirstOrDefault(b => b.Command is not null && b.IsLoaded
            && b.CommandParameter is string id && string.Equals(id, vm.ActiveSceneId, StringComparison.Ordinal)
            && b.Content is Grid);
    }

    private void OnMultiviewTileMenu(object? sender, Controls.TileContextMenuEventArgs e)
    {
        if (ViewModel is { } studio) Services.StudioMenus.OnMultiviewTileMenu(studio, XamlRoot, e);
        else e.Flyout.Items.Clear();
    }

    private void OnNdiOutputTileClicked(object sender, RoutedEventArgs args) =>
        NdiOutputControls.ToggleFromTile(ViewModel, sender);

    private void OnNdiTextBoxKeyDown(object sender, KeyRoutedEventArgs args) =>
        NdiOutputControls.CommitTextOnEnter(ViewModel, sender, args);

    // ==== Multiviewer header fit (P1 graphics rail) ====
    // The 380 px rail narrows the multiviewer column; at 1360 px and below the header's labelled
    // buttons no longer fit and the Graphics rail toggle was clipped. When the labelled row does not
    // fit, the buttons drop their text and keep icon, tooltip and automation name.
    private List<TextBlock>? _directorHeaderLabels;
    private double _directorHeaderFullWidth;

    private void OnDirectorHeaderSizeChanged(object sender, SizeChangedEventArgs args)
    {
        if (DirectorHeader.Child is not Grid grid) return;
        if (_directorHeaderLabels is null)
        {
            var found = DescendantsOf(grid).OfType<TextBlock>().Where(t => t.Tag as string == "DirectorHeaderLabel").ToList();
            if (found.Count == 0) return; // button templates not applied yet; the next size change finds them
            _directorHeaderLabels = found;
        }
        var labelled = _directorHeaderLabels[0].Visibility == Visibility.Visible;
        if (labelled || _directorHeaderFullWidth <= 0)
        {
            foreach (var label in _directorHeaderLabels) label.Visibility = Visibility.Visible;
            grid.Measure(new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity));
            // The live-inputs summary (the star column) trims, so it only needs a short stub of room.
            var summary = grid.Children.OfType<TextBlock>().FirstOrDefault(t => Grid.GetColumn(t) == 2);
            var summarySlack = summary is null ? 0 : Math.Max(0, summary.DesiredSize.Width - 80);
            _directorHeaderFullWidth = grid.DesiredSize.Width - summarySlack + DirectorHeader.Padding.Left + DirectorHeader.Padding.Right + DirectorHeader.BorderThickness.Left + DirectorHeader.BorderThickness.Right;
        }
        var fits = args.NewSize.Width >= _directorHeaderFullWidth;
        foreach (var label in _directorHeaderLabels) label.Visibility = fits ? Visibility.Visible : Visibility.Collapsed;
    }

    private static IEnumerable<DependencyObject> DescendantsOf(DependencyObject root)
    {
        for (var i = 0; i < Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChild(root, i); yield return child;
            foreach (var descendant in DescendantsOf(child)) yield return descendant;
        }
    }

    public StudioViewModel? ViewModel
    {
        get => (StudioViewModel?)GetValue(ViewModelProperty);
        set => SetValue(ViewModelProperty, value);
    }

    /// <summary>The nav bar, exposed so the window can use it as the title-bar
    /// drag region (the app draws its own top bar; no separate caption strip).</summary>
    public FrameworkElement TitleBarDragRegion => NavTitleBar;

    internal void PrepareForShutdown()
    {
        // MainWindow detaches the ViewModel before XAML raises Unloaded.
        _participantListRefresh.Deactivate();
        ViewModel = null;
    }

    private static void OnViewModelChanged(DependencyObject sender, DependencyPropertyChangedEventArgs args)
    {
        var workspace = (StudioWorkspace)sender;
        workspace.BindViewModel(workspace.IsLoaded ? (StudioViewModel?)args.NewValue : null, workspace._boundViewModel);
    }

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        _participantListRefresh.Activate();
        BindViewModel(ViewModel, _boundViewModel);
        ScheduleParticipantListRefresh();
        StartHeaderClock();
        BeginCrashReportScan();
        FooterTelemetry.SizeChanged -= OnFooterTelemetrySizeChanged;
        FooterTelemetry.SizeChanged += OnFooterTelemetrySizeChanged;
        PlacePerformanceCells();
    }

    private void OnFooterTelemetrySizeChanged(object sender, SizeChangedEventArgs args)
    {
        if (Math.Abs(args.NewSize.Width - args.PreviousSize.Width) > 0.5) PlacePerformanceCells();
    }

    /// <summary>The performance strip (docs/reference/studio-status-strip.md) sits beside DROPPED when the footer is wide enough
    /// for every telemetry cell in one row, else between OUTPUTS and the transport in the action row (StudioFooterLayoutPanel; its own line only when even that is too narrow), so the footer never scrolls sideways and the Studio keeps its height (the layout
    /// probe's rule). Decided from the footer's width and the cells' fixed widths only, so it cannot oscillate.</summary>
    internal void PlacePerformanceCells()
    {
        var grid = FooterTelemetryGrid;
        var cells = PerformanceCells;
        var narrowHost = PerformanceCellsActionHost;
        var available = FooterTelemetry.ActualWidth - FooterTelemetry.Padding.Left - FooterTelemetry.Padding.Right;
        if (available <= 0) return;
        var inGrid = ReferenceEquals(cells.Parent, grid);
        var unbounded = new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity);
        cells.Measure(unbounded);
        grid.Measure(unbounded);
        var oneRow = grid.DesiredSize.Width + (inGrid ? 0 : cells.DesiredSize.Width);
        var wide = oneRow <= available + 0.5;
        if (wide == inGrid) return;
        if (wide)
        {
            narrowHost.Children.Remove(cells);
            Grid.SetColumn(cells, 2);
            grid.Children.Add(cells);
        }
        else
        {
            grid.Children.Remove(cells);
            narrowHost.Children.Add(cells);
        }
    }

    // ==== S1 crash pipeline (docs/beta-engineering-spec.md §S1) ====
    // Launch-time dump detection is async and OFF the startup critical path; the
    // InfoBar is a static one-shot surface driven entirely from this code-behind
    // (no bound collections — 0xc000027b rules). Nothing is ever auto-sent.

    private static int _crashScanStarted; // once per process, not per load
    private CrashReportCoordinator? _crashCoordinator;
    private IReadOnlyList<CrashDumpFile>? _pendingCrashDumps;

    private void BeginCrashReportScan()
    {
        if (Interlocked.Exchange(ref _crashScanStarted, 1) == 1)
        {
            return;
        }

        var coordinator = CrashReportCoordinator.CreateFromEnvironment();
        if (coordinator is null)
        {
            LaunchLog.Write("crash-report: telemetry endpoint/key not configured — crash reporting disabled");
            return;
        }

        _crashCoordinator = coordinator;
        _ = RunCrashReportScanAsync(coordinator);
    }

    private async Task RunCrashReportScanAsync(CrashReportCoordinator coordinator)
    {
        try
        {
            var dumps = await Task.Run(coordinator.ScanAndAdvanceWatermark).ConfigureAwait(true);
            if (dumps.Count == 0)
            {
                return;
            }

            _pendingCrashDumps = dumps;
            var newest = dumps[^1];
            CrashReportBar.Message =
                $"A crash dump from {newest.ProcessName} was found " +
                $"({(dumps.Count == 1 ? "1 dump" : $"{dumps.Count} dumps")}). " +
                "Send a report to help fix it? The report (dump + recent logs, secrets redacted) " +
                "is saved locally either way — nothing is sent unless you click Send.";
            CrashReportBar.IsOpen = true;
        }
        catch (Exception ex)
        {
            // The crash reporter must never take the studio down.
            LaunchLog.Write($"crash-report: launch scan failed {ex.GetType().Name}: {ex.Message}");
        }
    }

    private async void OnCrashReportSendClicked(object sender, RoutedEventArgs e)
    {
        var coordinator = _crashCoordinator;
        var dumps = _pendingCrashDumps;
        if (coordinator is null || dumps is null || dumps.Count == 0)
        {
            CrashReportBar.IsOpen = false;
            return;
        }

        CrashReportSendButton.IsEnabled = false;
        CrashReportBar.Message = "Assembling and sending the crash report…";

        try
        {
            var settings = (_boundViewModel ?? ViewModel)?.Settings;
            Func<string, Task<bool>> writeBundle = settings is null
                ? static _ => Task.FromResult(false)
                : settings.TryWriteSupportBundleSnapshotAsync;

            var outcome = await coordinator.SendAsync(dumps, writeBundle).ConfigureAwait(true);

            CrashReportBar.Severity = outcome.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning;
            CrashReportBar.Title = outcome.Success ? "Crash report sent" : "Crash report not sent";
            CrashReportBar.Message = outcome.Message;
            if (outcome.Success || !outcome.CanRetry)
            {
                _pendingCrashDumps = null;
                CrashReportSendButton.Visibility = Visibility.Collapsed;
            }
            else
            {
                CrashReportSendButton.Content = "Try again";
                CrashReportSendButton.IsEnabled = true;
            }
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"crash-report: send failed {ex.GetType().Name}: {ex.Message}");
            CrashReportBar.Severity = InfoBarSeverity.Error;
            CrashReportBar.Title = "Crash report not sent";
            CrashReportBar.Message = $"Sending failed: {ex.Message}";
            CrashReportSendButton.Content = "Try again";
            CrashReportSendButton.IsEnabled = true;
        }
    }

    private void OnUnloaded(object sender, RoutedEventArgs e)
    {
        _participantListRefresh.Deactivate();
        _headerClockTimer?.Stop();
        SetPreviewLayoutOverlayOpen(false);
        BindViewModel(null, _boundViewModel);
    }

    // ==== POS-1: preview-layout editing overlay (sources-redesign-spec §B2) ====
    // Same wiring contract as the Scenes tab (SourcesPage): feed PreviewCanvasLayers,
    // commit via CommitPreviewCanvasLayer (the S2b preview DRAFT — program untouched
    // until Take/Update), gate snapshot refreshes during interaction.

    private bool _previewLayoutEditorWired;

    private void OnEditPreviewLayoutToggled(object sender, RoutedEventArgs e) =>
        SetPreviewLayoutOverlayOpen(EditLayoutToggle.IsChecked == true);

    // POS-2: the Add-overlay menu is rebuilt each time it opens so it always reflects
    // the current media bin / role set (a one-shot build would go stale).
    private void OnAddOverlayFlyoutOpening(object sender, object e) =>
        OverlayLayerMenuBuilder.Populate(AddOverlayFlyout, _boundViewModel ?? ViewModel);

    private void OnEditPreviewLayoutDoneClicked(object sender, RoutedEventArgs e)
    {
        EditLayoutToggle.IsChecked = false;
        SetPreviewLayoutOverlayOpen(false);
    }

    private void SetPreviewLayoutOverlayOpen(bool open)
    {
        if (PreviewLayoutOverlay is null)
        {
            return;
        }

        PreviewLayoutOverlay.Visibility = open ? Visibility.Visible : Visibility.Collapsed;
        if (open)
        {
            if (!_previewLayoutEditorWired)
            {
                StudioSceneCanvasEditor.LayerChanged += OnStudioCanvasLayerChanged;
                StudioSceneCanvasEditor.PresetRequested += OnStudioCanvasPresetRequested;
                StudioSceneCanvasEditor.InteractionChanged += OnStudioCanvasInteractionChanged;
                _previewLayoutEditorWired = true;
            }

            if (_boundViewModel is not null)
            {
                _boundViewModel.PropertyChanged += OnPreviewLayoutVmPropertyChanged;
                _boundViewModel.PreviewCanvasLayers.CollectionChanged += OnPreviewLayoutLayersChanged;
            }

            RefreshStudioSceneCanvasEditor();
        }
        else
        {
            if (_boundViewModel is not null)
            {
                _boundViewModel.PropertyChanged -= OnPreviewLayoutVmPropertyChanged;
                _boundViewModel.PreviewCanvasLayers.CollectionChanged -= OnPreviewLayoutLayersChanged;
                _boundViewModel.SetCanvasInteractionActive(false);
            }
        }
    }

    private void OnPreviewLayoutVmPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.PreviewCanvasLayers))
        {
            RefreshStudioSceneCanvasEditor();
        }
    }

    private void OnPreviewLayoutLayersChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (StudioSceneCanvasEditor.IsInteracting)
        {
            return;
        }

        RefreshStudioSceneCanvasEditor();
    }

    private void RefreshStudioSceneCanvasEditor()
    {
        var layers = _boundViewModel?.PreviewCanvasLayers.ToList();
        StudioSceneCanvasEditor.SetLayers(layers, layers?.FirstOrDefault());
    }

    private void OnStudioCanvasLayerChanged(object? sender, SceneCanvasLayerViewModel layer) =>
        _boundViewModel?.CommitPreviewCanvasLayer(layer);

    private void OnStudioCanvasPresetRequested(object? sender, string preset) =>
        _boundViewModel?.ApplyCanvasPreset(preset);

    private void OnStudioCanvasInteractionChanged(object? sender, bool isInteracting)
    {
        _boundViewModel?.SetCanvasInteractionActive(isInteracting);
        if (!isInteracting)
        {
            RefreshStudioSceneCanvasEditor();
        }
    }

    // Drives the wall-clock shown next to the P/P out button (HH:mm:ss, ticked once a
    // second) -- the clock the operator asked to move out of the program-tile corner.
    private void StartHeaderClock()
    {
        _headerClockTimer ??= new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        _headerClockTimer.Tick -= OnHeaderClockTick;
        _headerClockTimer.Tick += OnHeaderClockTick;
        OnHeaderClockTick(this, null);
        _headerClockTimer.Start();
    }

    private void OnHeaderClockTick(object? sender, object? e) =>
        HeaderClockText.Text = CoreVideoPro.WinUI.Controls.MultiviewOverlayFormatting.FormatClock(DateTime.Now);

    private void BindViewModel(StudioViewModel? next, StudioViewModel? previous)
    {
        if (ReferenceEquals(previous, next))
        {
            return;
        }

        if (previous is not null)
        {
            previous.PropertyChanged -= OnViewModelPropertyChanged;
        }

        _boundViewModel = next;
        if(ProductionFooter is not null)ProductionFooter.Visibility=next?.IsSourcesTab==true||next?.IsOverlaysTab==true?Visibility.Collapsed:Visibility.Visible;

        if (next is not null)
        {
            next.PropertyChanged += OnViewModelPropertyChanged;
        }

        ScheduleParticipantListRefresh();
    }

    private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if(e.PropertyName==nameof(StudioViewModel.ActiveTab)&&ProductionFooter is not null)
            ProductionFooter.Visibility=_boundViewModel?.IsSourcesTab==true||_boundViewModel?.IsOverlaysTab==true?Visibility.Collapsed:Visibility.Visible;
        if (e.PropertyName is nameof(StudioViewModel.ParticipantListItems))
        {
            ScheduleParticipantListRefresh();
        }
        // Comms keys are panel-scoped: focus the desk when its tab opens (our own window).
        if (e.PropertyName == nameof(StudioViewModel.IsCommsTab) && _boundViewModel?.IsCommsTab == true)
            _dispatcher?.TryEnqueue(() => CommsPageHost.FocusDesk());
    }

    /// <summary>The window deactivated: every held Comms key goes up (MainWindow).</summary>
    public void ReleaseCommsKeys() => CommsPageHost.ReleaseEverything();

    private void ScheduleParticipantListRefresh()
    {
        _participantListRefresh.Schedule();
    }

    // Owner: the room panel is redundant with the Sources tab. The X on the
    // panel hides it; the "Room" toggle in the multiviewer header brings it back.
    private void OnHideRoomPanelClicked(object sender, RoutedEventArgs args)
    {
        if (ViewModel is not null)
        {
            ViewModel.ShowRoomPanel = false;
        }
    }
}
