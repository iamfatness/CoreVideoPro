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
        var old = rig.SaveAccount(); // a previous machine on this PC: replaced only once the new account exists
        await using var service = rig.NewService();
        rig.Platform.DevicePolls.Enqueue("pending");
        rig.Platform.DevicePolls.Enqueue("approve");

        var flow = await service.BeginDeviceSignInAsync(CancellationToken.None);

        // Fix round 1 ruling: the working licence stays while the flow runs.
        Assert.NotNull(rig.Keys.Open(old.KeyName));
        Assert.Equal(old.MachineId, rig.Saved.MachineId);
        Assert.True(service.Current.SignedIn);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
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
        Assert.Null(rig.Keys.Open(old.KeyName));
        Assert.True(rig.Platform.MachineRevoked(old.MachineId)); // the old seat was freed (R42)
        Assert.False(service.Current.PreviousSeatHeld);
        Assert.NotNull(rig.Keys.Open(saved.KeyName));
        Assert.NotNull(saved.Refresh);
        Assert.Equal(rig.Platform.Jwks.Keys, rig.Store.LoadJwksCache(FakePlatform.Origin)!.Keys);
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
        var refreshes = rig.Platform.Requests(TokenPath);
        await service.RenewNowAsync(CancellationToken.None);
        Assert.Equal(refreshes, rig.Platform.Requests(TokenPath));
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
        Assert.Equal(2, rig.Platform.Requests("/api/machine/me")); // a trial's every-tick renewals skip R43 and R1 within the hour
        Assert.Equal(2, rig.Platform.Requests("/.well-known/jwks.json"));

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

    [Fact]
    public async Task Cancelled_or_failed_re_sign_in_keeps_the_previous_account_licensed()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        var refresh = rig.Store.ReadRefreshUnlocked(old);
        await using var service = rig.NewService();

        // Cancelled mid-flow.
        var flow = await service.BeginDeviceSignInAsync(CancellationToken.None);
        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5)); // one pending poll
        flow.Cancel();
        Assert.Equal(SignInStatus.Cancelled, (await flow.Completion.WaitAsync(TimeSpan.FromSeconds(10))).Status);
        AssertUntouched();

        // Denied, then expired.
        rig.Platform.DevicePolls.Enqueue("deny");
        flow = await service.BeginDeviceSignInAsync(CancellationToken.None);
        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5));
        Assert.Equal(SignInStatus.Denied, (await flow.Completion.WaitAsync(TimeSpan.FromSeconds(10))).Status);
        AssertUntouched();
        rig.Platform.DevicePolls.Enqueue("expire");
        flow = await service.BeginDeviceSignInAsync(CancellationToken.None);
        await rig.Scheduler.AdvanceWhenPendingAsync(TimeSpan.FromSeconds(5));
        Assert.Equal(SignInStatus.Expired, (await flow.Completion.WaitAsync(TimeSpan.FromSeconds(10))).Status);
        AssertUntouched();

        // A refused enrolment, and a platform that is down for R37.
        Assert.Equal(SignInStatus.Failed, (await service.EnrolAsync("cve_wrong", CancellationToken.None)).Status);
        AssertUntouched();
        rig.Platform.Down = true;
        await Assert.ThrowsAsync<PlatformException>(() => service.BeginDeviceSignInAsync(CancellationToken.None));
        rig.Platform.Down = false;
        AssertUntouched();

        // Only the old machine's key is left, and it still renews.
        Assert.Equal(1, rig.Keys.Count);
        Assert.Equal(RenewalResult.Renewed, (await service.RenewNowAsync(CancellationToken.None)).Result);
        Assert.False(rig.Platform.ReuseDetected);

        void AssertUntouched()
        {
            var saved = rig.Saved;
            Assert.Equal(old.MachineId, saved.MachineId);
            Assert.Equal(old.KeyName, saved.KeyName);
            Assert.Equal(refresh, rig.Store.ReadRefreshUnlocked(saved));
            Assert.NotNull(rig.Keys.Open(old.KeyName));
            Assert.False(rig.Platform.MachineRevoked(old.MachineId));
            Assert.True(service.Current.SignedIn);
            Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
            Assert.Null(service.Current.SignedOutReason);
        }
    }

    [Fact]
    public async Task Re_sign_in_frees_the_old_seat_only_after_the_new_account_is_saved()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Platform.EnrolmentTokens.Add("cve_enrol");
        string? storedWhenOldSignedOut = null;
        rig.Platform.Script("/api/machine/sign-out", Scripted.PassThrough(() => storedWhenOldSignedOut = rig.Store.Load().State?.MachineId));
        await using var service = rig.NewService();

        var result = await service.EnrolAsync("cve_enrol", CancellationToken.None);

        Assert.Equal(SignInStatus.SignedIn, result.Status);
        var saved = rig.Saved;
        Assert.NotEqual(old.MachineId, saved.MachineId);
        Assert.Equal(saved.MachineId, storedWhenOldSignedOut); // R42 for the old machine went after the new account was saved
        Assert.True(rig.Platform.MachineRevoked(old.MachineId));
        Assert.False(rig.Platform.MachineRevoked(saved.MachineId));
        Assert.Null(rig.Keys.Open(old.KeyName));
        Assert.False(service.Current.PreviousSeatHeld);
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Re_sign_in_with_old_sign_out_unreachable_deletes_locally_and_says_the_seat_is_held()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Platform.EnrolmentTokens.Add("cve_enrol");
        rig.Platform.Script("/api/machine/sign-out", Scripted.Answer(503, "<html>bad gateway</html>"));
        await using var service = rig.NewService();
        var oldExpires = service.Current.LeaseExpires;

        var result = await service.EnrolAsync("cve_enrol", CancellationToken.None);

        Assert.Equal(SignInStatus.SignedIn, result.Status);
        Assert.False(rig.Platform.MachineRevoked(old.MachineId));
        Assert.Null(rig.Keys.Open(old.KeyName));
        Assert.NotEqual(old.MachineId, rig.Saved.MachineId);
        Assert.True(service.Current.SignedIn);
        Assert.True(service.Current.PreviousSeatHeld);
        Assert.NotNull(oldExpires);
        Assert.Equal(oldExpires, service.Current.PreviousSeatHeldUntil);

        // The note survives renewals, and goes with a sign-out.
        Assert.Equal(RenewalResult.Renewed, (await service.RenewNowAsync(CancellationToken.None)).Result);
        Assert.True(service.Current.PreviousSeatHeld);
        await service.SignOutAsync(force: true, CancellationToken.None);
        Assert.False(service.Current.PreviousSeatHeld);
    }

    [Fact]
    public async Task Public_calls_return_before_any_store_or_key_work_on_the_caller()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        var work = new System.Collections.Concurrent.ConcurrentQueue<int>();
        var store = new AccountStore(rig.Dir,
            s => { work.Enqueue(Environment.CurrentManagedThreadId); return FakeDpapi.Protect(s); },
            s => { work.Enqueue(Environment.CurrentManagedThreadId); return FakeDpapi.Unprotect(s); });
        var keys = new RecordingKeyStore(rig.Keys, work);
        var context = new QueueingContext();
        var callerThread = -1;
        var workBeforeReturn = -1;
        var calls = new List<Task>();
        using var checksDone = new ManualResetEventSlim(false);
        using var issued = new ManualResetEventSlim(false);
        var caller = new Thread(() =>
        {
            SynchronizationContext.SetSynchronizationContext(context);
            callerThread = Environment.CurrentManagedThreadId;
            var service = rig.NewService(store, keys, initialize: false);
            var init = service.InitializeAsync(); // returns at once; the lock and the account are read on the pool
            workBeforeReturn = work.Count(id => id == callerThread);
            init.Wait(TimeSpan.FromSeconds(10)); // initialised, so no call below can defer its work behind initialisation
            calls.Add(init);
            // One at a time, so none can defer its work behind another's: each must return before touching a file, DPAPI or a key.
            void Issue(Func<Task> call)
            {
                var task = call();
                workBeforeReturn += work.Count(id => id == callerThread);
                calls.Add(task);
                try { task.Wait(TimeSpan.FromSeconds(10)); } catch (AggregateException) { }
            }
            Issue(() => service.RenewNowAsync(CancellationToken.None));
            Issue(() => service.EnrolAsync("cve_wrong", CancellationToken.None));
            Issue(() => service.BeginDeviceSignInAsync(CancellationToken.None).ContinueWith(t => { if (t.IsCompletedSuccessfully) t.Result.Cancel(); }, TaskScheduler.Default));
            Issue(() => service.SignOutAsync(force: false, CancellationToken.None));
            Issue(() => service.SignOutAsync(force: true, CancellationToken.None));
            service.StartBackground();
            workBeforeReturn += work.Count(id => id == callerThread);
            issued.Set();
            checksDone.Wait(TimeSpan.FromSeconds(90)); // keep the thread (and its id) alive until the checks are done
        });
        caller.Start();
        Assert.True(issued.Wait(TimeSpan.FromSeconds(60)));
        foreach (var call in calls)
        {
            try { await call.WaitAsync(TimeSpan.FromSeconds(10)); } catch (Exception e) when (e is not TimeoutException) { }
        }

        Assert.Equal(0, workBeforeReturn);
        Assert.NotEmpty(work); // the work did run: on the pool
        Assert.DoesNotContain(callerThread, work);
        Assert.Equal(0, context.Posts); // nothing came back to the caller's context
        checksDone.Set();
        Assert.True(caller.Join(TimeSpan.FromSeconds(10)));
    }

    [Fact]
    public async Task Renewal_that_waits_out_its_budget_behind_another_operation_is_busy_not_a_failure()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        using var unblock = new ManualResetEventSlim(true);
        var blocked = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        // A DPAPI call that stalls (a domain controller away) while a forced sign-out holds the service.
        var store = new AccountStore(rig.Dir, FakeDpapi.Protect, s =>
        {
            if (!unblock.IsSet)
            {
                blocked.TrySetResult();
                unblock.Wait(TimeSpan.FromSeconds(30));
            }
            return FakeDpapi.Unprotect(s);
        });
        await using var service = rig.NewService(store);
        service.StartBackground();

        unblock.Reset();
        var signOut = service.SignOutAsync(force: true, CancellationToken.None);
        await blocked.Task.WaitAsync(TimeSpan.FromSeconds(10));
        var renew = service.RenewNowAsync(CancellationToken.None);
        await rig.Scheduler.WaitForPendingAsync(rig.Time.Now + LicenceService.RenewalBudget);
        await rig.Scheduler.AdvanceAsync(LicenceService.RenewalBudget, settle: TimeSpan.FromMilliseconds(200));
        var outcome = await renew.WaitAsync(TimeSpan.FromSeconds(10));
        unblock.Set();
        await signOut.WaitAsync(TimeSpan.FromSeconds(10));

        Assert.Equal(RenewalResult.Busy, outcome.Result);
        Assert.Equal("busy", outcome.Reason);
        Assert.Equal(0, rig.Platform.Requests(TokenPath)); // nothing was sent
    }

    [Fact]
    public async Task Account_lock_lost_mid_run_stops_the_loop_and_says_so()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        await using var service = rig.NewService();
        rig.Platform.LeaseTier = "trial";
        Assert.Equal(RenewalResult.Renewed, (await service.RenewNowAsync(CancellationToken.None)).Result); // now a trial: every tick renews
        service.StartBackground();
        Assert.Equal(1, rig.Platform.Requests(LeasePath));

        service.ReleaseLockForTest(); // as if other code disposed the store's lock under the service

        await rig.Scheduler.AdvanceAsync(LicenceService.TickInterval);
        Assert.Equal(RenewalResult.AccountLocked, service.Current.LastRenewal!.Result);
        await rig.Scheduler.AdvanceAsync(TimeSpan.FromHours(1));
        Assert.Equal(0, rig.Scheduler.Pending); // the loop stopped rather than ticking on silently
        Assert.Equal(2, rig.Platform.Requests(LeasePath)); // the one R41 on the cached access token; its lease could not be saved
    }

    [Fact]
    public async Task Failure_after_the_new_account_is_saved_never_deletes_the_new_key()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Platform.EnrolmentTokens.Add("cve_enrol");
        // The old machine's key signs normally until the new account is saved, then CNG fails (R42's proof is the first signature
        // after the commit point).
        var keys = new FailingAfterSwitchKeyStore(rig.Keys, old, rig.Store);
        var log = new System.Collections.Concurrent.ConcurrentQueue<string>();
        await using var service = rig.NewService(keys: keys, log: log.Enqueue);

        var result = await service.EnrolAsync("cve_enrol", CancellationToken.None);

        Assert.True(keys.Threw);
        Assert.Equal(SignInStatus.SignedIn, result.Status);
        var saved = rig.Saved;
        Assert.NotEqual(old.MachineId, saved.MachineId);
        Assert.NotNull(rig.Keys.Open(saved.KeyName)); // the committed key survives
        Assert.Null(rig.Keys.Open(old.KeyName)); // the old key is still deleted
        Assert.True(service.Current.SignedIn);
        Assert.Equal(LicenceTier.Licensed, service.Current.LeaseTier);
        Assert.True(service.Current.PreviousSeatHeld); // R42 did not succeed
        Assert.False(rig.Platform.MachineRevoked(old.MachineId));
        Assert.Equal(RenewalResult.Renewed, (await service.RenewNowAsync(CancellationToken.None)).Result);

        // A fixed message, never a secret.
        Assert.NotEmpty(log);
        foreach (var line in log)
        {
            foreach (var secret in rig.Platform.Secrets) Assert.DoesNotContain(secret, line, StringComparison.Ordinal);
        }
    }

    [Fact]
    public async Task A_lock_held_by_another_process_is_retried_by_a_later_call()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        var first = rig.NewService();
        var other = new AccountStore(rig.Dir, FakeDpapi.Protect, FakeDpapi.Unprotect);
        await using var second = rig.NewService(other);
        Assert.False(second.HoldsAccountLock);
        Assert.Equal(RenewalResult.AccountLocked, (await second.RenewNowAsync(CancellationToken.None)).Result);

        await first.DisposeAsync(); // the other process exits

        Assert.Equal(RenewalResult.Renewed, (await second.RenewNowAsync(CancellationToken.None)).Result);
        Assert.True(second.HoldsAccountLock);
        Assert.True(second.Current.SignedIn);
    }

    [Fact]
    public async Task Foreign_jwks_cache_never_verifies_a_production_lease()
    {
        // Landing review C1, scenario B: a signing key cached while an override was set stays in the file after the override is
        // cleared. Tagged with the origin that served it, it is not trusted for production leases.
        await using var rig = new LicenceRig();
        rig.SaveAccount(); // the lease is signed by the fake platform's key, which is not bundled
        using (rig.Store.AcquireLock()) rig.Store.SaveJwksCache(rig.Platform.Jwks, "https://lic.example");

        await using var service = rig.NewService();

        Assert.True(service.Current.SignedIn);
        Assert.Equal(LicenceTier.None, service.Current.LeaseTier);
        Assert.Equal("lease-unknown-key", service.Current.LeaseProblem);
    }

    [Fact]
    public async Task Account_saved_under_another_origin_is_not_trusted_for_anything()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount(); // production account and production-tagged cache
        using var other = new PlatformClient(rig.Platform, new Uri("https://lic.example"), rig.Clock, new DpopProofs(rig.Clock), TimeSpan.FromSeconds(15));

        await using var service = rig.NewService(client: other);

        Assert.False(service.Current.SignedIn);
        Assert.Equal("origin-changed", service.Current.SignedOutReason);
        Assert.Equal(LicenceTier.None, service.Current.LeaseTier);
        Assert.Null(service.Current.LeaseExpires);
        Assert.True(service.Current.NonProductionOrigin);
        Assert.Equal(RenewalResult.SignedOut, (await service.RenewNowAsync(CancellationToken.None)).Result);
        Assert.Equal(0, rig.Platform.Requests(TokenPath)); // nothing sent to the other origin
    }

    [Fact]
    public async Task Launch_settles_an_interrupted_refresh_with_its_one_retry_inside_the_window()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        var refresh = rig.Store.ReadRefreshUnlocked(old);
        // The last run sent R40; the platform rotated, then the app closed before the answer was saved.
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        using (rig.Store.AcquireLock())
        {
            using var cancel = new CancellationTokenSource(TimeSpan.FromMilliseconds(300));
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() => new RefreshRotation(rig.Store, rig.Client, () => rig.Time.Now).GetAccessTokenAsync(old, rig.Keys.Open(old.KeyName)!, cancel.Token));
        }
        Assert.NotNull(rig.Saved.RefreshInFlight);
        Assert.Equal(1, rig.Platform.Spends);

        rig.Time.Advance(TimeSpan.FromSeconds(100)); // relaunched 100 s after the send
        await using var service = rig.NewService();

        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials); // the one allowed retry, same credential
        Assert.False(rig.Platform.ReuseDetected);
        Assert.False(rig.Platform.MachineRevoked(old.MachineId));
        var saved = rig.Saved;
        Assert.Null(saved.RefreshInFlight);
        Assert.False(saved.PossiblySpent);
        Assert.Equal(rig.Platform.CurrentRefreshOf(old.MachineId), rig.Store.ReadRefreshUnlocked(saved));
        Assert.True(service.Current.SignedIn);
        Assert.Null(service.Current.LastRenewal);
        Assert.Equal(RenewalResult.Renewed, (await service.RenewNowAsync(CancellationToken.None)).Result);
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Sign_out_reason_and_lease_survive_a_restart()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Platform.Script(TokenPath, Scripted.Answer(400, """{"error":"invalid_grant"}"""));
        var first = rig.NewService();
        Assert.Equal(RenewalResult.SignedOut, (await first.RenewNowAsync(CancellationToken.None)).Result);
        var running = first.Current;
        await first.DisposeAsync();

        await using var relaunched = rig.NewService();

        var now = relaunched.Current;
        Assert.False(now.SignedIn);
        Assert.Equal("invalid_grant", now.SignedOutReason);
        Assert.Equal(running.LeaseTier, now.LeaseTier); // one shape in both paths
        Assert.Equal(LicenceTier.Licensed, now.LeaseTier);
        Assert.Equal(running.LeaseExpires, now.LeaseExpires);
        Assert.Equal(running.Org, now.Org);
        Assert.Null(rig.Saved.Refresh);
        Assert.Equal("invalid_grant", rig.Saved.SignedOutReason);
    }

    [Theory]
    [InlineData("/api/machine/lease", "machine-revoked")]
    [InlineData("/api/machine/me", "org-suspended")]
    public async Task A_403_sign_out_from_R41_or_R43_drops_the_credential_like_R40(string path, string code)
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Platform.Script(path, Scripted.Answer(403, $$"""{"error":"{{code}}"}"""));
        var first = rig.NewService();

        var outcome = await first.RenewNowAsync(CancellationToken.None);

        Assert.Equal(RenewalResult.SignedOut, outcome.Result);
        Assert.Equal(code, outcome.Reason);
        Assert.Null(rig.Saved.Refresh);
        Assert.Equal(code, rig.Saved.SignedOutReason);
        await first.DisposeAsync();
        await using var relaunched = rig.NewService();
        Assert.False(relaunched.Current.SignedIn);
        Assert.Equal(code, relaunched.Current.SignedOutReason);
        Assert.Equal(RenewalResult.SignedOut, (await relaunched.RenewNowAsync(CancellationToken.None)).Result); // never presented again
        Assert.Equal(1, rig.Platform.Requests(TokenPath));
    }

    [Fact]
    public async Task Lease_problem_is_named_not_swallowed()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromDays(31)); // the venue lease ran out while the app was closed

        await using var service = rig.NewService();

        Assert.True(service.Current.SignedIn);
        Assert.Equal(LicenceTier.None, service.Current.LeaseTier);
        Assert.Equal("lease-expired", service.Current.LeaseProblem);
        rig.Platform.LeaseTier = "licensed";
        Assert.Equal(RenewalResult.Renewed, (await service.RenewNowAsync(CancellationToken.None)).Result);
        Assert.Null(service.Current.LeaseProblem);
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
    public CountingKeyStore Keys { get; } = new(new InMemoryMachineKeyStore());
    public string Dir { get; } = Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"licence-{Guid.NewGuid():N}");
    public AccountStore Store { get; }
    public FakeScheduler Scheduler { get; }
    public MetadataHandler Metadata { get; }

    public AccountState Saved => Store.Load().State!;

    /// <summary>A service, initialised (lock taken, account read) unless <paramref name="initialize"/> is false.</summary>
    public LicenceService NewService(AccountStore? store = null, IMachineKeyStore? keys = null, bool initialize = true, Action<string>? log = null, PlatformClient? client = null)
    {
        var s = new LicenceService(store ?? Store, keys ?? Keys, client ?? Client, new CloudKindDetector(Metadata, TimeSpan.FromSeconds(2)), () => Time.Now, Scheduler, random: () => 0.5, log: log);
        _services.Add(s);
        if (initialize) s.InitializeAsync().Wait(TimeSpan.FromSeconds(10));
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
            Store.SaveJwksCache(Platform.Jwks, FakePlatform.Origin);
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

/// <summary>An in-memory key store that counts the keys it holds.</summary>
internal sealed class CountingKeyStore(IMachineKeyStore inner) : IMachineKeyStore
{
    private readonly System.Collections.Concurrent.ConcurrentDictionary<string, bool> _names = new(StringComparer.Ordinal);

    public int Count => _names.Count;

    public IMachineKey Create()
    {
        var key = inner.Create();
        _names[key.Name] = true;
        return key;
    }

    public IMachineKey? Open(string name) => inner.Open(name);

    public void Delete(string name)
    {
        inner.Delete(name);
        _names.TryRemove(name, out _);
    }
}

/// <summary>Records the thread of every key operation (CNG work in production).</summary>
internal sealed class RecordingKeyStore(IMachineKeyStore inner, System.Collections.Concurrent.ConcurrentQueue<int> threads) : IMachineKeyStore
{
    public IMachineKey Create()
    {
        threads.Enqueue(Environment.CurrentManagedThreadId);
        return inner.Create();
    }

    public IMachineKey? Open(string name)
    {
        threads.Enqueue(Environment.CurrentManagedThreadId);
        return inner.Open(name);
    }

    public void Delete(string name)
    {
        threads.Enqueue(Environment.CurrentManagedThreadId);
        inner.Delete(name);
    }
}

/// <summary>A single-threaded UI-like context that never runs what is posted to it, and counts the posts.</summary>
internal sealed class QueueingContext : SynchronizationContext
{
    private int _posts;

    public int Posts => Volatile.Read(ref _posts);

    public override void Post(SendOrPostCallback d, object? state) => Interlocked.Increment(ref _posts);

    public override void Send(SendOrPostCallback d, object? state) => Interlocked.Increment(ref _posts);
}

/// <summary>
/// Hands out the old machine's key wrapped so that, once the stored account is no longer the old machine's (the new account was
/// saved), signing with it throws a CNG error.
/// </summary>
internal sealed class FailingAfterSwitchKeyStore(IMachineKeyStore inner, AccountState old, AccountStore store) : IMachineKeyStore
{
    private int _threw;

    private AccountState Old => old;

    private AccountStore Store => store;

    public bool Threw => Volatile.Read(ref _threw) != 0;

    public IMachineKey Create() => inner.Create();

    public IMachineKey? Open(string name) =>
        inner.Open(name) is { } key && name == old.KeyName ? new Failing(key, this) : inner.Open(name);

    public void Delete(string name) => inner.Delete(name);

    private sealed class Failing(IMachineKey key, FailingAfterSwitchKeyStore owner) : IMachineKey
    {
        public string Name => key.Name;
        public PublicJwk PublicJwk => key.PublicJwk;
        public string Thumbprint => key.Thumbprint;

        public byte[] SignEs256(ReadOnlySpan<byte> data)
        {
            var stored = owner.Store.Load().State?.MachineId;
            if (stored is not null && stored != owner.Old.MachineId)
            {
                Interlocked.Exchange(ref owner._threw, 1);
                throw new System.Security.Cryptography.CryptographicException("the key set does not exist");
            }
            return key.SignEs256(data);
        }
    }
}
