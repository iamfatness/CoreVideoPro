using System.Globalization;
using System.Text.RegularExpressions;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>What the launch gate's licence service does in these tests: scripted decisions, a scripted enrolment.</summary>
internal sealed class FakeLaunchAccount : ILaunchAccount
{
    private readonly List<string> _events;

    public FakeLaunchAccount(List<string> events) => _events = events;

    public LicenceSnapshot Current { get; set; } = new(false, null, null, null, LicenceTier.None, null, null, null, null, null, false);

    /// <summary>The launch decision; <see cref="CheckFirst"/> calls the checking listener before it answers (a renewal).</summary>
    public Func<LaunchDecision> Launch { get; set; } = () => new LaunchDecision.SignIn("no-account");

    public bool CheckFirst { get; set; }

    public Queue<LaunchDecision> AfterSignIn { get; } = new();

    public Func<string, SignInResult> Enrol { get; set; } = _ => new SignInResult(SignInStatus.Failed, "invalid_grant");

    public List<string> EnrolTokens { get; } = [];

    public async Task<LaunchDecision> DecideLaunchAsync(bool enforced, Action? checking, CancellationToken ct)
    {
        _events.Add("decide");
        await Task.Yield();
        if (CheckFirst) checking?.Invoke();
        return Launch();
    }

    public Task<LaunchDecision> DecideAfterSignInAsync(CancellationToken ct)
    {
        _events.Add("decide-after-sign-in");
        return Task.FromResult(AfterSignIn.Dequeue());
    }

    public Task<SignInResult> EnrolAsync(string token, CancellationToken ct)
    {
        _events.Add("enrol");
        EnrolTokens.Add(token);
        return Task.FromResult(Enrol(token));
    }
}

/// <summary>The sign-in window as the launch gate drives it, recorded.</summary>
internal sealed class FakeSignInScreen : ISignInScreen
{
    private readonly List<string> _events;
    private readonly TaskCompletionSource _closed = new(TaskCreationOptions.RunContinuationsAsynchronously);

    public FakeSignInScreen(List<string> events) => _events = events;

    /// <summary>What the person ends with in the window (null: Quit).</summary>
    public LaunchLicence? Answer { get; set; }

    public Task Closed => _closed.Task;

    public void CloseByPerson() => _closed.TrySetResult();

    public void ShowChecking() => _events.Add("checking");

    public Task<LaunchLicence?> SignInAsync(string reason)
    {
        _events.Add($"sign-in({reason})");
        return Task.FromResult(Answer);
    }

    public Task ShowErrorAsync(string message)
    {
        _events.Add($"error({message})");
        return Task.CompletedTask;
    }
}

/// <summary>
/// Platform phase 2, Task 10: the launch gate in the app (docs/reference/cvp-licence.md P4 "In the app"). The decision path runs
/// without XAML through <see cref="IAppLaunchHost"/> and <see cref="AppLaunchSequence"/>: no Studio (MainWindow, StudioViewModel,
/// bridge, control server) exists before the decision, a second instance redirects before anything opens the account, and the
/// sign-in window replaces Task 9's watermarked stand-in.
/// </summary>
[Collection("PreferenceEnvironment")]
public sealed class AppLaunchGateTests
{
    private static readonly LaunchLicence Licensed = new(LaunchTier.Licensed, null);
    private static readonly LaunchLicence Trial = new(LaunchTier.Trial, null);
    private static readonly Uri Production = new(LicenceService.ProductionOrigin);

    private static AppLaunchHost Host(List<string> events, FakeLaunchAccount? account, FakeSignInScreen screen, bool enforced = true, string? refusal = null) =>
        new(enforced, account, refusal, () =>
        {
            events.Add("window");
            return screen;
        }, line => events.Add("log: " + line), action => action());

