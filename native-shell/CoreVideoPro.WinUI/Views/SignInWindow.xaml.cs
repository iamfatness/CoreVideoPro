using System.ComponentModel;
using System.Runtime.InteropServices;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using WinRT.Interop;

namespace CoreVideoPro.WinUI.Views;

/// <summary>The button that takes focus in a sign-in window state (landing L3 design review S5).</summary>
public enum SignInPrimary
{
    None,
    OpenActivate,
    GetNewCode,
    StartTrial,
    Quit,
}

/// <summary>
/// The launch sign-in window (platform phase 2, Task 10; docs/reference/cvp-licence.md "Sign-in window"). Its whole state is
/// <see cref="SignInViewModel"/>'s; this code-behind hosts <see cref="DeviceSignInPanel"/>, sizes and centres the window, and turns the
/// title bar's close into Quit. The close is cancelled and the window hidden instead, so the app never reaches WinUI's last-window
/// shutdown drain with a half-built shell (0xc000027b): the launch gate quits the process itself.
/// </summary>
public sealed partial class SignInWindow : Window
{
    /// <summary>The client area's width in DIPs; its height follows the card (<see cref="ClientSizeFor"/>).</summary>
    public const int WidthDip = 640;

    /// <summary>The first height in DIPs, before the card has been measured (the sign-in state is about this tall).</summary>
    public const int HeightDip = 470;

    /// <summary>The background around the card, in DIPs, on every side (the root grid's padding).</summary>
    public const int CardMargin = 28;

    /// <summary>The gap kept between the window and the work area's edges, in DIPs (fix round 2).</summary>
    public const int ScreenMargin = 16;

    private bool _allowClose;
    private bool _placed;
    private bool _quitting;
    private SignInPrimary _focused = SignInPrimary.None;
    private int _focusAttempts;

    /// <summary>A primary that is not focusable yet (its panel still loading) is tried again on the dispatcher, at most this often.</summary>
    private const int FocusAttempts = 20;
    private readonly Button _statusQuit;

    /// <summary>
    /// Landing L3 design review S5: the button a state leads with, which takes focus whenever the state changes. Signing in: Open while
    /// a code is shown, Get a new code after an ending, nothing while a code is being fetched; the trial result: Start trial; an error:
    /// Quit; checking: nothing.
    /// </summary>
    public static SignInPrimary PrimaryFor(SignInWindowStage stage, bool canGetNewCode, bool canOpenActivate) => stage switch
    {
        SignInWindowStage.SignIn when canGetNewCode => SignInPrimary.GetNewCode,
        SignInWindowStage.SignIn when canOpenActivate => SignInPrimary.OpenActivate,
        SignInWindowStage.Trial => SignInPrimary.StartTrial,
        SignInWindowStage.Error => SignInPrimary.Quit,
        _ => SignInPrimary.None,
    };

    /// <summary>
    /// Fix round 2: the client size and position that keep the whole window (client plus its frame) inside <paramref name="work"/>
    /// with <paramref name="margin"/> px on every side. The client height is capped (the card then scrolls); the position keeps its
    /// place when it fits and is pulled inside otherwise (a window that grew downward moves up). All in physical pixels.
    /// </summary>
    internal static (Windows.Graphics.SizeInt32 Client, Windows.Graphics.PointInt32 Position) FitInWorkArea(Windows.Graphics.SizeInt32 wanted, int frameWidth,
        int frameHeight, Windows.Graphics.PointInt32 position, Windows.Graphics.RectInt32 work, int margin)
    {
        var maxClientHeight = Math.Max(1, work.Height - 2 * margin - frameHeight);
        var maxClientWidth = Math.Max(1, work.Width - 2 * margin - frameWidth);
        var client = new Windows.Graphics.SizeInt32(Math.Min(wanted.Width, maxClientWidth), Math.Min(wanted.Height, maxClientHeight));
        int Clamp(int value, int start, int length, int outer) =>
            Math.Max(start + margin, Math.Min(value, start + length - margin - outer));
        var x = Clamp(position.X, work.X, work.Width, client.Width + frameWidth);
        var y = Clamp(position.Y, work.Y, work.Height, client.Height + frameHeight);
        return (client, new Windows.Graphics.PointInt32(x, y));
    }

    /// <summary>Fix round 2: once Quit (or the title bar's close) hid the window, nothing shows it again; nor after the Studio took over.</summary>
    internal static bool MayBringToFront(bool quitting, bool closedForStudio) => !quitting && !closedForStudio;

