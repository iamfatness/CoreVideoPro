using System.Collections.Concurrent;
using System.Globalization;
using System.Text.Json;
using System.Text.RegularExpressions;
using CoreVideoPro.Control;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>A scriptable <see cref="IAccountLicence"/>: raises <see cref="Changed"/> wherever the test asks (a worker thread).</summary>
internal sealed class FakeAccountLicence : IAccountLicence
{
    public LicenceSnapshot Current { get; set; } = AccountViewModelTests.Loading;
    public bool HoldsAccountLock { get; set; } = true;
    public event Action<LicenceSnapshot>? Changed;
    public int Renewals;
    public TaskCompletionSource<RenewalOutcome> Renewal { get; set; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
    public Queue<Func<DeviceSignInSession>> SignIns { get; } = new();
    public Exception? BeginThrows { get; set; }
    public Queue<SignOutResult> SignOuts { get; } = new();
    public List<bool> SignOutForces { get; } = [];

    public void Raise(LicenceSnapshot s)
    {
        Current = s;
        Changed?.Invoke(s);
    }

    public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct)
    {
        Interlocked.Increment(ref Renewals);
        return Renewal.Task;
    }

    public Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct) =>
        BeginThrows is { } e ? Task.FromException<DeviceSignInSession>(e) : Task.FromResult(SignIns.Dequeue()());

    public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct)
    {
        SignOutForces.Add(force);
        return Task.FromResult(SignOuts.Dequeue());
    }
}

/// <summary>A dispatcher stand-in: queues work until the test pumps it on its own thread.</summary>
internal sealed class QueueDispatcher
{
    private readonly ConcurrentQueue<Action> _queue = new();

    public void Post(Action action) => _queue.Enqueue(action);

    public int Pending => _queue.Count;

    public void Pump()
    {
        while (_queue.TryDequeue(out var action)) action();
    }
}

public sealed class AccountViewModelTests
{
    internal static readonly LicenceSnapshot Loading = new(false, null, null, null, LicenceTier.None, null, null, null, "loading", null, false);
    internal static readonly Uri Production = new("https://manage.corevideo.io");
    private static readonly DateTimeOffset Now = new(2026, 12, 20, 12, 0, 0, TimeSpan.Zero);
    private static readonly DateTimeOffset Expires = new(2027, 1, 19, 14, 5, 0, TimeSpan.Zero);

    internal static LicenceSnapshot Licensed(string? trialReason = null, LicenceTier tier = LicenceTier.Licensed, bool nonProduction = false) => new(
        SignedIn: true,
        Org: new OrgRef("o_AAAAAAAAAAAAAAAA", "Studio One"),
        Show: new ShowRef("s_BBBBBBBBBBBBBBBB", "Office Hours", "office-hours"),
        Kind: "venue",
        LeaseTier: tier,
        LeaseExpires: Expires,
        RenewAfter: Expires.AddDays(-29),
        LastRenewal: new RenewalOutcome(Now.AddMinutes(-5), RenewalResult.Renewed, null),
        SignedOutReason: null,
        TrialReason: trialReason,
        NonProductionOrigin: nonProduction);

    private static AccountViewModel NewVm(IAccountLicence? licence, Action<Action>? post = null, Uri? origin = null, Func<string, Task>? open = null) =>
        new(licence, origin ?? Production, post ?? (a => a()), open: open ?? (_ => Task.CompletedTask), zone: TimeZoneInfo.Utc,
            culture: CultureInfo.InvariantCulture, now: () => Now);

    [Theory]
    [InlineData("account")] [InlineData(" Account ")] [InlineData("licence")] [InlineData("license")] [InlineData("sign-in")] [InlineData("LICENCE")]
    public void Account_section_key_and_aliases_normalise(string key) =>
        Assert.Equal("account", ProductionSettingsSections.Normalize(key));

