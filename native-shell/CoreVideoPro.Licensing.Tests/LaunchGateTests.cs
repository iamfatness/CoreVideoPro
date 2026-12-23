using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// The licence decision at launch (Task 9, contract P4): <see cref="LaunchGate.Decide"/> on its own, offline, on a given clock, against
/// leases signed by a test platform key, plus ruling C1 (an enforced build never starts licensed or trial off production).
/// </summary>
public sealed class LaunchGateTests
{
    private const string Production = "https://manage.corevideo.io";
    private const string Org = "o_AAAAAAAAAAAAAAAA";
    private const string Machine = "m_CCCCCCCCCCCCCCCC";
    private const long T = 1_798_000_000; // the lease's issued time

    private readonly LeaseSigner _platform = new("test-launch-1");
    private readonly InMemoryMachineKeyStore _keys = new();

    [Fact]
    public void Dev_build_starts_not_enforced_without_reading_the_account()
    {
        var decision = LaunchGate.Decide(false, () => throw new Xunit.Sdk.XunitException("the account was read"), new ThrowingKeyStore(),
            _platform.Jwks, cached: null, Production, T);

        var start = Assert.IsType<LaunchDecision.Start>(decision);
        Assert.Same(LaunchLicence.NotEnforced, start.Licence);
        Assert.Equal(LaunchTier.NotEnforced, start.Licence.Tier);
        Assert.Null(start.Licence.Lease);
        Assert.False(start.Licence.OutputWatermark);
    }

    [Fact]
    public void Valid_licensed_lease_starts_licensed()
    {
        var (state, _) = Account("licensed");

        var start = Assert.IsType<LaunchDecision.Start>(Decide(state, T + 60));

        Assert.Equal(LaunchTier.Licensed, start.Licence.Tier);
        Assert.False(start.Licence.OutputWatermark);
        Assert.Equal(Machine, start.Licence.Lease!.Machine);
        Assert.Equal(T + LeaseLifetimes.VenueTtlS, start.Licence.Lease.Expires);
    }

    [Fact]
    public void Valid_trial_lease_starts_trial_with_output_watermark()
    {
        var (state, _) = Account("trial");

        var start = Assert.IsType<LaunchDecision.Start>(Decide(state, T + 60));

        Assert.Equal(LaunchTier.Trial, start.Licence.Tier);
        Assert.True(start.Licence.OutputWatermark);
        Assert.Equal("trial", start.Licence.Lease!.Tier);
    }

    [Fact]
    public void Clock_shifted_30d_minus_1s_starts_30d_plus_1s_needs_sign_in()
    {
        // Review Focus 3: a venue lease issued at T expires at T + 30 d, on this machine's clock, with no skew.
        var (withCredential, _) = Account("licensed");
        var withoutCredential = withCredential with { Refresh = null };

        Assert.IsType<LaunchDecision.Start>(Decide(withCredential, T + 2_591_999));
        Assert.IsType<LaunchDecision.Start>(Decide(withCredential, T + LeaseLifetimes.VenueTtlS - 1));

        Assert.Equal(new LaunchDecision.RenewThenDecide("lease-expired"), Decide(withCredential, T + 2_592_001));
        Assert.Equal(new LaunchDecision.SignIn("lease-expired"), Decide(withoutCredential, T + 2_592_001));
    }

    [Fact]
    public void Lease_with_unknown_kid_and_no_cached_jwks_needs_sign_in_reason_named()
    {
        // Review Focus 5: the bundled JWKS lacks a rotated key and nothing is cached.
        var rotated = new LeaseSigner("rotated-2027");
        var (state, _) = Account("licensed", signer: rotated);

        Assert.Equal(new LaunchDecision.SignIn("lease-unknown-key"), Decide(state with { Refresh = null }, T + 60));
        Assert.Equal(new LaunchDecision.RenewThenDecide("lease-unknown-key"), Decide(state, T + 60));

        // The same lease starts once the rotated key is in the cache for this origin.
        Assert.IsType<LaunchDecision.Start>(Decide(state, T + 60, cached: rotated.Jwks));
    }

