using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Control;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>What the person chose after a sign-out the platform did not confirm.</summary>
public enum SignOutRetryChoice
{
    Cancel,
    TryAgain,
    SignOutAnyway,
}

/// <summary>The dialogs Settings → Account needs; the settings window implements it over its XamlRoot, tests fake it.</summary>
public interface IAccountDialogs
{
    /// <summary>Shows <c>DeviceSignInPanel</c> for <paramref name="flow"/> in a dialog until it signs in or the person closes it.</summary>
    Task ShowSignInAsync(DeviceSignInFlow flow);

    /// <summary>The sign-out confirmation (<see cref="AccountText.SignOutConfirmText"/>), Cancel focused. True to sign out.</summary>
    Task<bool> ConfirmSignOutAsync(string title, string message);

    /// <summary>After an unconfirmed sign-out: Try again, Sign out anyway, or Cancel.</summary>
    Task<SignOutRetryChoice> AskAfterFailedSignOutAsync(string message);
}

/// <summary>
/// Settings → Account (platform phase 2, Task 5). Owns the <see cref="IAccountLicence.Changed"/> subscription and marshals every
/// update through the injected <c>post</c> (<see cref="UiDispatch"/> in the app); the lines are one <see cref="AccountLines"/>
/// record, so a snapshot that changes nothing shown re-binds nothing (the signature gate, docs/reference/winui-crash-class-0xc000027b.md).
/// No command blocks the UI thread: the service runs everything on the thread pool. No secret reaches this type except the sign-in
/// code, which lives in <see cref="DeviceSignInFlow"/> for the screen only. Task 11: it also carries the running licence's lines
/// (<see cref="RunningLicence"/>: the Studio's trial and licence warning bars, the page's RUNNING and WATERMARK tiles), set
/// through the same <c>post</c> under their own signature (<see cref="RunningLines"/>).
/// </summary>
public sealed partial class AccountViewModel : ObservableObject, IDisposable
{
    private readonly IAccountLicence? _licence;
    private readonly bool _launchGated;
    private readonly Uri _origin;
    private readonly Action<Action> _post;
    private readonly Func<string, Task> _open;
    private readonly string? _unavailable;
    private readonly string? _proxyRefusal;
    private readonly TimeZoneInfo _zone;
    private readonly CultureInfo _culture;
    private readonly Func<DateTimeOffset> _now;
    private readonly object _renewGate = new();
    private readonly RunningLicence? _running;
    private Task _renew = Task.CompletedTask;
    private AccountLines? _shown;
    private RunningLines? _runningShown;
    private bool _disposed;

    public AccountViewModel(IAccountLicence? licence, Uri origin, Action<Action> post, Func<string, Task>? open = null,
        string? unavailable = null, string? proxyRefusal = null, TimeZoneInfo? zone = null, CultureInfo? culture = null,
        Func<DateTimeOffset>? now = null, bool? launchGated = null, RunningLicence? running = null)
    {
        _launchGated = launchGated ?? BuildLicencePolicy.Enforced;
        _licence = licence;
        _origin = origin ?? throw new ArgumentNullException(nameof(origin));
        _post = post ?? throw new ArgumentNullException(nameof(post));
        _open = open ?? ExternalUriLauncher.OpenAsync;
        _unavailable = licence is null ? unavailable ?? "CoreVideo could not start the account service." : null;
        _proxyRefusal = proxyRefusal;
        _zone = zone ?? TimeZoneInfo.Local;
        _culture = culture ?? CultureInfo.CurrentCulture;
        _now = now ?? (() => DateTimeOffset.UtcNow);
        _running = running;
        Apply(licence?.Current);
        ApplyRunning();
        if (licence is not null) licence.Changed += OnChanged;
        if (running is not null) running.Changed += OnRunningChanged;
    }

    /// <summary>No licence service (composition refused or failed): the page says why and offers nothing. <paramref name="running"/>
    /// still reports the tier this process runs with and the core's watermark fact.</summary>
    public static AccountViewModel Unavailable(string reason, RunningLicence? running = null, Action<Action>? post = null) =>
        new(null, new Uri(LicenceService.ProductionOrigin), post ?? (action => action()), unavailable: reason, running: running);