    [Fact]
    public void View_model_lines_for_licensed_trial_signed_out()
    {
        var licence = new FakeAccountLicence { Current = Licensed() };
        var vm = NewVm(licence);

        Assert.True(vm.SignedIn);
        Assert.Equal("Signed in to Studio One", vm.Headline);
        Assert.Equal("Studio One", vm.OrgName);
        Assert.Equal("Office Hours", vm.ShowName);
        Assert.Equal("CoreVideo Pro", vm.ProductLine);
        Assert.Equal("Licensed", vm.TierLine);
        Assert.Equal("Licence valid until Tue 19 Jan 2027, 14:05 (in 30 days)", vm.LeaseLine);
        Assert.Equal("Venue", vm.KindLine);
        Assert.Equal("Last check 11:55: renewed.", vm.LastRenewalLine);
        Assert.False(vm.LastRenewalProblem);
        Assert.True(vm.HoldsSeat);
        Assert.Equal("", vm.SignedOutReasonLine);
        Assert.Equal("", vm.NonProductionLine);
        Assert.True(vm.CanCheckNow);
        Assert.True(vm.CanSignOut);
        Assert.False(vm.CanSignIn);

        licence.Raise(Licensed("no-free-seats", LicenceTier.Trial));
        Assert.Equal("Trial: no free Pro seats in Studio One", vm.TierLine);
        Assert.False(vm.HoldsSeat);
        licence.Raise(Licensed("seats-over-limit", LicenceTier.Trial));
        Assert.Equal("Trial: seats over limit", vm.TierLine);
        licence.Raise(Licensed() with { Kind = "cloud" });
        Assert.Equal("Cloud", vm.KindLine);

        licence.Raise(new LicenceSnapshot(false, null, null, null, LicenceTier.None, null, null,
            new RenewalOutcome(Now, RenewalResult.SignedOut, "invalid_grant"), "invalid_grant", null, false));
        Assert.False(vm.SignedIn);
        Assert.Equal("Signed out", vm.Headline);
        Assert.Equal("Signed out at manage.corevideo.io. Sign in again.", vm.SignedOutReasonLine);
        Assert.Equal("", vm.TierLine);
        Assert.Equal("", vm.LeaseLine);
        Assert.Equal("", vm.OrgName);
        Assert.True(vm.CanSignIn);
        Assert.False(vm.CanCheckNow);
    }

    [Theory]
    [InlineData("machine-revoked", "Signed out at manage.corevideo.io. Sign in again.")]
    [InlineData("org-suspended", "Organisation suspended.")]
    [InlineData("refresh-lost", "Sign in again.")] // retired (nothing produces it since the quarantine ruling): the generic line
    [InlineData("refresh-reuse", "manage.corevideo.io ended this sign-in (credential used twice). Sign in again.")]
    [InlineData("account-unreadable", "Saved sign-in can't be read. Sign in again.")]
    [InlineData("key-missing", "Sign-in key missing. Sign in again.")]
    [InlineData("origin-changed", "Saved sign-in is for another platform address. Sign in again.")]
    [InlineData("signed-out", "")] // signed out here: the headline says it
    [InlineData("something-new", "Sign in again.")]
    [InlineData(null, "")]
    public void Signed_out_reason_sentences(string? reason, string expected) =>
        Assert.Equal(expected, AccountText.SignedOutReason(reason, "manage.corevideo.io"));

    [Fact]
    public void Loading_until_the_service_has_read_the_account_then_signed_out()
    {
        var licence = new FakeAccountLicence();
        var vm = NewVm(licence);
        Assert.Equal("Loading…", vm.Headline);
        Assert.True(vm.Loading);
        Assert.False(vm.CanSignIn);

        licence.Raise(Loading with { SignedOutReason = null });
        Assert.Equal("Signed out", vm.Headline);
        Assert.Equal("", vm.SignedOutReasonLine);
        Assert.True(vm.CanSignIn);
    }

    [Fact]
    public void Non_production_origin_is_named_and_locked_account_is_explained()
    {
        var licence = new FakeAccountLicence { Current = Licensed(nonProduction: true), HoldsAccountLock = false };
        var vm = NewVm(licence, origin: new Uri("http://127.0.0.1:8787"));
        Assert.Equal("Test platform: http://127.0.0.1:8787 (COREVIDEO_PLATFORM_URL)", vm.NonProductionLine);
        Assert.Contains("Another CoreVideo Pro on this PC is using the account", vm.ProblemLine, StringComparison.Ordinal);
    }

    [Fact]
    public void Unavailable_service_says_why_and_offers_nothing()
    {
        var vm = AccountViewModel.Unavailable("COREVIDEO_PLATFORM_URL is set but is not https://host[:port] (http only on this PC), so sign-in is off.");
        Assert.Equal("Account unavailable", vm.Headline);
        Assert.Contains("COREVIDEO_PLATFORM_URL", vm.ProblemLine, StringComparison.Ordinal);
        Assert.False(vm.CanSignIn);
        Assert.False(vm.CanCheckNow);
        // Task 11: enforcement is this build's, even with no service.
        Assert.Equal(ControlAccountState.Unavailable with { Enforcement = BuildLicencePolicy.Enforcement }, vm.ControlNode());
        Assert.Equal((false, "unavailable"), vm.TryStartRenew());
    }