    /// <summary>
    /// The client size in physical pixels for a card <paramref name="cardHeightDip"/> tall at <paramref name="dpi"/> (0: 96): the
    /// fixed width, and the card plus <see cref="CardMargin"/> above and below, rounded up so nothing is clipped. Fix round 1: the
    /// window is sized to its content in every state, so no empty band is left under the card.
    /// </summary>
    public static Windows.Graphics.SizeInt32 ClientSizeFor(double cardHeightDip, uint dpi)
    {
        var scale = dpi == 0 ? 1.0 : dpi / 96.0;
        return new Windows.Graphics.SizeInt32((int)Math.Ceiling(WidthDip * scale - 1e-9), (int)Math.Ceiling((cardHeightDip + CardMargin * 2) * scale - 1e-9));
    }

    public SignInWindow(SignInViewModel viewModel)
    {
        ViewModel = viewModel ?? throw new ArgumentNullException(nameof(viewModel));
        InitializeComponent();
        Title = SignInViewModel.Title;
        Panel = new DeviceSignInPanel(viewModel.Flow);
        SignInPanelHost.Content = Panel;
        // Nice 9: while signing in, Quit ends the panel's status row (the footer row is only for the trial result and an error).
        _statusQuit = new Button { Content = "Quit", MinWidth = 88, Command = viewModel.QuitCommand };
        if (Application.Current?.Resources.TryGetValue("StudioGhostButton", out var ghost) == true && ghost is Style style) _statusQuit.Style = style;
        AutomationProperties.SetName(_statusQuit, "Quit");
        Panel.StatusAction = _statusQuit;
        // S5: Esc is Quit in every state that offers Quit (not while checking).
        var escape = new KeyboardAccelerator { Key = Windows.System.VirtualKey.Escape };
        escape.Invoked += OnEscape;
        RootLayout.KeyboardAccelerators.Add(escape);
        RootLayout.KeyboardAcceleratorPlacementMode = KeyboardAcceleratorPlacementMode.Hidden;
        // S5: each state's primary takes focus, coalesced onto the dispatcher after the change (never inside the binding callback).
        viewModel.PropertyChanged += OnStateChanged;
        viewModel.Flow.PropertyChanged += OnStateChanged;
        RootLayout.Loaded += (_, _) => QueueFocus();
        Panel.Loaded += (_, _) => QueueFocus(); // the panel loads when the sign-in state first shows it: its buttons can take focus only then
        Activated += (_, args) =>
        {
            if (args.WindowActivationState != WindowActivationState.Deactivated) QueueFocus();
        };
        // A Window's x:Bind initialises on its first Activated; apply the bindings now so the window is right before it is shown
        // (and offscreen in the layout probe, which never activates it).
        Bindings.Update();
        AppWindow.Closing += OnClosing;
        Card.SizeChanged += (_, _) => FitToContent();
        viewModel.Quitting += HideNow;
    }

    public SignInViewModel ViewModel { get; }

    public DeviceSignInPanel Panel { get; }

    /// <summary>The card the window is sized to, for the layout probe.</summary>
    internal FrameworkElement CardElement => Card;

    /// <summary>Raised once when the person asks to close the window (the title bar's X, Alt+F4).</summary>
    public event Action? CloseRequested;

    public static Visibility VisibleWhen(bool value) => value ? Visibility.Visible : Visibility.Collapsed;

    public static Visibility VisibleWhenLine(bool shown, string line) => shown && !string.IsNullOrEmpty(line) ? Visibility.Visible : Visibility.Collapsed;

    /// <summary>The Quit at the right end of the sign-in panel's status row, for the layout probe.</summary>
    internal Button StatusQuit => _statusQuit;

    /// <summary>The button focused last by <see cref="FocusPrimary"/>, for the layout probe.</summary>
    internal SignInPrimary FocusedPrimary => _focused;

    private void OnStateChanged(object? sender, PropertyChangedEventArgs args)
    {
        if (args.PropertyName is not (nameof(SignInViewModel.Stage) or nameof(DeviceSignInFlow.CanGetNewCode) or nameof(DeviceSignInFlow.CanOpenActivate))) return;
        _focusAttempts = 0;
        QueueFocus();
    }

    private void QueueFocus()
    {
        try
        {
            DispatcherQueue.TryEnqueue(Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, FocusPrimary);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: queueing the sign-in focus failed ({ex.GetType().Name})");
        }
    }