    /// <summary>Runs the app's launch sequence with recording steps; the Studio and the quit are counted, never built.</summary>
    private static async Task<(AppLaunchOutcome Outcome, int Studios)> Run(List<string> events, Func<IAppLaunchHost> host, bool secondInstance = false)
    {
        var studios = 0;
        var outcome = await AppLaunchSequence.RunAsync(
            redirectToPrimary: () =>
            {
                events.Add("redirect?");
                return Task.FromResult(secondInstance);
            },
            listenForActivations: () => events.Add("listen"),
            createHost: () =>
            {
                events.Add("host");
                return host();
            },
            startStudio: licence =>
            {
                studios++;
                events.Add($"studio({licence.Tier})");
            },
            quitBeforeStudio: () =>
            {
                events.Add("quit");
                return Task.CompletedTask;
            },
            CancellationToken.None);
        return (outcome, studios);
    }

    [Fact]
    public async Task No_valid_lease_creates_no_main_window_and_no_bridge()
    {
        var events = new List<string>();
        var account = new FakeLaunchAccount(events) { Launch = () => new LaunchDecision.SignIn("lease-expired") };
        var screen = new FakeSignInScreen(events) { Answer = null }; // the person quits at the sign-in window

        var (outcome, studios) = await Run(events, () => Host(events, account, screen));

        Assert.Equal(AppLaunchOutcome.Quit, outcome);
        Assert.Equal(0, studios); // no MainWindow, so no StudioViewModel, bridge, core or control server
        Assert.Equal(
            ["redirect?", "listen", "host", "decide", "log: licence: enforced, sign in needed (lease-expired)", "window", "sign-in(lease-expired)",
                "log: licence: quit at sign-in", "quit"],
            events);

        // With a licence from the window, the Studio is built once, after everything else.
        events.Clear();
        screen.Answer = Licensed;
        (outcome, studios) = await Run(events, () => Host(events, account, screen));
        Assert.Equal(AppLaunchOutcome.Studio, outcome);
        Assert.Equal(1, studios);
        Assert.Equal("studio(Licensed)", events[^1]);
        Assert.True(events.IndexOf("sign-in(lease-expired)") < events.IndexOf("studio(Licensed)"));

        // In the app itself: nothing Studio-shaped is built before the gate answers, and MainWindow is built in one place only.
        var app = ReadApp();
        var gate = app.IndexOf("AppLaunchSequence.RunAsync(", StringComparison.Ordinal);
        Assert.True(gate > 0);
        Assert.Equal(gate, app.LastIndexOf("AppLaunchSequence.RunAsync(", StringComparison.Ordinal));
        Assert.Single(Regex.Matches(app, @"new MainWindow\("));
        foreach (var studioPart in new[] { "new StudioViewModel", "HttpControlServer", "CreateBridge", "MediaCoreSupervisor", "LaunchLicence(LaunchTier.Trial" })
        {
            Assert.DoesNotContain(studioPart, app, StringComparison.Ordinal);
        }
        // The Studio is built only from the startStudio step, which the sequence calls after the host answered.
        Assert.Matches(new Regex(@"startStudio:\s*licence\s*=>\s*StartStudio\(", RegexOptions.Singleline), app);
        Assert.DoesNotContain("LaunchLicenceStartup", app, StringComparison.Ordinal); // Task 9's watermarked stand-in is gone
    }

    [Fact]
    public async Task Renew_then_decide_starts_licensed_when_renewal_succeeds_within_10s()
    {
        var events = new List<string>();
        var account = new FakeLaunchAccount(events) { CheckFirst = true, Launch = () => new LaunchDecision.Start(Licensed) };
        var screen = new FakeSignInScreen(events);
        var host = Host(events, account, screen);

        var licence = await host.ResolveAsync(CancellationToken.None);

        Assert.Same(Licensed, licence);
        // The window showed Checking your licence… while the service renewed, then the Studio starts: no sign-in asked.
        Assert.Equal(["decide", "window", "checking", "log: licence: enforced, licensed"], events);
        Assert.Equal(TimeSpan.FromSeconds(10), LicenceService.LaunchBudget);

        // A valid lease that needs no renewal shows no window at all.
        events.Clear();
        var quiet = Host(events, new FakeLaunchAccount(events) { Launch = () => new LaunchDecision.Start(Trial) }, screen);
        Assert.Same(Trial, await quiet.ResolveAsync(CancellationToken.None));
        Assert.DoesNotContain("window", events);
        Assert.Contains("log: licence: enforced, trial, outputs watermarked", events);
    }

