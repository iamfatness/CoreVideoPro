using System.Text.Json;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// The licence service (Task 4): sign-in, the background renewal loop on a fake scheduler, the backoff, sign-out, and the rules that
/// keep it off the air (Review Focus 2 and 3). Time is the fake clock; the scheduler fires only when a test advances it.
/// </summary>
public sealed class LicenceServiceTests
{
    private const string TokenPath = "/api/machine/token";
    private const string LeasePath = "/api/machine/lease";

    [Fact]
    public async Task Sign_in_device_flow_saves_account_and_jwks_cache()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount(); // a previous machine on this PC: its key and account go first
        await using var service = rig.NewService();
        rig.Platform.DevicePolls.Enqueue("pending");
        rig.Platform.DevicePolls.Enqueue("approve");

        var flow = await service.BeginDeviceSignInAsync(CancellationToken.None);

        Assert.Null(rig.Keys.Open(old.KeyName));
        Assert.False(service.Current.SignedIn);
        Assert.Matches("^BCDF-[A-Z]{4}$", flow.UserCode);
        Assert.Equal(new Uri(FakePlatform.Origin + "/activate"), flow.VerificationUri);
        Assert.Equal(rig.Time.Now.AddSeconds(900), flow.ExpiresAt);
        Assert.DoesNotContain(flow.UserCode, flow.ToString());
        Assert.Equal("venue", rig.Platform.LastMachineInfo!["kind_hint"]!.GetValue<string>()); // the detector found no cloud

        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5)); // pending
        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5)); // approved
        var result = await flow.Completion.WaitAsync(TimeSpan.FromSeconds(10));

        Assert.Equal(SignInStatus.SignedIn, result.Status);
        var saved = rig.Saved;
        Assert.Equal("device", saved.SignedInBy);
        Assert.Equal(FakePlatform.Origin, saved.Origin);
        Assert.Equal("pro", saved.Product);
        Assert.NotEqual(old.KeyName, saved.KeyName);
        Assert.NotNull(rig.Keys.Open(saved.KeyName));
        Assert.NotNull(saved.Refresh);
        Assert.Equal(rig.Platform.Jwks.Keys, rig.Store.LoadJwksCache()!.Keys);
        Assert.Equal(1, rig.Platform.Requests("/.well-known/jwks.json"));

        var now = service.Current;
        Assert.True(now.SignedIn);
        Assert.Equal(LicenceTier.Licensed, now.LeaseTier);
        Assert.Equal(new OrgRef("o_AAAAAAAAAAAAAAAA", "Studio One"), now.Org);
        Assert.Equal("office-hours", now.Show!.Slug);
        Assert.Equal("venue", now.Kind);
        Assert.Equal(rig.Time.Now.AddDays(30).ToUnixTimeSeconds(), now.LeaseExpires!.Value.ToUnixTimeSeconds());
        Assert.False(now.NonProductionOrigin);

        // The grant's access token is cached: the first renewal needs no refresh.
        await service.RenewNowAsync(CancellationToken.None);
        Assert.Equal(0, rig.Platform.Requests(TokenPath));
        Assert.Equal(RenewalResult.Renewed, service.Current.LastRenewal!.Result);
    }

    [Fact]
    public async Task Enrol_sends_cloud_hint_only_when_detected()
    {
        await using (var rig = new LicenceRig(cloud: true))
        {
            rig.Platform.EnrolmentTokens.Add("cve_enrol-token-1");
            await using var service = rig.NewService();
            var result = await service.EnrolAsync("cve_enrol-token-1", CancellationToken.None);
            Assert.Equal(SignInStatus.SignedIn, result.Status);
            Assert.Equal("cloud", rig.Platform.LastMachineInfo!["kind_hint"]!.GetValue<string>());
            Assert.Equal("enrolment", rig.Saved.SignedInBy);
            Assert.Equal("cloud", service.Current.Kind);
        }
        await using (var rig = new LicenceRig(cloud: false))
        {
            rig.Platform.EnrolmentTokens.Add("cve_enrol-token-2");
            await using var service = rig.NewService();
            Assert.Equal(SignInStatus.SignedIn, (await service.EnrolAsync("cve_enrol-token-2", CancellationToken.None)).Status);
            Assert.Null(rig.Platform.LastMachineInfo!["kind_hint"]?.GetValue<string>()); // the server's default is cloud
            var refused = await service.EnrolAsync("cve_wrong", CancellationToken.None);
            Assert.Equal(SignInStatus.Failed, refused.Status);
            Assert.Equal("invalid_grant", refused.Reason);
        }
    }

    [Fact]
    public async Task Trial_renews_every_tick_licensed_only_after_renew_after()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount(); // a licensed venue lease: renew_after = issued + 1 day
        rig.Platform.LeaseTier = "licensed";
        await using var service = rig.NewService();
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
        service.StartBackground();

        for (var i = 0; i < 6; i++) await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(0, rig.Platform.Requests(LeasePath));

        // Past renew_after: the next tick renews, and the new lease puts renew_after a day out again.
        rig.Time.Advance(TimeSpan.FromDays(1));
        await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(1, rig.Platform.Requests(LeasePath));
        Assert.Equal(RenewalResult.Renewed, service.Current.LastRenewal!.Result);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
        Assert.Equal(1, rig.Platform.Requests("/api/machine/me"));
        Assert.Equal(1, rig.Platform.Requests("/.well-known/jwks.json"));
        for (var i = 0; i < 3; i++) await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(1, rig.Platform.Requests(LeasePath));

        // The seat goes: the next due renewal brings a trial lease, and a trial renews on every tick (a granted seat is noticed
        // within 5 min).
        rig.Platform.LeaseTier = "trial";
        rig.Time.Advance(TimeSpan.FromDays(1));
        await rig.Scheduler.AdvanceAsync(TimeSpan.Zero); // the tick that fell due during the jump
        Assert.Equal(2, rig.Platform.Requests(LeasePath));
        Assert.Equal(LicenceTier.Trial, service.Current.LeaseTier);
        Assert.Equal("no-free-seats", service.Current.TrialReason);
        await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(4, rig.Platform.Requests(LeasePath));

        // A seat is granted: the trial tick picks it up, then renewals wait for renew_after again.
        rig.Platform.LeaseTier = "licensed";
        await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(5, rig.Platform.Requests(LeasePath));
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
        Assert.Null(service.Current.TrialReason);
        await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(5, rig.Platform.Requests(LeasePath));

        // Each renewal stored its lease (through the rotation, on the stored state: the credential is the rotated one).
        Assert.Equal(rig.Platform.CurrentRefreshOf(rig.Saved.MachineId), rig.Store.ReadRefreshUnlocked(rig.Saved));
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Hanging_platform_renew_returns_within_timeout_and_loop_backs_off()
    {
        await using var rig = new LicenceRig(clientTimeout: TimeSpan.FromMinutes(5)); // only the service's own budget can end the call
        rig.SaveAccount();
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        await using var service = rig.NewService();
        service.StartBackground();
        var start = rig.Time.Now;

        var renew = service.RenewNowAsync(CancellationToken.None);
        await rig.Scheduler.WaitForPendingAsync(start + LicenceService.RenewalBudget);
        Assert.False(renew.IsCompleted);
        await rig.Scheduler.AdvanceAsync(LicenceService.RenewalBudget); // 15 s of fake time
        var outcome = await renew.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.True(rig.Time.Now - start <= TimeSpan.FromSeconds(16));
        Assert.Equal(RenewalResult.Unreachable, outcome.Result);
        Assert.Equal("timeout", outcome.Reason);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier); // the running tier is unchanged
        Assert.Equal(1, rig.Platform.Requests(TokenPath));
        var failedAt = rig.Time.Now;

        // Backoff: the next attempt at +1 min, not before.
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromSeconds(59));
        Assert.Equal(1, rig.Platform.Requests(TokenPath));
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromSeconds(1), settle: TimeSpan.FromMilliseconds(500));
        Assert.Equal(2, rig.Platform.Requests(TokenPath)); // the one allowed retry, which hangs too
        await rig.Scheduler.AdvanceAsync(LicenceService.RenewalBudget);
        Assert.Equal(failedAt + TimeSpan.FromMinutes(1) + LicenceService.RenewalBudget, service.Current.LastRenewal!.At);
        Assert.Equal(RenewalResult.Unreachable, service.Current.LastRenewal.Result);
        failedAt = rig.Time.Now;

        // Then +2 min. The credential's retry is spent, so it is quarantined without being presented: a renewal failure, not a
        // sign-out; the machine keeps its lease.
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromSeconds(119));
        Assert.Equal(failedAt, service.Current.LastRenewal!.At);
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromSeconds(1));
        Assert.Equal(failedAt + TimeSpan.FromMinutes(2), service.Current.LastRenewal!.At);
        Assert.Equal(RenewalResult.Quarantined, service.Current.LastRenewal.Result);
        Assert.Equal(RefreshRotation.Quarantined, service.Current.LastRenewal.Reason);
        Assert.True(service.Current.SignedIn);
        Assert.Null(service.Current.SignedOutReason);
        Assert.Equal(2, rig.Platform.Requests(TokenPath));
        Assert.False(rig.Platform.ReuseDetected);

        // Then +4 min.
        var quarantinedAt = rig.Time.Now;
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromSeconds(239));
        Assert.Equal(quarantinedAt, service.Current.LastRenewal!.At);
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromSeconds(1));
        Assert.Equal(quarantinedAt + TimeSpan.FromMinutes(4), service.Current.LastRenewal!.At);
    }

    [Fact]
    public async Task Expiry_while_running_changes_no_tier()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        await using var service = rig.NewService();
        var events = new List<LicenceSnapshot>();
        service.Changed += s => { lock (events) events.Add(s); };
        service.StartBackground();
        var expires = service.Current.LeaseExpires!.Value;
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);

        // The clock jumps 31 days, past the lease's expiry; the platform cannot be reached.
        rig.Platform.Down = true;
        rig.Time.Advance(TimeSpan.FromDays(31));
        Assert.True(rig.Time.Now > expires);
        await rig.Scheduler.AdvanceAsync(TimeSpan.Zero); // the tick that fell due during the jump
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromMinutes(1));
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromMinutes(2));

        Assert.NotEqual(RenewalResult.Renewed, service.Current.LastRenewal!.Result);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
        Assert.Equal(expires, service.Current.LeaseExpires);
        Assert.True(service.Current.SignedIn);
        await service.FlushEventsAsync();
        lock (events)
        {
            Assert.NotEmpty(events);
            Assert.All(events, e => Assert.Equal(LicenceTier.Licensed, e.LeaseTier));
        }

        // A renewal that answers is what changes the tier.
        rig.Platform.Down = false;
        rig.Platform.LeaseTier = "trial";
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromMinutes(4));
        Assert.Equal(RenewalResult.Renewed, service.Current.LastRenewal!.Result);
        Assert.Equal(LicenceTier.Trial, service.Current.LeaseTier);
    }

    [Fact]
    public async Task Signed_out_reason_from_invalid_grant()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Platform.Script(TokenPath, Scripted.Answer(400, """{"error":"invalid_grant"}"""));
        await using var service = rig.NewService();
        service.StartBackground();

        var outcome = await service.RenewNowAsync(CancellationToken.None);

        Assert.Equal(RenewalResult.SignedOut, outcome.Result);
        Assert.False(service.Current.SignedIn);
        Assert.Equal("invalid_grant", service.Current.SignedOutReason);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier); // the running tier does not move; the next launch decides
        Assert.True(File.Exists(Path.Combine(rig.Dir, AccountStore.AccountFileName))); // the lease file stays

        // The loop stopped: no more requests however long it runs.
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromHours(2));
        Assert.Equal(1, rig.Platform.Requests(TokenPath));
        Assert.Equal(0, rig.Platform.Requests(LeasePath));
    }

    [Fact]
    public async Task Sign_out_unreachable_offers_force_and_force_clears_locally()
    {
        await using var rig = new LicenceRig();
        var state = rig.SaveAccount();
        await using var service = rig.NewService();
        rig.Platform.Down = true;

        var result = await service.SignOutAsync(force: false, CancellationToken.None);

        Assert.Equal(SignOutStatus.Unreachable, result.Status);
        Assert.Equal(service.Current.LeaseExpires, result.LeaseExpires);
        Assert.NotNull(result.LeaseExpires);
        Assert.True(service.Current.SignedIn);
        Assert.NotNull(rig.Keys.Open(state.KeyName));
        Assert.NotNull(rig.Store.Load().State);

        var forced = await service.SignOutAsync(force: true, CancellationToken.None);

        Assert.Equal(SignOutStatus.SignedOut, forced.Status);
        Assert.Null(rig.Keys.Open(state.KeyName));
        Assert.Null(rig.Store.Load().State);
        Assert.False(File.Exists(Path.Combine(rig.Dir, AccountStore.JwksCacheFileName)));
        Assert.False(service.Current.SignedIn);
        Assert.Equal(LicenceTier.None, service.Current.LeaseTier);
        Assert.False(rig.Platform.MachineRevoked(state.MachineId)); // the seat stays taken until the lease ends or an admin frees it
    }

    [Fact]
    public async Task Sign_out_reachable_releases_the_machine()
    {
        await using var rig = new LicenceRig();
        var state = rig.SaveAccount();
        await using var service = rig.NewService();

        var result = await service.SignOutAsync(force: false, CancellationToken.None);

        Assert.Equal(SignOutStatus.SignedOut, result.Status);
        Assert.True(rig.Platform.MachineRevoked(state.MachineId));
        Assert.Null(rig.Keys.Open(state.KeyName));
        Assert.Null(rig.Store.Load().State);
        Assert.False(service.Current.SignedIn);
        Assert.Equal("signed-out", service.Current.SignedOutReason);
    }

    [Fact]
    public async Task Changed_is_raised_off_the_caller_thread()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        await using var service = rig.NewService();
        using var release = new ManualResetEventSlim(false);
        var handlerThread = -1;
        var raised = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        service.Changed += _ =>
        {
            Interlocked.CompareExchange(ref handlerThread, Environment.CurrentManagedThreadId, -1);
            raised.TrySetResult();
            release.Wait(TimeSpan.FromSeconds(10)); // a slow subscriber (a UI marshal) holds nothing up
        };

        RenewalOutcome? outcome = null;
        var callerThread = -1;
        var caller = new Thread(() =>
        {
            callerThread = Environment.CurrentManagedThreadId;
            outcome = service.RenewNowAsync(CancellationToken.None).GetAwaiter().GetResult();
        });
        caller.Start();
        Assert.True(caller.Join(TimeSpan.FromSeconds(10)), "the renewal waited on a Changed subscriber");
        Assert.Equal(RenewalResult.Renewed, outcome!.Result);

        await raised.Task.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.NotEqual(callerThread, handlerThread);
        release.Set();
    }

    [Fact]
    public async Task Second_process_cannot_take_the_lock_and_says_so()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        await using var first = rig.NewService();
        Assert.True(first.HoldsAccountLock);

        var other = new AccountStore(rig.Dir, FakeDpapi.Protect, FakeDpapi.Unprotect);
        await using var second = rig.NewService(other);

        Assert.False(second.HoldsAccountLock);
        Assert.Equal(RenewalResult.AccountLocked, second.Current.LastRenewal!.Result);
        var outcome = await second.RenewNowAsync(CancellationToken.None);
        Assert.Equal(RenewalResult.AccountLocked, outcome.Result);
        Assert.Equal(0, rig.Platform.Requests(TokenPath));
        await Assert.ThrowsAsync<AccountLockedException>(() => second.BeginDeviceSignInAsync(CancellationToken.None));
    }

    [Fact]
    public async Task Quarantined_credential_keeps_the_lease_and_says_so()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        // Both sends answered 503: the platform may have rotated, so the credential is quarantined.
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(503, "<html>bad gateway</html>"));
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(503, "<html>bad gateway</html>"));
        await using var service = rig.NewService();

        var outcome = await service.RenewNowAsync(CancellationToken.None);

        Assert.Equal(RenewalResult.Quarantined, outcome.Result);
        Assert.Equal("refresh-quarantined", outcome.Reason);
        Assert.True(service.Current.SignedIn);
        Assert.Null(service.Current.SignedOutReason);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
        Assert.True(rig.Saved.PossiblySpent);
    }

    [Fact]
    public async Task No_secret_in_snapshots_events_results_or_messages()
    {
        await using var rig = new LicenceRig();
        var seen = new List<string>();
        rig.SaveAccount();
        rig.Platform.EnrolmentTokens.Add("cve_secret-enrolment-token");
        await using var service = rig.NewService();
        service.Changed += s => { lock (seen) seen.Add(Describe(s)); };

        seen.Add(Describe(service.Current));
        seen.Add(Describe(await service.RenewNowAsync(CancellationToken.None)));
        rig.Platform.LeaseTier = "trial";
        rig.Time.Advance(TimeSpan.FromDays(2));
        seen.Add(Describe(await service.RenewNowAsync(CancellationToken.None)));
        seen.Add(Describe(await service.EnrolAsync("cve_secret-enrolment-token", CancellationToken.None)));
        seen.Add(Describe(await service.EnrolAsync("cve_another-secret-token", CancellationToken.None)));

        rig.Platform.DevicePolls.Enqueue("deny");
        var flow = await service.BeginDeviceSignInAsync(CancellationToken.None);
        seen.Add(flow.ToString()!);
        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5));
        seen.Add(Describe(await flow.Completion.WaitAsync(TimeSpan.FromSeconds(10))));

        rig.Platform.DevicePolls.Enqueue("approve");
        flow = await service.BeginDeviceSignInAsync(CancellationToken.None);
        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5));
        seen.Add(Describe(await flow.Completion.WaitAsync(TimeSpan.FromSeconds(10))));
        rig.Platform.Script(TokenPath, Scripted.Answer(400, """{"error":"invalid_grant"}"""));
        rig.Platform.ExpireAccessTokens();
        seen.Add(Describe(await service.RenewNowAsync(CancellationToken.None)));
        seen.Add(Describe(await service.SignOutAsync(force: false, CancellationToken.None)));
        seen.Add(Describe(await service.SignOutAsync(force: true, CancellationToken.None)));
        await service.FlushEventsAsync();

        var secrets = rig.Platform.Secrets.Append("cve_another-secret-token").ToList();
        Assert.NotEmpty(secrets);
        lock (seen)
        {
            Assert.True(seen.Count > 10);
            foreach (var text in seen)
            {
                foreach (var secret in secrets) Assert.DoesNotContain(secret, text, StringComparison.Ordinal);
            }
        }
    }

    private static string Describe(object value) => value + "\n" + JsonSerializer.Serialize(value, value.GetType());
}

