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
    Task<bool> ConfirmSignOutAsync();

    /// <summary>After an unconfirmed sign-out: Try again, Sign out anyway, or Cancel.</summary>
    Task<SignOutRetryChoice> AskAfterFailedSignOutAsync(string message);
}

/// <summary>
/// Settings → Account (platform phase 2, Task 5). Owns the <see cref="IAccountLicence.Changed"/> subscription and marshals every
/// update through the injected <c>post</c> (<see cref="UiDispatch"/> in the app); the lines are one <see cref="AccountLines"/>
/// record, so a snapshot that changes nothing shown re-binds nothing (the signature gate, docs/reference/winui-crash-class-0xc000027b.md).
/// No command blocks the UI thread: the service runs everything on the thread pool. No secret reaches this type except the sign-in
/// code, which lives in <see cref="DeviceSignInFlow"/> for the screen only. In L1 the page never mentions watermarks: nothing
/// enforces a licence yet.
/// </summary>
public sealed partial class AccountViewModel : ObservableObject, IDisposable
{
    private readonly IAccountLicence? _licence;
    private readonly Uri _origin;
    private readonly Action<Action> _post;
    private readonly Func<string, Task> _open;
    private readonly string? _unavailable;
    private readonly string? _proxyRefusal;
    private readonly TimeZoneInfo _zone;
    private readonly CultureInfo _culture;
    private readonly Func<DateTimeOffset> _now;
    private readonly object _renewGate = new();
    private Task _renew = Task.CompletedTask;
    private AccountLines? _shown;
    private bool _disposed;

    public AccountViewModel(IAccountLicence? licence, Uri origin, Action<Action> post, Func<string, Task>? open = null,
        string? unavailable = null, string? proxyRefusal = null, TimeZoneInfo? zone = null, CultureInfo? culture = null,
        Func<DateTimeOffset>? now = null)
    {
        _licence = licence;
        _origin = origin ?? throw new ArgumentNullException(nameof(origin));
        _post = post ?? throw new ArgumentNullException(nameof(post));
        _open = open ?? ExternalUriLauncher.OpenAsync;
        _unavailable = licence is null ? unavailable ?? "CoreVideo could not start the account service." : null;
        _proxyRefusal = proxyRefusal;
        _zone = zone ?? TimeZoneInfo.Local;
        _culture = culture ?? CultureInfo.CurrentCulture;
        _now = now ?? (() => DateTimeOffset.UtcNow);
        Apply(licence?.Current);
        if (licence is not null) licence.Changed += OnChanged;
    }

    /// <summary>No licence service (composition refused or failed): the page says why and offers nothing.</summary>
    public static AccountViewModel Unavailable(string reason) =>
        new(null, new Uri(LicenceService.ProductionOrigin), action => action(), unavailable: reason);

    /// <summary>Set by the settings window while it is open; the commands that need a dialog do nothing without it.</summary>
    public IAccountDialogs? Dialogs { get; set; }

    /// <summary>The platform this app uses (production, or the <c>COREVIDEO_PLATFORM_URL</c> override).</summary>
    public Uri Origin => _origin;

    /// <summary><c>Open manage.corevideo.io/org</c> (the origin in use).</summary>
    public string ManageLabel => $"Open {AccountText.Host(_origin)}/org";

    public string SignInHint => $"Sign in shows a code. You approve it at {AccountText.Host(_origin)}/activate from any device signed in to your organisation.";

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

    public bool CanSignIn => Available && !Loading && !SignedIn && !Busy;

    public bool CanCheckNow => Available && SignedIn && !CheckingNow;

    public bool CanSignOut => Available && SignedIn && !Busy;

    /// <summary>The <c>account</c> node of control state (contract P3). Safe from any thread: it reads the service's volatile snapshot.</summary>
    public ControlAccountState ControlNode() => AccountControlNode.From(_licence?.Current);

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
            await licence.RenewNowAsync(CancellationToken.None).ConfigureAwait(false);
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
            if (!await dialogs.ConfirmSignOutAsync()) return;
            ActionLine = "Signing out…";
            var result = await _licence.SignOutAsync(force: false, CancellationToken.None);
            while (result.Status != SignOutStatus.SignedOut)
            {
                var choice = await dialogs.AskAfterFailedSignOutAsync(AccountText.FailedSignOut(result, _origin, _zone, _culture));
                if (choice == SignOutRetryChoice.Cancel)
                {
                    Post(() => ActionLine = "Still signed in.");
                    return;
                }
                Post(() => ActionLine = "Signing out…");
                result = await _licence.SignOutAsync(force: choice == SignOutRetryChoice.SignOutAnyway, CancellationToken.None);
            }
            Post(() => ActionLine = "Signed out. CoreVideo keeps running until you close it; the next launch asks you to sign in.");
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
        SignedOutReasonLine = lines.SignedOutReasonLine;
        NonProductionLine = lines.NonProductionLine;
        PreviousSeatLine = lines.PreviousSeatLine;
        ProblemLine = lines.ProblemLine;
        SignInCommand.NotifyCanExecuteChanged();
    }

    partial void OnLoadingChanged(bool value) => SignInCommand.NotifyCanExecuteChanged();

    partial void OnSignedInChanged(bool value)
    {
        OnPropertyChanged(nameof(CanSignIn));
        OnPropertyChanged(nameof(CanSignOut));
        OnPropertyChanged(nameof(CanCheckNow));
    }

    partial void OnAvailableChanged(bool value) => OnSignedInChanged(value);

    partial void OnBusyChanged(bool value) => OnSignedInChanged(value);

    partial void OnCheckingNowChanged(bool value) => OnPropertyChanged(nameof(CanCheckNow));

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        if (_licence is not null) _licence.Changed -= OnChanged;
    }
}
