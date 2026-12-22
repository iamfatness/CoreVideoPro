using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// The refresh reuse rules (platform-api.md "Refresh client rules"; Review Focus 1). The fake platform applies the server's reuse
/// rule, so <see cref="FakePlatform.ReuseDetected"/> staying false is the proof that the client never presented a credential a third
/// time, after the window, or after replacing it.
/// </summary>
public sealed class RefreshRotationTests
{
    private const string TokenPath = "/api/machine/token";

    [Fact]
    public async Task Refresh_rotates_saves_the_new_credential_and_caches_the_access_token()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        var rotation = rig.NewRotation();

        var access = await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None);
        Assert.Contains(access, rig.Platform.Secrets);
        var saved = rig.Saved;
        Assert.Null(saved.RefreshInFlight);
        Assert.NotEqual(refresh, rig.Store.ReadRefresh(saved));
        Assert.Equal(rig.Platform.CurrentRefreshOf(state.MachineId), rig.Store.ReadRefresh(saved));

        // Cached until 60 s before it expires.
        rig.Time.Advance(TimeSpan.FromSeconds(3600 - 61));
        Assert.Equal(access, await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal(1, rig.Platform.Requests(TokenPath));
        rig.Time.Advance(TimeSpan.FromSeconds(2));
        Assert.NotEqual(access, await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal(2, rig.Platform.Requests(TokenPath));
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task In_flight_is_saved_before_the_send()
    {
        using var rig = new Rig();
        var (state, _, _) = rig.SignedIn();
        RefreshInFlight? seen = null;
        rig.Platform.Script(TokenPath, new Scripted(ScriptKind.LoseAfterAct, Before: () => seen = rig.Saved.RefreshInFlight));
        await rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None);
        Assert.Equal(new RefreshInFlight(rig.Time.Now, RetryUsed: false), seen);
    }

    [Fact]
    public async Task Lost_answer_retried_once_with_same_credential_within_110s()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        RefreshInFlight? beforeRetry = null;
        // The first answer is lost 100 s after the send (a slow reset); the retry records what was saved just before it went.
        rig.Platform.Script(TokenPath, Scripted.LoseAfterAct(() => rig.Time.Advance(TimeSpan.FromSeconds(100))));
        rig.Platform.Script(TokenPath, Scripted.PassThrough(() => beforeRetry = rig.Saved.RefreshInFlight));

        var access = await rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None);

        Assert.Contains(access, rig.Platform.Secrets);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        Assert.Equal(2, rig.Platform.Spends);
        Assert.True(beforeRetry!.RetryUsed);
        Assert.Null(rig.Saved.RefreshInFlight);
        Assert.Equal(rig.Platform.CurrentRefreshOf(state.MachineId), rig.Store.ReadRefresh(rig.Saved));
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Lost_answer_after_110s_quarantines_without_a_retry()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.LoseAfterAct(() => rig.Time.Advance(TimeSpan.FromSeconds(111))));

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        Assert.Equal("refresh-quarantined", e.Reason);
        Assert.Equal(1, rig.Platform.Presentations);
        AssertQuarantined(rig, refresh);
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Second_retry_is_never_sent()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
        rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
        var rotation = rig.NewRotation();

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        Assert.Equal("refresh-quarantined", e.Reason);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Platform.ReuseDetected);
        AssertQuarantined(rig, refresh);

        // Asked again while the platform is unreachable: the probe fails and nothing is presented.
        rig.Platform.Down = true;
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal(0, rig.Platform.RefreshRequestsWhileDown);
        Assert.Equal(2, rig.Platform.Presentations);
    }

    [Fact]
    public async Task Retry_answered_with_an_error_quarantines_and_never_presents_a_third_time_at_once()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
        rig.Platform.Script(TokenPath, Scripted.Answer(429, """{"error":"rate-limited"}"""));
        var rotation = rig.NewRotation();

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal("refresh-quarantined", e.Reason);
        AssertQuarantined(rig, refresh);
        Assert.Equal(1, rig.Platform.Presentations); // the scripted 429 never reached the credential
        Assert.Equal(2, rig.Platform.Requests(TokenPath));
    }

    [Fact]
    public async Task Crash_after_send_retry_within_110s_quarantine_after()
    {
        // Within 110 s: the next launch retries once with the same credential.
        using (var rig = new Rig())
        {
            var (state, refresh, _) = rig.SignedIn();
            await CrashAfterSend(rig, state);
            Assert.Equal(new RefreshInFlight(rig.Time.Now, false), rig.Saved.RefreshInFlight);

            rig.Time.Advance(TimeSpan.FromSeconds(100));
            var relaunched = rig.NewRotation();
            await relaunched.RecoverAfterLaunchAsync(rig.Saved, rig.Key, CancellationToken.None);

            Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
            Assert.False(rig.Platform.ReuseDetected);
            Assert.Null(rig.Saved.RefreshInFlight);
            Assert.Equal(rig.Platform.CurrentRefreshOf(state.MachineId), rig.Store.ReadRefresh(rig.Saved));
            // The recovered access token is cached: no further refresh.
            await relaunched.GetAccessTokenAsync(rig.Saved, rig.Key, CancellationToken.None);
            Assert.Equal(2, rig.Platform.Presentations);
        }

        // After 110 s: quarantined (kept, possibly spent) without being presented.
        using (var rig = new Rig())
        {
            var (state, refresh, _) = rig.SignedIn();
            await CrashAfterSend(rig, state);
            rig.Time.Advance(TimeSpan.FromSeconds(115));
            var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().RecoverAfterLaunchAsync(rig.Saved, rig.Key, CancellationToken.None));
            Assert.Equal("refresh-quarantined", e.Reason);
            Assert.Equal([refresh], rig.Platform.PresentedCredentials);
            AssertQuarantined(rig, refresh);
            Assert.False(rig.Platform.ReuseDetected);
        }

        // A crash after the retry was sent: quarantined, not presented at launch, at any age.
        using (var rig = new Rig())
        {
            var (state, refresh, _) = rig.SignedIn();
            await CrashAfterSend(rig, state);
            rig.Store.Save(rig.Saved with { RefreshInFlight = rig.Saved.RefreshInFlight! with { RetryUsed = true } });
            rig.Time.Advance(TimeSpan.FromSeconds(5));
            var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().RecoverAfterLaunchAsync(rig.Saved, rig.Key, CancellationToken.None));
            Assert.Equal("refresh-quarantined", e.Reason);
            Assert.Equal(1, rig.Platform.Presentations);
            AssertQuarantined(rig, refresh);
        }
    }

    [Fact]
    public async Task Recover_with_nothing_in_flight_sends_nothing()
    {
        using var rig = new Rig();
        var (state, _, _) = rig.SignedIn();
        await rig.NewRotation().RecoverAfterLaunchAsync(state, rig.Key, CancellationToken.None);
        Assert.Equal(0, rig.Platform.Requests(TokenPath));
    }

    [Fact]
    public async Task Late_answer_to_an_earlier_request_is_discarded()
    {
        using var rig = new Rig(TimeSpan.FromMilliseconds(300));
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct()); // the platform rotates; the answer is held past the timeout
        var rotation = rig.NewRotation();

        var access = await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None); // timeout, then the one retry
        var kept = rig.Store.ReadRefresh(rig.Saved);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);

        rig.Platform.ReleaseHung(); // the first request's answer finally arrives
        await Task.Delay(200);

        Assert.Equal(kept, rig.Store.ReadRefresh(rig.Saved));
        Assert.Equal(rig.Platform.CurrentRefreshOf(state.MachineId), kept);

        // The kept credential is the live one: the next refresh is a clean rotation, not reuse.
        rig.Time.Advance(TimeSpan.FromHours(1));
        Assert.NotEqual(access, await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.False(rig.Platform.ReuseDetected);
        Assert.Equal(3, rig.Platform.Spends);
    }

    [Fact]
    public async Task Concurrent_GetAccessToken_calls_send_one_refresh()
    {
        using var rig = new Rig();
        var (state, _, _) = rig.SignedIn();
        var rotation = rig.NewRotation();
        var gate = new ManualResetEventSlim();
        rig.Platform.Script(TokenPath, Scripted.PassThrough(() => gate.Wait(TimeSpan.FromSeconds(5))));

        var calls = Enumerable.Range(0, 8).Select(_ => Task.Run(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None))).ToArray();
        await Task.Delay(100);
        gate.Set();
        var tokens = await Task.WhenAll(calls);

        Assert.Single(tokens.Distinct());
        Assert.Equal(1, rig.Platform.Requests(TokenPath));
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Theory]
    [InlineData(400, "invalid_grant")]
    [InlineData(403, "machine-revoked")]
    [InlineData(403, "org-suspended")]
    public async Task Invalid_grant_and_403s_mean_signed_out_and_clear_the_credential(int status, string code)
    {
        using var rig = new Rig();
        var (state, _, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.Answer(status, $$"""{"error":"{{code}}"}"""));

        var e = await Assert.ThrowsAsync<SignedOutException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        Assert.Equal(code, e.Reason);
        Assert.Null(rig.Saved.Refresh);
        Assert.Null(rig.Saved.RefreshInFlight);
        Assert.Equal(state.Lease, rig.Saved.Lease); // the account (and its lease) stays; only the credential goes
    }

    /// <summary>Answers after which the platform may already have rotated (controller ruling, fix round 1): any 5xx, a 2xx the client
    /// cannot use (a field missing, a wrong token type, a body over the cap). The platform acted in each case.</summary>
    public static TheoryData<int, string> Ambiguous => new()
    {
        { 500, """{"error":"internal"}""" },
        { 502, "<html>bad gateway</html>" },
        { 503, """{"error":"not-configured"}""" },
        { 524, "" },
        { 200, """{"access_token":"a","token_type":"DPoP","expires_in":3600}""" },
        { 200, """{"access_token":"a","token_type":"Bearer","expires_in":3600,"refresh_token":"r"}""" },
        { 201, """{"access_token":"a","token_type":"DPoP","expires_in":3600,"refresh_token":"r"}""" },
        { 200, "{\"pad\":\"" + new string('x', PlatformClient.MaxAnswerBytes) + "\"}" },
    };

    [Theory]
    [MemberData(nameof(Ambiguous))]
    public async Task Ambiguous_answer_is_retried_once_with_the_same_credential(int status, string body)
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(status, body));

        var access = await rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None);

        Assert.Contains(access, rig.Platform.Secrets);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials); // the second is the platform's one allowed retry
        Assert.Equal(2, rig.Platform.Spends);
        Assert.False(rig.Platform.ReuseDetected);
        Assert.Null(rig.Saved.RefreshInFlight);
        Assert.Equal(rig.Platform.CurrentRefreshOf(state.MachineId), rig.Store.ReadRefresh(rig.Saved));
    }

    [Theory]
    [MemberData(nameof(Ambiguous))]
    public async Task Ambiguous_answer_twice_quarantines_the_credential(int status, string body)
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(status, body));
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(status, body));
        var rotation = rig.NewRotation();

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        Assert.Equal("refresh-quarantined", e.Reason);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Platform.ReuseDetected);
        AssertQuarantined(rig, refresh);
        rig.Platform.Down = true;
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal(2, rig.Platform.Presentations);
        Assert.Equal(0, rig.Platform.RefreshRequestsWhileDown);
    }

    [Fact]
    public async Task Ambiguous_then_lost_and_lost_then_ambiguous_quarantine()
    {
        using (var rig = new Rig())
        {
            var (state, refresh, _) = rig.SignedIn();
            rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(502, ""));
            rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
            await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
            Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
            AssertQuarantined(rig, refresh);
            Assert.False(rig.Platform.ReuseDetected);
        }
        using (var rig = new Rig())
        {
            var (state, refresh, _) = rig.SignedIn();
            rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
            rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(200, "{}"));
            await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
            Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
            AssertQuarantined(rig, refresh);
            Assert.False(rig.Platform.ReuseDetected);
        }
    }

    [Fact]
    public async Task Recovered_retry_answered_ambiguously_quarantines_without_reuse()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        await CrashAfterSend(rig, state);
        rig.Time.Advance(TimeSpan.FromSeconds(60));
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(500, """{"error":"internal"}"""));

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().RecoverAfterLaunchAsync(rig.Saved, rig.Key, CancellationToken.None));

        Assert.Equal("refresh-quarantined", e.Reason);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Platform.ReuseDetected);
        AssertQuarantined(rig, refresh);
    }

    [Theory]
    [InlineData(429, """{"error":"rate-limited"}""")]
    [InlineData(400, """{"error":"invalid_request"}""")]
    [InlineData(400, """{"error":"unsupported_grant_type"}""")]
    [InlineData(409, """{"error":"conflict"}""")]
    public async Task Refusals_before_rotation_keep_the_credential(int status, string body)
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.Answer(status, body)); // the Worker refuses before rotate(): nothing spent
        var rotation = rig.NewRotation();

        var e = await Assert.ThrowsAsync<PlatformException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal(status, e.Status);
        Assert.Equal(1, rig.Platform.Requests(TokenPath)); // no retry
        Assert.Equal(refresh, rig.Store.ReadRefresh(rig.Saved));
        Assert.Null(rig.Saved.RefreshInFlight);

        await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None);
        Assert.Equal([refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Retry_is_abandoned_before_the_platform_window_closes()
    {
        // The first answer is lost 110 s after the send (the edge of the client window); the retry black-holes. The client gives up
        // on it at send + 115 s, so a retry still stuck in connect by then never reaches the platform past its 120 s.
        using var rig = new Rig(TimeSpan.FromSeconds(15));
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.LoseAfterAct(() => rig.Time.Advance(TimeSpan.FromSeconds(110))));
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        var sw = System.Diagnostics.Stopwatch.StartNew();

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        Assert.Equal("refresh-quarantined", e.Reason);
        Assert.InRange(sw.Elapsed, TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(10)); // 115 - 110 = 5 s, not the 15 s call timeout
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        AssertQuarantined(rig, refresh);
    }

    // ---- quarantine (fix round 2 ruling) ---------------------------------------------------------------------------------------

    [Fact]
    public async Task Outage_then_recovery_the_machine_survives()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        var rotation = rig.NewRotation();
        rig.Platform.Down = true; // the edge answers 503 before the Worker: nothing is rotated

        var e = await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal("refresh-quarantined", e.Reason);
        Assert.Equal(2, rig.Platform.RefreshRequestsWhileDown); // the send and its one retry
        Assert.Equal(0, rig.Platform.Presentations);
        AssertQuarantined(rig, refresh);

        // Still down: every later attempt is probed and refused before any R40.
        for (var i = 0; i < 3; i++)
        {
            rig.Time.Advance(TimeSpan.FromMinutes(1));
            await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        }
        Assert.Equal(2, rig.Platform.RefreshRequestsWhileDown);
        Assert.Equal(3, rig.Platform.Requests("/healthz"));

        // Back: one probe, one presentation, a clean rotation, the quarantine cleared.
        rig.Platform.Down = false;
        var access = await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None);
        Assert.Contains(access, rig.Platform.Secrets);
        Assert.Equal([refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Platform.ReuseDetected);
        Assert.False(rig.Saved.PossiblySpent);
        Assert.Null(rig.Saved.RefreshInFlight);
        Assert.Equal(rig.Platform.CurrentRefreshOf(state.MachineId), rig.Store.ReadRefresh(rig.Saved));
    }

    [Fact]
    public async Task Rotated_then_5xx_twice_then_recovery_is_reuse_and_signs_out()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(502, ""));
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(502, ""));
        var rotation = rig.NewRotation();
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal(2, rig.Platform.Spends); // the platform did rotate, twice (send and graceful retry)

        rig.Time.Advance(TimeSpan.FromMinutes(5));
        var e = await Assert.ThrowsAsync<SignedOutException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        Assert.Equal("refresh-reuse", e.Reason);
        Assert.Equal([refresh, refresh, refresh], rig.Platform.PresentedCredentials); // one later presentation, after one probe
        Assert.Equal(1, rig.Platform.Requests("/healthz"));
        Assert.True(rig.Platform.ReuseDetected);
        Assert.True(rig.Platform.MachineRevoked(state.MachineId));
        Assert.Null(rig.Saved.Refresh);
        Assert.False(rig.Saved.PossiblySpent);
        Assert.Null(rig.Saved.RefreshInFlight);
    }

    [Fact]
    public async Task Quarantined_presentation_answered_ambiguously_waits_for_the_next_probe()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        var rotation = rig.NewRotation();
        rig.Platform.Down = true;
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        rig.Platform.Down = false;

        // The probe answers, the presentation does not: stay quarantined, no second presentation in the same attempt.
        rig.Platform.Script(TokenPath, Scripted.ActThenAnswer(503, """{"error":"not-configured"}"""));
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        Assert.Equal([refresh], rig.Platform.PresentedCredentials);
        Assert.Equal(1, rig.Platform.Requests("/healthz"));
        Assert.True(rig.Saved.PossiblySpent);

        // The next attempt probes again, then presents once: inside the platform's window that is its allowed retry.
        rig.Time.Advance(TimeSpan.FromSeconds(30));
        await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None);
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        Assert.Equal(2, rig.Platform.Requests("/healthz"));
        Assert.False(rig.Platform.ReuseDetected);
        Assert.False(rig.Saved.PossiblySpent);
    }

    [Fact]
    public async Task Quarantine_survives_a_restart()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        rig.Platform.Down = true;
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));

        // Relaunch while still down: launch recovery presents nothing, and neither does the first refresh.
        var relaunched = rig.NewRotation();
        await relaunched.RecoverAfterLaunchAsync(rig.Saved, rig.Key, CancellationToken.None);
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => relaunched.GetAccessTokenAsync(rig.Saved, rig.Key, CancellationToken.None));
        Assert.Equal(2, rig.Platform.RefreshRequestsWhileDown);
        AssertQuarantined(rig, refresh);

        rig.Platform.Down = false;
        await relaunched.RecoverAfterLaunchAsync(rig.Saved, rig.Key, CancellationToken.None); // still nothing at launch
        Assert.Equal(0, rig.Platform.Presentations);
        await relaunched.GetAccessTokenAsync(rig.Saved, rig.Key, CancellationToken.None);
        Assert.Equal([refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Saved.PossiblySpent);
    }

    [Fact]
    public async Task Quarantined_credential_answered_with_a_4xx_stays_quarantined()
    {
        using var rig = new Rig();
        var (state, refresh, _) = rig.SignedIn();
        var rotation = rig.NewRotation();
        rig.Platform.Down = true;
        await Assert.ThrowsAsync<PlatformUnavailableException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        rig.Platform.Down = false;
        rig.Platform.Script(TokenPath, Scripted.Answer(429, """{"error":"rate-limited"}"""));

        Assert.Equal(429, (await Assert.ThrowsAsync<PlatformException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None))).Status);
        AssertQuarantined(rig, refresh);
    }

    private static void AssertQuarantined(Rig rig, string refresh)
    {
        Assert.True(rig.Saved.PossiblySpent);
        Assert.Null(rig.Saved.RefreshInFlight);
        Assert.Equal(refresh, rig.Store.ReadRefresh(rig.Saved));
    }

    [Fact]
    public async Task Two_rotations_over_one_store_never_send_R40_at_once()
    {
        using var rig = new Rig();
        var (state, _, _) = rig.SignedIn();
        var a = rig.NewRotation();
        var b = rig.NewRotation();
        var inFlight = 0;
        var overlap = false;
        void Enter()
        {
            if (Interlocked.Increment(ref inFlight) > 1) overlap = true;
            Thread.Sleep(150);
            Interlocked.Decrement(ref inFlight);
        }
        rig.Platform.Script(TokenPath, Scripted.PassThrough(Enter));
        rig.Platform.Script(TokenPath, Scripted.PassThrough(Enter));

        await Task.WhenAll(
            Task.Run(() => a.GetAccessTokenAsync(state, rig.Key, CancellationToken.None)),
            Task.Run(() => b.GetAccessTokenAsync(state, rig.Key, CancellationToken.None)));

        Assert.False(overlap);
        Assert.Equal(2, rig.Platform.PresentedCredentials.Distinct().Count()); // each presented the credential then current
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Expired_access_token_401_invalid_token_refreshes_then_retries_once()
    {
        using var rig = new Rig();
        var (state, _, access) = rig.SignedIn();
        var rotation = rig.NewRotation();
        rotation.UseAccessToken(state.MachineId, access, 3600);
        rig.Platform.ExpireAccessTokens();

        var lease = await rotation.CallWithAccessAsync(state, rig.Key, (token, ct) => rig.Client.RenewLeaseAsync(rig.Key, token, ct), CancellationToken.None);

        Assert.Equal("trial", lease.Tier);
        Assert.Equal(2, rig.Platform.Requests("/api/machine/lease"));
        Assert.Equal(1, rig.Platform.Requests(TokenPath));

        // A second 401 after the refresh is not retried again.
        rig.Platform.ExpireAccessTokens();
        rig.Platform.Script("/api/machine/lease", Scripted.Answer(401, """{"error":"invalid_token"}"""));
        rig.Platform.Script("/api/machine/lease", Scripted.Answer(401, """{"error":"invalid_token"}"""));
        var e = await Assert.ThrowsAsync<PlatformException>(() =>
            rotation.CallWithAccessAsync(state, rig.Key, (token, ct) => rig.Client.RenewLeaseAsync(rig.Key, token, ct), CancellationToken.None));
        Assert.Equal("invalid_token", e.Code);
        Assert.Equal(4, rig.Platform.Requests("/api/machine/lease"));
        Assert.Equal(2, rig.Platform.Requests(TokenPath));
    }

    [Fact]
    public async Task Without_the_account_lock_nothing_is_read_or_sent()
    {
        using var rig = new Rig(takeLock: false);
        var (state, refresh, _) = rig.SignedIn();
        var rotation = rig.NewRotation();

        await Assert.ThrowsAsync<AccountLockedException>(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
        rig.Platform.ExpireAccessTokens();
        await Assert.ThrowsAsync<AccountLockedException>(() => rotation.RecoverAfterLaunchAsync(state with { RefreshInFlight = new(rig.Time.Now, false) }, rig.Key, CancellationToken.None));
        await Assert.ThrowsAsync<AccountLockedException>(() => rotation.UpdateAccountAsync(s => s, CancellationToken.None));

        Assert.Equal(0, rig.Platform.Requests(TokenPath));
        using (rig.Store.AcquireLock()) Assert.Equal(refresh, rig.Store.ReadRefresh(rig.Saved));
    }

    [Fact]
    public async Task Account_updates_go_through_the_rotation_and_keep_the_credential()
    {
        using var rig = new Rig();
        var (state, _, _) = rig.SignedIn();
        var rotation = rig.NewRotation();
        await rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None);
        var rotated = rig.Store.ReadRefresh(rig.Saved);

        // A caller holding the stale sign-in state writes a new lease: the rotated credential survives.
        await rotation.UpdateAccountAsync(s => s with { Lease = "new.lease.jws" }, CancellationToken.None);
        Assert.Equal("new.lease.jws", rig.Saved.Lease);
        Assert.Equal(rotated, rig.Store.ReadRefresh(rig.Saved));
        await Assert.ThrowsAsync<InvalidOperationException>(() => rotation.UpdateAccountAsync(s => s with { Refresh = null }, CancellationToken.None));
        await Assert.ThrowsAsync<InvalidOperationException>(() => rotation.UpdateAccountAsync(s => s with { PossiblySpent = true }, CancellationToken.None));

        // possibly_spent is stored, and an account file without it reads as false.
        rig.Store.Save(rig.Saved with { PossiblySpent = true });
        Assert.True(rig.Saved.PossiblySpent);
        Assert.Contains("\"possibly_spent\": true", File.ReadAllText(Path.Combine(rig.Dir, "account.json")));
        rig.Store.Save(rig.Saved with { PossiblySpent = false });
        var text = File.ReadAllText(Path.Combine(rig.Dir, "account.json")).Replace("\"possibly_spent\": false", "\"unused\": 0");
        File.WriteAllText(Path.Combine(rig.Dir, "account.json"), text);
        Assert.False(rig.Saved.PossiblySpent);
    }

    [Fact]
    public async Task No_secret_in_exception_messages()
    {
        var thrown = new List<Exception>();
        var printed = new List<string>();
        var secrets = new List<string>();

        async Task Catch(Func<Task> f)
        {
            try { await f(); }
            catch (Exception e) { thrown.Add(e); }
        }

        using (var rig = new Rig(TimeSpan.FromMilliseconds(300)))
        {
            rig.Platform.EnrolmentTokens.Add("cve_enrolment-SECRET-token");
            var (state, _, access) = rig.SignedIn();
            var rotation = rig.NewRotation();

            // Records that carry secrets print redacted.
            var code = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", MachineInfo.ForThisMachine("venue"), CancellationToken.None);
            rig.Platform.DevicePolls.Enqueue("approve");
            var granted = await rig.Client.PollDeviceTokenAsync(rig.Key, code.DeviceCode, CancellationToken.None);
            var grant = await rig.Client.EnrolAsync(rig.Key, "cve_enrolment-SECRET-token", MachineInfo.ForThisMachine(null), CancellationToken.None);
            var refreshed = await rig.Client.RefreshOnceAsync(rig.Key, rig.Store.ReadRefresh(state)!, CancellationToken.None);
            var lease = await rig.Client.RenewLeaseAsync(rig.Key, access, CancellationToken.None);
            printed.AddRange([code.ToString(), granted.ToString(), grant.ToString(), refreshed.ToString(), lease.ToString(), rig.Saved.ToString()]);

            // Every failure path.
            await Catch(() => rig.Client.EnrolAsync(rig.Key, "cve_wrong-SECRET", MachineInfo.ForThisMachine(null), CancellationToken.None));
            await Catch(() => rig.Client.RefreshOnceAsync(rig.Key, "cvr_presented-SECRET-credential", CancellationToken.None));
            rig.Platform.Script(TokenPath, Scripted.Answer(400, """{"error":"invalid_grant"}"""));
            await Catch(() => rotation.GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
            rig.Platform.Script("/api/machine/me", Scripted.Answer(200, """{"machine":"cvr_echoed-SECRET"}"""));
            await Catch(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None));
            rig.Platform.Script("/api/machine/me", Scripted.Answer(500, """{"error":"at.echoed-SECRET"}"""));
            await Catch(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None));
            rig.Platform.Script("/api/machine/me", Scripted.HangAfterAct());
            await Catch(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None));
            rig.Platform.Script("/api/machine/me", Scripted.LoseAfterAct());
            await Catch(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None));
            var failed = await rig.Client.PollDeviceTokenAsync(rig.Key, "cvd_unknown-SECRET-device-code", CancellationToken.None);
            printed.Add(failed.ToString());

            secrets.AddRange(rig.Platform.Secrets);
            secrets.AddRange(["cve_wrong-SECRET", "cvr_presented-SECRET-credential", "cvd_unknown-SECRET-device-code", "SECRET"]);
            secrets.Add(rig.Store.ReadRefresh(rig.Saved) ?? "unused-placeholder");
        }

        using (var rig = new Rig())
        {
            var (state, _, _) = rig.SignedIn();
            rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
            rig.Platform.Script(TokenPath, Scripted.LoseAfterAct());
            await Catch(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, CancellationToken.None));
            secrets.AddRange(rig.Platform.Secrets);
        }

        Assert.True(thrown.Count >= 8, $"only {thrown.Count} exceptions");
        Assert.Contains(thrown, e => e is SignedOutException);
        Assert.Contains(thrown, e => e is PlatformException { Transport: true });
        foreach (var text in thrown.Select(e => e.ToString()).Concat(printed))
        {
            foreach (var secret in secrets.Where(s => s.Length >= 6)) Assert.DoesNotContain(secret, text);
        }
    }

    /// <summary>The app sends R40 and dies before the answer is saved: the platform rotated, the in-flight mark is on disk.</summary>
    private static async Task CrashAfterSend(Rig rig, AccountState state)
    {
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        using var cts = new CancellationTokenSource(TimeSpan.FromMilliseconds(200));
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => rig.NewRotation().GetAccessTokenAsync(state, rig.Key, cts.Token));
        Assert.Equal(1, rig.Platform.Spends);
    }
}
