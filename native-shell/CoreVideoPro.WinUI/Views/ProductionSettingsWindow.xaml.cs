using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using WinRT.Interop;

namespace CoreVideoPro.WinUI.Views;

public sealed partial class ProductionSettingsWindow : Window, IAccountDialogs
{
    internal const int DefaultWidth = 1180;
    internal const int DefaultHeight = 780;
    private const int WindowWidth = DefaultWidth;
    private const int WindowHeight = DefaultHeight;

    /// <summary>The smallest size the window can be dragged to (<see cref="OverlappedPresenter.PreferredMinimumWidth"/>); every section
    /// button stays fully visible here and at the default size (SettingsNavLayoutProbe).</summary>
    internal const int MinimumWidth = 900;
    internal const int MinimumHeight = 640;

    public ProductionSettingsWindow(StudioViewModel viewModel)
    {
        ViewModel = viewModel ?? throw new ArgumentNullException(nameof(viewModel));
        Account = viewModel.Account;

        InitializeComponent();
        AboutVersionText.Text = AppAbout.VersionLabel;
        AboutNdiTrademarkText.Text = AppAbout.NdiTrademarkNotice;
        Closed += OnWindowClosed;
        ApplyChromeAndSize();
        ShowSection(ProductionSettingsSections.Default);
        AccountPanel.Attach(Account);
        Account.Dialogs = this;
    }

    public StudioViewModel ViewModel { get; }

    /// <summary>Settings → Account (platform phase 2), captured once: MainWindow sets it before any settings window opens.</summary>
    public AccountViewModel Account { get; }

    public event EventHandler? WindowClosed;

    /// <summary>Raised with the normalized key each time a section is shown, so the owner can
    /// remember the last-used section.</summary>
    public event EventHandler<string>? SectionShown;

    public void ShowSection(string? section)
    {
        var key = ProductionSettingsSections.Normalize(section);
        ShowPanel(key switch
        {
            "streaming" => StreamingPanel,
            "audio" => AudioPanel,
            "recording" => RecordingPanel,
            "multiviewer" => MultiviewerPanel,
            "ffmpeg" => FfmpegPanel,
            "tally" => TallyPanel,
            "remote" => RemotePanel,
            "account" => AccountPanel,
            "health" => HealthPanel,
            _ => OutputPanel
        });
        SectionShown?.Invoke(this, key);
    }

    private void OnWindowClosed(object sender, WindowEventArgs args)
    {
        Closed -= OnWindowClosed;
        if (ReferenceEquals(Account.Dialogs, this)) Account.Dialogs = null;
        _signInDialog?.Hide();
        WindowClosed?.Invoke(this, EventArgs.Empty);
    }

    private void OnNdiOutputSwitchToggled(object sender, RoutedEventArgs args) =>
        NdiOutputControls.ToggleFromSwitch(ViewModel, sender);