/// <summary>A scheduler driven by the fake clock: callbacks fire, in due order, only inside <see cref="AdvanceAsync"/>.</summary>
internal sealed class FakeScheduler(FakeTime time) : ITimerScheduler
{
    private readonly object _gate = new();
    private readonly List<Entry> _entries = [];
    private long _sequence;

    public int Pending
    {
        get { lock (_gate) return _entries.Count; }
    }

    public IDisposable Schedule(TimeSpan due, Func<Task> callback)
    {
        var e = new Entry(this, time.Now + (due < TimeSpan.Zero ? TimeSpan.Zero : due), Interlocked.Increment(ref _sequence), callback);
        lock (_gate) _entries.Add(e);
        return e;
    }

    /// <summary>
    /// Moves the clock forward by <paramref name="by"/>, firing every callback that falls due (each at its own due time) and waiting
    /// up to <paramref name="settle"/> of real time for the work each one started (a hung call is left running).
    /// </summary>
    public async Task AdvanceAsync(TimeSpan by, TimeSpan? settle = null)
    {
        var target = time.Now + by;
        while (true)
        {
            Entry? next;
            lock (_gate)
            {
                next = _entries.Where(x => x.Due <= target).OrderBy(x => x.Due).ThenBy(x => x.Sequence).FirstOrDefault();
                if (next is not null) _entries.Remove(next);
            }
            if (next is null) break;
            if (next.Due > time.Now) time.Now = next.Due;
            var work = Task.Run(next.Callback);
            await Task.WhenAny(work, Task.Delay(settle ?? TimeSpan.FromSeconds(5)));
        }
        if (target > time.Now) time.Now = target;
    }

