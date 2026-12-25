using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.Windows.AppLifecycle;
using WinRT.Interop;

namespace CoreVideoPro.WinUI;

public partial class App : Application
{
    private static readonly AppActivationCoordinator Activation = new();
    private static Window? _window;
    // Platform phase 2, Task 10: the launch gate (it owns the licence composition and so the account lock) and its sign-in window.
    private AppLaunchHost? _launchHost;
    private SignInWindowScreen? _signInScreen;
    private readonly DispatcherQueue _dispatcher = DispatcherQueue.GetForCurrentThread()
        ?? throw new InvalidOperationException("Application requires a UI dispatcher.");
    private static int _firstChanceWrongThread;
    private readonly AudioMeterStressProbe? _meterProbe;
    private readonly OperatorSettingsProbe? _settingsProbe;
    private readonly SourceGradeWorkspaceProbe? _gradeProbe;
    private readonly SourceInspectVideoProbe? _inspectProbe;
    private readonly string? _engineHostStudioConfig;
    private readonly (string Native, string Report)? _graphicsAcceptance;

    public App() : this(null) { }

    internal App(AudioMeterStressProbe? meterProbe, OperatorSettingsProbe? settingsProbe = null, SourceGradeWorkspaceProbe? gradeProbe = null, SourceInspectVideoProbe? inspectProbe = null, string? engineHostStudioConfig = null,
        (string Native, string Report)? graphicsAcceptance = null)
    {
        _engineHostStudioConfig = engineHostStudioConfig; _graphicsAcceptance = graphicsAcceptance;
        _meterProbe = meterProbe; _settingsProbe = settingsProbe; _gradeProbe = gradeProbe; _inspectProbe = inspectProbe;
        InitializeComponent();
        // Isolated probes use real resources without registering app activation.
        if (_graphicsAcceptance is not null || _engineHostStudioConfig is not null || _meterProbe is not null || _settingsProbe is not null || _gradeProbe is not null || _inspectProbe is not null) return;
        ApplicationLifecycle.BindActivation(Activation);
        // DIAGNOSTIC (limited to 5 writes so it can't destabilize): the recurring
        // CoreMessagingXP 0xc000027b crash is a cross-thread UI access surfacing as
        // RPC_E_WRONG_THREAD before the native fail-fast (no managed/createdump stack).
        // First-chance fires BEFORE the fail-fast — log the stack to find the off-thread
        // binding/UI call, like we did for ApplyLiveProductionPatch.
        AppDomain.CurrentDomain.FirstChanceException += (_, e) =>
        {
            var hr = unchecked((uint)e.Exception.HResult);
            if ((hr == 0x8001010Eu /*RPC_E_WRONG_THREAD*/ || hr == 0x80000013u /*RO_E_CLOSED*/ ||
                 e.Exception is System.InvalidCastException) &&
                System.Threading.Interlocked.Increment(ref _firstChanceWrongThread) <= 8)
            {
                // Environment.StackTrace = the LIVE thread stack (the off-thread caller
                // chain). e.Exception.StackTrace is incomplete at first-chance.
                try { LaunchLog.Write($"firstchance {e.Exception.GetType().Name} hr=0x{hr:X8} #{_firstChanceWrongThread}:\n{Environment.StackTrace}"); } catch { }
            }
        };
        // UI-thread failures only. Other threads: ProcessFaultLogging (installed in Program.Main) and CallbackFaultBarrier.
        UnhandledException += (_, e) =>
        {
            LaunchLog.Write($"unhandled: {e.Exception}");
            // Keep the operator app alive on RECOVERABLE exceptions instead of
            // fail-fasting the whole process. Observed culprits: off-thread x:Bind
            // updates (COMException RPC_E_WRONG_THREAD 0x8001010E) and async
            // [RelayCommand] failures surfacing as COM-interop InvalidCastExceptions.
            // The exception is logged above for root-causing; the failed operation
            // simply doesn't complete and re-runs on the next tick/user action.
            // Genuinely fatal conditions (OOM, stack overflow) are not in this set.
            if (e.Exception is System.Runtime.InteropServices.COMException
                or System.InvalidCastException
                or System.InvalidOperationException
                or System.ObjectDisposedException
                or System.OperationCanceledException)
            {
                e.Handled = true;
            }
        };
    }

    internal static void NotifyMainWindowClosed() => _window = null;