    private void OnNdiTextBoxKeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs args) =>
        NdiOutputControls.CommitTextOnEnter(ViewModel, sender, args);

    private void OnOutputClicked(object sender, RoutedEventArgs args) => ShowSection("output");

    private void OnStreamingClicked(object sender, RoutedEventArgs args) => ShowSection("streaming");

    private void OnAudioClicked(object sender, RoutedEventArgs args) => ShowSection("audio");

    private void OnRecordingClicked(object sender, RoutedEventArgs args) => ShowSection("recording");

    private void OnMultiviewerClicked(object sender, RoutedEventArgs args) => ShowSection("multiviewer");

    private void OnFfmpegClicked(object sender, RoutedEventArgs args) => ShowSection("ffmpeg");

    private void OnHealthClicked(object sender, RoutedEventArgs args) => ShowSection("health");

    private void OnTallyClicked(object sender, RoutedEventArgs args) => ShowSection("tally");

    private void OnRemoteClicked(object sender, RoutedEventArgs args) => ShowSection("remote");

    private void OnAccountClicked(object sender, RoutedEventArgs args) => ShowSection("account");

    public static Visibility VisibleWhenText(string? text) => string.IsNullOrEmpty(text) ? Visibility.Collapsed : Visibility.Visible;

    // Settings > Remote. The show secret is committed on focus loss or Enter (never per keystroke). The
    // box keeps the pasted text until the save succeeds, so a failed save never loses a secret the admin
    // page shows only once; on success it is cleared at once and never shown back.
    private void OnRemoteSecretLostFocus(object sender, RoutedEventArgs args) => CommitRemoteSecret();

    private void OnRemoteSecretKeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs args)
    {
        if (args.Key != Windows.System.VirtualKey.Enter) return;
        args.Handled = true;
        CommitRemoteSecret();
    }

    private bool _remoteSecretSaving;

    private async void CommitRemoteSecret()
    {
        var secret = RemoteSecretBox.Password;
        if (string.IsNullOrWhiteSpace(secret) || _remoteSecretSaving) return;
        var replacing = ViewModel.RemoteHasSecret;
        _remoteSecretSaving = true;
        try
        {
            if (!await ViewModel.SaveRemoteSecretAsync(secret)) return;  // kept in the box; the panel says why
            if (RemoteSecretBox.Password == secret) RemoteSecretBox.Password = "";
            // Replacing a saved secret: fold the box away again (with none saved, the binding hides it).
            if (replacing) RemoteSecretBox.Visibility = Visibility.Collapsed;
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("remote: save secret failed", ex);
        }
        finally
        {
            _remoteSecretSaving = false;
        }
    }

    /// <summary>Shows the paste box over a saved secret (the saved one is never displayed).</summary>
    private void OnRemoteReplaceSecretClicked(object sender, RoutedEventArgs args)
    {
        RemoteSecretBox.Visibility = Visibility.Visible;
        RemoteSecretBox.Focus(FocusState.Programmatic);
    }

    private void OnRemoteConnectClicked(object sender, RoutedEventArgs args) => ViewModel.ConnectRemote();

    private void OnRemoteDisconnectClicked(object sender, RoutedEventArgs args) => ViewModel.DisconnectRemote();

    private void OnRemoteOpenSiteClicked(object sender, RoutedEventArgs args) => OpenRemoteLink(ViewModel.RemoteSiteLink);

    private void OnRemoteOpenAdminClicked(object sender, RoutedEventArgs args) => OpenRemoteLink(ViewModel.RemoteAdminLink);

    private static void OpenRemoteLink(string link)
    {
        try
        {
            if (!Uri.TryCreate(link, UriKind.Absolute, out var uri) || (uri.Scheme != Uri.UriSchemeHttps && uri.Scheme != Uri.UriSchemeHttp)) return;
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo { FileName = uri.AbsoluteUri, UseShellExecute = true });
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("remote: open site failed", ex);
        }
    }

    public static Visibility CollapsedWhen(bool value) => value ? Visibility.Collapsed : Visibility.Visible;

    // #1426: the tally key is committed on focus loss or Enter, never per keystroke (each commit starts a new publish session),
    // and the box is cleared after saving so the key is never held in the visual tree.
    private void OnTallyKeyLostFocus(object sender, RoutedEventArgs args) => CommitTallyKey();

    private void OnTallyKeyKeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs args)
    {
        if (args.Key != Windows.System.VirtualKey.Enter) return;
        args.Handled = true;
        CommitTallyKey();
    }

    private void CommitTallyKey()
    {
        var key = TallyKeyBox.Password;
        if (string.IsNullOrWhiteSpace(key)) return;
        ViewModel.SetPanelistTallyKey(key);
        TallyKeyBox.Password = "";
    }

    private void OnCopyTallyLinkClicked(object sender, RoutedEventArgs args)
    {
        var link = ViewModel.PanelistTallyLink;
        if (string.IsNullOrEmpty(link)) return;
        try
        {
            var package = new Windows.ApplicationModel.DataTransfer.DataPackage();
            package.SetText(link);
            Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(package);
        }
        catch (Exception ex)
        {
            LaunchLog.WriteException("tally: copy link failed", ex);
        }
    }

    /// <summary>x:Bind function binding for the section's two conditional lines. A pure static, not
    /// an IValueConverter: a converter is an untestable instance in a resource dictionary, this is
    /// an ordinary method.</summary>
    public static Visibility VisibleWhen(bool value) => value ? Visibility.Visible : Visibility.Collapsed;

    // Pick the folder where recordings are written. The whole path plumbing already
    // exists (RecordingTargetFolder -> targetFolder wire -> core resolveTargetDir); this
    // just gives the operator a real folder picker instead of hand-typing a path.
    private async void OnBrowseRecordingFolderClicked(object sender, RoutedEventArgs args)
    {
        try
        {
            var picker = new Windows.Storage.Pickers.FolderPicker
            {
                SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.VideosLibrary,
            };
            picker.FileTypeFilter.Add("*"); // required or PickSingleFolderAsync throws
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(this));
            var folder = await picker.PickSingleFolderAsync();
            if (folder is not null && !string.IsNullOrWhiteSpace(folder.Path))
            {
                ViewModel.RecordingTargetFolder = folder.Path;
            }
        }
        catch
        {
            // Picker can throw if the shell COM apartment is busy; leave the field as-is.
        }
    }

    // Reveal the current recording folder in Explorer so the operator can confirm where
    // files land (creates it if it does not exist yet).
    private void OnOpenRecordingFolderClicked(object sender, RoutedEventArgs args)
    {
        var path = ViewModel.RecordingTargetFolder;
        if (string.IsNullOrWhiteSpace(path))
        {
            return;
        }

        try
        {
            System.IO.Directory.CreateDirectory(path);
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
            {
                FileName = path,
                UseShellExecute = true,
            });
        }
        catch
        {
            // Non-fatal: an invalid/inaccessible path just doesn't open.
        }
    }

    private void ShowPanel(FrameworkElement activePanel)
    {
        OutputPanel.Visibility = activePanel == OutputPanel ? Visibility.Visible : Visibility.Collapsed;
        StreamingPanel.Visibility = activePanel == StreamingPanel ? Visibility.Visible : Visibility.Collapsed;
        AudioPanel.Visibility = activePanel == AudioPanel ? Visibility.Visible : Visibility.Collapsed;
        RecordingPanel.Visibility = activePanel == RecordingPanel ? Visibility.Visible : Visibility.Collapsed;
        MultiviewerPanel.Visibility = activePanel == MultiviewerPanel ? Visibility.Visible : Visibility.Collapsed;
        FfmpegPanel.Visibility = activePanel == FfmpegPanel ? Visibility.Visible : Visibility.Collapsed;
        TallyPanel.Visibility = activePanel == TallyPanel ? Visibility.Visible : Visibility.Collapsed;
        RemotePanel.Visibility = activePanel == RemotePanel ? Visibility.Visible : Visibility.Collapsed;
        AccountPanel.Visibility = activePanel == AccountPanel ? Visibility.Visible : Visibility.Collapsed;
        HealthPanel.Visibility = activePanel == HealthPanel ? Visibility.Visible : Visibility.Collapsed;
    }

    private void ApplyChromeAndSize()
    {
        var hwnd = WindowNative.GetWindowHandle(this);
        var windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
        var appWindow = AppWindow.GetFromWindowId(windowId);
        if (appWindow is null)
        {
            return;
        }

        appWindow.Resize(new Windows.Graphics.SizeInt32(WindowWidth, WindowHeight));
        WindowChromeService.Apply(this, appWindow);

        if (appWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.IsMaximizable = true;
            presenter.IsMinimizable = true;
            presenter.IsResizable = true;
            presenter.PreferredMinimumWidth = MinimumWidth;
            presenter.PreferredMinimumHeight = MinimumHeight;
        }
    }
}