    /// <summary>Waits (real time) until some callback is scheduled, then advances.</summary>
    public async Task AdvanceWhenPendingAsync(TimeSpan by)
    {
        await WaitUntilAsync(() => Pending > 0);
        await AdvanceAsync(by);
    }

    /// <summary>Waits (real time) until a callback is scheduled for exactly <paramref name="due"/>.</summary>
    public Task WaitForPendingAsync(DateTimeOffset due) => WaitUntilAsync(() =>
    {
        lock (_gate) return _entries.Any(x => x.Due == due);
    });

    private static async Task WaitUntilAsync(Func<bool> condition)
    {
        var deadline = DateTime.UtcNow.AddSeconds(10);
        while (!condition())
        {
            if (DateTime.UtcNow > deadline) throw new TimeoutException("nothing was scheduled");
            await Task.Delay(10);
        }
    }

    private sealed class Entry(FakeScheduler owner, DateTimeOffset due, long sequence, Func<Task> callback) : IDisposable
    {
        public DateTimeOffset Due { get; } = due;
        public long Sequence { get; } = sequence;
        public Func<Task> Callback { get; } = callback;

        public void Dispose()
        {
            lock (owner._gate) owner._entries.Remove(this);
        }
    }
}

/// <summary>The service's world: fake platform, fake clock and scheduler, an in-memory key store, a temp account folder.</summary>
internal sealed class LicenceRig : IAsyncDisposable
{
    private readonly bool _cloud;
    private readonly List<LicenceService> _services = [];

