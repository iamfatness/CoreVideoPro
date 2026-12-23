using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public enum SignInWindowStage
{
    /// <summary><c>Checking your licence…</c>: the launch decision is renewing, or a sign-in is being decided.</summary>
    Checking,

    /// <summary>The reason line and the device sign-in panel.</summary>
    SignIn,

    /// <summary>Signed in, but the organisation has no free seat: start a watermarked trial, manage seats, or quit.</summary>
    Trial,

    /// <summary>An error and Quit.</summary>
    Error,
}

/// <summary>
/// The sign-in window's copy (owner ruling 2026-12-21: labels, values, actions and status only). Each reason line is the status
/// sentence alone (landing L3 design review: the window's title and its code already say what to do); nothing explains how
/// licensing works.
/// </summary>
public static class SignInText
{
    /// <summary>The fact only (landing L3 design review Must 2): the window's one action is Quit.</summary>
    public static string NonProductionError => $"{LicenceComposition.PlatformUrlVariable} is set.";

    /// <summary>The line above the sign-in panel for a launch reason code (P4): its status sentence, or empty (no line) for a first
    /// sign-in or a code with no sentence.</summary>
    public static string ReasonLine(string reason, LicenceSnapshot? stored, Uri origin, TimeZoneInfo zone, CultureInfo culture)
    {
        ArgumentNullException.ThrowIfNull(origin);
        var host = AccountText.Host(origin);
        var status = reason switch
        {
            "no-account" or "" => null,
            "lease-expired" => stored?.LeaseEnded is { } ended
                ? $"Your licence ended on {TimeZoneInfo.ConvertTime(ended, zone).ToString("d MMMM yyyy", culture)}."
                : "Your licence ended.",
            "lease-wrong-machine" => "Your licence is for another PC.",
            "lease-unknown-key" or "lease-invalid" or "wrong-product" => "Your licence couldn't be verified.",
            "signed-out" => "This PC was signed out.",
            "revoked" => $"This PC was signed out at {host}.",
            "org-suspended" => "Your organisation is suspended.",
            "account-unreadable" => "Saved sign-in can't be read.",
            "key-missing" => "Sign-in key missing.",
            "origin-changed" => "Saved sign-in is for another platform address.",
            "enrolment-failed" => "Enrolment didn't finish.",
            "enrolment-unreachable" => $"Couldn't reach {host} to enrol.",
            _ => null,
        };
        return status ?? "";
    }
}

/// <summary>
/// The model behind <c>SignInWindow</c> (platform phase 2, Task 10): one window through <see cref="SignInWindowStage.Checking"/>,
/// <see cref="SignInWindowStage.SignIn"/> (with <see cref="DeviceSignInFlow"/>), <see cref="SignInWindowStage.Trial"/> and
/// <see cref="SignInWindowStage.Error"/>. After the device flow signs in, <c>decideAgain</c> (the service's
/// <see cref="LicenceService.DecideAfterSignInAsync"/>) runs off the UI thread while the window shows <c>Checking your licence…</c>:
/// licensed completes <see cref="Result"/> at once; a trial waits for <c>Start trial</c>; another sign-in reason goes back to the
/// panel with its line. Quit, or closing the window, completes <see cref="Result"/> with null. Every property is written through
/// <c>post</c> (the UI dispatcher in the app), never from a worker thread (0xc000027b).
/// </summary>
public sealed partial class SignInViewModel : ObservableObject
{
    public const string Title = "Sign in to CoreVideo";
    public const string CheckingText = "Checking your licence…";
    public const string TrialConsequence = "Outputs will be watermarked.";

    private readonly IAccountLicence _account;
    private readonly Uri _origin;
    private readonly Func<CancellationToken, Task<LaunchDecision>> _decideAgain;
    private readonly Action<Action> _post;
    private readonly Func<string, Task> _open;
    private readonly TimeZoneInfo _zone;
    private readonly CultureInfo _culture;
    private readonly TaskCompletionSource<LaunchLicence?> _result = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private readonly CancellationTokenSource _closing = new();
    private LaunchLicence? _trial;

    public SignInViewModel(IAccountLicence account, Uri origin, Func<CancellationToken, Task<LaunchDecision>> decideAgain, Action<Action> post,
        Func<string, Task>? open = null, TimeZoneInfo? zone = null, CultureInfo? culture = null)
    {
        _account = account ?? throw new ArgumentNullException(nameof(account));
        _origin = origin ?? throw new ArgumentNullException(nameof(origin));
        _decideAgain = decideAgain ?? throw new ArgumentNullException(nameof(decideAgain));
        _post = post ?? throw new ArgumentNullException(nameof(post));
        _open = open ?? ExternalUriLauncher.OpenAsync;
        _zone = zone ?? TimeZoneInfo.Local;
        _culture = culture ?? CultureInfo.CurrentCulture;
        Flow = new DeviceSignInFlow(account, origin, post, _open, _zone, _culture);
        Flow.SignedIn += OnSignedIn;
        ManageSeatsLabel = "Manage seats";
    }