    [Fact]
    public void Lease_for_edge_or_another_machine_is_refused()
    {
        var (edge, _) = Account("licensed", product: "edge");
        Assert.Equal(new LaunchDecision.SignIn("wrong-product"), Decide(edge with { Refresh = null }, T + 60));
        Assert.Equal(new LaunchDecision.RenewThenDecide("wrong-product"), Decide(edge, T + 60));

        // An account file that says it is not Pro is refused before any lease is read.
        var (pro, _) = Account("licensed");
        Assert.Equal(new LaunchDecision.SignIn("wrong-product"), Decide(pro with { Product = "edge" }, T + 60));

        // Another machine's lease (machine id), another org's lease, and a lease bound to another key (jkt).
        var (otherMachine, _) = Account("licensed", leaseMachine: "m_DDDDDDDDDDDDDDDD");
        Assert.Equal(new LaunchDecision.SignIn("lease-wrong-machine"), Decide(otherMachine with { Refresh = null }, T + 60));
        Assert.Equal(new LaunchDecision.RenewThenDecide("lease-wrong-machine"), Decide(otherMachine, T + 60));

        var (otherOrg, _) = Account("licensed", leaseOrg: "o_EEEEEEEEEEEEEEEE");
        Assert.Equal(new LaunchDecision.SignIn("lease-wrong-machine"), Decide(otherOrg with { Refresh = null }, T + 60));

        var (otherKey, _) = Account("licensed", leaseJkt: _keys.Create().Thumbprint);
        Assert.Equal(new LaunchDecision.SignIn("lease-wrong-machine"), Decide(otherKey with { Refresh = null }, T + 60));
    }

    [Fact]
    public void Missing_cng_key_reads_key_missing()
    {
        var (state, key) = Account("licensed");
        _keys.Delete(key.Name);

        Assert.Equal(new LaunchDecision.SignIn("key-missing"), Decide(state, T + 60));

        // A key store that throws (a broken CNG provider) reads the same, never a crash.
        Assert.Equal(new LaunchDecision.SignIn("key-missing"),
            LaunchGate.Decide(true, () => new AccountLoad(state, null), new ThrowingKeyStore(), _platform.Jwks, null, Production, T + 60));
    }

    [Fact]
    public void Unreadable_account_reads_account_unreadable()
    {
        Assert.Equal(new LaunchDecision.SignIn("account-unreadable"),
            LaunchGate.Decide(true, () => new AccountLoad(null, "account.json is damaged or incomplete"), _keys, _platform.Jwks, null, Production, T));
        Assert.Equal(new LaunchDecision.SignIn("account-unreadable"),
            LaunchGate.Decide(true, () => throw new IOException("disk"), _keys, _platform.Jwks, null, Production, T));
        Assert.Equal(new LaunchDecision.SignIn("no-account"),
            LaunchGate.Decide(true, () => new AccountLoad(null, null), _keys, _platform.Jwks, null, Production, T));
    }

    [Fact]
    public void Non_production_origin_never_starts_licensed_or_trial_in_an_enforced_build()
    {
        // L1 landing ruling C1: a configured origin other than exactly https://manage.corevideo.io is no licence at launch, whatever
        // the lease says, and the account is not even read.
        foreach (var origin in new[] { "https://staging.corevideo.io", "http://127.0.0.1:8787", "https://manage.corevideo.io:8443", "https://MANAGE.corevideo.io", "https://manage.corevideo.io/", "" })
        {
            foreach (var tier in new[] { "licensed", "trial" })
            {
                // A lease that verifies perfectly for that origin, account and key.
                var (state, _) = Account(tier, issuer: origin.Length == 0 ? Production : origin);
                Assert.Equal(new LaunchDecision.SignIn("non-production-origin"),
                    LaunchGate.Decide(true, () => new AccountLoad(state, null), _keys, _platform.Jwks, cached: _platform.Jwks, origin, T + 60));
                Assert.Equal(new LaunchDecision.SignIn("non-production-origin"),
                    LaunchGate.Decide(true, () => throw new Xunit.Sdk.XunitException("the account was read"), _keys, _platform.Jwks, null, origin, T + 60));
            }
        }

        // A dev build is not enforced at any origin.
        Assert.IsType<LaunchDecision.Start>(LaunchGate.Decide(false, () => throw new Xunit.Sdk.XunitException("read"), _keys, _platform.Jwks, null,
            "https://staging.corevideo.io", T));
    }

    [Fact]
    public void Account_saved_under_another_origin_is_not_trusted()
    {
        var (state, _) = Account("licensed");

        Assert.Equal(new LaunchDecision.SignIn("origin-changed"), Decide(state with { Origin = "https://staging.corevideo.io" }, T + 60));
    }

