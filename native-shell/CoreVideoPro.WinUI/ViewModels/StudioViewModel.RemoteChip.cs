using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// The Studio top bar's REMOTE chip and its flyout (owner-approved mockup 2026-12-24; docs/reference/studio-status-strip.md).
/// Strangler partial; the projection lives in <see cref="RemoteChipPresenter"/>. Inputs: the gateway link and its presence
/// frame (<see cref="RemoteGatewayController"/>), the control session's switcher lease (attached by MainWindow) and the ring of
/// the last remote actions (<see cref="RemoteActions"/>, recorded by <see cref="StudioControlSurface"/>). Every input change is
/// coalesced onto the same low-priority UI turn as Settings > Remote. UI thread only; bound properties change only when their
/// value does.
/// </summary>
public sealed partial class StudioViewModel
{
    private ControlLease? _controlLease;
    private RemoteChipPresenter? _remoteChip;
    private DispatcherQueueTimer? _remoteRevokeTimer;
    private string _remoteFlyoutStatus = "";

    /// <summary>The last control actions remote clients ran (LAST REMOTE ACTIONS). Recorded on the UI thread by the control surface.</summary>
    internal ControlRemoteActionLog RemoteActions { get; } = new();

    private RemoteChipPresenter RemoteChip => _remoteChip ??= new RemoteChipPresenter(
        new RelayCommand<string>(ReleaseRemotePerson), new RelayCommand<string>(RevokeRemotePerson));

    /// <summary>MainWindow, once the control surface exists: the lease every transport shares (<see cref="ControlSession.For"/>).</summary>
    internal void AttachControlLease(ControlLease lease)
    {
        if (ReferenceEquals(_controlLease, lease)) return;
        if (_controlLease is not null) _controlLease.Changed -= OnRemoteChipInputChanged;
        _controlLease = lease;
        lease.Changed += OnRemoteChipInputChanged;
        RemoteActions.Changed -= OnRemoteChipInputChanged;
        RemoteActions.Changed += OnRemoteChipInputChanged;
        QueueRemoteGatewayView();
    }

    /// <summary>MainWindow, while the control surface is torn down.</summary>
    internal void DetachControlLease()
    {
        if (_controlLease is not null) _controlLease.Changed -= OnRemoteChipInputChanged;
        _controlLease = null;
        RemoteActions.Changed -= OnRemoteChipInputChanged;
        _remoteRevokeTimer?.Stop();
    }

    // Any thread (the lease raises outside its lock on the caller's thread).
    private void OnRemoteChipInputChanged(object? sender, EventArgs e) => QueueRemoteGatewayView();

    public bool RemoteChipVisible => RemoteChip.ChipVisible;
    public string RemoteChipText => RemoteChip.ChipText;
    public string RemoteChipAccessibleName => RemoteChip.ChipAccessibleName;
    public Brush RemoteChipBackground => ThemeBrush(RemoteChip.ChipSwitching ? "StudioRemoteBrush" : "StudioRemoteTintBrush");
    public Brush RemoteChipBorder => ThemeBrush(RemoteChip.ChipSwitching ? "StudioRemoteBrush" : "StudioRemoteLineBrush");
    public Brush RemoteChipForeground => ThemeBrush(RemoteChip.ChipSwitching ? "StudioBackgroundBrush" : "StudioRemoteTextBrush");
    public Brush RemoteChipIcon => ThemeBrush(RemoteChip.ChipSwitching ? "StudioBackgroundBrush" : "StudioRemoteBrush");
    public string RemoteFlyoutHeader => RemoteChip.Header;
    public string RemoteConnectedText => RemoteChip.ConnectedText;
    public IReadOnlyList<RemotePersonRow> RemotePeople => RemoteChip.People;
    public IReadOnlyList<RemoteActionRow> RemoteActionRows => RemoteChip.Actions;
    public bool RemoteHasActions => RemoteChip.HasActions;
    public string RemoteTakeBackLabel => RemoteChip.TakeBackLabel;
    /// <summary>The last flyout action's outcome ("Revoked Sam", "Revoke failed"); empty otherwise.</summary>
    public string RemoteFlyoutStatus => _remoteFlyoutStatus;
    public bool RemoteHasFlyoutStatus => _remoteFlyoutStatus.Length > 0;

    /// <summary>Take back control: the local operator takes the switcher lease (it always wins). Once it holds it, the same
    /// button releases it so remote switchers can work again.</summary>
    [RelayCommand]
    private void TakeBackRemoteControl()
    {
        var lease = _controlLease;
        if (lease is null) return;
        var localHolds = lease.Current is { Local: true };
        _ = localHolds ? lease.Release(null) : lease.Takeover(null);
        LaunchLog.Write(localHolds ? "control: lease released by the CVP operator (Studio Remote)" : "control: lease taken by the CVP operator (Studio Remote)");
    }