    [Fact]
    public async Task Renew_then_decide_times_out_to_sign_in()
    {
        var events = new List<string>();
        // The service's one 10 s cap turned an unanswered renewal into SignIn with the lease's problem.
        var account = new FakeLaunchAccount(events) { CheckFirst = true, Launch = () => new LaunchDecision.SignIn("lease-expired") };
        var screen = new FakeSignInScreen(events) { Answer = Licensed };

        Assert.Same(Licensed, await Host(events, account, screen).ResolveAsync(CancellationToken.None));
        Assert.Equal(
            ["decide", "window", "checking", "log: licence: enforced, sign in needed (lease-expired)", "sign-in(lease-expired)", "log: licence: enforced, licensed, after sign-in"],
            events);
        Assert.Equal(1, events.Count(e => e == "window")); // one window: Checking turns into the sign-in

        // The window's reason line names the date the stored lease ended (read from the verified, expired lease).
        var ended = new DateTimeOffset(2027, 1, 19, 14, 5, 0, TimeSpan.Zero);
        var stored = account.Current with { LeaseEnded = ended };
        Assert.Equal("Your licence ended on 19 January 2027.",
            SignInText.ReasonLine("lease-expired", stored, Production, TimeZoneInfo.Utc, CultureInfo.InvariantCulture));
        Assert.Equal("Your licence ended.",
            SignInText.ReasonLine("lease-expired", account.Current, Production, TimeZoneInfo.Utc, CultureInfo.InvariantCulture));
        Assert.Equal("", SignInText.ReasonLine("no-account", null, Production, TimeZoneInfo.Utc, CultureInfo.InvariantCulture));
        // Design review Must 1: a reason with no status sentence shows no line at all (no bare action).
        Assert.Equal("", SignInText.ReasonLine("some-future-reason", null, Production, TimeZoneInfo.Utc, CultureInfo.InvariantCulture));

        // Closing the Checking window quits, whatever the decision then says.
        events.Clear();
        var closing = new FakeSignInScreen(events);
        var closer = new FakeLaunchAccount(events) { CheckFirst = true, Launch = () => { closing.CloseByPerson(); return new LaunchDecision.Start(Licensed); } };
        Assert.Null(await Host(events, closer, closing).ResolveAsync(CancellationToken.None));
    }

    [Fact]
    public async Task Trial_result_requires_start_trial_click()
    {
        var (vm, licence, ui, opened) = SignIn(new LaunchDecision.Start(Trial));
        await Settle(ui);

        Assert.Equal(SignInWindowStage.Trial, vm.Stage);
        Assert.Equal("No free Pro seats in Studio One.", vm.TrialStatus);
        Assert.Equal("Outputs will be watermarked.", SignInViewModel.TrialConsequence);
        Assert.False(vm.Result.IsCompleted); // nothing starts until the person chooses

        await vm.ManageSeatsCommand.ExecuteAsync(null);
        Assert.Equal(["https://manage.corevideo.io/org"], opened);
        Assert.False(vm.Result.IsCompleted);

        vm.StartTrialCommand.Execute(null);
        Assert.Same(Trial, await vm.Result);

        // Licensed needs no click; the window closes and the Studio starts.
        var (licensed, _, ui2, _) = SignIn(new LaunchDecision.Start(Licensed));
        await Settle(ui2);
        Assert.True(licensed.Result.IsCompleted);
        Assert.Same(Licensed, await licensed.Result);

        // Quit on the trial result starts nothing.
        var (quitting, _, ui3, _) = SignIn(new LaunchDecision.Start(Trial));
        await Settle(ui3);
        quitting.QuitCommand.Execute(null);
        Assert.Null(await quitting.Result);
        _ = licence;
    }