    [Theory]
    [InlineData("machine-revoked", "revoked")]
    [InlineData("refresh-reuse", "revoked")]
    [InlineData("org-suspended", "org-suspended")]
    [InlineData("invalid_grant", "signed-out")]
    [InlineData("signed-out", "signed-out")]
    [InlineData("something-new", "signed-out")]
    public void Dropped_credential_needs_sign_in_with_the_persisted_reason_even_with_a_valid_lease(string persisted, string reason)
    {
        // The platform signed this machine out (persisted signed_out_reason): the next launch asks for sign-in, whatever the lease.
        var (state, _) = Account("licensed");
        var dropped = state with { Refresh = null, SignedOutReason = persisted };

        Assert.Equal(new LaunchDecision.SignIn(reason), Decide(dropped, T + 60));
        Assert.Equal(new LaunchDecision.SignIn(reason), Decide(dropped, T + 2_592_001));
    }

    [Fact]
    public void Valid_lease_without_a_credential_or_a_reason_needs_sign_in()
    {
        // Ruling (fix round 1, M2): a signed-out machine never runs Licensed on what is left of its lease.
        var (state, _) = Account("licensed");
        var noCredential = state with { Refresh = null, SignedOutReason = null };

        Assert.Equal(new LaunchDecision.SignIn("signed-out"), Decide(noCredential, T + 60));
        Assert.Equal(new LaunchDecision.SignIn("signed-out"), Decide(noCredential with { SignedOutReason = "" }, T + 60));
    }

    [Fact]
    public void A_forged_or_damaged_lease_is_lease_invalid()
    {
        var forger = new LeaseSigner(_platform.Kid); // the right kid, another key
        var (forged, _) = Account("licensed", signer: forger);
        Assert.Equal(new LaunchDecision.SignIn("lease-invalid"), Decide(forged with { Refresh = null }, T + 60));

        var (state, _) = Account("licensed");
        Assert.Equal(new LaunchDecision.RenewThenDecide("lease-invalid"), Decide(state with { Lease = "not-a-lease" }, T + 60));
        Assert.Equal(new LaunchDecision.RenewThenDecide("lease-invalid"), Decide(state with { Lease = "" }, T + 60));
    }

    // ---- helpers -----------------------------------------------------------------------------------------------------------

    private LaunchDecision Decide(AccountState state, long nowS, Jwks? cached = null) =>
        LaunchGate.Decide(true, () => new AccountLoad(state, null), _keys, _platform.Jwks, cached, Production, nowS);

    private (AccountState State, IMachineKey Key) Account(string tier, string product = "pro", string? leaseMachine = null, string? leaseOrg = null,
        string? leaseJkt = null, LeaseSigner? signer = null, string issuer = Production)
    {
        var key = _keys.Create();
        var lease = (signer ?? _platform).Sign(new JsonObject
        {
            ["iss"] = issuer,
            ["lid"] = "l_" + Base64Url.Encode(RandomNumberGenerator.GetBytes(12)),
            ["org"] = leaseOrg ?? Org,
            ["machine"] = leaseMachine ?? Machine,
            ["product"] = product,
            ["jkt"] = leaseJkt ?? key.Thumbprint,
            ["issued"] = T,
            ["renew_after"] = T + LeaseLifetimes.VenueRenewAfterS,
            ["expires"] = T + LeaseLifetimes.VenueTtlS,
            ["kind"] = "venue",
            ["tier"] = tier,
        });
        var state = new AccountState(
            V: 1,
            Origin: issuer,
            Issuer: issuer,
            MachineId: Machine,
            Org: new AccountOrg(Org, "Studio One"),
            Show: null,
            Kind: "venue",
            Product: "pro",
            KeyName: key.Name,
            SignedInBy: "device",
            Lease: lease,
            Refresh: "dpapi:opaque-test-blob",
            RefreshInFlight: null);
        return (state, key);
    }

    /// <summary>A platform lease signing key (ES256) and its one-key JWKS.</summary>
    internal sealed class LeaseSigner(string kid)
    {
        private readonly ECDsa _key = ECDsa.Create(ECCurve.NamedCurves.nistP256);

        public string Kid { get; } = kid;

        public Jwks Jwks
        {
            get
            {
                var q = _key.ExportParameters(false).Q;
                return new Jwks([new JwksKey(Kid, Base64Url.Encode(q.X), Base64Url.Encode(q.Y), "ES256", "sig")]);
            }
        }

