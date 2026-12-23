using System.Runtime.InteropServices;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using WinRT.Interop;

namespace CoreVideoPro.WinUI.Views;

/// <summary>
/// The launch sign-in window (platform phase 2, Task 10; docs/reference/cvp-licence.md "Sign-in window"). Its whole state is
/// <see cref="SignInViewModel"/>'s; this code-behind hosts <see cref="DeviceSignInPanel"/>, sizes and centres the window, and turns the
/// title bar's close into Quit. The close is cancelled and the window hidden instead, so the app never reaches WinUI's last-window
/// shutdown drain with a half-built shell (0xc000027b): the launch gate quits the process itself.
/// </summary>
public sealed partial class SignInWindow : Window
{
    /// <summary>The window's client-area size in DIPs (scaled to the monitor's DPI when placed).</summary>
    public const int WidthDip = 640;
    public const int HeightDip = 560;

    private bool _allowClose;

    public SignInWindow(SignInViewModel viewModel)
    {
        ViewModel = viewModel ?? throw new ArgumentNullException(nameof(viewModel));
        InitializeComponent();
        Title = SignInViewModel.Title;
        Panel = new DeviceSignInPanel(viewModel.Flow);
        SignInPanelHost.Content = Panel;
        // A Window's x:Bind initialises on its first Activated; apply the bindings now so the window is right before it is shown
        // (and offscreen in the layout probe, which never activates it).
        Bindings.Update();
        AppWindow.Closing += OnClosing;
    }

    public SignInViewModel ViewModel { get; }

    public DeviceSignInPanel Panel { get; }

    /// <summary>Raised once when the person asks to close the window (the title bar's X, Alt+F4).</summary>
    public event Action? CloseRequested;

    public static Visibility VisibleWhen(bool value) => value ? Visibility.Visible : Visibility.Collapsed;

    public static Visibility VisibleWhenLine(bool shown, string line) => shown && !string.IsNullOrEmpty(line) ? Visibility.Visible : Visibility.Collapsed;

    /// <summary>Sizes the window for this monitor's DPI, centres it on the primary work area, fixes its size, and brings it forward.</summary>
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
        var scale = Native.GetDpiForWindow(hwnd) / 96.0;
        if (scale <= 0) scale = 1;
        appWindow.ResizeClient(new Windows.Graphics.SizeInt32((int)Math.Round(WidthDip * scale), (int)Math.Round(HeightDip * scale)));
        var area = DisplayArea.GetFromWindowId(Win32Interop.GetWindowIdFromWindow(hwnd), DisplayAreaFallback.Primary);
        if (area is not null)
        {
            var work = area.WorkArea;
            var size = appWindow.Size;
            appWindow.Move(new Windows.Graphics.PointInt32(work.X + Math.Max(0, (work.Width - size.Width) / 2), work.Y + Math.Max(0, (work.Height - size.Height) / 2)));
        }
        appWindow.Show();
        Activate();
        Native.SetForegroundWindow(hwnd);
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