    private void ReleaseRemotePerson(string? id)
    {
        if (string.IsNullOrEmpty(id) || _controlLease is null) return;
        if (_controlLease.ReleaseHolder(id)) LaunchLog.Write($"control: lease of {id} released by the CVP operator (Studio Remote)");
    }

    private async void RevokeRemotePerson(string? id)
    {
        if (string.IsNullOrEmpty(id)) return;
        var now = DateTimeOffset.UtcNow;
        if (!RemoteChip.PressRevoke(id, now))
        {
            ArmRemoteRevokeTimer();
            RefreshRemoteChip();
            return;
        }

        var name = RemoteChip.People.FirstOrDefault(p => p.Id == id)?.Name ?? id;
        GatewayRevokeOutcome outcome;
        try
        {
            outcome = await RemoteGateway.RevokeInviteAsync(id).ConfigureAwait(true);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"control: gateway: revoke {id} failed ({ex.GetType().Name}: {ex.Message})");
            outcome = GatewayRevokeOutcome.Failed;
        }

        // Revoked: their pages are closed, so their switcher lease (no expiry) goes too.
        if (outcome == GatewayRevokeOutcome.Revoked) _controlLease?.ReleaseHolder(id);
        SetRemoteFlyoutStatus(outcome switch
        {
            GatewayRevokeOutcome.Revoked => $"Revoked {name}",
            GatewayRevokeOutcome.NotFound => "Invite not found",
            GatewayRevokeOutcome.Unauthorized => "Show secret refused",
            GatewayRevokeOutcome.NotConfigured => "Remote is off",
            _ => "Revoke failed"
        });
        RefreshRemoteChip();
    }

    private void ArmRemoteRevokeTimer()
    {
        if (_dispatcher is null) return;
        if (_remoteRevokeTimer is null)
        {
            _remoteRevokeTimer = _dispatcher.CreateTimer();
            _remoteRevokeTimer.IsRepeating = false;
            _remoteRevokeTimer.Tick += (_, _) => RefreshRemoteChip();
        }
        _remoteRevokeTimer.Interval = RemoteChipPresenter.RevokeConfirmWindow + TimeSpan.FromMilliseconds(100);
        _remoteRevokeTimer.Stop();
        _remoteRevokeTimer.Start();
    }

    private void SetRemoteFlyoutStatus(string text)
    {
        if (_remoteFlyoutStatus == text) return;
        _remoteFlyoutStatus = text;
        OnPropertyChanged(nameof(RemoteFlyoutStatus));
        OnPropertyChanged(nameof(RemoteHasFlyoutStatus));
    }

    /// <summary>UI thread: re-projects the chip from the controller, the lease and the action ring.</summary>
    private void RefreshRemoteChip()
    {
        var controller = RemoteGateway;
        var connected = controller.Status?.State == GatewayLinkState.Connected;
        var showId = controller.Resolution.Options?.ShowId ?? controller.Settings.ShowId;
        if (!RemoteChip.Apply(connected, showId, controller.Presence, _controlLease?.Current, RemoteActions.Recent(), DateTimeOffset.UtcNow))
            return;
        OnPropertyChanged(nameof(RemoteChipVisible));
        OnPropertyChanged(nameof(RemoteChipText));
        OnPropertyChanged(nameof(RemoteChipAccessibleName));
        OnPropertyChanged(nameof(RemoteChipBackground));
        OnPropertyChanged(nameof(RemoteChipBorder));
        OnPropertyChanged(nameof(RemoteChipForeground));
        OnPropertyChanged(nameof(RemoteChipIcon));
        OnPropertyChanged(nameof(RemoteFlyoutHeader));
        OnPropertyChanged(nameof(RemoteConnectedText));
        OnPropertyChanged(nameof(RemotePeople));
        OnPropertyChanged(nameof(RemoteActionRows));
        OnPropertyChanged(nameof(RemoteHasActions));
        OnPropertyChanged(nameof(RemoteTakeBackLabel));
        if (!RemoteChip.ChipVisible) SetRemoteFlyoutStatus("");
    }

    // StudioTheme tokens; read on the UI thread by x:Bind.
    private static Brush ThemeBrush(string key) =>
        Application.Current?.Resources.TryGetValue(key, out var value) == true && value is Brush brush
            ? brush
            : new SolidColorBrush(Microsoft.UI.Colors.Transparent);
}
