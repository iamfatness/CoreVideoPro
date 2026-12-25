using CoreVideoPro.Licensing;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The licence service (or why there is none) and the licence this process runs with, decided before the Studio is built.</summary>
internal sealed record LaunchStartup(LicenceComposition? Composition, string? Refusal, LaunchLicence Licence);

/// <summary>The launch gate as <c>App.OnLaunched</c> sees it (platform phase 2, Task 10): the licence to start the Studio with, or null to quit.</summary>
internal interface IAppLaunchHost
{
    Task<LaunchLicence?> ResolveAsync(CancellationToken ct);
}

/// <summary>What the launch gate needs from the licence service: <see cref="LicenceService"/> in the app (<see cref="LicenceLaunchAccount"/>), a fake in tests.</summary>
internal interface ILaunchAccount
{
    LicenceSnapshot Current { get; }

    Task<LaunchDecision> DecideLaunchAsync(bool enforced, Action? checking, CancellationToken ct);

    Task<LaunchDecision> DecideAfterSignInAsync(CancellationToken ct);

    Task<SignInResult> EnrolAsync(string token, CancellationToken ct);
}

/// <summary>
/// The sign-in window as the launch gate drives it (<c>SignInWindowScreen</c> in the app, a recorder in tests). Called on the UI
/// thread only. The window is created on first use and stays one window through every state.
/// </summary>
internal interface ISignInScreen
{
    /// <summary>Completes when the person closed the window.</summary>
    Task Closed { get; }

    /// <summary><c>Checking your licence…</c> while the launch decision renews.</summary>
    void ShowChecking();

    /// <summary>Sign-in for a launch reason code. Completes with the licence the person ends with, or null when they quit.</summary>
    Task<LaunchLicence?> SignInAsync(string reason);

    /// <summary>An error and <c>Quit</c>. Completes when the person quits.</summary>
    Task ShowErrorAsync(string message);
}

/// <summary>The app's <see cref="ILaunchAccount"/>: a pass-through to the one <see cref="LicenceService"/>.</summary>
internal sealed class LicenceLaunchAccount(LicenceService service) : ILaunchAccount
{
    public LicenceSnapshot Current => service.Current;

    public Task<LaunchDecision> DecideLaunchAsync(bool enforced, Action? checking, CancellationToken ct) => service.DecideLaunchAsync(enforced, ct, checking);

    public Task<LaunchDecision> DecideAfterSignInAsync(CancellationToken ct) => service.DecideAfterSignInAsync(ct);

    public Task<SignInResult> EnrolAsync(string token, CancellationToken ct) => service.EnrolAsync(token, ct);
}

/// <summary>
/// The launch gate in the app (platform phase 2, Task 10, contract P4; docs/reference/cvp-licence.md "In the app"). It owns the
/// licence composition, and so the account folder's lock, for the process lifetime: the Studio is handed the same service.
/// <list type="number">
/// <item><see cref="EnrolmentTokenVariable"/> is read once and removed from the process environment first, in every build, before
/// any child process exists. It is never logged or stored.</item>
/// <item>A dev build: <c>NotEnforced</c>, nothing read, no window.</item>
/// <item>No service: the error and Quit.</item>
/// <item>The launch decision (<see cref="LicenceService.DecideLaunchAsync"/>, one 10 s cap). While it renews, the sign-in window
/// shows <c>Checking your licence…</c>. <c>Start</c> starts the Studio (a stored trial too, as Task 9 decided).</item>
/// <item>Otherwise, with a token: <see cref="LicenceService.EnrolAsync"/> without UI, then a fresh decision; a <c>Start</c> starts
/// the Studio (unattended, a trial too). A failed enrolment opens the sign-in window with its reason.</item>
/// <item>The sign-in window, until it yields a licence or the person quits. <c>non-production-origin</c> is an error and Quit:
/// signing in cannot change it.</item>
/// </list>
/// Every await resumes on the caller's (UI) context; the service does its work on the thread pool.
/// </summary>
internal sealed class AppLaunchHost : IAppLaunchHost
{
    public const string DevBuildLine = "licence: dev build, not enforced";
    public const string GateOffLine = "licence: release build, launch gate off";
    public const string EnrolmentTokenVariable = "COREVIDEO_ENROLMENT_TOKEN";

    private readonly bool _enforced;
    private readonly string _notEnforcedLine;
    private readonly ILaunchAccount? _account;
    private readonly string? _refusal;
    private readonly Func<ISignInScreen> _createScreen;
    private readonly Action<string> _log;
    private readonly Action<Action> _post;
    private ISignInScreen? _screen;
    private bool _decided;