    public DeviceSignInFlow Flow { get; }

    /// <summary>Raised once, on the UI thread, when the person quits (Quit, or the title bar's close): the window hides at once.</summary>
    public event Action? Quitting;

    /// <summary>The licence to start the Studio with, or null to quit. Completes once.</summary>
    public Task<LaunchLicence?> Result => _result.Task;

    public string ManageSeatsLabel { get; }

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(IsChecking), nameof(IsSigningIn), nameof(IsTrial), nameof(IsError), nameof(ShowQuit), nameof(QuitInStatusRow))]
    private SignInWindowStage stage = SignInWindowStage.Checking;

    [ObservableProperty] private string reasonLine = "";
    [ObservableProperty] private string trialStatus = "";
    [ObservableProperty] private string errorLine = "";

    public bool IsChecking => Stage == SignInWindowStage.Checking;
    public bool IsSigningIn => Stage == SignInWindowStage.SignIn;
    public bool IsTrial => Stage == SignInWindowStage.Trial;
    public bool IsError => Stage == SignInWindowStage.Error;

    /// <summary>
    /// The footer's Quit: the trial result and an error. While signing in, Quit ends the panel's status row instead
    /// (<see cref="QuitInStatusRow"/>, landing L3 design review Nice 9), so no row is left holding only Quit; never while checking.
    /// </summary>
    public bool ShowQuit => Stage is SignInWindowStage.Trial or SignInWindowStage.Error;

    /// <summary>Quit at the right end of the sign-in panel's status row (<c>Waiting for approval…</c>).</summary>
    public bool QuitInStatusRow => Stage == SignInWindowStage.SignIn;

    /// <summary><c>Checking your licence…</c>. Call on the UI thread.</summary>
    public void ShowChecking() => Stage = SignInWindowStage.Checking;

    /// <summary>The panel, with the line for <paramref name="reason"/>, and a new code. Call on the UI thread.</summary>
    public void BeginSignIn(string reason)
    {
        ReasonLine = SignInText.ReasonLine(reason, _account.Current, _origin, _zone, _culture);
        Stage = SignInWindowStage.SignIn;
        Flow.Start();
    }

    /// <summary>The error and Quit. Call on the UI thread.</summary>
    public void ShowError(string message)
    {
        Flow.Cancel();
        ErrorLine = message;
        Stage = SignInWindowStage.Error;
    }

    /// <summary>The window closed: the same as Quit.</summary>
    public void WindowClosed() => Finish(null);

    private void OnSignedIn()
    {
        Stage = SignInWindowStage.Checking;
        _ = DecideAsync();
    }

    private async Task DecideAsync()
    {
        LaunchDecision decision;
        try
        {
            decision = await _decideAgain(_closing.Token).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: decision after sign-in failed ({ex.GetType().Name})");
            decision = new LaunchDecision.SignIn("account-unreadable");
        }
        var current = _account.Current;
        _post(() => Apply(decision, current.Org?.Name, current.TrialReason));
    }

    /// <summary>The trial result's status line: the lease's trial reason, in the organisation's name.</summary>
    public static string TrialLine(string? org, string? trialReason)
    {
        var where = string.IsNullOrEmpty(org) ? "" : $" in {org}";
        return trialReason == "seats-over-limit" ? $"Seats over limit{where}." : $"No free Pro seats{where}.";
    }

    private void Apply(LaunchDecision decision, string? org, string? trialReason)
    {
        if (_result.Task.IsCompleted) return;
        switch (decision)
        {
            case LaunchDecision.Start { Licence.Tier: LaunchTier.Trial } trial:
                _trial = trial.Licence;
                TrialStatus = TrialLine(org, trialReason);
                Stage = SignInWindowStage.Trial;
                break;
            case LaunchDecision.Start start:
                Finish(start.Licence);
                break;
            case LaunchDecision.SignIn s:
                BeginSignIn(s.Reason);
                break;
            case LaunchDecision.RenewThenDecide r:
                BeginSignIn(r.Reason);
                break;
        }
    }

    [RelayCommand]
    private void StartTrial()
    {
        if (_trial is { } trial) Finish(trial);
    }

    /// <summary>Opens <c>/org</c> on the platform, where seats are managed.</summary>
    [RelayCommand]
    private async Task ManageSeatsAsync()
    {
        try
        {
            await _open(new Uri(_origin, "/org").AbsoluteUri);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: opening the organisation page failed ({ex.GetType().Name})");
        }
    }

    [RelayCommand]
    private void Quit() => Finish(null);

    private void Finish(LaunchLicence? licence)
    {
        if (!_result.TrySetResult(licence)) return;
        if (licence is null)
        {
            try
            {
                Quitting?.Invoke();
            }
            catch (Exception ex)
            {
                LaunchLog.Write($"licence: hiding the sign-in window failed ({ex.GetType().Name})");
            }
        }
        Flow.Cancel();
        try
        {
            _closing.Cancel();
        }
        catch (ObjectDisposedException)
        {
        }
    }

    public override string ToString() => $"SignInViewModel {{ Stage = {Stage} }}";
}
