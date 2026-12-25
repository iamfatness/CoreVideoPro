using CoreVideoPro.Control;
using CoreVideoPro.Control.Http;
using CoreVideoPro.Control.Osc;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using System.Net;
using WinRT.Interop;

namespace CoreVideoPro.WinUI;

public sealed partial class MainWindow : Window
{
    // The whole close budget (and the core's exit grace inside it) lives in ShutdownBudget.
    private static readonly TimeSpan ShutdownTimeout = ShutdownBudget.ShutdownTimeout;
    private static readonly TimeSpan ShutdownWatchdog = ShutdownBudget.ShutdownWatchdog;
    private static readonly TimeSpan ResourceMonitorInterval = TimeSpan.FromMilliseconds(750);

    private readonly AppWindow _appWindow;
    private readonly SystemResourceMonitorService _resourceMonitor = new();
    private readonly DispatcherQueue? _dispatcher = DispatcherQueue.GetForCurrentThread();
    private DispatcherQueueTimer? _resourceMonitorTimer;
    private StudioControlSurface? _controlSurface;
    private OscControlServer? _controlServer;
    private HttpControlServer? _httpControlServer;
    private UpdateNotificationService.UpdateOffer? _updateOffer;
    private bool _resourceMonitoringStopped;
    private bool _shutdownStarted;
    private bool _allowWindowClose;
    // T1.8: the close guard (ask while outputs are live, finish the files, then close).
    private readonly CloseGuardFlow _closeGuard;
    // App releases its window reference on Closed; the fallback must outlive it.
    private static System.Threading.Timer? _shutdownWatchdogTimer;
    // Platform phase 2: the one licence service (LicenceComposition), started after the window is built.
    private LicenceComposition? _licence;
    // Task 11: the running tier, warnings and the core's watermark fact (RunningLicence).
    private RunningLicence? _running;

    public StudioViewModel ViewModel { get; }

    internal bool IsShuttingDown => _shutdownStarted || _allowWindowClose;

    internal MainWindow(LaunchStartup launch)
    {
        ArgumentNullException.ThrowIfNull(launch);
        ViewModel = new StudioViewModel(launch.Licence);
        InitializeComponent();
        RootContent.ViewModel = ViewModel;

        var hwnd = WindowNative.GetWindowHandle(this);
        var windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
        _appWindow = AppWindow.GetFromWindowId(windowId)
                     ?? throw new InvalidOperationException("Could not resolve the main AppWindow.");

        Title = "CoreVideo Pro";
        // Merge the branded nav into the title bar so there is no separate
        // Windows caption strip duplicating "CoreVideo Pro" above the logo.
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(RootContent.TitleBarDragRegion);
        WindowChromeService.Apply(this, _appWindow, extendTitleBar: true);
        Activated += OnWindowActivated;
        RootContent.Loaded += OnRootContentLoaded;
        _closeGuard = CreateCloseGuard();
        _appWindow.Closing += OnAppWindowClosing;
        Closed += OnWindowClosed;

        ViewModel.MukanaQuestions.Load(CoreVideoAppData.Root);
        ViewModel.LoadMukanaPanelistLinks(CoreVideoAppData.Root);
        // #1424: the OHG show engine is retired. Its old files move out of the app folder into a dated
        // retired-ohg backup at launch, before the control surface is built (called from the constructor, so gating the control server cannot skip it). Retirement never throws and never
        // overwrites; the catch is belt and braces, because nothing about it may stop the launch.
        try
        {
            foreach (var line in OhgFileRetirement.Run(CoreVideoAppData.Root, DateTimeOffset.Now).LogLines()) LaunchLog.Write(line);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"ohg: retirement skipped ({ex.Message})");
        }

        // Settings → Account and the control node read the licence; build it before the control surface. Construction does no I/O.
        ComposeLicence(launch);

