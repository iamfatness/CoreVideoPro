using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml.Media;
using Windows.UI;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// The Zoom feed row on the Output page (#1538 phase 2, docs/reference/zoom-feed.md): CVP joins a second meeting (B)
/// itself and sends Program and a return bus as its camera and mic. The operator types the link and the display name,
/// picks the return and the account (Guest, or a second Zoom account for a meeting that requires sign-in), and joins.
/// Status, the sent resolution and the audio back are the core's <c>zoomFeed</c> node, never the shell's intent.
/// </summary>
public sealed partial class ZoomFeedViewModel : ObservableObject
{
    public const string DefaultDisplayName = "CoreVideo Pro";
    public const string DefaultReturnBusId = "ret-1";
    public static readonly IReadOnlyList<string> ReturnBusIds = ["ret-1", "ret-2", "ret-3", "ret-4"];

    private Func<Task>? _join;
    private Func<Task>? _leave;
    private Func<Task>? _signIn;
    private Func<Task>? _signOut;
    private bool _busy;

    /// <summary>The picker's labels, in <see cref="ReturnBusIds"/> order.</summary>
    public IReadOnlyList<string> ReturnBusLabels { get; } = ["RET 1", "RET 2", "RET 3", "RET 4"];

    /// <summary>A link or a bare meeting id (with its passcode in the link). Never saved.</summary>
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(CanJoin))]
    [NotifyCanExecuteChangedFor(nameof(JoinCommand))]
    private string _meetingLink = string.Empty;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(CanJoin))]
    [NotifyCanExecuteChangedFor(nameof(JoinCommand))]
    private string _displayName = DefaultDisplayName;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(ReturnBusIndex))]
    private string _returnBusId = DefaultReturnBusId;

    /// <summary>False = Guest (display name only); true = the feed's own Zoom account (Sign in below).</summary>
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(CanJoin), nameof(AccountActionLabel), nameof(ShowAccountAction))]
    [NotifyCanExecuteChangedFor(nameof(JoinCommand))]
    private bool _useFeedAccount;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(CanJoin), nameof(AccountActionLabel))]
    [NotifyCanExecuteChangedFor(nameof(JoinCommand))]
    private bool _feedAccountSignedIn;

    /// <summary>The core's <c>zoomFeed</c> node; null = a core without the feed (shown as Off).</summary>
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(Status), nameof(StatusText), nameof(IsError), nameof(StatusBrush), nameof(SendingResolution),
        nameof(AudioBack), nameof(CanJoin), nameof(CanLeave), nameof(CanEdit), nameof(IsActive), nameof(ActiveReturnBusId))]
    [NotifyCanExecuteChangedFor(nameof(JoinCommand), nameof(LeaveCommand))]
    private MediaCoreZoomFeedState? _state;

    /// <summary>The core's refusal of the last Join or Leave (or the shell's own, e.g. no sign-in), shown as the status
    /// until the next attempt or until the core reports the feed active.</summary>
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(StatusText), nameof(IsError), nameof(StatusBrush))]
    private string? _commandError;

    public int ReturnBusIndex
    {
        get => Math.Max(0, IndexOfBus(ReturnBusId));
        set
        {
            if (value < 0 || value >= ReturnBusIds.Count) return;
            ReturnBusId = ReturnBusIds[value];
        }
    }

    /// <summary>off | joining | waiting_room | live | error (absent = off).</summary>
    public string Status => string.IsNullOrWhiteSpace(State?.Status) ? MediaCoreZoomFeedState.StatusOff : State!.Status;

    public bool IsActive => Status is not (MediaCoreZoomFeedState.StatusOff);

    /// <summary>The return the running feed sends to B (the core keeps the Zoom feed strip out of it); null while off.</summary>
    public string? ActiveReturnBusId => IsActive && Status != MediaCoreZoomFeedState.StatusError
        ? (string.IsNullOrWhiteSpace(State?.ReturnBusId) ? null : State!.ReturnBusId)
        : null;

    public bool IsError => Status == MediaCoreZoomFeedState.StatusError ||
        (!string.IsNullOrWhiteSpace(CommandError) && Status == MediaCoreZoomFeedState.StatusOff);

    public string StatusText => FormatStatus(State, CommandError);

    /// <summary>Red on error, green while live, muted otherwise. One brush per colour (the state changes at snapshot rate
    /// while live; created on first read, on the UI thread).</summary>
    public Brush StatusBrush => IsError
        ? _errorBrush ??= new SolidColorBrush(Color.FromArgb(255, 229, 67, 63))
        : Status == MediaCoreZoomFeedState.StatusLive
            ? _liveBrush ??= new SolidColorBrush(Color.FromArgb(255, 34, 200, 110))
            : _idleBrush ??= new SolidColorBrush(Color.FromArgb(255, 140, 154, 148));

    private Brush? _errorBrush, _liveBrush, _idleBrush;

    public string SendingResolution => FormatSendingResolution(State);

    public string AudioBack => FormatAudioBack(State);

    public bool CanJoin => !_busy &&
        !string.IsNullOrWhiteSpace(MeetingLink) && !string.IsNullOrWhiteSpace(DisplayName) &&
        Status is MediaCoreZoomFeedState.StatusOff or MediaCoreZoomFeedState.StatusError &&
        (!UseFeedAccount || FeedAccountSignedIn);

    public bool CanLeave => !_busy && Status != MediaCoreZoomFeedState.StatusOff;

    /// <summary>The link, name, return and account apply at Join: locked while the feed holds a place in meeting B.</summary>
    public bool CanEdit => Status is MediaCoreZoomFeedState.StatusOff or MediaCoreZoomFeedState.StatusError;

    public bool ShowAccountAction => UseFeedAccount;

    public string AccountActionLabel => FeedAccountSignedIn ? "Sign out" : "Sign in";

    /// <summary>Wires the actions (the studio view model owns the core, the credentials and the second account).</summary>
    public void Attach(Func<Task> join, Func<Task> leave, Func<Task> signIn, Func<Task> signOut)
    {
        _join = join;
        _leave = leave;
        _signIn = signIn;
        _signOut = signOut;
    }

    [RelayCommand(CanExecute = nameof(CanJoin))]
    private async Task JoinAsync()
    {
        if (_join is null) return;
        await RunBusyAsync(_join);
    }

    [RelayCommand(CanExecute = nameof(CanLeave))]
    private async Task LeaveAsync()
    {
        if (_leave is null) return;
        await RunBusyAsync(_leave);
    }

    [RelayCommand]
    private async Task AccountActionAsync()
    {
        var action = FeedAccountSignedIn ? _signOut : _signIn;
        if (action is not null) await action();
    }

    /// <summary>The core's latest state. A feed the core reports active clears a stale refusal.</summary>
    public void ApplyCoreState(MediaCoreZoomFeedState? state)
    {
        if (Equals(state, State)) return;
        State = state;
        if (state?.IsActive == true && state.Status != MediaCoreZoomFeedState.StatusError) CommandError = null;
    }

    /// <summary>The saved settings (the meeting link is never saved).</summary>
    public void Restore(string? displayName, string? returnBusId, bool useFeedAccount)
    {
        DisplayName = string.IsNullOrWhiteSpace(displayName) ? DefaultDisplayName : displayName.Trim();
        ReturnBusId = IndexOfBus(returnBusId) >= 0 ? returnBusId! : DefaultReturnBusId;
        UseFeedAccount = useFeedAccount;
    }

    /// <summary><c>state.zoomFeed</c> for the control API (read-only remotely).</summary>
    public ControlZoomFeedState ToControlState()
    {
        var state = State;
        if (state is null) return ControlZoomFeedState.Off;
        return new ControlZoomFeedState(
            Status,
            string.IsNullOrWhiteSpace(state.Error) ? null : state.Error,
            string.IsNullOrWhiteSpace(state.ReturnBusId) ? null : state.ReturnBusId,
            state.SendWidth, state.SendHeight, state.SendFps,
            string.IsNullOrWhiteSpace(state.AudioBack) ? "off" : state.AudioBack!,
            state.Audio?.Underruns ?? 0,
            state.VideoFrames?.Sent ?? 0);
    }

    public static string FormatStatus(MediaCoreZoomFeedState? state, string? commandError = null)
    {
        var status = string.IsNullOrWhiteSpace(state?.Status) ? MediaCoreZoomFeedState.StatusOff : state!.Status;
        if (status == MediaCoreZoomFeedState.StatusOff && !string.IsNullOrWhiteSpace(commandError))
            return $"Error · {commandError}";
        return status switch
        {
            MediaCoreZoomFeedState.StatusJoining => "Joining",
            MediaCoreZoomFeedState.StatusWaitingRoom => "Waiting room",
            MediaCoreZoomFeedState.StatusLive => "Live",
            MediaCoreZoomFeedState.StatusError => !string.IsNullOrWhiteSpace(state?.Error)
                ? $"Error · {state!.Error}"
                : !string.IsNullOrWhiteSpace(commandError) ? $"Error · {commandError}" : "Error",
            _ => "Off"
        };
    }

    /// <summary>"1920×1080 · 30" while the picture is being sent, else "—".</summary>
    public static string FormatSendingResolution(MediaCoreZoomFeedState? state)
    {
        if (state is null || state.Status != MediaCoreZoomFeedState.StatusLive || state.Video != "sending" ||
            state.SendWidth <= 0 || state.SendHeight <= 0)
            return "—";
        var fps = state.SendFps > 0 ? " · " + state.SendFps.ToString("0.##", CultureInfo.InvariantCulture) : string.Empty;
        return $"{state.SendWidth}×{state.SendHeight}{fps}";
    }

    public static string FormatAudioBack(MediaCoreZoomFeedState? state) =>
        state is null || state.Status != MediaCoreZoomFeedState.StatusLive
            ? "—"
            : state.AudioBack switch
            {
                "waiting" => "Waiting for recording permission",
                "receiving" => "Receiving",
                _ => "—"
            };

    private async Task RunBusyAsync(Func<Task> action)
    {
        SetBusy(true);
        try { await action(); }
        finally { SetBusy(false); }
    }

    private void SetBusy(bool busy)
    {
        _busy = busy;
        OnPropertyChanged(nameof(CanJoin));
        OnPropertyChanged(nameof(CanLeave));
        JoinCommand.NotifyCanExecuteChanged();
        LeaveCommand.NotifyCanExecuteChanged();
    }

    private static int IndexOfBus(string? busId)
    {
        for (var i = 0; i < ReturnBusIds.Count; i++)
            if (string.Equals(ReturnBusIds[i], busId, StringComparison.Ordinal)) return i;
        return -1;
    }
}