    /// <summary>On the UI thread, after load: focus the state's primary once per change of primary (a person's own Tab is kept).</summary>
    private void FocusPrimary()
    {
        if (_allowClose || _quitting) return;
        if (!RootLayout.IsLoaded) return;
        var primary = PrimaryFor(ViewModel.Stage, ViewModel.Flow.CanGetNewCode, ViewModel.Flow.CanOpenActivate);
        if (primary == _focused) return;
        Microsoft.UI.Xaml.Controls.Control? target = primary switch
        {
            SignInPrimary.OpenActivate => Panel.OpenActivate,
            SignInPrimary.GetNewCode => Panel.GetNewCode,
            SignInPrimary.StartTrial => StartTrialButton,
            SignInPrimary.Quit => QuitButton,
            _ => null,
        };
        try
        {
            if (target is null || target.Focus(FocusState.Programmatic))
            {
                _focused = primary;
                _focusAttempts = 0;
            }
            else if (++_focusAttempts < FocusAttempts)
            {
                QueueFocus(); // bounded: not focusable yet (loading); a later state change resets the count
            }
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: focusing the sign-in window's {primary} failed ({ex.GetType().Name})");
        }
    }

    private void OnEscape(KeyboardAccelerator sender, KeyboardAcceleratorInvokedEventArgs args)
    {
        if (ViewModel.Stage == SignInWindowStage.Checking) return;
        args.Handled = true;
        ViewModel.QuitCommand.Execute(null);
    }

    /// <summary>
    /// Sizes the window to its card for this monitor's DPI, centres it on the work area of the display it opens on (the primary
    /// display when Windows names none), fixes its size, and brings it forward.
    /// </summary>
    internal void PlaceAndShow()
    {
        var hwnd = WindowNative.GetWindowHandle(this);
        var appWindow = AppWindow;
        WindowChromeService.Apply(this, appWindow);
        if (appWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.IsMaximizable = false;
            presenter.IsMinimizable = true;
            presenter.IsResizable = false;
        }
        // Measure the card before the first show, so the window opens at its content's height (no resize after it appears).
        var card = HeightDip - CardMargin * 2.0;
        try
        {
            RootLayout.Measure(new Windows.Foundation.Size(WidthDip, double.PositiveInfinity));
            if (Card.DesiredSize.Height > 0) card = Card.DesiredSize.Height;
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: measuring the sign-in window failed ({ex.GetType().Name})");
        }
        appWindow.ResizeClient(ClientSizeFor(card, Native.GetDpiForWindow(hwnd)));
        Centre();
        _placed = true;
        KeepInWorkArea(ClientSizeFor(card, Native.GetDpiForWindow(hwnd)));
        appWindow.Show();
        BringToFront();
    }

    /// <summary>Shows, restores and activates the window and asks for the foreground (an activation from a second launch, Task 10 fix round).</summary>
    internal void BringToFront()
    {
        if (!MayBringToFront(_quitting, _allowClose)) return;
        try
        {
            var appWindow = AppWindow;
            if (appWindow.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Minimized } presenter) presenter.Restore();
            appWindow.Show();
            Activate();
            Native.SetForegroundWindow(WindowNative.GetWindowHandle(this));
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: bringing the sign-in window forward failed ({ex.GetType().Name})");
        }
    }

    /// <summary>The client height follows the card in every state; the top edge stays where it is once shown.</summary>
    private void FitToContent()
    {
        if (_allowClose || Card.ActualHeight <= 0) return;
        try
        {
            var size = ClientSizeFor(Card.ActualHeight, Native.GetDpiForWindow(WindowNative.GetWindowHandle(this)));
            if (_placed)
            {
                KeepInWorkArea(size);
                return;
            }
            // Not placed (the layout probe's offscreen window): follow the card, never move it on screen.
            var current = AppWindow.ClientSize;
            if (current.Width == size.Width && current.Height == size.Height) return;
            AppWindow.ResizeClient(size);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: fitting the sign-in window failed ({ex.GetType().Name})");
        }
    }

    /// <summary>Resizes to <paramref name="wanted"/> capped to the work area, and moves the whole window inside it (fix round 2).</summary>
    private void KeepInWorkArea(Windows.Graphics.SizeInt32 wanted)
    {
        var hwnd = WindowNative.GetWindowHandle(this);
        var area = DisplayArea.GetFromWindowId(Win32Interop.GetWindowIdFromWindow(hwnd), DisplayAreaFallback.Primary);
        if (area is null)
        {
            AppWindow.ResizeClient(wanted);
            return;
        }
        var outer = AppWindow.Size;
        var inner = AppWindow.ClientSize;
        var scale = Native.GetDpiForWindow(hwnd) is var dpi and > 0 ? dpi / 96.0 : 1.0;
        var (client, at) = FitInWorkArea(wanted, Math.Max(0, outer.Width - inner.Width), Math.Max(0, outer.Height - inner.Height), AppWindow.Position,
            area.WorkArea, (int)Math.Round(ScreenMargin * scale));
        if (inner.Width != client.Width || inner.Height != client.Height) AppWindow.ResizeClient(client);
        var position = AppWindow.Position;
        if (position.X != at.X || position.Y != at.Y) AppWindow.Move(at);
    }

    private void Centre()
    {
        var area = DisplayArea.GetFromWindowId(Win32Interop.GetWindowIdFromWindow(WindowNative.GetWindowHandle(this)), DisplayAreaFallback.Primary);
        if (area is null) return;
        var work = area.WorkArea;
        var size = AppWindow.Size;
        AppWindow.Move(new Windows.Graphics.PointInt32(work.X + Math.Max(0, (work.Width - size.Width) / 2), work.Y + Math.Max(0, (work.Height - size.Height) / 2)));
    }

    /// <summary>Quit: the window goes at once, as the title bar's close does, while the gate releases the account and ends the process.</summary>
    private void HideNow()
    {
        if (_allowClose) return;
        _quitting = true;
        try
        {
            AppWindow.Hide();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: hiding the sign-in window failed ({ex.GetType().Name})");
        }
    }

    /// <summary>Closes the window for good (the Studio's window is already up, so this is not the last window).</summary>
    internal void CloseForStudio()
    {
        _allowClose = true;
        try
        {
            AppWindow.Closing -= OnClosing;
            Close();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: closing the sign-in window failed ({ex.GetType().Name})");
        }
    }

    private void OnClosing(AppWindow sender, AppWindowClosingEventArgs args)
    {
        if (_allowClose) return;
        args.Cancel = true;
        _quitting = true;
        try
        {
            sender.Hide();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: hiding the sign-in window failed ({ex.GetType().Name})");
        }
        CloseRequested?.Invoke();
    }

    private static class Native
    {
        [DllImport("user32.dll")]
        internal static extern uint GetDpiForWindow(IntPtr hwnd);

        [DllImport("user32.dll")]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool SetForegroundWindow(IntPtr hwnd);
    }
}