    [Fact]
    public void Changed_from_a_worker_thread_updates_on_the_ui_dispatcher_only()
    {
        var ui = new QueueDispatcher();
        var licence = new FakeAccountLicence();
        var vm = NewVm(licence, ui.Post);
        var uiThread = Environment.CurrentManagedThreadId;
        var changedOn = new ConcurrentBag<int>();
        vm.PropertyChanged += (_, _) => changedOn.Add(Environment.CurrentManagedThreadId);

        Task.Run(() => licence.Raise(Licensed())).Wait(); // a worker thread, as the service raises it
        Assert.Equal("Loading…", vm.Headline); // nothing applied on the worker
        Assert.Empty(changedOn);
        Assert.Equal(1, ui.Pending);

        ui.Pump();
        Assert.Equal("Signed in to Studio One", vm.Headline);
        Assert.NotEmpty(changedOn);
        Assert.All(changedOn, id => Assert.Equal(uiThread, id));

        // The signature gate: the same snapshot again re-binds nothing.
        changedOn.Clear();
        Task.Run(() => licence.Raise(Licensed())).Wait(); // a worker thread, as the service raises it
        ui.Pump();
        Assert.Empty(changedOn);
    }

    [Fact]
    public void Control_state_account_node_has_no_secret_fields()
    {
        var licence = new FakeAccountLicence { Current = Licensed() with { PreviousSeatHeld = true, PreviousSeatHeldUntil = Expires } };
        var vm = NewVm(licence);
        var state = ControlState.Empty with { Account = vm.ControlNode() };
        var json = JsonSerializer.Serialize(state, new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.CamelCase });
        using var doc = JsonDocument.Parse(json);
        var account = doc.RootElement.GetProperty("account");

        Assert.Equal(
            new[] { "signedIn", "org", "show", "product", "kind", "tier", "leaseExpires", "renewAfter", "lastRenewal", "runningTier", "watermark", "enforcement" }.Order(),
            account.EnumerateObject().Select(p => p.Name).Order());
        Assert.Equal(new[] { "at", "outcome" }.Order(), account.GetProperty("lastRenewal").EnumerateObject().Select(p => p.Name).Order());
        Assert.Equal(new[] { "id", "name" }.Order(), account.GetProperty("org").EnumerateObject().Select(p => p.Name).Order());
        Assert.Equal("licensed", account.GetProperty("tier").GetString());
        Assert.Equal("2027-01-19T14:05:00Z", account.GetProperty("leaseExpires").GetString());
        Assert.Equal("renewed", account.GetProperty("lastRenewal").GetProperty("outcome").GetString());
        Assert.Equal("pro", account.GetProperty("product").GetString());
        // Task 11: no running licence attached, so no running tier and no core fact (absent, never assumed); this build's enforcement.
        Assert.Equal(JsonValueKind.Null, account.GetProperty("runningTier").ValueKind);
        Assert.Equal(JsonValueKind.Null, account.GetProperty("watermark").ValueKind);
        Assert.Equal(BuildLicencePolicy.Enforcement, account.GetProperty("enforcement").GetString());

