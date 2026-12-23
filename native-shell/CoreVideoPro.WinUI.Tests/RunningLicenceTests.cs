using System.Collections.Concurrent;
using System.Globalization;
using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Platform phase 2, Task 11: the running licence. The tier a process started with only improves (Trial to Licensed, which clears the
/// output watermark once, fire and forget, retried on the next snapshot that still says <c>on</c>); a licensed process never goes back
/// to Trial; a trial lease, an expired lease, a sign-out or a revocation while running only warns. A dev build shows nothing and
/// clears nothing. The watermark shown is the core's fact, and a mismatch with the shell's intent is logged and named.
/// </summary>
public sealed class RunningLicenceTests
{
    internal static readonly DateTimeOffset Now = new(2026, 12, 20, 12, 0, 0, TimeSpan.Zero);
    private static readonly DateTimeOffset Expires = new(2027, 1, 19, 14, 5, 0, TimeSpan.Zero);

    internal const string SeatsSentence = "Your organisation has more machines than seats. This PC will start as a trial next time.";
    internal const string RevokedSentence = "This PC was signed out at manage.corevideo.io.";

    internal static LicenceSnapshot Lease(LicenceTier tier, string? trialReason = null) =>
        AccountViewModelTests.Licensed(trialReason, tier) with { LeaseExpires = Expires, RenewAfter = Expires.AddDays(-29) };

    internal static LicenceSnapshot SignedOut(string? reason) =>
        new(false, null, null, null, LicenceTier.None, null, null, null, reason, null, false);

    /// <summary>A clear that counts its calls and completes (or fails) as the test says.</summary>
    internal sealed class FakeClear
    {
        public int Calls;
        public Func<Task> Next { get; set; } = () => Task.CompletedTask;

        public Task Run(CancellationToken ct)
        {
            Interlocked.Increment(ref Calls);
            return Next();
        }
    }

    internal sealed class Clock
    {
        public DateTimeOffset At = Now;
    }

    internal static RunningLicence New(LaunchTier tier, IAccountLicence? licence, FakeClear clear, ConcurrentQueue<string>? log = null,
        Clock? clock = null, string enforcement = "enforced") =>
        new(new LaunchLicence(tier, null), licence, clear.Run, line => log?.Enqueue(line), schedule: action => action(),
            now: () => (clock ?? new Clock()).At, zone: TimeZoneInfo.Utc, culture: CultureInfo.InvariantCulture, enforcement: enforcement);

    internal static AccountViewModel Vm(IAccountLicence licence, RunningLicence running, Action<Action>? post = null) =>
        new(licence, AccountViewModelTests.Production, post ?? (a => a()), open: _ => Task.CompletedTask, zone: TimeZoneInfo.Utc,
            culture: CultureInfo.InvariantCulture, now: () => Now, running: running);

    [Fact]
    public void Trial_to_licensed_clears_watermark_once_and_hides_trial_bar()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial, "no-free-seats") };
        var clear = new FakeClear();
        var log = new ConcurrentQueue<string>();
        var clock = new Clock();
        var running = New(LaunchTier.Trial, licence, clear, log, clock);
        var improved = 0;
        running.TierImproved += () => Interlocked.Increment(ref improved);
        var vm = Vm(licence, running);

        running.ObserveOutputWatermark("on");
        Assert.Equal(LaunchTier.Trial, running.Tier);
        Assert.True(vm.TrialBarVisible);
        Assert.False(vm.LicenceWarningVisible);
        Assert.Equal("This PC: Trial. Outputs are watermarked.", vm.RunningLine);
        Assert.Equal(0, clear.Calls);

        // A renewal that answers licensed: the tier improves and the watermark is cleared once.
        Task.Run(() => licence.Raise(Lease(LicenceTier.Licensed))).Wait();
        Assert.Equal(LaunchTier.Licensed, running.Tier);
        Assert.Equal(1, improved);
        Assert.Equal(1, clear.Calls);
        Assert.False(vm.TrialBarVisible);
        Assert.Equal("This PC: Licensed.", vm.RunningLine);
        Assert.Contains(log, line => line.Contains("licensed while running", StringComparison.Ordinal));

        // The core's next snapshots: one still marked (it lags the clear), then off. Neither clears again, and the lag is no mismatch.
        running.ObserveOutputWatermark("on");
        Assert.Null(running.WatermarkMismatch);
        running.ObserveOutputWatermark("off");
        Task.Run(() => licence.Raise(Lease(LicenceTier.Licensed))).Wait();
        clock.At = clock.At.AddMinutes(10);
        running.ObserveOutputWatermark("off");
        Assert.Equal(1, clear.Calls);
        Assert.Equal(1, improved);
        Assert.Null(running.WatermarkMismatch);
        Assert.Equal("off", running.WatermarkFact);
        Assert.Equal("", vm.WatermarkMismatchLine);

        var node = vm.ControlNode();
        Assert.Equal("licensed", node.RunningTier);
        Assert.Equal("off", node.Watermark);
        Assert.Equal("enforced", node.Enforcement);
    }

    [Fact]
    public void A_failed_clear_is_logged_and_retried_on_the_next_snapshot_that_still_says_on()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clear = new FakeClear { Next = () => Task.FromException(new TimeoutException("core did not answer")) };
        var log = new ConcurrentQueue<string>();
        var running = New(LaunchTier.Trial, licence, clear, log);
        running.ObserveOutputWatermark("on");

        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Equal(1, clear.Calls);
        Assert.Contains(log, line => line.Contains("clear failed (TimeoutException)", StringComparison.Ordinal));
        // Still marked while the clear fails: that is named, never hidden.
        Assert.Equal("on", running.WatermarkMismatch);

        clear.Next = () => Task.CompletedTask;
        running.ObserveOutputWatermark("on");
        Assert.Equal(2, clear.Calls);
        running.ObserveOutputWatermark("off");
        running.ObserveOutputWatermark("off");
        Assert.Equal(2, clear.Calls);
        Assert.Null(running.WatermarkMismatch);
        Assert.Equal(LaunchTier.Licensed, running.Tier);
    }

    [Fact]
    public void Licensed_never_returns_to_trial_while_running()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Licensed) };
        var clear = new FakeClear();
        var log = new ConcurrentQueue<string>();
        var clock = new Clock();
        var running = New(LaunchTier.Licensed, licence, clear, log, clock);
        var vm = Vm(licence, running);
        Assert.Null(running.Warning);
        Assert.False(vm.LicenceWarningVisible);

        // A renewal answers trial (seats over limit): the tier stays Licensed and only a warning appears.
        licence.Raise(Lease(LicenceTier.Trial, "seats-over-limit"));
        Assert.Equal(LaunchTier.Licensed, running.Tier);
        Assert.Equal(SeatsSentence, running.Warning);
        Assert.True(vm.LicenceWarningVisible);
        Assert.Equal($"Sign in again before your next launch. {SeatsSentence}", vm.LicenceWarningText);
        Assert.False(vm.TrialBarVisible);
        Assert.Equal("This PC: Licensed.", vm.RunningLine);

        licence.Raise(Lease(LicenceTier.Trial, "no-free-seats"));
        Assert.Equal(SeatsSentence, running.Warning);

        // The lease's end passes while running: the tier still stays; the warning names the date.
        clock.At = Expires.AddMinutes(1);
        licence.Raise(Lease(LicenceTier.Licensed) with { LastRenewal = new RenewalOutcome(clock.At, RenewalResult.Unreachable, "timeout") });
        Assert.Equal(LaunchTier.Licensed, running.Tier);
        Assert.Equal("Your licence ended on 19 January 2027.", running.Warning);

        // A licensed renewal clears the warning. Nothing ever cleared a watermark: a licensed launch has none.
        clock.At = Now;
        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Null(running.Warning);
        Assert.False(vm.LicenceWarningVisible);
        Assert.Equal(0, clear.Calls);
        Assert.Equal(LaunchTier.Licensed, running.Tier);
    }

    [Theory]
    [InlineData("invalid_grant", RevokedSentence)]
    [InlineData("machine-revoked", RevokedSentence)]
    [InlineData("revoked", RevokedSentence)]
    [InlineData("org-suspended", "Your organisation is suspended.")]
    [InlineData("refresh-lost", "CoreVideo could not confirm this PC's sign-in.")]
    [InlineData("refresh-interrupted", "CoreVideo could not confirm this PC's sign-in.")]
    [InlineData("signed-out", "")]
    public void Signed_out_while_running_keeps_tier_and_warns(string reason, string sentence)
    {
        foreach (var tier in new[] { LaunchTier.Licensed, LaunchTier.Trial })
        {
            var licence = new FakeAccountLicence { Current = Lease(tier == LaunchTier.Trial ? LicenceTier.Trial : LicenceTier.Licensed) };
            var clear = new FakeClear();
            var running = New(tier, licence, clear);
            var vm = Vm(licence, running);

            licence.Raise(SignedOut(reason));
            Assert.Equal(tier, running.Tier);
            Assert.Equal(sentence, running.Warning);
            Assert.True(vm.LicenceWarningVisible);
            Assert.Equal(sentence.Length == 0 ? "Sign in again before your next launch." : $"Sign in again before your next launch. {sentence}",
                vm.LicenceWarningText);
            Assert.Equal(tier == LaunchTier.Trial, vm.TrialBarVisible);
            Assert.Equal(0, clear.Calls);
        }
    }

    [Fact]
    public void Loading_is_not_a_sign_out()
    {
        var licence = new FakeAccountLicence { Current = SignedOut("loading") };
        var running = New(LaunchTier.Licensed, licence, new FakeClear());
        Assert.Null(running.Warning);
    }

    [Fact]
    public void Dev_build_shows_no_bar_and_never_clears()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clear = new FakeClear();
        var running = New(LaunchTier.NotEnforced, licence, clear, enforcement: "dev");
        var improved = 0;
        running.TierImproved += () => improved++;
        var vm = Vm(licence, running);

        foreach (var s in new[] { Lease(LicenceTier.Licensed), Lease(LicenceTier.Trial, "seats-over-limit"), SignedOut("invalid_grant"), SignedOut("org-suspended") })
        {
            licence.Raise(s);
            running.ObserveOutputWatermark("off");
            Assert.Equal(LaunchTier.NotEnforced, running.Tier);
            Assert.Null(running.Warning);
            Assert.False(vm.TrialBarVisible);
            Assert.False(vm.LicenceWarningVisible);
            Assert.Equal("", vm.RunningLine);
        }
        Assert.Equal(0, clear.Calls);
        Assert.Equal(0, improved);
        var node = vm.ControlNode();
        Assert.Null(node.RunningTier);
        Assert.Equal("off", node.Watermark);
        Assert.Equal("dev", node.Enforcement);
    }

    [Fact]
    public void Fact_on_while_licensed_is_reported_as_mismatch()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Licensed) };
        var log = new ConcurrentQueue<string>();
        var running = New(LaunchTier.Licensed, licence, new FakeClear(), log);
        var vm = Vm(licence, running);
        Assert.Null(running.WatermarkFact);
        Assert.Null(vm.ControlNode().Watermark); // no core fact yet: unknown, never assumed

        running.ObserveOutputWatermark("on");
        Assert.Equal("on", running.WatermarkMismatch);
        Assert.Equal("Watermark mismatch: the core reports on.", vm.WatermarkMismatchLine);
        Assert.Equal("on", vm.ControlNode().Watermark);
        Assert.Equal("licensed", vm.ControlNode().RunningTier);
        Assert.Contains(log, line => line.Contains("WATERMARK MISMATCH", StringComparison.Ordinal) && line.Contains("running licensed", StringComparison.Ordinal)
            && line.Contains("core reports on", StringComparison.Ordinal));

        running.ObserveOutputWatermark("off");
        Assert.Null(running.WatermarkMismatch);
        Assert.Equal("", vm.WatermarkMismatchLine);
    }

    [Theory]
    [InlineData("off")]
    [InlineData("unsupported")]
    [InlineData("unavailable")]
    public void Trial_without_the_mark_is_reported_as_mismatch(string fact)
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var log = new ConcurrentQueue<string>();
        var running = New(LaunchTier.Trial, licence, new FakeClear(), log);
        var vm = Vm(licence, running);

        running.ObserveOutputWatermark(fact);
        Assert.Equal(fact, running.WatermarkMismatch);
        Assert.Equal($"Watermark mismatch: the core reports {fact}.", vm.WatermarkMismatchLine);
        // The page never claims a mark the core does not report.
        Assert.Equal("This PC: Trial.", vm.RunningLine);
        Assert.Contains(log, line => line.Contains("WATERMARK MISMATCH", StringComparison.Ordinal) && line.Contains("running trial", StringComparison.Ordinal));

        running.ObserveOutputWatermark("on");
        Assert.Null(running.WatermarkMismatch);
        Assert.Equal("This PC: Trial. Outputs are watermarked.", vm.RunningLine);
    }

    [Fact]
    public void Licensed_after_trial_still_marked_past_the_settle_time_is_a_mismatch_and_retried()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clear = new FakeClear();
        var clock = new Clock();
        var running = New(LaunchTier.Trial, licence, clear, clock: clock);
        running.ObserveOutputWatermark("on");
        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Equal(1, clear.Calls);

        running.ObserveOutputWatermark("on");
        Assert.Null(running.WatermarkMismatch);
        Assert.Equal(1, clear.Calls);

        clock.At = clock.At + RunningLicence.ClearSettle;
        running.ObserveOutputWatermark("on");
        Assert.Equal("on", running.WatermarkMismatch);
        Assert.Equal(2, clear.Calls);
    }

    [Fact]
    public void Control_node_carries_the_running_tier_the_core_fact_and_this_builds_enforcement_without_secrets()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial, "no-free-seats") };
        var running = New(LaunchTier.Trial, licence, new FakeClear());
        running.ObserveOutputWatermark("on");
        var vm = Vm(licence, running);

        var state = ControlState.Empty with { Account = vm.ControlNode() };
        var json = JsonSerializer.Serialize(state, new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.CamelCase });
        using var doc = JsonDocument.Parse(json);
        var account = doc.RootElement.GetProperty("account");
        Assert.Equal(
            new[] { "signedIn", "org", "show", "product", "kind", "tier", "leaseExpires", "renewAfter", "lastRenewal", "runningTier", "watermark", "enforcement" }.Order(),
            account.EnumerateObject().Select(p => p.Name).Order());
        Assert.Equal("trial", account.GetProperty("runningTier").GetString());
        Assert.Equal("on", account.GetProperty("watermark").GetString());
        Assert.Equal("enforced", account.GetProperty("enforcement").GetString());
        Assert.Equal("trial", account.GetProperty("tier").GetString());
    }
}