    /// <param name="notEnforcedLine">The launch.log line when not <paramref name="enforced"/>: <see cref="DevBuildLine"/> or, for a
    /// release build with the gate off, <see cref="GateOffLine"/> (<see cref="BuildLicencePolicy.NotEnforcedLine"/>).</param>
    public AppLaunchHost(bool enforced, ILaunchAccount? account, string? refusal, Func<ISignInScreen> screen, Action<string> log, Action<Action> post,
        string notEnforcedLine = DevBuildLine)
    {
        _enforced = enforced;
        _notEnforcedLine = notEnforcedLine ?? throw new ArgumentNullException(nameof(notEnforcedLine));
        _account = account;
        _refusal = refusal;
        _createScreen = screen ?? throw new ArgumentNullException(nameof(screen));
        _log = log ?? throw new ArgumentNullException(nameof(log));
        _post = post ?? throw new ArgumentNullException(nameof(post));
    }

    /// <summary>The service the Studio is handed (null with <see cref="Refusal"/> when none could be built).</summary>
    public LicenceComposition? Composition { get; private init; }

    public string? Refusal => _refusal;

    /// <summary>
    /// The app's host over the one <see cref="LicenceComposition"/> the app built after the single-instance redirect (construction
    /// does no I/O; the lock is taken by the decision, on the thread pool). <paramref name="screen"/> builds the sign-in window
    /// around it on first use (with a null composition it only ever shows the error).
    /// </summary>
    public static AppLaunchHost Create(bool enforced, LicenceComposition? composition, string? refusal, Action<string> log,
        Func<LicenceComposition?, ISignInScreen> screen, Action<Action> post, string notEnforcedLine = DevBuildLine)
    {
        ArgumentNullException.ThrowIfNull(screen);
        var account = composition is null ? null : new LicenceLaunchAccount(composition.Service);
        return new AppLaunchHost(enforced, account, refusal, () => screen(composition), log, post, notEnforcedLine) { Composition = composition };
    }

    /// <summary>The launch.log line for a decision (a short code, never a secret).</summary>
    public static string Line(LaunchDecision decision) => decision switch
    {
        LaunchDecision.Start { Licence.Tier: LaunchTier.Licensed } => "licence: enforced, licensed",
        LaunchDecision.Start { Licence.Tier: LaunchTier.Trial } => "licence: enforced, trial, outputs watermarked",
        LaunchDecision.Start => DevBuildLine,
        LaunchDecision.SignIn s => $"licence: enforced, sign in needed ({s.Reason})",
        LaunchDecision.RenewThenDecide r => $"licence: enforced, sign in needed ({r.Reason})",
        _ => "licence: enforced, sign in needed (lease-invalid)",
    };

    public async Task<LaunchLicence?> ResolveAsync(CancellationToken ct)
    {
        var token = TakeEnrolmentToken();
        if (!_enforced)
        {
            _log(_notEnforcedLine);
            return LaunchLicence.NotEnforced;
        }
        if (_account is not { } account)
        {
            _log("licence: enforced, account service unavailable");
            await Screen().ShowErrorAsync(_refusal ?? "CoreVideo could not start the account service.");
            _log("licence: quit at sign-in");
            return null;
        }

        LaunchDecision decision;
        try
        {
            decision = await account.DecideLaunchAsync(true, Checking, ct);
        }
        catch (Exception ex)
        {
            _log($"licence: launch decision failed ({ex.GetType().Name})");
            decision = new LaunchDecision.SignIn("account-unreadable");
        }
        _decided = true;
        _log(Line(decision));
        if (_screen is { Closed.IsCompleted: true })
        {
            _log("licence: quit at sign-in");
            return null; // closed while Checking your licence…
        }
        if (decision is LaunchDecision.Start start) return start.Licence;

        var reason = decision is LaunchDecision.SignIn s ? s.Reason : "lease-invalid";
        if (token is not null)
        {
            var (enrolled, failure) = await EnrolAsync(account, token, ct);
            if (_screen is { Closed.IsCompleted: true })
            {
                _log("licence: quit at sign-in");
                return null; // the Checking window was closed while the enrolment ran
            }
            if (enrolled is not null) return enrolled;
            reason = failure;
        }

        if (reason == "non-production-origin")
        {
            await Screen().ShowErrorAsync(ViewModels.SignInText.NonProductionError);
            _log("licence: quit at sign-in");
            return null;
        }

        var licence = await Screen().SignInAsync(reason);
        _log(licence is null ? "licence: quit at sign-in" : $"{Line(new LaunchDecision.Start(licence))}, after sign-in");
        return licence;
    }

    /// <summary>The token, read once and removed from this process's environment whatever happens next (children never see it).</summary>
    private static string? TakeEnrolmentToken()
    {
        string? token;
        try
        {
            token = Environment.GetEnvironmentVariable(EnrolmentTokenVariable);
        }
        finally
        {
            Environment.SetEnvironmentVariable(EnrolmentTokenVariable, null);
        }
        return string.IsNullOrWhiteSpace(token) ? null : token.Trim();
    }