        var secretName = new Regex("token|secret|credential|refresh|proof|code|key|jws|lease$|dpop", RegexOptions.IgnoreCase);
        var secretValue = new Regex(@"^[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{4,}$|dpapi:|\bcv[rde]_|^[A-Z0-9]{4}-[A-Z0-9]{4}$");
        foreach (var (name, value) in Walk(account, "account"))
        {
            Assert.DoesNotMatch(secretName, name.Split('.')[^1]);
            if (value is not null) Assert.DoesNotMatch(secretValue, value);
        }
    }

    private static IEnumerable<(string Name, string? Value)> Walk(JsonElement e, string path)
    {
        if (e.ValueKind == JsonValueKind.Object)
        {
            foreach (var p in e.EnumerateObject())
            {
                yield return ($"{path}.{p.Name}", null);
                foreach (var inner in Walk(p.Value, $"{path}.{p.Name}")) yield return inner;
            }
        }
        else if (e.ValueKind == JsonValueKind.String)
        {
            yield return (path, e.GetString());
        }
    }

    [Fact]
    public void Account_renew_action_returns_started()
    {
        var licence = new FakeAccountLicence { Current = Licensed() };
        var vm = NewVm(licence);

        var first = AccountControlNode.Renew(vm);
        Assert.True(first.Ok);
        Assert.Equal("{\"started\":true}", first.Data);
        Assert.Equal(1, licence.Renewals);
        Assert.True(vm.CheckingNow);
        Assert.False(vm.CanCheckNow);

        var second = AccountControlNode.Renew(vm);
        Assert.Equal("{\"started\":false,\"reason\":\"in-progress\"}", second.Data);
        Assert.Equal(1, licence.Renewals);

        licence.Renewal.SetResult(new RenewalOutcome(Now, RenewalResult.Renewed, null));
        SpinWait.SpinUntil(() => !vm.CheckingNow, TimeSpan.FromSeconds(5));
        Assert.False(vm.CheckingNow);

        licence.Raise(Loading);
        Assert.Equal("{\"started\":false,\"reason\":\"loading\"}", AccountControlNode.Renew(vm).Data);
        licence.Raise(Loading with { SignedOutReason = null });
        Assert.Equal("{\"started\":false,\"reason\":\"not-signed-in\"}", AccountControlNode.Renew(vm).Data);
        Assert.Equal("{\"started\":false,\"reason\":\"unavailable\"}", AccountControlNode.Renew(null).Data);
    }

    [Fact]
    public void Renew_is_registered_off_the_switcher_lease()
    {
        Assert.True(ControlActionRegistry.TryGet("account.renew", out var action));
        Assert.False(action.Switcher);
        Assert.Empty(action.Params);
        Assert.Contains("account.renew", StudioControlSurface.SupportedActionIds);
    }

    private sealed class FakeDialogs : IAccountDialogs
    {
        public bool Confirm = true;
        public Queue<SignOutRetryChoice> Choices { get; } = new();
        public List<string> Asked { get; } = [];
        public Func<DeviceSignInFlow, Task> OnSignIn { get; set; } = _ => Task.CompletedTask;

        public Task ShowSignInAsync(DeviceSignInFlow flow) => OnSignIn(flow);

        public List<(string Title, string Message)> Confirms { get; } = [];

        public Task<bool> ConfirmSignOutAsync(string title, string message)
        {
            Confirms.Add((title, message));
            return Task.FromResult(Confirm);
        }

        public Task<SignOutRetryChoice> AskAfterFailedSignOutAsync(string message)
        {
            Asked.Add(message);
            return Task.FromResult(Choices.Dequeue());
        }
    }

    [Fact]
    public async Task Sign_out_unreachable_offers_sign_out_anyway_with_the_seat_consequence()
    {
        var licence = new FakeAccountLicence { Current = Licensed() };
        licence.SignOuts.Enqueue(new SignOutResult(SignOutStatus.Unreachable, Expires, "timeout"));
        licence.SignOuts.Enqueue(new SignOutResult(SignOutStatus.SignedOut, null, null));
        var dialogs = new FakeDialogs();
        dialogs.Choices.Enqueue(SignOutRetryChoice.SignOutAnyway);
        var vm = NewVm(licence);
        vm.Dialogs = dialogs;

        await vm.SignOutCommand.ExecuteAsync(null);

        Assert.Equal([false, true], licence.SignOutForces);
        Assert.Equal(
            "Couldn't reach manage.corevideo.io. Signing out anyway leaves the seat taken until Tue 19 Jan 2027, 14:05 or an admin releases it.",
            Assert.Single(dialogs.Asked));
        Assert.Equal("Signed out of Studio One.", vm.ActionLine);
        Assert.DoesNotContain("launch", vm.ActionLine, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public async Task Sign_out_cancelled_at_the_confirm_calls_nothing()
    {
        var licence = new FakeAccountLicence { Current = Licensed() };
        var vm = NewVm(licence);
        vm.Dialogs = new FakeDialogs { Confirm = false };

        await vm.SignOutCommand.ExecuteAsync(null);

        Assert.Empty(licence.SignOutForces);
        Assert.Equal("", vm.ActionLine);
    }

    [Fact]
    public async Task Manage_opens_the_org_page_of_the_origin_in_use()
    {
        var opened = new List<string>();
        var vm = NewVm(new FakeAccountLicence { Current = Licensed() }, open: url => { opened.Add(url); return Task.CompletedTask; });
        await vm.ManageCommand.ExecuteAsync(null);
        Assert.Equal(["https://manage.corevideo.io/org"], opened);
    }

    [Theory]
    [InlineData(null, "https://manage.corevideo.io/")]
    [InlineData("  ", "https://manage.corevideo.io/")]
    [InlineData("http://127.0.0.1:8787", "http://127.0.0.1:8787/")]
    [InlineData("https://staging.example.test/", "https://staging.example.test/")]
    public void Platform_origin_override_resolves(string? setting, string expected)
    {
        Assert.Equal(expected, LicenceComposition.ResolveOrigin(setting, out var refusal)!.AbsoluteUri);
        Assert.Null(refusal);
    }

    [Theory]
    [InlineData("http://staging.example.test")]
    [InlineData("https://manage.corevideo.io/api")]
    [InlineData("https://user:pw@manage.corevideo.io")]
    [InlineData("manage.corevideo.io")]
    public void Platform_origin_override_that_is_not_an_origin_is_refused_never_production(string setting)
    {
        Assert.Null(LicenceComposition.ResolveOrigin(setting, out var refusal));
        Assert.Contains("COREVIDEO_PLATFORM_URL", refusal, StringComparison.Ordinal);
    }

    // ---- Design fix round (task-5-design-review.md, rulings M1, S1-S4, S9, S12) ----

    [Fact]
    public async Task Sign_out_confirm_names_the_org_is_tier_correct_and_names_the_next_launch_only_when_launch_is_gated()
    {
        var dialogs = new FakeDialogs { Confirm = false };
        var vm = NewVm(new FakeAccountLicence { Current = Licensed() });
        vm.Dialogs = dialogs;
        await vm.SignOutCommand.ExecuteAsync(null);

        var trial = NewVm(new FakeAccountLicence { Current = Licensed("no-free-seats", LicenceTier.Trial) });
        trial.Dialogs = dialogs;
        await trial.SignOutCommand.ExecuteAsync(null);

        // Task 10 restored the launch sentence because the gate exists. This test assembly gates only when LicenceGate.props turns the
        // gate on (#1573). A dev build (npm run app) or a release build with the gate off has no gate, so its confirm promises
        // nothing about the next launch.
        var gated = BuildLicencePolicyTests.ExpectedEnforcement() == "enforced";
        Assert.Equal(gated, BuildLicencePolicy.Enforced);
        var next = gated ? " The next launch asks you to sign in." : "";
        Assert.Equal(
            [
                ("Sign this PC out of Studio One?", "Frees this PC's seat in Studio One. Your show and Zoom meeting keep running." + next),
                ("Sign this PC out of Studio One?", "This trial PC holds no seat. Your show and Zoom meeting keep running." + next),
            ],
            dialogs.Confirms);
        Assert.Equal("Frees this PC's seat in Studio One. Your show and Zoom meeting keep running.",
            AccountText.SignOutConfirmText("Studio One", holdsSeat: true, launchGated: false));
        Assert.Equal("This trial PC holds no seat. Your show and Zoom meeting keep running.",
            AccountText.SignOutConfirmText("Studio One", holdsSeat: false, launchGated: false));
        Assert.Equal(
            "Couldn't reach manage.corevideo.io.",
            AccountText.FailedSignOut(new SignOutResult(SignOutStatus.Unreachable, Expires, "timeout"), Production, holdsSeat: false, TimeZoneInfo.Utc, CultureInfo.InvariantCulture));
    }

    [Theory]
    [InlineData("no-free-seats", "Trial: no free Pro seats in Studio One")]
    [InlineData("seats-over-limit", "Trial: seats over limit")]
    [InlineData(null, "Trial")]
    public void Trial_copy_per_reason_says_nothing_is_limited_and_never_mentions_a_watermark(string? reason, string expected)
    {
        var vm = NewVm(new FakeAccountLicence { Current = Licensed(reason, LicenceTier.Trial) });
        Assert.Equal(expected, vm.TierLine);
        Assert.False(vm.HoldsSeat);
        Assert.DoesNotContain("watermark", vm.TierLine + vm.LeaseLine, StringComparison.OrdinalIgnoreCase);
    }

    [Theory]
    [InlineData(RenewalResult.Renewed, null, false, "Last check 11:58: renewed.")]
    [InlineData(RenewalResult.Unreachable, "timeout", true, "Last check 11:58: couldn't reach manage.corevideo.io. Licence valid until Tue 19 Jan 2027, 14:05.")]
    [InlineData(RenewalResult.Quarantined, "refresh-quarantined", true, "Last check 11:58: manage.corevideo.io couldn't confirm it. Licence valid until Tue 19 Jan 2027, 14:05.")]
    [InlineData(RenewalResult.Refused, "lease-invalid", true, "Last check 11:58: the new licence couldn't be verified. Licence valid until Tue 19 Jan 2027, 14:05.")]
    [InlineData(RenewalResult.Refused, "http-429", true, "Last check 11:58: manage.corevideo.io refused the renewal. Licence valid until Tue 19 Jan 2027, 14:05.")]
    [InlineData(RenewalResult.Failed, "internal-error", true, "Last check 11:58: renewal failed on this PC. Licence valid until Tue 19 Jan 2027, 14:05.")]
    [InlineData(RenewalResult.Busy, "busy", false, "Last check 11:58: busy, retrying.")]
    public void Renewal_problems_read_as_warnings_in_plain_words(RenewalResult result, string? reason, bool problem, string expected)
    {
        var vm = NewVm(new FakeAccountLicence { Current = Licensed() with { LastRenewal = new RenewalOutcome(Now.AddMinutes(-2), result, reason) } });
        Assert.Equal(expected, vm.LastRenewalLine);
        Assert.Equal(problem, vm.LastRenewalProblem);
        if (reason is not null && reason.Contains('-')) Assert.DoesNotContain(reason, vm.LastRenewalLine, StringComparison.Ordinal); // no raw codes
        Assert.Equal("", vm.ProblemLine); // 30 days left: not yet a banner
    }

    [Fact]
    public void A_failed_check_with_the_licence_ending_soon_raises_the_banner()
    {
        var vm = NewVm(new FakeAccountLicence
        {
            Current = Licensed() with { LeaseExpires = Now.AddDays(2), LastRenewal = new RenewalOutcome(Now, RenewalResult.Unreachable, "timeout") },
        });
        Assert.Equal("Licence ends Tue 22 Dec 2026, 12:00 and the last check failed. Check this PC's internet connection.", vm.ProblemLine);
    }

    [Fact]
    public async Task Lock_held_disables_sign_in_check_now_and_sign_out_and_try_again_retakes_it()
    {
        var licence = new FakeAccountLicence
        {
            Current = Licensed() with { LastRenewal = new RenewalOutcome(Now, RenewalResult.AccountLocked, "account-locked") },
            HoldsAccountLock = false,
        };
        var vm = NewVm(licence);
        Assert.False(vm.HoldsLock);
        Assert.False(vm.CanCheckNow);
        Assert.False(vm.CanSignOut);
        Assert.False(vm.CheckNowCommand.CanExecute(null));
        Assert.False(vm.SignOutCommand.CanExecute(null));
        Assert.True(vm.ShowRetryLock);
        Assert.Equal("Another CoreVideo Pro on this PC is using the account.", vm.ProblemLine);

        licence.Raise(Loading with { SignedOutReason = null });
        Assert.False(vm.CanSignIn);
        Assert.False(vm.ShowSignInButton);

        licence.HoldsAccountLock = true;
        licence.Renewal.SetResult(new RenewalOutcome(Now, RenewalResult.NotSignedIn, "no-account"));
        await vm.RetryLockCommand.ExecuteAsync(null);
        Assert.Equal(1, licence.Renewals);
        Assert.True(vm.HoldsLock);
        Assert.True(vm.CanSignIn);
        Assert.True(vm.ShowSignInButton);
        Assert.False(vm.ShowRetryLock);
        Assert.Equal("", vm.ProblemLine);
    }

    [Fact]
    public void Sign_in_is_hidden_while_loading_or_unavailable_and_the_hint_follows_signed_out()
    {
        var loading = NewVm(new FakeAccountLicence());
        Assert.False(loading.ShowSignInButton);
        var unavailable = AccountViewModel.Unavailable("x");
        Assert.False(unavailable.ShowSignInButton);
        var signedOut = NewVm(new FakeAccountLicence { Current = Loading with { SignedOutReason = null } });
        Assert.True(signedOut.ShowSignInButton);
    }

    [Fact]
    public void Check_now_says_it_ran_even_when_nothing_else_changes()
    {
        var licence = new FakeAccountLicence { Current = Licensed() };
        var vm = NewVm(licence);
        vm.CheckNowCommand.Execute(null);
        Assert.Equal("Checking…", vm.CheckNowLabel);
        licence.Renewal.SetResult(new RenewalOutcome(Now, RenewalResult.Renewed, null));
        SpinWait.SpinUntil(() => !vm.CheckingNow, TimeSpan.FromSeconds(5));
        Assert.Equal("Check now", vm.CheckNowLabel);
        Assert.Equal("Checked just now: renewed.", vm.ActionLine);
    }
}
