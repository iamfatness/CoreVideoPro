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
        Assert.Equal("Trial · watermarked", vm.RunningTierValue);
        Assert.Equal("On", vm.WatermarkValue);
        Assert.False(vm.WatermarkMismatch);
        Assert.Equal(0, clear.Calls);

        // A renewal that answers licensed: the tier improves and the watermark is cleared once.
        Task.Run(() => licence.Raise(Lease(LicenceTier.Licensed))).Wait();
        Assert.Equal(LaunchTier.Licensed, running.Tier);
        Assert.Equal(1, improved);
        Assert.Equal(1, clear.Calls);
        Assert.False(vm.TrialBarVisible);
        Assert.Equal("Licensed", vm.RunningTierValue);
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
        Assert.Equal("Off", vm.WatermarkValue);
        Assert.False(vm.WatermarkMismatch);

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
        var clock = new Clock();
        var running = New(LaunchTier.Trial, licence, clear, log, clock);
        running.ObserveOutputWatermark("on");

        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Equal(1, clear.Calls);
        Assert.Contains(log, line => line.Contains("clear failed (TimeoutException)", StringComparison.Ordinal));
        // Still marked while the clear fails: that is named, never hidden.
        Assert.Equal("on", running.WatermarkMismatch);

        clear.Next = () => Task.CompletedTask;
        // Fix round 2: the retry waits for the first back-off step (2 s after the failed attempt ended).
        running.ObserveOutputWatermark("on");
        Assert.Equal(1, clear.Calls);
        clock.At += RunningLicence.FirstRetryDelay;
        running.ObserveOutputWatermark("on");
        Assert.Equal(2, clear.Calls);
        running.ObserveOutputWatermark("off");
        running.ObserveOutputWatermark("off");
        Assert.Equal(2, clear.Calls);
        Assert.Null(running.WatermarkMismatch);
        Assert.Equal(LaunchTier.Licensed, running.Tier);
    }

    [Fact]
    public void A_clear_that_keeps_failing_backs_off_from_2_s_doubling_to_60_s_and_logs_the_first_and_every_10th_failure()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clock = new Clock();
        var attempts = new List<DateTimeOffset>();
        var clear = new FakeClear { Next = () => { attempts.Add(clock.At); return Task.FromException(new TimeoutException("core refused")); } };
        var log = new ConcurrentQueue<string>();
        var running = New(LaunchTier.Trial, licence, clear, log, clock);
        running.ObserveOutputWatermark("on");
        licence.Raise(Lease(LicenceTier.Licensed));

        // An hour of "on" snapshots every 100 ms from a core that refuses every clear.
        var end = clock.At.AddHours(1);
        while (clock.At < end)
        {
            clock.At = clock.At.AddMilliseconds(100);
            running.ObserveOutputWatermark("on");
        }

        // Spacing: 2, 4, 8, 16, 32, then 60 s (measured from the end of the failed attempt; snapshots are 100 ms apart).
        for (var i = 1; i < attempts.Count; i++)
        {
            var wanted = TimeSpan.FromSeconds(Math.Min(60, 2 * Math.Pow(2, i - 1)));
            var gap = attempts[i] - attempts[i - 1];
            Assert.True(gap >= wanted && gap < wanted + TimeSpan.FromMilliseconds(150), $"retry {i}: {gap.TotalSeconds:F1} s, wanted {wanted.TotalSeconds} s");
        }
        // 0, 2, 6, 14, 30, 62, then every 60 s to 3600: 6 + 58 = 64 attempts, not ~1,800.
        Assert.Equal(64, attempts.Count);
        Assert.Equal(64, clear.Calls);
        // It never gives up while the core says on and the PC is licensed: the last attempt is within one cap of the end.
        Assert.True(end - attempts[^1] <= TimeSpan.FromSeconds(60));
        Assert.Equal(LaunchTier.Licensed, running.Tier);
        Assert.Equal("on", running.WatermarkMismatch);

        // Logged: the 1st failure, then every 10th (10, 20, ... 60): 7 lines, the last with its count. No per-retry line beyond those.
        var failures = log.Where(line => line.Contains("clear failed", StringComparison.Ordinal)).ToList();
        Assert.Equal(7, failures.Count);
        Assert.Contains("(x1)", failures[0], StringComparison.Ordinal);
        Assert.Contains("(x60)", failures[^1], StringComparison.Ordinal);
        Assert.True(log.Count < 20, $"{log.Count} log lines in an hour");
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
        Assert.Equal("Licensed", vm.RunningTierValue); // the running tier, labelled; the saved lease is its own tile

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
            Assert.Equal("Not enforced", vm.RunningTierValue); // design review Must 4: a dev build shows the tile, saying so
            Assert.Equal("Off", vm.WatermarkValue);
            Assert.False(vm.WatermarkMismatch);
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
        Assert.True(vm.WatermarkMismatch);
        Assert.Equal("On", vm.WatermarkValue);
        Assert.Equal("Licensed", vm.RunningTierValue);
        Assert.Equal("on", vm.ControlNode().Watermark);
        Assert.Equal("licensed", vm.ControlNode().RunningTier);
        Assert.Contains(log, line => line.Contains("WATERMARK MISMATCH", StringComparison.Ordinal) && line.Contains("running licensed", StringComparison.Ordinal)
            && line.Contains("core reports on", StringComparison.Ordinal));

        running.ObserveOutputWatermark("off");
        Assert.Null(running.WatermarkMismatch);
        Assert.False(vm.WatermarkMismatch);
        Assert.Equal("Off", vm.WatermarkValue);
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
        Assert.True(vm.WatermarkMismatch);
        // The WATERMARK tile is the core's fact, never the tier's intent.
        Assert.Equal(char.ToUpperInvariant(fact[0]) + fact[1..], vm.WatermarkValue);
        Assert.Equal("Trial · watermarked", vm.RunningTierValue);
        Assert.Contains(log, line => line.Contains("WATERMARK MISMATCH", StringComparison.Ordinal) && line.Contains("running trial", StringComparison.Ordinal));

        running.ObserveOutputWatermark("on");
        Assert.Null(running.WatermarkMismatch);
        Assert.False(vm.WatermarkMismatch);
        Assert.Equal("On", vm.WatermarkValue);
    }

    [Fact]
    public void Still_marked_after_a_clear_is_one_mismatch_and_never_resent()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clear = new FakeClear();
        var clock = new Clock();
        var log = new ConcurrentQueue<string>();
        var running = New(LaunchTier.Trial, licence, clear, log, clock);
        running.ObserveOutputWatermark("on");
        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Equal(1, clear.Calls);

        running.ObserveOutputWatermark("on");
        Assert.Null(running.WatermarkMismatch);

        // Past the settle time: one lagging "on" is debounced; the next one is the mismatch.
        clock.At = clock.At + RunningLicence.ClearSettle;
        running.ObserveOutputWatermark("on");
        Assert.Null(running.WatermarkMismatch);
        running.ObserveOutputWatermark("on");
        Assert.Equal("on", running.WatermarkMismatch);

        // A core that keeps saying on (snapshots every few hundred ms for a minute): no resend, one MISMATCH line.
        for (var i = 0; i < 120; i++)
        {
            clock.At = clock.At.AddMilliseconds(500);
            running.ObserveOutputWatermark("on");
        }
        Assert.Equal(1, clear.Calls);
        Assert.Single(log, line => line.Contains("WATERMARK MISMATCH", StringComparison.Ordinal));
        Assert.Single(log, line => line.Contains("clear sent", StringComparison.Ordinal));
        Assert.DoesNotContain(log, line => line.Contains("clearing again", StringComparison.Ordinal));
        Assert.Equal("on", running.WatermarkMismatch);
    }

    [Fact]
    public void A_single_lagging_on_after_a_clear_logs_no_false_mismatch()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clock = new Clock();
        var log = new ConcurrentQueue<string>();
        var running = New(LaunchTier.Trial, licence, new FakeClear(), log, clock);
        running.ObserveOutputWatermark("on");
        licence.Raise(Lease(LicenceTier.Licensed));
        clock.At = clock.At + RunningLicence.ClearSettle + TimeSpan.FromMilliseconds(100);
        running.ObserveOutputWatermark("on");
        running.ObserveOutputWatermark("off");
        Assert.Null(running.WatermarkMismatch);
        Assert.DoesNotContain(log, line => line.Contains("mismatch", StringComparison.OrdinalIgnoreCase));
    }

    [Fact]
    public void The_supervisors_clear_failed_status_resends_on_the_next_on_snapshot()
    {
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clear = new FakeClear();
        var clock = new Clock();
        var running = New(LaunchTier.Trial, licence, clear, clock: clock);
        running.ObserveOutputWatermark("on");
        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Equal(1, clear.Calls);
        running.ObserveOutputWatermark("on");
        Assert.Equal(1, clear.Calls);

        // The supervisor's clear after an in-flight handshake failed (OutputWatermarkClearFailedStatus): the core stays marked.
        running.ReportClearFailed();
        Assert.Equal("on", running.WatermarkMismatch);
        clock.At += RunningLicence.FirstRetryDelay;
        running.ObserveOutputWatermark("on");
        Assert.Equal(2, clear.Calls);
        running.ObserveOutputWatermark("off");
        running.ObserveOutputWatermark("off");
        Assert.Equal(2, clear.Calls);
        Assert.Null(running.WatermarkMismatch);
    }

    [Fact]
    public void A_trial_lease_never_reads_as_an_ended_licence_and_the_end_date_is_the_lease_end()
    {
        var clock = new Clock { At = Expires.AddDays(1) };
        // A licensed process whose lease turned into a trial that has since expired: still the seats sentence.
        var licensed = new FakeAccountLicence { Current = Lease(LicenceTier.Licensed) };
        var running = New(LaunchTier.Licensed, licensed, new FakeClear(), clock: clock);
        licensed.Raise(Lease(LicenceTier.Trial, "no-free-seats"));
        Assert.Equal(SeatsSentence, running.Warning);
        // A trial process on its own expired trial lease: no licence ended.
        var trial = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var trialRunning = New(LaunchTier.Trial, trial, new FakeClear(), clock: clock);
        Assert.Null(trialRunning.Warning);
        // lease-expired with no LeaseEnded: the lease's own end is the date.
        licensed.Raise(Lease(LicenceTier.Licensed) with { LeaseProblem = "lease-expired", LeaseEnded = null });
        Assert.Equal("Your licence ended on 19 January 2027.", running.Warning);
    }

    [Fact]
    public void An_expired_licensed_lease_never_improves_the_tier()
    {
        var clock = new Clock { At = Expires.AddMinutes(1) };
        var licence = new FakeAccountLicence { Current = Lease(LicenceTier.Trial) };
        var clear = new FakeClear();
        var running = New(LaunchTier.Trial, licence, clear, clock: clock);
        licence.Raise(Lease(LicenceTier.Licensed));
        Assert.Equal(LaunchTier.Trial, running.Tier);
        Assert.Equal(0, clear.Calls);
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
