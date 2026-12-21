using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>
/// The device sign-in panel: the user code large, selectable and copyable, <c>Open manage.corevideo.io/activate</c> (opens
/// <c>verification_uri_complete</c>), the "on any device" line, the status, and <c>Get a new code</c> after an expired, denied or
/// network end. All state is <see cref="DeviceSignInFlow"/>'s. Hosted by Settings → Account in a ContentDialog; Task 10's launch
/// sign-in window reuses it.
/// </summary>
public sealed partial class DeviceSignInPanel : UserControl
{
    public DeviceSignInPanel(DeviceSignInFlow flow)
    {
        Flow = flow ?? throw new ArgumentNullException(nameof(flow));
        InitializeComponent();
    }

    public DeviceSignInFlow Flow { get; }

    public static Visibility VisibleWhen(bool value) => value ? Visibility.Visible : Visibility.Collapsed;

    private void OnCopyCodeClicked(object sender, RoutedEventArgs args)
    {
        var code = Flow.UserCode;
        if (string.IsNullOrEmpty(code)) return;
        try
        {
            var package = new Windows.ApplicationModel.DataTransfer.DataPackage();
            package.SetText(code);
            Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(package);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: copy code failed ({ex.GetType().Name})");
        }
    }
}