    public LicenceRig(bool cloud = false, TimeSpan? clientTimeout = null)
    {
        _cloud = cloud;
        Platform = new FakePlatform(Time);
        Clock = new PlatformClock(() => Time.Now);
        Client = new PlatformClient(Platform, new Uri(FakePlatform.Origin), Clock, new DpopProofs(Clock), clientTimeout ?? TimeSpan.FromSeconds(15));
        Store = new AccountStore(Dir, FakeDpapi.Protect, FakeDpapi.Unprotect);
        Scheduler = new FakeScheduler(Time);
        Metadata = new MetadataHandler((req, _) => _cloud && req.RequestUri!.AbsolutePath == "/latest/api/token" ? MetadataHandler.Answer(200, "imds-token") : null);
    }

    public FakeTime Time { get; } = new();
    public FakePlatform Platform { get; }
    public PlatformClock Clock { get; }
    public PlatformClient Client { get; }
    public InMemoryMachineKeyStore Keys { get; } = new();
    public string Dir { get; } = Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"licence-{Guid.NewGuid():N}");
    public AccountStore Store { get; }
    public FakeScheduler Scheduler { get; }
    public MetadataHandler Metadata { get; }

    public AccountState Saved => Store.Load().State!;

    public LicenceService NewService(AccountStore? store = null)
    {
        var s = new LicenceService(store ?? Store, Keys, Client, new CloudKindDetector(Metadata, TimeSpan.FromSeconds(2)), () => Time.Now, Scheduler, random: () => 0.5);
        _services.Add(s);
        return s;
    }

    /// <summary>A signed-in machine saved to the folder (lock taken and released), with the platform's keys in the JWKS cache.</summary>
    public AccountState SaveAccount(string kind = "venue")
    {
        var key = Keys.Create();
        var (machine, refresh, _, lease) = Platform.SignIn(key, kind);
        var state = Store.WithRefresh(new AccountState(
            V: 1,
            Origin: FakePlatform.Origin,
            Issuer: FakePlatform.Origin,
            MachineId: machine,
            Org: new AccountOrg("o_AAAAAAAAAAAAAAAA", "Studio One"),
            Show: null,
            Kind: kind,
            Product: "pro",
            KeyName: key.Name,
            SignedInBy: "device",
            Lease: lease,
            Refresh: null,
            RefreshInFlight: null), refresh);
        using (Store.AcquireLock())
        {
            Store.Save(state);
            Store.SaveJwksCache(Platform.Jwks);
        }
        return state;
    }

    public async ValueTask DisposeAsync()
    {
        foreach (var s in _services) await s.DisposeAsync();
        Client.Dispose();
        Platform.Dispose();
        Metadata.Dispose();
        try { Directory.Delete(Dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
    }
}

internal static class AccountStoreTestExtensions
{
    /// <summary>Reads the stored credential for an assertion while the service holds the lock (decrypts the blob directly).</summary>
    public static string? ReadRefreshUnlocked(this AccountStore _, AccountState state) => state.Refresh is { } blob ? FakeDpapi.Unprotect(blob) : null;
}