/// <summary>
/// The <c>zoom-feed-join</c> payload (#1538 phase 2). The feed must never carry the operator's own Zoom account: that
/// account is already in meeting A, and Zoom refuses the same account twice (<c>account-busy-elsewhere</c>). As a guest
/// the feed takes only the operator's SDK JWT (it authorises the app, not a user) and no ZAK; with the feed account it
/// takes that account's SDK JWT and ZAK. The synthetic QA join (<see cref="SyntheticZoomJoin"/>) sends
/// <c>sdkJwt: "synthetic"</c> and no ZAK.
/// </summary>
public static class ZoomFeedJoinPayload
{
    public static Dictionary<string, object?> Build(
        string meetingLink,
        string displayName,
        string returnBusId,
        bool useFeedAccount,
        ZoomJoinCredentials? operatorCredentials,
        ZoomJoinCredentials? feedAccountCredentials,
        bool synthetic)
    {
        var link = (meetingLink ?? string.Empty).Trim();
        var payload = new Dictionary<string, object?>
        {
            ["meetingUrl"] = link,
            ["displayName"] = (displayName ?? string.Empty).Trim(),
            ["returnBusId"] = returnBusId
        };
        var details = ZoomMeetingUrlParser.Parse(link);
        if (!string.IsNullOrWhiteSpace(details.Passcode)) payload["passcode"] = details.Passcode;

        if (synthetic)
        {
            payload["sdkJwt"] = SyntheticZoomJoin.SyntheticSdkJwt;
            return payload;
        }

        if (useFeedAccount)
        {
            if (!string.IsNullOrWhiteSpace(feedAccountCredentials?.SdkJwt)) payload["sdkJwt"] = feedAccountCredentials!.SdkJwt;
            if (!string.IsNullOrWhiteSpace(feedAccountCredentials?.UserZak)) payload["userZak"] = feedAccountCredentials!.UserZak;
            return payload;
        }

        // Guest: the app's SDK JWT only. Never the operator's ZAK.
        if (!string.IsNullOrWhiteSpace(operatorCredentials?.SdkJwt)) payload["sdkJwt"] = operatorCredentials!.SdkJwt;
        return payload;
    }
}
