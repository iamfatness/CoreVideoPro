using System.Text.Json;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>One machine, one fake platform, one client, one locked account store in a temp folder.</summary>
internal sealed class Rig : IDisposable
{
    public FakeTime Time { get; } = new();
    public FakePlatform Platform { get; }
    public IMachineKey Key { get; } = new InMemoryMachineKeyStore().Create();
    public PlatformClock Clock { get; }
    public PlatformClient Client { get; }
    public string Dir { get; } = Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"platform-{Guid.NewGuid():N}");
    public AccountStore Store { get; }
    private IDisposable? _lock;

    public Rig(TimeSpan? timeout = null, bool takeLock = true)
    {
        Platform = new FakePlatform(Time);
        Clock = new PlatformClock(() => Time.Now);
        Client = new PlatformClient(Platform, new Uri(FakePlatform.Origin), Clock, new DpopProofs(Clock), timeout ?? TimeSpan.FromSeconds(15));
        Store = new AccountStore(Dir, FakeDpapi.Protect, FakeDpapi.Unprotect);
        if (takeLock) _lock = Store.AcquireLock();
    }

    public RefreshRotation NewRotation() => new(Store, Client, () => Time.Now);

    /// <summary>A signed-in machine saved to the store, as after a device sign-in.</summary>
    public (AccountState State, string Refresh, string Access) SignedIn(string kind = "venue")
    {
        var (machine, refresh, access, lease) = Platform.SignIn(Key, kind);
        var state = Store.WithRefresh(new AccountState(
            V: 1,
            Origin: FakePlatform.Origin,
            Issuer: FakePlatform.Origin,
            MachineId: machine,
            Org: new AccountOrg("o_AAAAAAAAAAAAAAAA", "Studio One"),
            Show: null,
            Kind: kind,
            Product: "pro",
            KeyName: Key.Name,
            SignedInBy: "device",
            Lease: lease,
            Refresh: null,
            RefreshInFlight: null), refresh);
        var held = _lock;
        if (held is null) _lock = Store.AcquireLock();
        Store.Save(state);
        if (held is null)
        {
            _lock!.Dispose();
            _lock = null;
        }
        return (state, refresh, access);
    }

    public AccountState Saved => Store.Load().State!;

    public void Dispose()
    {
        _lock?.Dispose();
        Client.Dispose();
        Platform.Dispose();
        try { Directory.Delete(Dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
    }
}

public sealed class PlatformClientTests
{
    private static readonly MachineInfo Info = new("Studio PC", "Windows 26300", "venue");

    [Fact]
    public async Task Device_flow_pending_slowdown_granted()
    {
        using var rig = new Rig();
        var code = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", Info, CancellationToken.None);
        Assert.Equal(900, code.ExpiresIn);
        Assert.Equal(5, code.Interval);
        Assert.Equal(new Uri(FakePlatform.Origin + "/activate"), code.VerificationUri);
        Assert.Equal("Studio PC", rig.Platform.LastMachineInfo!["name"]!.GetValue<string>());

        rig.Platform.DevicePolls.Enqueue("pending");
        rig.Platform.DevicePolls.Enqueue("slow_down");
        rig.Platform.DevicePolls.Enqueue("approve");
        Assert.IsType<DevicePoll.Pending>(await rig.Client.PollDeviceTokenAsync(rig.Key, code.DeviceCode, CancellationToken.None));
        Assert.IsType<DevicePoll.SlowDown>(await rig.Client.PollDeviceTokenAsync(rig.Key, code.DeviceCode, CancellationToken.None));

        // The loop: the third outcome (approve) after waits of 5 s; and the whole flow again with slow_down adding 5 s.
        var granted = Assert.IsType<DevicePoll.Granted>(await rig.Client.PollDeviceTokenAsync(rig.Key, code.DeviceCode, CancellationToken.None));
        Assert.StartsWith("m_", granted.Grant.MachineId);
        Assert.Contains(granted.Grant.Lease, rig.Platform.Secrets); // verbatim
        var claims = LeaseVerifier.Verify(granted.Grant.Lease, rig.Platform.Jwks, FakePlatform.Origin, rig.Time.Now.ToUnixTimeSeconds(), rig.Key.Thumbprint);
        Assert.Equal(granted.Grant.MachineId, claims.Machine);

        var code2 = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", Info, CancellationToken.None);
        rig.Platform.DevicePolls.Enqueue("pending");
        rig.Platform.DevicePolls.Enqueue("slow_down");
        rig.Platform.DevicePolls.Enqueue("pending");
        rig.Platform.DevicePolls.Enqueue("approve");
        var waits = new List<TimeSpan>();
        var done = await rig.Client.PollUntilDoneAsync(rig.Key, code2, (d, _) => { waits.Add(d); return Task.CompletedTask; }, CancellationToken.None);
        Assert.IsType<DevicePoll.Granted>(done);
        Assert.Equal([5, 5, 10, 10], waits.Select(w => w.TotalSeconds));
    }

    [Fact]
    public async Task Device_flow_denied_expired_are_terminal()
    {
        using var rig = new Rig();
        var code = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", Info, CancellationToken.None);
        rig.Platform.DevicePolls.Enqueue("deny");
        var polls = 0;
        var denied = await rig.Client.PollUntilDoneAsync(rig.Key, code, (_, _) => { polls++; return Task.CompletedTask; }, CancellationToken.None);
        Assert.IsType<DevicePoll.Denied>(denied);
        Assert.Equal(1, polls);

        var code2 = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", Info, CancellationToken.None);
        rig.Platform.DevicePolls.Enqueue("expire");
        Assert.IsType<DevicePoll.Expired>(await rig.Client.PollUntilDoneAsync(rig.Key, code2, (_, _) => Task.CompletedTask, CancellationToken.None));

        // Never approved: the loop stops at expires_in without polling past it.
        var code3 = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", Info, CancellationToken.None);
        var before = rig.Platform.Requests("/api/device/token");
        Assert.IsType<DevicePoll.Expired>(await rig.Client.PollUntilDoneAsync(rig.Key, code3, (_, _) => Task.CompletedTask, CancellationToken.None));
        Assert.Equal(900 / 5, rig.Platform.Requests("/api/device/token") - before);

        // A key other than the code's is refused and terminal.
        var other = new InMemoryMachineKeyStore().Create();
        var failed = Assert.IsType<DevicePoll.Failed>(await rig.Client.PollDeviceTokenAsync(other, code3.DeviceCode, CancellationToken.None));
        Assert.Equal("invalid_dpop_proof", failed.Error.Code);
    }

    [Fact]
    public async Task Enrol_sends_kind_hint_and_returns_grant()
    {
        using var rig = new Rig();
        rig.Platform.EnrolmentTokens.Add("cve_enrolment-token-secret");
        var grant = await rig.Client.EnrolAsync(rig.Key, "cve_enrolment-token-secret", Info, CancellationToken.None);
        Assert.Equal("venue", rig.Platform.LastMachineInfo!["kind_hint"]!.GetValue<string>());
        Assert.Equal("Windows 26300", rig.Platform.LastMachineInfo!["os"]!.GetValue<string>());
        Assert.Equal("venue", grant.Kind);
        Assert.Equal("Studio One", grant.Org.Name);
        Assert.Equal("office-hours", grant.Show!.Slug);
        Assert.Equal(3600, grant.ExpiresIn);

        var cloud = await rig.Client.EnrolAsync(rig.Key, "cve_enrolment-token-secret", Info with { KindHint = null }, CancellationToken.None);
        Assert.Null(rig.Platform.LastMachineInfo!["kind_hint"]?.GetValue<string>());
        Assert.Equal("cloud", cloud.Kind);

        var e = await Assert.ThrowsAsync<PlatformException>(() => rig.Client.EnrolAsync(rig.Key, "cve_wrong", Info, CancellationToken.None));
        Assert.Equal((401, "invalid_grant", false), (e.Status, e.Code, e.Transport));
        Assert.True(e.MeansSignedOut);
    }

    [Fact]
    public void Machine_info_is_this_machine_within_platform_limits()
    {
        var info = MachineInfo.ForThisMachine(null);
        Assert.Equal(Environment.MachineName.Length > 80 ? Environment.MachineName[..80] : Environment.MachineName, info.Name);
        Assert.Equal("Windows " + Environment.OSVersion.Version.Build, info.Os);
        Assert.Null(info.KindHint);
        Assert.Equal(80, new MachineInfo(new string('n', 200), "Windows 1", "cloud").Clamped().Name.Length);
        Assert.Throws<ArgumentException>(() => new MachineInfo("pc", "Windows 1", "gold").Clamped());
    }

    [Fact]
    public async Task Machine_calls_send_dpop_bound_access_never_bearer()
    {
        using var rig = new Rig();
        var (_, _, access) = rig.SignedIn("cloud");
        var lease = await rig.Client.RenewLeaseAsync(rig.Key, access, CancellationToken.None);
        Assert.Equal("trial", lease.Tier);
        Assert.Equal("no-free-seats", lease.Reason);
        Assert.Equal(TimeSpan.FromSeconds(21_600 - 3_600), lease.Expires - lease.RenewAfter);
        var me = await rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None);
        Assert.Equal("Studio One", me.Org.Name);
        Assert.Null(me.Machine.Show);
        Assert.NotNull(me.Lease);
        var jwks = await rig.Client.FetchJwksAsync(CancellationToken.None);
        Assert.Equal(FakePlatform.Kid, jwks.Keys.Single().Kid);
        await rig.Client.SignOutAsync(rig.Key, access, CancellationToken.None);
        Assert.False(rig.Platform.BearerSeen);
    }

    [Fact]
    public async Task Dpop_401_with_Date_600s_ahead_one_corrected_retry_nothing_spent()
    {
        using var rig = new Rig();
        var (_, refresh, _) = rig.SignedIn();
        rig.Platform.ServerOffsetS = 600;
        Assert.Equal(0, rig.Platform.Spends);

        var answer = await rig.Client.RefreshOnceAsync(rig.Key, refresh, CancellationToken.None);

        Assert.Equal(2, rig.Platform.Requests("/api/machine/token")); // the refused proof, then one corrected retry
        Assert.Equal(1, rig.Platform.Presentations);                  // the refused one never reached the credential
        Assert.Equal(1, rig.Platform.Spends);
        Assert.Equal(600, rig.Clock.OffsetS);
        Assert.Equal(rig.Platform.CurrentRefreshOf(rig.Saved.MachineId), answer.RefreshToken);
        Assert.False(rig.Platform.ReuseDetected);
    }

    [Fact]
    public async Task Dpop_401_without_Date_is_not_retried()
    {
        using var rig = new Rig();
        var (_, refresh, _) = rig.SignedIn();
        rig.Platform.Script("/api/machine/token", Scripted.Answer(401, """{"error":"invalid_dpop_proof"}""", noDate: true));
        var e = await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RefreshOnceAsync(rig.Key, refresh, CancellationToken.None));
        Assert.Equal((401, "invalid_dpop_proof", false), (e.Status, e.Code, e.Transport));
        Assert.Equal(1, rig.Platform.Requests("/api/machine/token"));
        Assert.Equal(0, rig.Clock.OffsetS);
    }

    [Fact]
    public async Task Dpop_401_with_a_Date_already_agreeing_is_not_retried()
    {
        using var rig = new Rig();
        var (_, refresh, _) = rig.SignedIn();
        rig.Platform.Script("/api/machine/token", Scripted.Answer(401, """{"error":"invalid_dpop_proof"}"""));
        await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RefreshOnceAsync(rig.Key, refresh, CancellationToken.None));
        Assert.Equal(1, rig.Platform.Requests("/api/machine/token"));
    }

    [Fact]
    public async Task Date_from_any_other_answer_never_moves_the_clock()
    {
        using var rig = new Rig();
        var (_, _, access) = rig.SignedIn();
        var far = rig.Time.Now.AddDays(3);
        // A 200 with a hostile Date (a middlebox), a 401 invalid_token, a 503 and R1 (no proof): all ignored.
        rig.Platform.Script("/api/machine/me", Scripted.Answer(200, MeBody, far));
        await rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None);
        rig.Platform.Script("/api/machine/lease", Scripted.Answer(401, """{"error":"invalid_token"}""", far));
        await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RenewLeaseAsync(rig.Key, access, CancellationToken.None));
        rig.Platform.Script("/api/machine/lease", Scripted.Answer(503, """{"error":"not-configured"}""", far));
        await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RenewLeaseAsync(rig.Key, access, CancellationToken.None));
        rig.Platform.Script("/.well-known/jwks.json", Scripted.Answer(401, """{"error":"invalid_dpop_proof"}""", far));
        await Assert.ThrowsAsync<PlatformException>(() => rig.Client.FetchJwksAsync(CancellationToken.None));
        Assert.Equal(0, rig.Clock.OffsetS);
    }

    [Fact]
    public async Task Missing_or_wrong_fields_are_unexpected_answers()
    {
        using var rig = new Rig();
        var (_, refresh, access) = rig.SignedIn();
        rig.Platform.Script("/api/machine/token", Scripted.Answer(200, """{"access_token":"a","token_type":"DPoP","expires_in":3600}"""));
        var e = await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RefreshOnceAsync(rig.Key, refresh, CancellationToken.None));
        Assert.Equal((200, "unexpected-answer", false), (e.Status, e.Code, e.Transport));

        rig.Platform.Script("/api/machine/token", Scripted.Answer(200, """{"access_token":"a","token_type":"Bearer","expires_in":3600,"refresh_token":"r"}"""));
        await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RefreshOnceAsync(rig.Key, refresh, CancellationToken.None));

        rig.Platform.Script("/api/machine/lease", Scripted.Answer(200, """{"lease":"x.y.z","renew_after":"2027-01-01T00:00:00Z","expires":"2027-01-02T00:00:00Z","tier":"gold"}"""));
        Assert.Equal("unexpected-answer", (await Assert.ThrowsAsync<PlatformException>(() => rig.Client.RenewLeaseAsync(rig.Key, access, CancellationToken.None))).Code);

        rig.Platform.Script("/api/machine/me", Scripted.Answer(200, "<html>captive portal</html>"));
        Assert.Equal("unexpected-answer", (await Assert.ThrowsAsync<PlatformException>(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None))).Code);

        // An error body whose code is not a contract-shaped word is never echoed.
        rig.Platform.Script("/api/machine/me", Scripted.Answer(502, """{"error":"Bad gateway: upstream said cvr_abc"}"""));
        Assert.Equal("http-502", (await Assert.ThrowsAsync<PlatformException>(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None))).Code);
    }

    [Fact]
    public async Task Hanging_platform_gives_up_within_the_timeout()
    {
        using var rig = new Rig(TimeSpan.FromMilliseconds(300));
        var (_, _, access) = rig.SignedIn();
        rig.Platform.Script("/api/machine/me", Scripted.HangAfterAct());
        var sw = System.Diagnostics.Stopwatch.StartNew();
        var e = await Assert.ThrowsAsync<PlatformException>(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None));
        Assert.True(sw.Elapsed < TimeSpan.FromSeconds(5), $"took {sw.Elapsed}");
        Assert.Equal((0, "timeout", true), (e.Status, e.Code, e.Transport));
    }

    [Fact]
    public void Qa_proxy_accepts_only_loopback_http_with_a_port()
    {
        Assert.Equal(new Uri("http://127.0.0.1:8888/"), PlatformHttp.QaProxy("http://127.0.0.1:8888", out var r1));
        Assert.Null(r1);
        Assert.Equal(new Uri("http://localhost:9000/"), PlatformHttp.QaProxy("http://localhost:9000/", out _));
        Assert.Null(PlatformHttp.QaProxy(null, out var none));
        Assert.Null(none);
        foreach (var bad in new[] { "http://10.0.0.5:8888", "https://127.0.0.1:8888", "http://127.0.0.1", "127.0.0.1:8888", "http://localhost:0", "http://user@localhost:80", " " })
        {
            Assert.Null(PlatformHttp.QaProxy(bad, out var refusal));
            Assert.Contains(PlatformHttp.ProxyVariable, refusal);
        }
        using var handler = PlatformHttp.CreateHandler("http://10.0.0.5:8888", out var loud);
        Assert.NotNull(loud);
        Assert.False(handler.AllowAutoRedirect);
    }

    [Fact]
    public async Task One_deadline_covers_the_corrected_resend()
    {
        // The proof refusal arrives late (800 ms of a 1 s budget) and the corrected resend hangs: the call still ends at about 1 s,
        // not 1.8 s. A client method never takes more than its timeout.
        using var rig = new Rig(TimeSpan.FromSeconds(1));
        var (_, _, access) = rig.SignedIn();
        rig.Platform.ServerOffsetS = 600;
        rig.Platform.Script("/api/machine/me", Scripted.PassThrough(() => Thread.Sleep(800)));
        rig.Platform.Script("/api/machine/me", Scripted.HangAfterAct());
        var sw = System.Diagnostics.Stopwatch.StartNew();

        var e = await Assert.ThrowsAsync<PlatformException>(() => rig.Client.GetMeAsync(rig.Key, access, CancellationToken.None));

        Assert.Equal("timeout", e.Code);
        Assert.Equal(2, rig.Platform.Requests("/api/machine/me"));
        Assert.True(sw.Elapsed < TimeSpan.FromMilliseconds(1500), $"took {sw.Elapsed}");
    }

    [Fact]
    public async Task Device_poll_backs_off_to_60s_after_a_429()
    {
        using var rig = new Rig();
        var code = await rig.Client.RequestDeviceCodeAsync(rig.Key, "pro", Info, CancellationToken.None);
        rig.Platform.Script("/api/device/token", Scripted.Answer(429, """{"error":"rate-limited"}"""));
        rig.Platform.DevicePolls.Enqueue("pending");
        rig.Platform.DevicePolls.Enqueue("approve");
        var waits = new List<double>();
        var done = await rig.Client.PollUntilDoneAsync(rig.Key, code, (d, _) => { waits.Add(d.TotalSeconds); return Task.CompletedTask; }, CancellationToken.None);
        Assert.IsType<DevicePoll.Granted>(done);
        Assert.Equal([5, 60, 5], waits); // the platform's retry-after is 60 s; then back to the interval
    }

    /// <summary>
    /// Probe (review, "cannot verify"): when a kept-alive connection closes after the server read a request with a body, does
    /// <see cref="SocketsHttpHandler"/> silently send that request again on a new connection? If it did, R40 could be presented
    /// twice with one proof behind the rotation's back. The production handler must surface the loss instead.
    /// </summary>
    [Fact]
    public async Task Production_handler_never_resends_a_post_whose_connection_died()
    {
        var listener = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0);
        listener.Start();
        var port = ((System.Net.IPEndPoint)listener.LocalEndpoint).Port;
        var received = 0;
        var server = Task.Run(async () =>
        {
            try
            {
                while (true)
                {
                    using var socket = await listener.AcceptSocketAsync();
                    using var stream = new System.Net.Sockets.NetworkStream(socket);
                    while (await ReadRequestAsync(stream))
                    {
                        if (Interlocked.Increment(ref received) == 1)
                        {
                            var ok = System.Text.Encoding.ASCII.GetBytes("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: keep-alive\r\n\r\n{}");
                            await stream.WriteAsync(ok);
                            continue;
                        }
                        break; // read the whole request (the platform acted), then drop the connection unanswered
                    }
                }
            }
            catch (Exception e) when (e is System.Net.Sockets.SocketException or ObjectDisposedException or IOException) { }
        });

        using var handler = PlatformHttp.CreateHandler(null, out _);
        using var http = new HttpClient(handler);
        var url = $"http://127.0.0.1:{port}/api/machine/token";
        using (var first = await http.PostAsync(url, new StringContent("{\"a\":1}"))) Assert.Equal(200, (int)first.StatusCode);
        await Assert.ThrowsAnyAsync<HttpRequestException>(() => http.PostAsync(url, new StringContent("{\"a\":2}")));
        await Task.Delay(300);
        listener.Stop();
        await server;

        Assert.Equal(2, received);
    }

    private static async Task<bool> ReadRequestAsync(Stream stream)
    {
        var head = new List<byte>();
        var one = new byte[1];
        while (!(head.Count >= 4 && head[^4] == '\r' && head[^3] == '\n' && head[^2] == '\r' && head[^1] == '\n'))
        {
            if (await stream.ReadAsync(one) == 0) return false;
            head.Add(one[0]);
        }
        var text = System.Text.Encoding.ASCII.GetString(head.ToArray());
        var m = System.Text.RegularExpressions.Regex.Match(text, "Content-Length: *([0-9]+)", System.Text.RegularExpressions.RegexOptions.IgnoreCase);
        var left = m.Success ? int.Parse(m.Groups[1].Value) : 0;
        var body = new byte[left];
        while (left > 0)
        {
            var n = await stream.ReadAsync(body.AsMemory(body.Length - left, left));
            if (n == 0) return false;
            left -= n;
        }
        return true;
    }

    internal const string MeBody = """{"machine":{"id":"m_AAAAAAAAAAAAAAAA","name":"PC","product":"pro","kind":"venue","show":null},"org":{"id":"o_AAAAAAAAAAAAAAAA","name":"Studio One"},"lease":null}""";
}