    /// <summary>Set by the settings window while it is open; the commands that need a dialog do nothing without it.</summary>
    public IAccountDialogs? Dialogs { get; set; }

    /// <summary>The platform this app uses (production, or the <c>COREVIDEO_PLATFORM_URL</c> override).</summary>
    public Uri Origin => _origin;

    /// <summary><c>Open manage.corevideo.io/org</c> (the origin in use).</summary>
    public string ManageLabel => $"Open {AccountText.Host(_origin)}/org";

    [ObservableProperty] private string headline = "";
    [ObservableProperty] private bool loading;
    [ObservableProperty, NotifyCanExecuteChangedFor(nameof(SignInCommand), nameof(CheckNowCommand), nameof(SignOutCommand))] private bool signedIn;
    [ObservableProperty] private string orgName = "";
    [ObservableProperty] private string showName = "";
    [ObservableProperty] private string productLine = "";
    [ObservableProperty] private string tierLine = "";
    [ObservableProperty] private string leaseLine = "";
    [ObservableProperty] private string kindLine = "";
    [ObservableProperty] private string lastRenewalLine = "";

    /// <summary>The last check did not renew: the line shows in the warning tone with a glyph (design review S3).</summary>
    [ObservableProperty] private bool lastRenewalProblem;
    [ObservableProperty] private bool holdsSeat;

    /// <summary>This process holds the account folder's lock; without it Sign in, Check now and Sign out are off (S9).</summary>
    [ObservableProperty, NotifyCanExecuteChangedFor(nameof(SignInCommand), nameof(CheckNowCommand), nameof(SignOutCommand))] private bool holdsLock;
    [ObservableProperty] private string signedOutReasonLine = "";
    [ObservableProperty] private string nonProductionLine = "";
    [ObservableProperty] private string previousSeatLine = "";
    [ObservableProperty] private string problemLine = "";
    [ObservableProperty, NotifyCanExecuteChangedFor(nameof(SignInCommand), nameof(CheckNowCommand), nameof(SignOutCommand))] private bool available;

    /// <summary>A Check now from the page or <c>account.renew</c> is running.</summary>
    [ObservableProperty, NotifyCanExecuteChangedFor(nameof(CheckNowCommand))] private bool checkingNow;

    [ObservableProperty, NotifyCanExecuteChangedFor(nameof(SignInCommand), nameof(SignOutCommand))] private bool busy;

    /// <summary>The result of the last thing the person did here (signed out, still signed in, ...).</summary>
    [ObservableProperty] private string actionLine = "";

    /// <summary>The Studio's trial bar (Task 11): the running tier is Trial.</summary>
    [ObservableProperty] private bool trialBarVisible;

    /// <summary>The Studio's licence warning bar: <see cref="RunningLicence.Warning"/> is set.</summary>
    [ObservableProperty] private bool licenceWarningVisible;

    /// <summary><c>Sign in again before your next launch.</c> plus the reason sentence.</summary>
    [ObservableProperty] private string licenceWarningText = "";

    /// <summary>Settings → Account shows the RUNNING and WATERMARK tiles (a running licence is attached).</summary>
    [ObservableProperty] private bool showRunning;

    /// <summary>RUNNING: <c>Licensed</c>, <c>Trial · watermarked</c> or <c>Not enforced</c>, from the running tier (never the lease).</summary>
    [ObservableProperty] private string runningTierValue = "";

    /// <summary>WATERMARK: the core's fact (<see cref="AccountText.WatermarkValue"/>).</summary>
    [ObservableProperty] private string watermarkValue = "";

    /// <summary>The core's fact contradicts the running tier: the WATERMARK value reads in the warning colour.</summary>
    [ObservableProperty] private bool watermarkMismatch;

    /// <summary>The core's <c>compositor.outputWatermark.state</c> (null until reported); a change pushes the control node.</summary>
    [ObservableProperty] private string? watermarkFact;

    public bool CanSignIn => Available && HoldsLock && !Loading && !SignedIn && !Busy;

    public bool CanCheckNow => Available && HoldsLock && SignedIn && !CheckingNow;

    public bool CanSignOut => Available && HoldsLock && SignedIn && !Busy;

    /// <summary>Sign in is shown only when it can be used, or while its dialog is open (S12).</summary>
    public bool ShowSignInButton => CanSignIn || (Busy && !SignedIn);