        StartResourceMonitoring();
        StartControlServer();
        StartUpdateCheck();
        // After the window is built: the service reads the account folder and starts renewing on the thread pool, never here.
        StartLicence();
    }

    private void ComposeLicence(LaunchStartup launch)
    {
        try
        {
            // Built by the launch gate (AppLaunchHost) before the window, so the gate and the Account page share the one service.
            _licence = launch.Composition;
            var refusal = launch.Refusal;
            var dispatcher = _dispatcher;
            // Task 11: the running licence (the launch tier, improved only to Licensed, which clears the output watermark; warnings;
            // the core's watermark fact). Its work runs on the thread pool; the account view model marshals it to the UI thread.
            _running = new RunningLicence(launch.Licence, _licence is null ? null : new LicenceServiceAccount(_licence.Service),
                ViewModel.ClearOutputWatermarkAsync, LaunchLog.Write);
            ViewModel.AttachRunningLicence(_running);
            if (_licence is null)
            {
                LaunchLog.Write($"licence: account service not started ({refusal})");
                ViewModel.Account = AccountViewModel.Unavailable(refusal ?? "CoreVideo could not start the account service.", _running,
                    action => UiDispatch.Run(dispatcher, action, "account"));
                return;
            }
            ViewModel.Account = new AccountViewModel(new LicenceServiceAccount(_licence.Service), _licence.Origin,
                action => UiDispatch.Run(dispatcher, action, "account"), proxyRefusal: _licence.ProxyRefusal, running: _running);
            LaunchLog.Write($"licence: platform {_licence.Origin.Host}{(_licence.NonProduction ? " (not production, COREVIDEO_PLATFORM_URL)" : "")}");
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: account service not started ({ex.GetType().Name})");
            // The running licence still drives the trial bar and the running line (fix round 1).
            var dispatcher = _dispatcher;
            ViewModel.Account = AccountViewModel.Unavailable("CoreVideo could not start the account service.", _running,
                action => UiDispatch.Run(dispatcher, action, "account"));
        }
    }

    private void StartLicence()
    {
        try
        {
            _licence?.Service.StartBackground();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: background renewal not started ({ex.GetType().Name})");
        }
    }

    // D4 startup version check: delayed, off-thread, one-shot, silent on any
    // failure (spec §7 — the update check is non-blocking). Only a strictly
    // newer, not-previously-dismissed version opens the static InfoBar.
    private void StartUpdateCheck()
    {
        if (_dispatcher is null)
        {
            return;
        }

        UpdateNotificationService.Start(_dispatcher, ShowUpdateBanner);
    }

    private void ShowUpdateBanner(UpdateNotificationService.UpdateOffer offer)
    {
        if (_shutdownStarted)
        {
            return;
        }

        _updateOffer = offer;
        UpdateBanner.Title = $"Update available — v{offer.NewVersion}";
        UpdateBanner.Message =
            $"You are on v{offer.CurrentVersion}. Dismiss to be reminded when the next version ships.";
        UpdateBanner.IsOpen = true;
    }

    private void OnUpdateBannerGetUpdate(object sender, RoutedEventArgs args)
    {
        if (_updateOffer is { } offer)
        {
            UpdateNotificationService.OpenDownload(offer.DownloadUrl);
        }
    }

    private void OnUpdateBannerDismissed(Microsoft.UI.Xaml.Controls.InfoBar sender, object args)
    {
        if (_updateOffer is { } offer)
        {
            UpdateNotificationService.RecordDismissed(offer.NewVersion);
        }
    }

    // Remote control (OSC) so control surfaces / a Bitfocus Companion module can drive the app.
    // Localhost + port 8010 by default; opt into LAN and a custom port via env vars. A bind
    // failure (e.g. port in use) is logged and swallowed — it must never block the app launch.
    private void StartControlServer()
    {
        if (_dispatcher is null)
        {
            return;
        }

        try
        {
            var port = 8010;
            if (int.TryParse(Environment.GetEnvironmentVariable("COREVIDEO_OSC_PORT"), out var configured) &&
                configured is > 0 and < 65536)
            {
                port = configured;
            }

            var oscLanRequested = string.Equals(Environment.GetEnvironmentVariable("COREVIDEO_OSC_LAN"), "1", StringComparison.Ordinal);
            var oscTrustedNetwork = string.Equals(Environment.GetEnvironmentVariable("COREVIDEO_OSC_TRUSTED_NETWORK"), "1", StringComparison.Ordinal);
            var oscLan = oscLanRequested && oscTrustedNetwork;
            if (oscLanRequested && !oscTrustedNetwork)
            {
                LaunchLog.Write("control: OSC remains on loopback. Unauthenticated LAN OSC requires COREVIDEO_OSC_TRUSTED_NETWORK=1 on a trusted network.");
            }

            var catalog = ControlCatalog.StaticOnly;

            _controlSurface = new StudioControlSurface(ViewModel, _dispatcher);
            // #1076: playout buttons and F-keys invoke the same surface by action id.
            GraphicsPlayoutActions.Surface = _controlSurface.InvokeAsync;
            // The Studio REMOTE chip shows and clears the one switcher lease every transport shares.
            ViewModel.AttachControlLease(ControlSession.For(_controlSurface).Lease);

            // OSC, HTTP and CVP Remote each start on their own: one failing (port 8010 taken by
            // another CVP or Companion, a bad COREVIDEO_OSC_PORT) never stops the others.
            try
            {
                _controlServer = new OscControlServer(_controlSurface, new OscControlServerOptions
                {
                    ListenPort = port,
                    BindAddress = oscLan ? IPAddress.Any : IPAddress.Loopback,
                    RefusalLog = line => LaunchLog.Write("control: " + line)
                }, catalog);
                _controlServer.Start();
                LaunchLog.Write($"control: OSC server listening on {(oscLan ? "0.0.0.0" : "127.0.0.1")}:{_controlServer.BoundPort}");
            }
            catch (Exception ex)
            {
                LaunchLog.Write($"control: OSC server failed to start ({ex.Message}) — HTTP/WS and CVP Remote still start");
            }

            // HTTP + WebSocket API sharing the same surface. Loopback needs no privileges;
            // LAN ("+") may require a Windows urlacl and always requires a bearer token.
            var httpLan = string.Equals(Environment.GetEnvironmentVariable("COREVIDEO_HTTP_LAN"), "1", StringComparison.Ordinal);
            var httpPort = 8011;
            if (int.TryParse(Environment.GetEnvironmentVariable("COREVIDEO_HTTP_PORT"), out var httpConfigured) &&
                httpConfigured is > 0 and < 65536)
            {
                httpPort = httpConfigured;
            }

            try
            {
                _httpControlServer = new HttpControlServer(_controlSurface, new HttpControlServerOptions
                {
                    ListenPort = httpPort,
                    Host = httpLan ? "+" : "127.0.0.1",
                    AuthToken = Environment.GetEnvironmentVariable("COREVIDEO_CONTROL_TOKEN")
                }, catalog);
                _httpControlServer.Start();
                LaunchLog.Write($"control: HTTP/WS API listening on http://{(httpLan ? "+" : "127.0.0.1")}:{httpPort}/ (GET /manifest, /state, /ws; POST /invoke)");
            }
            catch (Exception ex)
            {
                LaunchLog.Write($"control: HTTP/WS API failed to start ({ex.Message}) — OSC and CVP Remote still start");
                _httpControlServer = null;
            }

            // CVP Remote: dial out to the hosted gateway. Settings > Remote drives it (the show secret
            // from its own DPAPI file); COREVIDEO_GATEWAY_URL/SHOW/KEY, when set, win. The
            // controller starts, stops and restarts the link live when the settings change. Relayed
            // invokes run through the same router as POST /invoke.
            // A {type:"video"} frame from the gateway turns the core's WHIP publisher on/off
            // (set-remote-video-output); the client turns it off whenever its link ends.
            var gatewaySurface = _controlSurface;
            var remoteVideo = ViewModel.RemoteVideoOutput;
            _ = StartRemoteGatewayAsync(options => CoreVideoPro.Control.Gateway.GatewayClient.Create(
                gatewaySurface, catalog, options, line => LaunchLog.Write("control: " + line), remoteVideo: remoteVideo));
        }
        catch (Exception ex)
        {
            // Only the control surface itself failing lands here; without it CVP Remote cannot run,
            // so the Remote panel says so instead of a bare "Off".
            LaunchLog.Write($"control: control surface failed to start ({ex.Message})");
            ViewModel.ReportRemoteGatewayUnavailable("CoreVideo Pro's control service did not start (details in launch.log)");
        }
    }

    private async Task StartRemoteGatewayAsync(Func<CoreVideoPro.Control.Gateway.GatewayClientOptions, CoreVideoPro.Control.Gateway.GatewayClient> factory)
    {
        try
        {
            await ViewModel.StartRemoteGatewayAsync(factory).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("control: gateway failed to start", ex);
        }
    }

    private async Task StopControlServerAsync()
    {
        // Its feedback timer and VM subscriptions are UI-owned. Close the
        // command gate before any asynchronous socket teardown or VM disposal.
        GraphicsPlayoutActions.Surface = null;
        TryShutdownStep("remote chip", ViewModel.DetachControlLease);
        TryShutdownStep("control surface", () => _controlSurface?.Dispose());
        _controlSurface = null;

        if (_httpControlServer is not null)
        {
            try
            {
                await _httpControlServer.DisposeAsync().ConfigureAwait(true);
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("shutdown: control server disposal", ex);
            }

            _httpControlServer = null;
        }

        try
        {
            await ViewModel.StopRemoteGatewayAsync().ConfigureAwait(true);
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("shutdown: gateway client disposal", ex);
        }

        if (_controlServer is not null)
        {
            try
            {
                await _controlServer.DisposeAsync().ConfigureAwait(true);
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("shutdown: control server disposal", ex);
            }

            _controlServer = null;
        }

    }

    private void OnWindowActivated(object sender, WindowActivatedEventArgs args)
    {
        if (_shutdownStarted || _allowWindowClose)
        {
            return;
        }

        WindowChromeService.Apply(this, _appWindow);
        // Comms talk keys never stay held when the operator switches windows.
        if (args.WindowActivationState == WindowActivationState.Deactivated) RootContent.ReleaseCommsKeys();
    }

    private void OnRootContentLoaded(object sender, RoutedEventArgs args)
    {
        if (IsShuttingDown) return;
        WindowChromeService.Apply(this, _appWindow);
    }

    private void StartResourceMonitoring()
    {
        if (_dispatcher is null)
        {
            return;
        }

        _resourceMonitor.ResourcesSampled += PushResourceSample;
        _resourceMonitor.Prime();
        PushResourceSample(
            _resourceMonitor.CpuLoadPercent,
            _resourceMonitor.MemoryLoadPercent,
            _resourceMonitor.DiskLoadPercent);

        _resourceMonitorTimer = _dispatcher.CreateTimer();
        _resourceMonitorTimer.Interval = ResourceMonitorInterval;
        _resourceMonitorTimer.Tick += OnResourceMonitorTick;
        _resourceMonitorTimer.Start();
        // The Studio footer's performance strip: CPU / GPU on the sampler's own thread, projected at 2 Hz.
        ViewModel.StartPerformanceStrip();
    }

    private void OnResourceMonitorTick(DispatcherQueueTimer sender, object args) =>
        _resourceMonitor.Sample();

    private void PushResourceSample(int cpu, int memory, int disk) =>
        ViewModel.Transport.ApplySystemResourceSample(cpu, memory, disk);

    private void StopResourceMonitoring()
    {
        if (_resourceMonitoringStopped)
        {
            return;
        }

        _resourceMonitoringStopped = true;

        if (_resourceMonitorTimer is not null)
        {
            _resourceMonitorTimer.Stop();
            _resourceMonitorTimer.Tick -= OnResourceMonitorTick;
            _resourceMonitorTimer = null;
        }

        _resourceMonitor.ResourcesSampled -= PushResourceSample;
        _resourceMonitor.Dispose();
        ViewModel.StopPerformanceStrip();
    }

    private void OnAppWindowClosing(AppWindow sender, AppWindowClosingEventArgs args)
    {
        if (_allowWindowClose)
        {
            return;
        }

        args.Cancel = true;

        // T1.8 (#461): the close guard decides first. CloseGuardFlow (tested) asks while outputs
        // are live, ignores a second close while it is active (never a force-exit — that is what
        // cuts the recording off), and on a dialog failure still finishes the files before closing.
        CloseRequestHandling handling;
        try
        {
            handling = _closeGuard.HandleCloseRequest(_shutdownStarted);
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("shutdown: close guard failed; using the existing shutdown path", ex);
            handling = CloseRequestHandling.Proceed;
        }

        if (handling == CloseRequestHandling.Proceed)
        {
            BeginShutdown();
        }
    }

    private CloseGuardFlow CreateCloseGuard() => new(
        evaluate: () => ViewModel.EvaluateCloseGuard(),
        ask: AskStopOutputsAsync,
        stopOutputs: decision => ViewModel.StopOutputsForCloseAsync(decision),
        beginShutdown: () =>
        {
            try
            {
                if (!_shutdownStarted) BeginShutdown();
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("shutdown: starting shutdown after the close guard failed; forcing exit", ex);
                ApplicationLifecycle.ForceExit();
            }
        },
        bringToFront: BringToFrontForCloseGuard,
        log: LaunchLog.Write,
        logException: (message, error) => LaunchLog.WriteException(message, error));

    private void BeginShutdown()
    {
        if (_shutdownStarted)
        {
            LaunchLog.Write("shutdown: close requested while cleanup is in progress — forcing exit");
            ApplicationLifecycle.ForceExit();
            return;
        }

        _shutdownStarted = true;
        LaunchLog.Write("shutdown: close requested");
        _ = ShutdownAsync();
    }

    // Restore a minimized window gently (never move/resize a SwapChainPanel window) and activate
    // it, so the dialog is never shown where the operator cannot see it.
    private void BringToFrontForCloseGuard()
    {
        if (_appWindow.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Minimized } presenter)
        {
            presenter.Restore();
        }

        Activate();
    }

    // "Stop outputs and close?" — returns true for "Stop and close". Throws when it cannot be shown;
    // CloseGuardFlow then takes the Stop-and-close path, never the old kill path.
    private async Task<bool> AskStopOutputsAsync(CloseGuardDecision decision)
    {
        // Let the AppWindow.Closing callback return before a modal dialog opens.
        await Task.Yield();
        var xamlRoot = Content?.XamlRoot
                       ?? throw new InvalidOperationException("The window has no XamlRoot to host the dialog.");
        var dialog = new Microsoft.UI.Xaml.Controls.ContentDialog
        {
            XamlRoot = xamlRoot,
            Title = CloseGuardPolicy.DialogTitle,
            Content = new Microsoft.UI.Xaml.Controls.TextBlock
            {
                Text = CloseGuardPolicy.DialogBody(decision),
                TextWrapping = TextWrapping.Wrap
            },
            PrimaryButtonText = CloseGuardPolicy.StopAndCloseButton,
            CloseButtonText = CloseGuardPolicy.KeepRunningButton,
            DefaultButton = Microsoft.UI.Xaml.Controls.ContentDialogButton.Close
        };
        if (Application.Current.Resources.TryGetValue("DefaultContentDialogStyle", out var style) && style is Style dialogStyle)
        {
            dialog.Style = dialogStyle;
        }

        var result = await dialog.ShowAsync();
        if (result == Microsoft.UI.Xaml.Controls.ContentDialogResult.Primary)
        {
            LaunchLog.Write("shutdown: operator chose Stop and close");
            return true;
        }

        return false;
    }

    private async Task ShutdownAsync()
    {
        // S3: kick the opt-in session-end telemetry FIRST so it runs concurrently
        // with teardown. Fire-and-forget with its own tight timeout — never awaited,
        // never gates the close (spec §S3.4 / §7). No-op unless consent is ON.
        try
        {
            ViewModel.Settings.FlushTelemetrySessionEnd();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"telemetry: session-end flush skipped ({ex.Message})");
        }

        // Keep the timer rooted until the process actually exits. Disposing it
        // after Close would leave a lingering SDK thread without a fallback.
        _shutdownWatchdogTimer = new System.Threading.Timer(
            _ => ApplicationLifecycle.ForceExit(),
            null,
            ShutdownWatchdog,
            Timeout.InfiniteTimeSpan);

        // Detach XAML and UI timers before starting worker disposal. Each step
        // is independent: a closed control must not skip media-core cleanup.
        TryShutdownStep("activation", ApplicationLifecycle.PrepareShutdown);
        TryShutdownStep("resource monitor", StopResourceMonitoring);
        TryShutdownStep("window chrome", () => WindowChromeService.ClearScheduledReapply(this));
        TryShutdownStep("Mukana questions", ViewModel.MukanaQuestions.Dispose);
        TryShutdownStep("workspace detach", () => RootContent.PrepareForShutdown());
        TryShutdownStep("UI preparation", () => ViewModel.PrepareForShutdown());
        // Task 11: unhook the running licence from the bridge and dispose it before the core and the service go.
        TryShutdownStep("running licence", () => ViewModel.DetachRunningLicence());

        var cleanupSucceeded = false;
        try
        {
            // Control sockets and blocking process teardown can drain together.
            // The UI continuation is required for AppWindow handlers and Close.
            await Task.WhenAll(
                    StopControlServerAsync(),
                    // #1426: one "off" to the panelist tally page so phones read TALLY OFF, bounded to 1 s.
                    ViewModel.StopPanelistTallyForShutdownAsync(),
                    // Platform phase 2: an enrolment machine frees its seat (Task 10, at most ShutdownBudget.EnrolmentSignOut), then the
                    // service stops renewing and releases the account folder lock (bounded by the same timeout).
                    Task.Run(async () =>
                    {
                        if (_licence is not { } licence) return;
                        await EnrolmentCloseSignOut.RunAsync(new LicenceServiceAccount(licence.Service), LaunchLog.Write, ShutdownBudget.EnrolmentSignOut).ConfigureAwait(false);
                        await licence.DisposeAsync().ConfigureAwait(false);
                    }),
                    Task.Run(async () => await ViewModel.DisposeAsync().ConfigureAwait(false)))
                .WaitAsync(ShutdownTimeout)
                .ConfigureAwait(true);
            cleanupSucceeded = true;
            LaunchLog.Write("shutdown: resources released");
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("shutdown: cleanup failed; forcing media core stop", ex);
            try
            {
                await Task.Run(() => ViewModel.ForceStopMediaCoreAsync())
                    .WaitAsync(TimeSpan.FromSeconds(1))
                    .ConfigureAwait(true);
            }
            catch (Exception stopError)
            {
                LaunchLog.WriteException("shutdown: force media core stop failed", stopError);
            }
        }
        finally
        {
            _allowWindowClose = true;
            try
            {
                _appWindow.Closing -= OnAppWindowClosing;
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("shutdown: detach closing handler", ex);
            }

            var windowClosed = false;
            try
            {
                Close();
                windowClosed = true;
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("shutdown: Close failed", ex);
            }

            // T1.7 (#457): after a clean shutdown the process is terminated directly. It is
            // NOT handed back to WinUI with Application.Current.Exit(): XAML's post-Exit
            // DispatcherQueueController::ShutdownQueue drain ran a leftover callback against
            // torn-down XAML and fail-fasted (0xc000027b, CoreMessagingXP) on 2 of 10 graceful
            // closes. Any failure keeps the ForceExit fallback. Why TerminateProcess and not
            // Environment.Exit: see ShutdownCompletion.
            ShutdownCompletion.Complete(
                cleanupSucceeded,
                windowClosed,
                stopLeftoverUiTimers: () => ViewModel.StopDispatcherTimersForShutdown(),
                log: LaunchLog.Write,
                terminateProcess: ShutdownCompletion.TerminateCurrentProcess,
                forceExitFallback: () => ApplicationLifecycle.ForceExit());
        }
    }

    private static void TryShutdownStep(string name, Action action)
    {
        try { action(); }
        catch (Exception ex) { LaunchLog.WriteException($"shutdown: {name} failed", ex); }
    }

    private void OnWindowClosed(object sender, WindowEventArgs args)
    {
        TryShutdownStep("resource monitor", StopResourceMonitoring);
        TryShutdownStep("window chrome", () => WindowChromeService.ClearScheduledReapply(this));
        App.NotifyMainWindowClosed();
    }
}