        public string Sign(JsonObject claims)
        {
            var header = $$"""{"alg":"ES256","typ":"cvp-lease+jwt","kid":"{{Kid}}"}""";
            var input = Base64Url.Encode(Encoding.UTF8.GetBytes(header)) + "." + Base64Url.Encode(Encoding.UTF8.GetBytes(claims.ToJsonString()));
            var sig = _key.SignData(Encoding.ASCII.GetBytes(input), HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
            return input + "." + Base64Url.Encode(sig);
        }
    }

    /// <summary>A key store whose every call fails (a broken CNG provider), or that must not be touched at all.</summary>
    private sealed class ThrowingKeyStore : IMachineKeyStore
    {
        public IMachineKey Create() => throw new CryptographicException("cng");
        public IMachineKey? Open(string name) => throw new CryptographicException("cng");
        public void Delete(string name) => throw new CryptographicException("cng");
    }
}

/// <summary>
/// The launch decision inside the app's one <see cref="LicenceService"/> (Task 9): <c>RenewThenDecide</c> renews through the service's
/// one <see cref="RefreshRotation"/> (after it settled any interrupted R40), bounded, then decides again; the decision is made once per
/// process.
/// </summary>
public sealed class LaunchDecisionServiceTests
{
    private const string LeasePath = "/api/machine/lease";
    private const string TokenPath = "/api/machine/token";

    [Fact]
    public async Task Dev_build_decides_without_initialising_the_service()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        await using var service = rig.NewService(initialize: false);

        var decision = await service.DecideLaunchAsync(enforced: false, CancellationToken.None);

        Assert.Same(LaunchLicence.NotEnforced, Assert.IsType<LaunchDecision.Start>(decision).Licence);
        Assert.False(service.HoldsAccountLock); // nothing was opened: no lock, no account read
        Assert.Equal("loading", service.Current.SignedOutReason);
        Assert.Equal(0, rig.Platform.Requests(TokenPath));
    }

    [Fact]
    public async Task Valid_stored_lease_starts_without_a_platform_call()
    {
        await using var rig = new LicenceRig();
        rig.Platform.LeaseTier = "licensed";
        rig.SaveAccount();
        await using var service = rig.NewService(initialize: false);

        var start = Assert.IsType<LaunchDecision.Start>(await service.DecideLaunchAsync(true, CancellationToken.None));

        Assert.Equal(LaunchTier.Licensed, start.Licence.Tier);
        Assert.Equal(0, rig.Platform.Requests(TokenPath));
        Assert.Equal(0, rig.Platform.Requests(LeasePath));
        // Decided once per process: a second ask is the same decision, with no second read or call.
        Assert.Same(start, await service.DecideLaunchAsync(true, CancellationToken.None));
    }

    [Fact]
    public async Task Expired_lease_with_a_credential_renews_through_the_rotation_then_starts()
    {
        await using var rig = new LicenceRig();
        rig.Platform.LeaseTier = "trial";
        var before = rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        await using var service = rig.NewService(initialize: false);

        var start = Assert.IsType<LaunchDecision.Start>(await service.DecideLaunchAsync(true, CancellationToken.None));

        Assert.Equal(LaunchTier.Trial, start.Licence.Tier);
        Assert.True(start.Licence.OutputWatermark);
        Assert.True(start.Licence.Lease!.Expires > rig.Time.Now.ToUnixTimeSeconds());
        Assert.Equal(1, rig.Platform.Requests(LeasePath));
        // Through the one rotation: the credential was spent once and the new one saved.
        Assert.Equal(1, rig.Platform.Spends);
        Assert.NotEqual(rig.Store.ReadRefreshUnlocked(before), rig.Store.ReadRefreshUnlocked(rig.Saved));
        Assert.Equal(rig.Platform.CurrentRefreshOf(before.MachineId), rig.Store.ReadRefreshUnlocked(rig.Saved));
    }

    [Fact]
    public async Task Expired_lease_and_an_unreachable_platform_needs_sign_in_with_the_lease_reason()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        rig.Platform.Down = true;
        await using var service = rig.NewService(initialize: false);