    [Fact]
    public async Task Sign_in_window_copy_is_labels_values_and_actions_only()
    {
        Assert.Equal("Sign in to CoreVideo", SignInViewModel.Title);
        Assert.Equal("Checking your licence…", SignInViewModel.CheckingText);

        // A renewal that still fails after sign-in goes back to sign-in with the new reason, never a dead end.
        var (vm, _, ui, _) = SignIn(new LaunchDecision.SignIn("lease-invalid"));
        await Settle(ui);
        Assert.Equal(SignInWindowStage.SignIn, vm.Stage);
        Assert.Equal("Your licence couldn't be verified.", vm.ReasonLine);

        // Every reason line is the status sentence alone (design review Must 1); none explains how licensing works.
        foreach (var reason in new[] { "no-account", "lease-expired", "lease-wrong-machine", "lease-unknown-key", "lease-invalid", "wrong-product",
                     "signed-out", "revoked", "org-suspended", "account-unreadable", "key-missing", "origin-changed", "enrolment-failed", "enrolment-unreachable" })
        {
            var line = SignInText.ReasonLine(reason, null, Production, TimeZoneInfo.Utc, CultureInfo.InvariantCulture);
            Assert.True(line.Length == 0 || line.EndsWith('.'), $"{reason}: {line}");
            Assert.DoesNotContain("Sign in to continue", line, StringComparison.Ordinal);
            Assert.True(line.Split(". ").Length == 1, $"{reason}: more than one sentence: {line}");
            foreach (var prose in new[] { "watermark", "seat", "trial", "because", "will run", "admin" })
                Assert.DoesNotContain(prose, line, StringComparison.OrdinalIgnoreCase);
        }

        // An error is the message and Quit.
        var events = new List<string>();
        var screen = new FakeSignInScreen(events);
        Assert.Null(await Host(events, account: null, screen, refusal: "CoreVideo could not start the account service.").ResolveAsync(CancellationToken.None));
        Assert.Contains("error(CoreVideo could not start the account service.)", events);
        events.Clear();
        var nonProduction = new FakeLaunchAccount(events) { Launch = () => new LaunchDecision.SignIn("non-production-origin") };
        Assert.Null(await Host(events, nonProduction, screen).ResolveAsync(CancellationToken.None));
        Assert.Contains($"error({SignInText.NonProductionError})", events);
        Assert.Equal("COREVIDEO_PLATFORM_URL is set.", SignInText.NonProductionError); // design review Must 2: the fact, no policy
        Assert.DoesNotContain(events, e => e.StartsWith("sign-in(", StringComparison.Ordinal));
    }

    [Fact]
    public async Task Second_instance_redirects_before_taking_the_account_lock()
    {
        var events = new List<string>();
        var (outcome, studios) = await Run(events, () => throw new InvalidOperationException("a redirected launch must not build the gate"), secondInstance: true);

        Assert.Equal(AppLaunchOutcome.Redirected, outcome);
        Assert.Equal(0, studios);
        Assert.Equal(["redirect?"], events); // no host: no LicenceComposition, no lock, no account read

        // In App.xaml.cs the redirect is the sequence's first step, and the composition (which owns the lock) is built in the host step.
        var app = ReadApp();
        var redirect = app.IndexOf("TryRedirectToPrimaryAsync", StringComparison.Ordinal);
        var compose = app.IndexOf("LicenceComposition.TryCreate", StringComparison.Ordinal);
        Assert.True(redirect > 0 && compose > redirect, "the account service is composed before the single-instance redirect");
        Assert.Matches(new Regex(@"createHost:\s*\(\)\s*=>\s*CreateLaunchHost\(", RegexOptions.Singleline), app);
        Assert.Matches(new Regex(@"redirectToPrimary:\s*\(\)\s*=>\s*Activation\.TryRedirectToPrimaryAsync\(", RegexOptions.Singleline), app);
    }