    /// <summary>Unattended enrolment, then a fresh decision. The licence to start, or the sign-in reason. Never logs the token.</summary>
    private async Task<(LaunchLicence? Licence, string Reason)> EnrolAsync(ILaunchAccount account, string token, CancellationToken ct)
    {
        SignInResult result;
        try
        {
            result = await account.EnrolAsync(token, ct);
        }
        catch (Exception ex)
        {
            // AccountLockedException: another CoreVideo Pro holds the account. The type only.
            result = new SignInResult(SignInStatus.Failed, ex is AccountLockedException ? "account-locked" : ex.GetType().Name);
        }
        if (!result.Succeeded)
        {
            _log($"licence: enrolment at launch failed ({result.Reason ?? result.Status.ToString()})");
            return (null, IsNetwork(result.Reason) ? "enrolment-unreachable" : "enrolment-failed");
        }
        _log("licence: enrolled at launch");

        LaunchDecision decision;
        try
        {
            decision = await account.DecideAfterSignInAsync(ct);
        }
        catch (Exception ex)
        {
            _log($"licence: decision after enrolment failed ({ex.GetType().Name})");
            return (null, "account-unreadable");
        }
        if (decision is LaunchDecision.Start start)
        {
            _log($"{Line(decision)}, after enrolment");
            return (start.Licence, "");
        }
        _log(Line(decision));
        return (null, decision is LaunchDecision.SignIn s ? s.Reason : "lease-invalid");
    }

    private static bool IsNetwork(string? reason) =>
        reason is "timeout" or "transport" || (reason is not null && reason.StartsWith("http-5", StringComparison.Ordinal));

    /// <summary>From the service, on the thread pool, when the launch decision goes to the platform.</summary>
    private void Checking() => _post(() =>
    {
        if (!_decided) Screen().ShowChecking();
    });

    private ISignInScreen Screen() => _screen ??= _createScreen();
}

/// <summary>What <see cref="AppLaunchSequence"/> ended with.</summary>
internal enum AppLaunchOutcome
{
    /// <summary>Another CoreVideo Pro is running; this launch was handed to it.</summary>
    Redirected,

    /// <summary>The person quit before the Studio existed.</summary>
    Quit,

    Studio,
}

/// <summary>
/// The normal launch, in order (Task 10): hand the launch to a running instance first (before anything opens the account folder or
/// takes its lock), listen for activations, build the gate (the licence composition), decide, then either start the Studio once or
/// quit. Nothing Studio-shaped (MainWindow, StudioViewModel, the core bridge, the control server) exists before the decision.
/// </summary>
internal static class AppLaunchSequence
{
    public static async Task<AppLaunchOutcome> RunAsync(Func<Task<bool>> redirectToPrimary, Action listenForActivations, Func<IAppLaunchHost> createHost,
        Action<LaunchLicence> startStudio, Func<Task> quitBeforeStudio, CancellationToken ct)
    {
        if (await redirectToPrimary()) return AppLaunchOutcome.Redirected;
        listenForActivations();
        var host = createHost();
        var licence = await host.ResolveAsync(ct);
        if (licence is null)
        {
            await quitBeforeStudio();
            return AppLaunchOutcome.Quit;
        }
        startStudio(licence);
        return AppLaunchOutcome.Studio;
    }
}

/// <summary>
/// An enrolment machine (<c>signed_in_by == "enrolment"</c>, a cloud or automated PC) frees its seat at a clean close (Task 10): R42
/// through <see cref="LicenceService.SignOutAsync"/> (not forced) within <see cref="ShutdownBudget.EnrolmentSignOut"/>, after the
/// outputs finished and before the service is disposed. Its token is cancelled at the budget, so the service's operation ends and the
/// lock is released in time. A failure is logged only; the close goes on. A device sign-in keeps its seat.
/// </summary>
internal static class EnrolmentCloseSignOut
{
    public static async Task RunAsync(IAccountLicence? account, Action<string> log, TimeSpan budget)
    {
        if (account?.Current is not { SignedIn: true, SignedInBy: "enrolment" }) return;
        using var cancel = new CancellationTokenSource(budget);
        try
        {
            var result = await account.SignOutAsync(force: false, cancel.Token).WaitAsync(budget).ConfigureAwait(false);
            log(result.Status == SignOutStatus.SignedOut
                ? "licence: enrolment machine signed out at close"
                : $"licence: enrolment sign-out at close: {result.Status} ({result.Reason})");
        }
        catch (Exception ex)
        {
            cancel.Cancel();
            log($"licence: enrolment sign-out at close did not finish ({ex.GetType().Name})");
        }
    }
}