    /// <summary>The lock is held by another CoreVideo Pro (or the folder is unusable): the banner offers Try again.</summary>
    public bool ShowRetryLock => Available && !Loading && !HoldsLock;

    public string CheckNowLabel => CheckingNow ? "Checking…" : "Check now";

    /// <summary>The <c>account</c> node of control state (contract P3). Safe from any thread: it reads the service's volatile snapshot.</summary>
    public ControlAccountState ControlNode() => AccountControlNode.From(_licence?.Current, _running?.Current);

    /// <summary>
    /// One renewal now, for Check now and <c>account.renew</c>. Returns at once: started, or why not (<c>unavailable</c>,
    /// <c>loading</c>, <c>not-signed-in</c>, <c>in-progress</c>). The outcome arrives as a snapshot (<c>lastRenewal</c>).
    /// </summary>
    public (bool Started, string? Reason) TryStartRenew()
    {
        if (_licence is null) return (false, "unavailable");
        var current = _licence.Current;
        if (!current.SignedIn && current.SignedOutReason == "loading") return (false, "loading");
        if (!current.SignedIn) return (false, "not-signed-in");
        lock (_renewGate)
        {
            if (!_renew.IsCompleted) return (false, "in-progress");
            _post(() => CheckingNow = true);
            _renew = RenewAsync(_licence);
        }
        return (true, null);
    }

    private async Task RenewAsync(IAccountLicence licence)
    {
        try
        {
            var outcome = await licence.RenewNowAsync(CancellationToken.None).ConfigureAwait(false);
            // Always say the check ran, even when nothing else on the page changes (S4).
            var line = outcome.Result == RenewalResult.Renewed ? "Checked just now: renewed." : "Checked just now: not renewed.";
            _post(() => ActionLine = line);
        }
        catch (Exception ex)
        {
            // RenewNowAsync throws only cancellation (disposal at close); anything else is a bug worth one line.
            LaunchLog.Write($"licence: check now ended early ({ex.GetType().Name})");
        }
        finally
        {
            _post(() => CheckingNow = false);
        }
    }

    [RelayCommand(CanExecute = nameof(CanCheckNow))]
    private void CheckNow() => TryStartRenew();

    /// <summary>Takes the account folder's lock again after the other CoreVideo Pro closed (the service retries the lock per call).</summary>
    [RelayCommand]
    private async Task RetryLockAsync()
    {
        if (_licence is null) return;
        try
        {
            await _licence.RenewNowAsync(CancellationToken.None);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: lock retry ended early ({ex.GetType().Name})");
        }
        Post(() => Apply(_licence.Current));
    }

    [RelayCommand(CanExecute = nameof(CanSignIn))]
    private async Task SignInAsync()
    {
        if (_licence is null || Dialogs is not { } dialogs) return;
        var flow = new DeviceSignInFlow(_licence, _origin, _post, _open);
        ActionLine = "";
        Busy = true;
        try
        {
            flow.Start();
            await dialogs.ShowSignInAsync(flow);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: sign-in dialog failed ({ex.GetType().Name})");
        }
        finally
        {
            flow.Cancel(); // no-op after success; stops polling when the dialog closed early
            Post(() => Busy = false);
        }
    }

    [RelayCommand(CanExecute = nameof(CanSignOut))]
    private async Task SignOutAsync()
    {
        if (_licence is null || Dialogs is not { } dialogs) return;
        Busy = true;
        try
        {
            var org = OrgName;
            var seat = HoldsSeat;
            if (!await dialogs.ConfirmSignOutAsync(AccountText.SignOutConfirmTitle(org), AccountText.SignOutConfirmText(org, seat, _launchGated))) return;
            ActionLine = "Signing out…";
            var result = await _licence.SignOutAsync(force: false, CancellationToken.None);
            while (result.Status != SignOutStatus.SignedOut)
            {
                var choice = await dialogs.AskAfterFailedSignOutAsync(AccountText.FailedSignOut(result, _origin, seat, _zone, _culture));
                if (choice == SignOutRetryChoice.Cancel)
                {
                    Post(() => ActionLine = "Still signed in.");
                    return;
                }
                Post(() => ActionLine = "Signing out…");
                result = await _licence.SignOutAsync(force: choice == SignOutRetryChoice.SignOutAnyway, CancellationToken.None);
            }
            Post(() => ActionLine = AccountText.SignedOutAction(org));
        }
        catch (AccountLockedException)
        {
            Post(() => ActionLine = "Another CoreVideo Pro on this PC is using the account. Close it, then try again.");
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: sign-out failed ({ex.GetType().Name})");
            Post(() => ActionLine = "Sign-out did not finish. This PC is still signed in.");
        }
        finally
        {
            Post(() => Busy = false);
        }
    }

