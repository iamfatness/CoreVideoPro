using System.Diagnostics;
using CoreVideoPro.Licensing;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Platform phase 2, Task 10: unattended enrolment at launch (<c>COREVIDEO_ENROLMENT_TOKEN</c>) and the enrolment machine's sign-out at a
/// clean close. The token is read once, used once, never logged or stored, and removed from the process environment before any child
/// process (core, engine, browser host) could inherit it.
/// </summary>
[Collection("PreferenceEnvironment")]
public sealed class EnrolmentAtLaunchTests
{
    private const string Token = "cve_launch-secret-7f3a9c";

    private static AppLaunchHost Host(List<string> events, FakeLaunchAccount account, FakeSignInScreen screen, bool enforced = true) =>
        new(enforced, account, null, () =>
        {
            events.Add("window");
            return screen;
        }, line =>
        {
            events.Add("log: " + line);
            LaunchLog.Write(line); // the real launch.log, isolated by the test project
        }, action => action());

    [Fact]
    public async Task Enrolment_token_signs_in_unattended_and_is_not_logged()
    {
        using var restore = EnvironmentScope.Capture([AppLaunchHost.EnrolmentTokenVariable]);
        Environment.SetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable, Token);
        var events = new List<string>();
        var account = new FakeLaunchAccount(events)
        {
            Launch = () => new LaunchDecision.SignIn("no-account"),
            Enrol = _ => new SignInResult(SignInStatus.SignedIn, null),
        };
        account.AfterSignIn.Enqueue(new LaunchDecision.Start(new LaunchLicence(LaunchTier.Licensed, null)));
        var screen = new FakeSignInScreen(events);

        var licence = await Host(events, account, screen).ResolveAsync(CancellationToken.None);