    internal static IntPtr MainWindowHandle =>
        _window is null ? IntPtr.Zero : WindowNative.GetWindowHandle(_window);

    protected override async void OnLaunched(LaunchActivatedEventArgs args)
    {
        if (_engineHostStudioConfig is not null)
        {
            try { await EngineHostCrashProbe.RunAsync(_engineHostStudioConfig, fullStudio: true); }
            catch (Exception ex) { LaunchLog.Write($"Studio crash probe failed: {ex}"); Environment.ExitCode = 1; }
            Exit(); return;
        }
        if (_graphicsAcceptance is { } acceptance)
        {
            try { await GraphicsAcceptanceProbe.RunAsync(acceptance.Native, acceptance.Report); }
            catch (Exception ex) { LaunchLog.Write($"Graphics acceptance probe failed: {ex}"); Environment.ExitCode = 1; }
            // The report is written and the probe's core is stopped: end the process with the probe's exit code (no WinUI drain).
            ShutdownCompletion.TerminateCurrentProcess((uint)Environment.ExitCode);
            Exit(); return;
        }
        if (_inspectProbe is not null) { await _inspectProbe.RunAsync(); Exit(); return; }
        if (_settingsProbe is not null)
        {
            await _settingsProbe.RunAsync();
            Exit();
            return;
        }
        if (_gradeProbe is not null) { await _gradeProbe.RunAsync(); Exit(); return; }
        if (_meterProbe is not null)
        {
            await _meterProbe.RunAsync();
            Exit();
            return;
        }
        try
        {
            // Platform phase 2 (Task 10, contract P4): a second instance hands its launch to the first before anything opens the
            // account folder; then the licence is decided once, before the Studio and its core exist. A dev build decides NotEnforced
            // without reading anything; an enforced build awaits the gate (its work runs on the thread pool), shows the sign-in
            // window when it must, and quits without ever building the Studio when the person quits there.
            var outcome = await AppLaunchSequence.RunAsync(
                redirectToPrimary: () => Activation.TryRedirectToPrimaryAsync(),
                listenForActivations: ListenForActivations,
                createHost: () => CreateLaunchHost(),
                startStudio: licence => StartStudio(licence),
                quitBeforeStudio: QuitBeforeStudioAsync,
                CancellationToken.None);
            if (outcome == AppLaunchOutcome.Redirected) Exit();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"launch failed: {ex}");
            throw;
        }
    }

    private void ListenForActivations()
    {
        Activation.Subscribe();
        Activation.SetActivationHandler(OnAppActivated);

        var callback = AppActivationCoordinator.FindOAuthCallbackUrl(Environment.GetCommandLineArgs());
        if (!string.IsNullOrWhiteSpace(callback))
        {
            LaunchLog.Write("oauth: startup callback argument detected");
        }
    }

    /// <summary>The one licence composition (no I/O yet) and the launch gate over it; the sign-in window is built on first use.</summary>
    private AppLaunchHost CreateLaunchHost()
    {
        var composition = LicenceComposition.TryCreate(LaunchLog.Write, out var refusal);
        var dispatcher = _dispatcher;
        _launchHost = AppLaunchHost.Create(BuildLicencePolicy.Enforced, composition, refusal, LaunchLog.Write,
            c => _signInScreen = new SignInWindowScreen(c, dispatcher),
            action => UiDispatch.Run(dispatcher, action, "launch-gate"), BuildLicencePolicy.NotEnforcedLine);
        return _launchHost;
    }

    /// <summary>The Studio, once, with the decided licence. The sign-in window closes only after the Studio's window is up.</summary>
    private void StartStudio(CoreVideoPro.Licensing.LaunchLicence licence)
    {
        var host = _launchHost ?? throw new InvalidOperationException("The launch gate decided without a host.");
        var mainWindow = new MainWindow(new LaunchStartup(host.Composition, host.Refusal, licence));
        _window = mainWindow;
        ApplyWindowChromeBeforeShow(mainWindow);
        mainWindow.Activate();
        mainWindow.ViewModel.HandleAppActivation(Activation.CurrentActivationArguments);

        BringMainWindowToForeground(mainWindow);
        _signInScreen?.CloseForStudio();
        _signInScreen = null;
    }

    /// <summary>
    /// Quit from the sign-in window: no Studio, core or control server exists. The account lock is released (bounded), then the
    /// process ends itself, never through WinUI's shutdown drain (docs/reference/winui-crash-class-0xc000027b.md, T1.7).
    /// </summary>
    private async Task QuitBeforeStudioAsync()
    {
        LaunchLog.Write("shutdown: quit before the Studio started");
        try
        {
            if (_launchHost?.Composition is { } composition)
            {
                await Task.Run(async () => await composition.DisposeAsync().ConfigureAwait(false)).WaitAsync(ShutdownBudget.ShutdownTimeout).ConfigureAwait(true);
            }
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("shutdown: releasing the account before quitting failed", ex);
        }
        ShutdownCompletion.TerminateCurrentProcess(0);
        Exit();
    }

    private void OnAppActivated(AppActivationArguments args)
    {
        // AppInstance.Activated may arrive on an RPC worker. Do not even read
        // Window.Content or call the OAuth coordinator until on the UI thread.
        if (_dispatcher.HasThreadAccess)
        {
            HandleActivationOnUiThread(args);
        }
        else if (!_dispatcher.TryEnqueue(() => HandleActivationOnUiThread(args)))
        {
            LaunchLog.Write("activation: UI dispatcher unavailable during shutdown");
        }
    }

    private void HandleActivationOnUiThread(AppActivationArguments args)
    {
        var mainWindow = _window as MainWindow;
        switch (AppActivationRouting.Route(mainWindow is not null, mainWindow?.IsShuttingDown == true, _signInScreen is not null))
        {
            case ActivationTarget.SignInWindow:
                // Only the launch sign-in window is up: no Studio to hand the activation to yet. A second launch (which let this
                // process take the foreground) brings the window forward, so one that opened behind other apps comes to the front.
                if (_signInScreen is { } signIn)
                {
                    signIn.BringToFront();
                    LaunchLog.Write("activation: sign-in window brought to the front; the activation is not handled while signing in");
                }
                return;
            case ActivationTarget.None:
                LaunchLog.Write("activation: main window unavailable or closing");
                return;
        }
        if (mainWindow is null) return;

        try
        {
            // Window.Content is the root Grid, not StudioWorkspace. The window
            // owns the view model regardless of the visual tree's container.
            mainWindow.ViewModel.HandleAppActivation(args);
            BringMainWindowToForeground(mainWindow);
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("activation: handling failed", ex);
        }
    }

    private static void ApplyWindowChromeBeforeShow(MainWindow window)
    {
        var hwnd = WindowNative.GetWindowHandle(window);
        var windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
        var appWindow = AppWindow.GetFromWindowId(windowId);
        if (appWindow is not null)
        {
            WindowChromeService.Apply(window, appWindow);
        }
    }

    /// <summary>Brings the main window forward (an Edit… jump from the multiview pop-out lands there). No-op when it is closed.</summary>
    internal static void BringMainWindowToForeground()
    {
        if (_window is { } window) BringMainWindowToForeground(window);
    }

    private static void BringMainWindowToForeground(Window window)
    {
        var hwnd = WindowNative.GetWindowHandle(window);
        var windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
        var appWindow = AppWindow.GetFromWindowId(windowId);
        if (appWindow is null)
        {
            return;
        }

        appWindow.Show();

        if (window is MainWindow mainWindow)
        {
            WindowChromeService.Apply(mainWindow, appWindow);
        }
        var displayArea = DisplayArea.GetFromWindowId(windowId, DisplayAreaFallback.Primary);
        if (displayArea is not null)
        {
            var work = displayArea.WorkArea;
            const int width = 1440;
            const int height = 900;
            var x = work.X + Math.Max(0, (work.Width - width) / 2);
            var y = work.Y + Math.Max(0, (work.Height - height) / 2);
            appWindow.MoveAndResize(new Windows.Graphics.RectInt32(x, y, width, height));
        }

        if (appWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.IsMaximizable = true;
            presenter.IsMinimizable = true;
            presenter.IsResizable = true;
            presenter.Restore();
        }

        NativeWindow.ShowAndForeground(hwnd);
        window.Activate();
    }

    private static class NativeWindow
    {
        [System.Runtime.InteropServices.DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

        [System.Runtime.InteropServices.DllImport("user32.dll")]
        private static extern bool SetForegroundWindow(IntPtr hWnd);

        internal static void ShowAndForeground(IntPtr hwnd)
        {
            if (hwnd == IntPtr.Zero)
            {
                return;
            }

            ShowWindow(hwnd, 9);
            SetForegroundWindow(hwnd);
        }
    }
}