    /// <summary>Opens <c>/org</c> on the platform (seats, machines, people).</summary>
    [RelayCommand]
    private async Task ManageAsync()
    {
        try
        {
            await _open(new Uri(_origin, "/org").AbsoluteUri);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"licence: could not open the organisation page ({ex.GetType().Name})");
            ActionLine = $"Windows could not open your browser. Open {AccountText.Host(_origin)}/org yourself.";
        }
    }

    private void OnChanged(LicenceSnapshot snapshot) => _post(() => Apply(snapshot));

    private void OnRunningChanged() => _post(ApplyRunning);

    /// <summary>On the UI thread: the running licence's lines, set only when one changed (the bars never churn).</summary>
    private void ApplyRunning()
    {
        if (_disposed) return;
        var lines = AccountText.Running(_running?.Current);
        if (lines == _runningShown) return;
        _runningShown = lines;
        TrialBarVisible = lines.TrialBar;
        LicenceWarningVisible = lines.WarningVisible;
        LicenceWarningText = lines.WarningText;
        ShowRunning = lines.ShowRunning;
        RunningTierValue = lines.RunningTierValue;
        WatermarkValue = lines.WatermarkValue;
        WatermarkMismatch = lines.WatermarkMismatch;
        WatermarkFact = lines.WatermarkFact;
    }

    private void Post(Action action) => _post(action);

    /// <summary>On the UI thread: compose, compare with what is shown, and set only what changed.</summary>
    private void Apply(LicenceSnapshot? snapshot)
    {
        if (_disposed) return;
        var lines = AccountText.Compose(snapshot, _licence?.HoldsAccountLock ?? false, _origin, _unavailable, _proxyRefusal, _now(), _zone, _culture);
        if (lines == _shown) return;
        _shown = lines;
        Headline = lines.Headline;
        Loading = lines.Loading;
        Available = lines.Available;
        SignedIn = lines.SignedIn;
        OrgName = lines.OrgName;
        ShowName = lines.ShowName;
        ProductLine = lines.ProductLine;
        TierLine = lines.TierLine;
        LeaseLine = lines.LeaseLine;
        KindLine = lines.KindLine;
        LastRenewalLine = lines.LastRenewalLine;
        LastRenewalProblem = lines.LastRenewalProblem;
        HoldsSeat = lines.HoldsSeat;
        HoldsLock = lines.HoldsLock;
        SignedOutReasonLine = lines.SignedOutReasonLine;
        NonProductionLine = lines.NonProductionLine;
        PreviousSeatLine = lines.PreviousSeatLine;
        ProblemLine = lines.ProblemLine;
        SignInCommand.NotifyCanExecuteChanged();
    }

    partial void OnLoadingChanged(bool value)
    {
        SignInCommand.NotifyCanExecuteChanged();
        OnSignedInChanged(value);
    }

    partial void OnSignedInChanged(bool value)
    {
        OnPropertyChanged(nameof(CanSignIn));
        OnPropertyChanged(nameof(CanSignOut));
        OnPropertyChanged(nameof(CanCheckNow));
        OnPropertyChanged(nameof(ShowSignInButton));
        OnPropertyChanged(nameof(ShowRetryLock));
    }

    partial void OnHoldsLockChanged(bool value) => OnSignedInChanged(value);

    partial void OnAvailableChanged(bool value) => OnSignedInChanged(value);

    partial void OnBusyChanged(bool value) => OnSignedInChanged(value);

    partial void OnCheckingNowChanged(bool value)
    {
        OnPropertyChanged(nameof(CanCheckNow));
        OnPropertyChanged(nameof(CheckNowLabel));
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        if (_licence is not null) _licence.Changed -= OnChanged;
        if (_running is not null) _running.Changed -= OnRunningChanged;
    }
}