        Assert.Equal(LaunchTier.Licensed, licence!.Tier);
        Assert.Equal([Token], account.EnrolTokens); // used once
        Assert.DoesNotContain("window", events); // no UI: enrolment is unattended
        Assert.Equal(["decide", "log: licence: enforced, sign in needed (no-account)", "enrol", "log: licence: enrolled at launch",
            "decide-after-sign-in", "log: licence: enforced, licensed, after enrolment"], events);
        Assert.Null(Environment.GetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable));
        Assert.DoesNotContain(events, e => e.Contains(Token, StringComparison.Ordinal));
        // Other test classes write launch.log in parallel: read it shared.
        var log = BoundedLogFile.ReadAllShared(DiagnosticLog.ResolveLogPath("launch.log"));
        Assert.Contains("licence: enrolled at launch", log, StringComparison.Ordinal);
        Assert.DoesNotContain(Token, log, StringComparison.Ordinal);
        Assert.DoesNotContain("launch-secret", log, StringComparison.Ordinal);
    }

    [Fact]
    public async Task Failed_enrolment_shows_the_sign_in_window_with_its_reason_and_still_removes_the_token()
    {
        using var restore = EnvironmentScope.Capture([AppLaunchHost.EnrolmentTokenVariable]);
        foreach (var (result, reason) in new[]
                 {
                     (new SignInResult(SignInStatus.Failed, "invalid_grant"), "enrolment-failed"),
                     (new SignInResult(SignInStatus.Failed, "timeout"), "enrolment-unreachable"),
                     (new SignInResult(SignInStatus.Failed, "http-503"), "enrolment-unreachable"),
                 })
        {
            Environment.SetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable, Token);
            var events = new List<string>();
            var account = new FakeLaunchAccount(events) { Launch = () => new LaunchDecision.SignIn("lease-expired"), Enrol = _ => result };
            var screen = new FakeSignInScreen(events) { Answer = null };

            Assert.Null(await Host(events, account, screen).ResolveAsync(CancellationToken.None));
            Assert.Contains($"sign-in({reason})", events);
            Assert.Contains($"log: licence: enrolment at launch failed ({result.Reason})", events);
            Assert.Null(Environment.GetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable));
            Assert.DoesNotContain(events, e => e.Contains(Token, StringComparison.Ordinal));
        }
    }

    [Fact]
    public async Task Token_is_removed_unused_when_the_launch_needs_no_sign_in_and_in_a_dev_build()
    {
        using var restore = EnvironmentScope.Capture([AppLaunchHost.EnrolmentTokenVariable]);
        foreach (var enforced in new[] { true, false })
        {
            Environment.SetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable, Token);
            var events = new List<string>();
            var account = new FakeLaunchAccount(events) { Launch = () => new LaunchDecision.Start(new LaunchLicence(LaunchTier.Licensed, null)) };

            Assert.NotNull(await Host(events, account, new FakeSignInScreen(events), enforced).ResolveAsync(CancellationToken.None));
            Assert.Empty(account.EnrolTokens);
            Assert.Null(Environment.GetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable));
        }
    }

    [Fact]
    public async Task Enrolment_machine_signs_out_on_clean_close_within_budget()
    {
        var lines = new List<string>();

        // A device sign-in keeps its seat at close.
        var device = new CloseAccount(SignedIn("device"));
        await EnrolmentCloseSignOut.RunAsync(device, lines.Add, TimeSpan.FromSeconds(1));
        Assert.Empty(device.SignOuts);
        Assert.Empty(lines);

        // An enrolment machine signs out (R42, not forced) and the result is logged.
        var enrolled = new CloseAccount(SignedIn("enrolment")) { Answer = Task.FromResult(new SignOutResult(SignOutStatus.SignedOut, null, "signed-out")) };
        await EnrolmentCloseSignOut.RunAsync(enrolled, lines.Add, TimeSpan.FromSeconds(1));
        Assert.Equal([false], enrolled.SignOuts);
        Assert.Equal(["licence: enrolment machine signed out at close"], lines);

        // A platform that never answers is given the budget, cancelled, logged, and the close goes on.
        lines.Clear();
        var hanging = new CloseAccount(SignedIn("enrolment")) { Answer = new TaskCompletionSource<SignOutResult>().Task };
        var watch = Stopwatch.StartNew();
        await EnrolmentCloseSignOut.RunAsync(hanging, lines.Add, TimeSpan.FromMilliseconds(300));
        Assert.True(watch.Elapsed < TimeSpan.FromSeconds(3), $"took {watch.Elapsed}");
        // The CTS budget timer can be mid-callback on a pool thread when RunAsync returns (Cancel() from another thread
        // does not wait for it), so wait for the callback's own signal rather than reading a flag at once.
        var signalled = await Task.WhenAny(hanging.CancelledSignal, Task.Delay(TimeSpan.FromSeconds(5)));
        Assert.True(signalled == hanging.CancelledSignal, "the sign-out's token was not cancelled at the budget");
        Assert.Equal(["licence: enrolment sign-out at close did not finish (TimeoutException)"], lines);

        // Unreachable, or throwing: logged only.
        lines.Clear();
        await EnrolmentCloseSignOut.RunAsync(new CloseAccount(SignedIn("enrolment")) { Answer = Task.FromResult(new SignOutResult(SignOutStatus.Unreachable, null, "timeout")) },
            lines.Add, TimeSpan.FromSeconds(1));
        await EnrolmentCloseSignOut.RunAsync(new CloseAccount(SignedIn("enrolment")) { Answer = Task.FromException<SignOutResult>(new AccountLockedException()) },
            lines.Add, TimeSpan.FromSeconds(1));
        Assert.Equal(["licence: enrolment sign-out at close: Unreachable (timeout)", "licence: enrolment sign-out at close did not finish (AccountLockedException)"], lines);

        // The budget fits inside the app's whole close budget, and is at most 5 s.
        Assert.True(ShutdownBudget.EnrolmentSignOut <= TimeSpan.FromSeconds(5));
        Assert.True(ShutdownBudget.EnrolmentSignOut < ShutdownBudget.ShutdownTimeout);
    }

    private static LicenceSnapshot SignedIn(string by) =>
        new LicenceSnapshot(true, new OrgRef("o_AAAAAAAAAAAAAAAA", "Studio One"), null, "cloud", LicenceTier.Licensed, null, null, null, null, null, false)
            with { SignedInBy = by };

    private sealed class CloseAccount(LicenceSnapshot current) : IAccountLicence
    {
        public LicenceSnapshot Current { get; } = current;
        public bool HoldsAccountLock => true;
        public event Action<LicenceSnapshot>? Changed { add { } remove { } }
        public Task<SignOutResult> Answer { get; init; } = Task.FromResult(new SignOutResult(SignOutStatus.SignedOut, null, "signed-out"));
        public List<bool> SignOuts { get; } = [];
        private readonly TaskCompletionSource _cancelled = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public Task CancelledSignal => _cancelled.Task;

        public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct) => throw new NotSupportedException();

        public Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct) => throw new NotSupportedException();

        public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct)
        {
            SignOuts.Add(force);
            ct.Register(() => _cancelled.TrySetResult());
            return Answer;
        }
    }
}