/// <summary>
/// The app's <see cref="ISignInScreen"/>: one <see cref="SignInWindow"/> around one <see cref="SignInViewModel"/> over the launch's
/// licence service. Built and called on the UI thread; the window is created on first use. Closing the window is Quit.
/// </summary>
internal sealed class SignInWindowScreen : ISignInScreen
{
    private readonly SignInViewModel _viewModel;
    private readonly TaskCompletionSource _closed = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private SignInWindow? _window;

    public SignInWindowScreen(LicenceComposition? composition, DispatcherQueue dispatcher)
    {
        ArgumentNullException.ThrowIfNull(dispatcher);
        IAccountLicence account = composition is null ? new NoAccount() : new LicenceServiceAccount(composition.Service);
        var origin = composition?.Origin ?? new Uri(LicenceService.ProductionOrigin);
        Func<CancellationToken, Task<LaunchDecision>> decideAgain = composition is null
            ? _ => Task.FromResult<LaunchDecision>(new LaunchDecision.SignIn("account-unreadable"))
            : composition.Service.DecideAfterSignInAsync;
        _viewModel = new SignInViewModel(account, origin, decideAgain, action => UiDispatch.Run(dispatcher, action, "sign-in"));
    }

    public Task Closed => _closed.Task;

    public void ShowChecking()
    {
        EnsureWindow().ViewModel.ShowChecking();
    }

    public Task<LaunchLicence?> SignInAsync(string reason)
    {
        EnsureWindow().ViewModel.BeginSignIn(reason);
        return _viewModel.Result;
    }

    public Task ShowErrorAsync(string message)
    {
        EnsureWindow().ViewModel.ShowError(message);
        return _viewModel.Result;
    }

    /// <summary>After the Studio's window is up.</summary>
    public void CloseForStudio() => _window?.CloseForStudio();

    /// <summary>An activation from a second launch while only this window is up.</summary>
    public void BringToFront() => _window?.BringToFront();

    private SignInWindow EnsureWindow()
    {
        if (_window is not null) return _window;
        _window = new SignInWindow(_viewModel);
        _window.CloseRequested += () =>
        {
            LaunchLog.Write("licence: sign-in window closed");
            _closed.TrySetResult();
            _viewModel.WindowClosed();
        };
        _window.PlaceAndShow();
        LaunchLog.Write("licence: sign-in window shown");
        return _window;
    }

    /// <summary>No account service: only the error state is ever shown, so nothing here is called.</summary>
    private sealed class NoAccount : IAccountLicence
    {
        public LicenceSnapshot Current { get; } = new(false, null, null, null, LicenceTier.None, null, null, null, "unavailable", null, false);
        public bool HoldsAccountLock => false;
        public event Action<LicenceSnapshot>? Changed { add { } remove { } }
        public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct) => throw new InvalidOperationException("no account service");
        public Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct) => throw new InvalidOperationException("no account service");
        public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct) => throw new InvalidOperationException("no account service");
    }
}
