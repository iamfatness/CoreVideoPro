using System.ComponentModel;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>
/// The device sign-in panel: the user code large, selectable and copyable, its expiry, the QR of <c>verification_uri_complete</c>
/// beside the code (Task 10), <c>Open manage.corevideo.io/activate</c> (opens <c>verification_uri_complete</c>), the status, and
/// <c>Get a new code</c> after an expired, denied or network end. All state is <see cref="DeviceSignInFlow"/>'s; this code-behind only
/// runs the expiry clock, the Copy feedback and the screen-reader announcement of a new code. Hosted by Settings → Account in a
/// ContentDialog and by the launch sign-in window.
/// </summary>
public sealed partial class DeviceSignInPanel : UserControl
{
    private static readonly TimeSpan CopiedFor = TimeSpan.FromSeconds(2);
    private DispatcherQueueTimer? _clock;
    private DispatcherQueueTimer? _copyReset;

    public DeviceSignInPanel(DeviceSignInFlow flow)
    {
        Flow = flow ?? throw new ArgumentNullException(nameof(flow));
        InitializeComponent();
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
    }

    public DeviceSignInFlow Flow { get; }

    /// <summary>
    /// The host's action at the right end of the status row (the sign-in window's Quit while signing in, landing L3 design review
    /// Nice 9); null in Settings' dialog. Set on the UI thread.
    /// </summary>
    public UIElement? StatusAction
    {
        get => StatusActionHost.Content as UIElement;
        set => StatusActionHost.Content = value;
    }

    /// <summary>The primary of the panel's state, for the host's focus (S5): Open, or Get a new code after an ending.</summary>
    internal Button OpenActivate => OpenActivateButton;

    internal Button GetNewCode => GetNewCodeButton;

    public static Visibility VisibleWhen(bool value) => value ? Visibility.Visible : Visibility.Collapsed;

    public static Visibility CollapsedWhen(bool value) => value ? Visibility.Collapsed : Visibility.Visible;

    private void OnLoaded(object sender, RoutedEventArgs args)
    {
        Flow.PropertyChanged += OnFlowChanged;
        _clock = DispatcherQueue.CreateTimer();
        _clock.Interval = TimeSpan.FromSeconds(5);
        _clock.Tick += (_, _) => Flow.UpdateExpiry(DateTimeOffset.UtcNow);
        _clock.Start();
    }

    private void OnUnloaded(object sender, RoutedEventArgs args)
    {
        Flow.PropertyChanged -= OnFlowChanged;
        _clock?.Stop();
        _copyReset?.Stop();
    }

    /// <summary>When a code arrives, announce it spelled out (the status line alone would announce only "Waiting for approval…").</summary>
    private void OnFlowChanged(object? sender, PropertyChangedEventArgs args)
    {
        if (args.PropertyName != nameof(DeviceSignInFlow.UserCodeSpoken) || Flow.UserCodeSpoken.Length == 0) return;
        Announce(Flow.UserCodeSpoken, "sign-in-code");
    }

    private void OnCopyCodeClicked(object sender, RoutedEventArgs args)
    {
        var code = Flow.UserCode;
        if (string.IsNullOrEmpty(code)) return;
        string result;
        try
        {
            var package = new Windows.ApplicationModel.DataTransfer.DataPackage();
            package.SetText(code);
            Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(package);
            result = "Copied";
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: copy code failed ({ex.GetType().Name})");
            result = "Couldn't copy";
        }
        ShowCopyResult(result);
    }

    private void ShowCopyResult(string result)
    {
        CopyCodeButton.Content = result;
        Announce(result == "Copied" ? "Code copied" : "Could not copy. Read the code from the screen.", "sign-in-copy");
        _copyReset ??= DispatcherQueue.CreateTimer();
        _copyReset.Stop();
        _copyReset.Interval = CopiedFor;
        _copyReset.IsRepeating = false;
        _copyReset.Tick += ResetCopy;
        _copyReset.Start();
    }

    private void ResetCopy(DispatcherQueueTimer sender, object args)
    {
        sender.Tick -= ResetCopy;
        CopyCodeButton.Content = "Copy code";
    }

    private void Announce(string text, string id)
    {
        try
        {
            FrameworkElementAutomationPeer.CreatePeerForElement(UserCodeText)?.RaiseNotificationEvent(
                AutomationNotificationKind.Other, AutomationNotificationProcessing.ImportantMostRecent, text, id);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: announcement failed ({ex.GetType().Name})");
        }
    }
}