    [Fact]
    public void Activations_while_only_the_sign_in_window_is_up_bring_it_forward()
    {
        var app = ReadApp();
        Assert.Contains("activation: sign-in window brought to the front", app, StringComparison.Ordinal);
    }

    [Fact]
    public void Dev_build_starts_not_enforced_and_never_shows_the_window()
    {
        var events = new List<string>();
        var host = Host(events, new FakeLaunchAccount(events), new FakeSignInScreen(events), enforced: false);
        var licence = host.ResolveAsync(CancellationToken.None).GetAwaiter().GetResult();
        Assert.Same(LaunchLicence.NotEnforced, licence);
        Assert.Equal([$"log: {AppLaunchHost.DevBuildLine}"], events);
    }

    [Fact]
    public void Gate_off_release_starts_not_enforced_reads_no_account_and_never_shows_the_window()
    {
        var events = new List<string>();
        var host = new AppLaunchHost(false, new FakeLaunchAccount(events), null, () =>
        {
            events.Add("window");
            return new FakeSignInScreen(events);
        }, line => events.Add("log: " + line), action => action(), AppLaunchHost.GateOffLine);
        var licence = host.ResolveAsync(CancellationToken.None).GetAwaiter().GetResult();
        Assert.Same(LaunchLicence.NotEnforced, licence);
        Assert.False(licence!.OutputWatermark);
        Assert.Equal([$"log: {AppLaunchHost.GateOffLine}"], events);
    }

    [Fact]
    public void The_app_logs_the_build_policys_not_enforced_line()
    {
        var app = ReadApp();
        Assert.Contains("BuildLicencePolicy.NotEnforcedLine", app, StringComparison.Ordinal);
    }

    // ---- helpers ------------------------------------------------------------------------------------------------------------------

    internal static (SignInViewModel Vm, FakeAccountLicence Licence, QueueDispatcher Ui, List<string> Opened) SignIn(LaunchDecision afterSignIn)
    {
        var licence = new FakeAccountLicence
        {
            Current = new LicenceSnapshot(true, new OrgRef("o_AAAAAAAAAAAAAAAA", "Studio One"), null, "venue", LicenceTier.Trial, null, null, null, null,
                "no-free-seats", false),
        };
        licence.SignIns.Enqueue(() => new DeviceSignInSession("WXYZ-2345", new Uri("https://manage.corevideo.io/activate"),
            new Uri("https://manage.corevideo.io/activate?code=WXYZ-2345"), DateTimeOffset.UtcNow.AddMinutes(15),
            Task.FromResult(new SignInResult(SignInStatus.SignedIn, null)), () => { }));
        licence.SignIns.Enqueue(() => new DeviceSignInSession("BCDF-GHJK", new Uri("https://manage.corevideo.io/activate"),
            new Uri("https://manage.corevideo.io/activate?code=BCDF-GHJK"), DateTimeOffset.UtcNow.AddMinutes(15),
            new TaskCompletionSource<SignInResult>().Task, () => { }));
        var ui = new QueueDispatcher();
        var opened = new List<string>();
        var vm = new SignInViewModel(licence, Production, _ => Task.FromResult(afterSignIn), ui.Post, url =>
        {
            opened.Add(url);
            return Task.CompletedTask;
        }, TimeZoneInfo.Utc, CultureInfo.InvariantCulture);
        vm.BeginSignIn("no-account");
        return (vm, licence, ui, opened);
    }

    private static async Task Settle(QueueDispatcher ui)
    {
        for (var i = 0; i < 50; i++)
        {
            await Task.Delay(10);
            ui.Pump();
        }
    }

    private static string ReadApp()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", "App.xaml.cs");
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException("App.xaml.cs");
    }
}