        Assert.Equal(new LaunchDecision.SignIn("lease-expired"), await service.DecideLaunchAsync(true, CancellationToken.None));
    }

    [Fact]
    public async Task Expired_lease_and_a_revoked_machine_needs_sign_in_with_the_platform_reason()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        rig.Platform.Script(TokenPath, Scripted.Answer(400, """{"error":"invalid_grant"}"""));
        await using var service = rig.NewService(initialize: false);

        Assert.Equal(new LaunchDecision.SignIn("signed-out"), await service.DecideLaunchAsync(true, CancellationToken.None));
        Assert.Null(rig.Saved.Refresh);
        Assert.Equal("invalid_grant", rig.Saved.SignedOutReason);
    }

    [Fact]
    public async Task An_interrupted_refresh_and_a_silent_platform_decide_within_one_overall_cap()
    {
        // Fix round 1, I1: initialisation (which settles an interrupted R40 on its own 15 s budget) and the renewal share ONE 10 s cap.
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1)); // the stored lease has expired
        var refresh = rig.Store.ReadRefreshUnlocked(old);
        // The last run sent R40; the platform rotated, then the app closed before the answer was saved.
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        using (rig.Store.AcquireLock())
        {
            using var cancel = new CancellationTokenSource(TimeSpan.FromMilliseconds(300));
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
                new RefreshRotation(rig.Store, rig.Client, () => rig.Time.Now).GetAccessTokenAsync(old, rig.Keys.Open(old.KeyName)!, cancel.Token));
        }
        Assert.NotNull(rig.Saved.RefreshInFlight);
        Assert.Equal(1, rig.Platform.Spends);
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct()); // the platform never answers the launch's retry either
        rig.Time.Advance(TimeSpan.FromSeconds(20)); // relaunched inside the retry window
        await using var service = rig.NewService(initialize: false);

        var decision = service.DecideLaunchAsync(true, CancellationToken.None);
        await WaitUntilAsync(() => rig.Platform.Requests(TokenPath) == 2); // the launch's one retry is on the wire, unanswered
        await rig.Scheduler.AdvanceAsync(LicenceService.LaunchBudget);

        // Decided at the cap from what is stored: the credential is there but the lease has expired.
        Assert.Equal(new LaunchDecision.SignIn("lease-expired"), await decision.WaitAsync(TimeSpan.FromSeconds(5)));
        // The crashed run's send, then the launch's one allowed retry: the launch presented the credential once.
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);

        // The interrupted R40 still settles afterwards, in the background, through the one rotation: the retry's answer is saved.
        rig.Platform.ReleaseHung();
        await service.InitializeAsync().WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal([refresh, refresh], rig.Platform.PresentedCredentials);
        Assert.False(rig.Platform.ReuseDetected);
        Assert.False(rig.Platform.MachineRevoked(old.MachineId));
        var saved = rig.Saved;
        Assert.Null(saved.RefreshInFlight);
        Assert.Equal(rig.Platform.CurrentRefreshOf(old.MachineId), rig.Store.ReadRefreshUnlocked(saved));
        // Nothing renews for the launch after its cap, and the decision does not change.
        Assert.Equal(0, rig.Platform.Requests(LeasePath));
        Assert.Equal(new LaunchDecision.SignIn("lease-expired"), await service.DecideLaunchAsync(true, CancellationToken.None));
    }

    [Fact]
    public async Task A_valid_lease_with_an_interrupted_refresh_starts_at_the_cap()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        using (rig.Store.AcquireLock())
        {
            using var cancel = new CancellationTokenSource(TimeSpan.FromMilliseconds(300));
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
                new RefreshRotation(rig.Store, rig.Client, () => rig.Time.Now).GetAccessTokenAsync(old, rig.Keys.Open(old.KeyName)!, cancel.Token));
        }
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        await using var service = rig.NewService(initialize: false);

        var decision = service.DecideLaunchAsync(true, CancellationToken.None);
        await WaitUntilAsync(() => rig.Platform.Requests(TokenPath) == 2);
        await rig.Scheduler.AdvanceAsync(LicenceService.LaunchBudget);

        var start = Assert.IsType<LaunchDecision.Start>(await decision.WaitAsync(TimeSpan.FromSeconds(5)));
        Assert.Equal(LaunchTier.Licensed, start.Licence.Tier);
        rig.Platform.ReleaseHung();
        await service.InitializeAsync().WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal(2, rig.Platform.PresentedCredentials.Count); // the crashed send and the launch's one retry, nothing more
        Assert.False(rig.Platform.ReuseDetected);
        Assert.False(rig.Platform.MachineRevoked(old.MachineId));
        Assert.Null(rig.Saved.RefreshInFlight);
    }

    [Fact]
    public async Task A_sharing_violation_at_the_cap_is_read_again_once()
    {
        // Landing L3 M-1: at the 10 s cap the stored decision can race the initialiser's File.Replace of account.json. One
        // IOException is read again after a short delay, so the race never reads as account-unreadable.
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        using (rig.Store.AcquireLock())
        {
            using var cancel = new CancellationTokenSource(TimeSpan.FromMilliseconds(300));
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
                new RefreshRotation(rig.Store, rig.Client, () => rig.Time.Now).GetAccessTokenAsync(old, rig.Keys.Open(old.KeyName)!, cancel.Token));
        }
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        await using var service = rig.NewService(initialize: false);

        var decision = service.DecideLaunchAsync(true, CancellationToken.None);
        await WaitUntilAsync(() => rig.Platform.Requests(TokenPath) == 2);
        var reads = 0;
        rig.Store.ReadAccountText = path =>
        {
            if (Interlocked.Increment(ref reads) == 1) throw new IOException("The process cannot access the file because it is being used by another process.");
            return File.ReadAllText(path);
        };
        await rig.Scheduler.AdvanceAsync(LicenceService.LaunchBudget);

        var start = Assert.IsType<LaunchDecision.Start>(await decision.WaitAsync(TimeSpan.FromSeconds(5)));
        Assert.Equal(LaunchTier.Licensed, start.Licence.Tier);
        Assert.Equal(2, reads);
        rig.Store.ReadAccountText = File.ReadAllText;
        rig.Platform.ReleaseHung();
        await service.InitializeAsync().WaitAsync(TimeSpan.FromSeconds(10));
    }

    [Fact]
    public async Task A_read_that_fails_twice_at_the_cap_is_account_unreadable()
    {
        await using var rig = new LicenceRig();
        var old = rig.SaveAccount();
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        using (rig.Store.AcquireLock())
        {
            using var cancel = new CancellationTokenSource(TimeSpan.FromMilliseconds(300));
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
                new RefreshRotation(rig.Store, rig.Client, () => rig.Time.Now).GetAccessTokenAsync(old, rig.Keys.Open(old.KeyName)!, cancel.Token));
        }
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        await using var service = rig.NewService(initialize: false);

        var decision = service.DecideLaunchAsync(true, CancellationToken.None);
        await WaitUntilAsync(() => rig.Platform.Requests(TokenPath) == 2);
        var reads = 0;
        rig.Store.ReadAccountText = _ =>
        {
            Interlocked.Increment(ref reads);
            throw new IOException("sharing violation");
        };
        await rig.Scheduler.AdvanceAsync(LicenceService.LaunchBudget);

        Assert.Equal(new LaunchDecision.SignIn("account-unreadable"), await decision.WaitAsync(TimeSpan.FromSeconds(5)));
        Assert.Equal(2, reads); // read once more, never a loop
        rig.Store.ReadAccountText = File.ReadAllText;
        rig.Platform.ReleaseHung();
        await service.InitializeAsync().WaitAsync(TimeSpan.FromSeconds(10));
    }

    [Fact]
    public async Task A_failing_key_read_at_launch_is_account_unreadable_and_logged()
    {
        // Fix round 1, M1: a local failure reading the keys is not a lease problem.
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        var lines = new System.Collections.Concurrent.ConcurrentQueue<string>();
        await using var service = rig.NewService(initialize: false, log: lines.Enqueue);
        service.BundledJwks = () => throw new InvalidOperationException("embedded resource missing");

        Assert.Equal(new LaunchDecision.SignIn("account-unreadable"), await service.DecideLaunchAsync(true, CancellationToken.None));
        Assert.Contains("licence: launch decision failed (InvalidOperationException)", lines);
        Assert.DoesNotContain(lines, l => l.Contains("embedded resource missing", StringComparison.Ordinal));
    }

    private static async Task WaitUntilAsync(Func<bool> condition)
    {
        var deadline = DateTime.UtcNow.AddSeconds(10);
        while (!condition())
        {
            if (DateTime.UtcNow > deadline) throw new TimeoutException("the condition never held");
            await Task.Delay(10);
        }
    }

    [Fact]
    public async Task A_hanging_platform_gives_up_within_the_launch_budget()
    {
        await using var rig = new LicenceRig();
        rig.SaveAccount();
        rig.Time.Advance(TimeSpan.FromSeconds(LeaseLifetimes.VenueTtlS + 1));
        rig.Platform.Script(TokenPath, Scripted.HangAfterAct());
        await using var service = rig.NewService(initialize: false);

        var decision = service.DecideLaunchAsync(true, CancellationToken.None);
        await rig.Scheduler.AdvanceWhenPendingAsync(LicenceService.LaunchBudget);

        Assert.Equal(new LaunchDecision.SignIn("lease-expired"), await decision.WaitAsync(TimeSpan.FromSeconds(10)));
        rig.Platform.ReleaseHung();
    }
}
