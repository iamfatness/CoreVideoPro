namespace CoreVideoPro.Licensing;

/// <summary>
/// One-shot timers for the licence service: the renewal tick, the backoff, the per-call budget and the device-flow poll interval.
/// Callbacks run off the caller's thread. Disposing the handle cancels a timer that has not fired. Tests use a fake driven by a
/// hand-moved clock.
/// </summary>
public interface ITimerScheduler
{
    IDisposable Schedule(TimeSpan due, Func<Task> callback);
}

/// <summary>The production scheduler: <see cref="TimeProvider"/> timers whose callbacks run on the thread pool.</summary>
public sealed class TimeProviderTimerScheduler(TimeProvider? time = null) : ITimerScheduler
{
    private readonly TimeProvider _time = time ?? TimeProvider.System;

    public IDisposable Schedule(TimeSpan due, Func<Task> callback)
    {
        ArgumentNullException.ThrowIfNull(callback);
        var fired = 0;
        return _time.CreateTimer(_ =>
        {
            if (Interlocked.Exchange(ref fired, 1) != 0) return;
            _ = Task.Run(async () =>
            {
                try
                {
                    await callback().ConfigureAwait(false);
                }
                catch (Exception)
                {
                    // A timer callback never takes the process down; the service's own callbacks catch everything already.
                }
            });
        }, null, due < TimeSpan.Zero ? TimeSpan.Zero : due, Timeout.InfiniteTimeSpan);
    }
}

/// <summary>
/// The app's licence (Task 4): sign-in, the background renewal loop, sign-out, and the <see cref="Current"/> snapshot.
///
/// <para><b>The lock.</b> The service takes the account folder's lock in its constructor and holds it until disposed (contract P1).
/// When another process holds it (<see cref="HoldsAccountLock"/> false) the service says so: <see cref="LicenceSnapshot.LastRenewal"/>
/// is <see cref="RenewalResult.AccountLocked"/>, renewals return that outcome without touching the network, and sign-in and sign-out
/// throw <see cref="AccountLockedException"/>. It never refreshes without the lock.</para>
///
/// <para><b>One rotation.</b> Every refresh and every account change goes through the service's one <see cref="RefreshRotation"/>;
/// leases and names are saved with <see cref="RefreshRotation.UpdateAccountAsync"/> on the stored state, never from a copy, so a
/// superseded refresh credential is never written back.</para>
///
/// <para><b>The loop.</b> A tick every <see cref="TickInterval"/> ± <see cref="TickJitter"/>. It renews when the lease is a trial (a
/// granted seat is noticed within 5 min), when there is no verified lease, when <c>now &gt;= renew_after</c>, or while backing off.
/// A renewal is R40 as needed, R41, R43 best-effort for names, then R1 into the JWKS cache; the new lease is verified and stored
/// whatever its tier. Failures back off 1, 2, 4, 8, 16, then 30 min; success resets. A <see cref="SignedOutException"/> (or a
/// sign-out code from the platform) sets <see cref="LicenceSnapshot.SignedIn"/> false with its reason and stops the loop; the lease
/// file stays for the next launch to decide. A quarantined credential is a renewal failure, not a sign-out. The loop never throws.</para>
///
/// <para><b>Never on air (spec 8.2).</b> Nothing here runs on a render, output, audio, Zoom or UI thread, and no call waits on one.
/// Each renewal and sign-out is bounded by <see cref="RenewalBudget"/> on the scheduler, separate from the client's per-call timeout,
/// so a black-holed platform gives up in time. A clock passing the lease's expiry changes no tier; only a renewal's answer does.
/// <see cref="Changed"/> is raised in order on the thread pool, never on the caller's thread, and nothing waits for a subscriber.</para>
///
/// <para><b>Secrets.</b> No snapshot, event, result, exception or log carries a token, credential, device or user code, enrolment
/// token, proof or lease JWS. Reasons are short codes.</para>
/// </summary>
public sealed class LicenceService : IAsyncDisposable
{
    public const string ProductionOrigin = "https://manage.corevideo.io";
    public const string Product = "pro";

    public static readonly TimeSpan TickInterval = TimeSpan.FromMinutes(5);
    public static readonly TimeSpan TickJitter = TimeSpan.FromSeconds(30);

    /// <summary>The whole of one renewal or sign-out, on the scheduler's clock. A refresh with its one retry can take two client timeouts
    /// and a call with refresh about four; this budget is the caller's bound (Review Focus 2).</summary>
    public static readonly TimeSpan RenewalBudget = TimeSpan.FromSeconds(15);

    public static readonly IReadOnlyList<TimeSpan> Backoff =
    [
        TimeSpan.FromMinutes(1), TimeSpan.FromMinutes(2), TimeSpan.FromMinutes(4), TimeSpan.FromMinutes(8), TimeSpan.FromMinutes(16), TimeSpan.FromMinutes(30),
    ];

    private readonly AccountStore _store;
    private readonly IMachineKeyStore _keys;
    private readonly PlatformClient _client;
    private readonly CloudKindDetector _detector;
    private readonly Func<DateTimeOffset> _now;
    private readonly ITimerScheduler _scheduler;
    private readonly Func<double> _random;
    private readonly RefreshRotation _rotation;
    private readonly string _issuer;
    private readonly bool _nonProduction;
    private readonly IDisposable? _lock;
    private readonly string? _lockFailure;
    private readonly CancellationTokenSource _lifetime = new();
    private readonly SemaphoreSlim _op = new(1, 1); // one renewal, sign-in commit or sign-out at a time
    private readonly object _gate = new();
    private readonly object _eventGate = new();

    private LicenceSnapshot _current;
    private Task _events = Task.CompletedTask;
    private bool _loopWanted;
    private bool _loopStopped;
    private int _failures;
    private IDisposable? _tick;
    private object? _tickToken;
    private DeviceSignIn? _signIn;
    private int _disposed;

    public LicenceService(AccountStore store, IMachineKeyStore keys, PlatformClient client, CloudKindDetector detector, Func<DateTimeOffset> now,
        ITimerScheduler scheduler, Func<double>? random = null)
    {
        _store = store ?? throw new ArgumentNullException(nameof(store));
        _keys = keys ?? throw new ArgumentNullException(nameof(keys));
        _client = client ?? throw new ArgumentNullException(nameof(client));
        _detector = detector ?? throw new ArgumentNullException(nameof(detector));
        _now = now ?? throw new ArgumentNullException(nameof(now));
        _scheduler = scheduler ?? throw new ArgumentNullException(nameof(scheduler));
        _random = random ?? Random.Shared.NextDouble;
        _rotation = new RefreshRotation(store, client, now);
        _issuer = client.Origin.GetLeftPart(UriPartial.Authority);
        _nonProduction = !string.Equals(_issuer, ProductionOrigin, StringComparison.Ordinal);

        try
        {
            _lock = store.AcquireLock();
        }
        catch (AccountLockedException)
        {
            _lockFailure = "account-locked";
        }
        catch (InvalidOperationException)
        {
            _lockFailure = "account-folder-unusable";
        }

        _current = ReadStored();
        if (_lockFailure is not null) _current = _current with { LastRenewal = new RenewalOutcome(_now(), RenewalResult.AccountLocked, _lockFailure) };
    }

    /// <summary>The licence as the app knows it now.</summary>
    public LicenceSnapshot Current => Volatile.Read(ref _current);

    /// <summary>Raised on the thread pool, in order, after every change of <see cref="Current"/>. Marshal to the UI yourself.</summary>
    public event Action<LicenceSnapshot>? Changed;

    /// <summary>False when another process holds the account folder (or it cannot be used): this process never refreshes.</summary>
    public bool HoldsAccountLock => _lock is not null;

    /// <summary>The service's one rotation over its store (the launch gate settles an interrupted refresh through it).</summary>
    internal RefreshRotation Rotation => _rotation;

    // ---- the loop ------------------------------------------------------------------------------------------------------------

    /// <summary>Starts the background tick. Idempotent. Does nothing without the lock.</summary>
    public void StartBackground()
    {
        ThrowIfDisposed();
        if (!HoldsAccountLock) return;
        lock (_gate)
        {
            if (_loopWanted) return;
            _loopWanted = true;
            ScheduleTickLocked(TickDelay());
        }
    }

    /// <summary>
    /// One renewal now (the Check now button, <c>account.renew</c>, a tick). Bounded by <see cref="RenewalBudget"/>. Never throws for
    /// a platform or local failure (the outcome says what happened); throws <see cref="OperationCanceledException"/> only for
    /// <paramref name="ct"/> or disposal.
    /// </summary>
    public async Task<RenewalOutcome> RenewNowAsync(CancellationToken ct)
    {
        ThrowIfDisposed();
        if (!HoldsAccountLock) return Apply(new RenewalOutcome(_now(), RenewalResult.AccountLocked, _lockFailure), null);
        return await RenewAsync(ct).ConfigureAwait(false);
    }

    private async Task<RenewalOutcome> RenewAsync(CancellationToken ct)
    {
        using var budget = CancellationTokenSource.CreateLinkedTokenSource(ct, _lifetime.Token);
        using var timer = _scheduler.Schedule(RenewalBudget, () => Cancel(budget));
        Renewal result;
        var entered = false;
        try
        {
            await _op.WaitAsync(budget.Token).ConfigureAwait(false);
            entered = true;
            result = await RenewCoreAsync(budget.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested && !_lifetime.IsCancellationRequested)
        {
            result = new Renewal(Outcome(RenewalResult.Unreachable, "timeout"), null);
        }
        finally
        {
            if (entered) _op.Release();
        }
        return Apply(result.Outcome, result.Snapshot);
    }

    /// <summary>One renewal under <see cref="_op"/>. Returns the outcome and, when renewed, the new snapshot. Throws only cancellation.</summary>
    private async Task<Renewal> RenewCoreAsync(CancellationToken ct)
    {
        var load = _store.Load();
        if (load.Unreadable is not null) return SignedOut("account-unreadable");
        if (load.State is not { } state) return new Renewal(Outcome(RenewalResult.NotSignedIn, "no-account"), null);
        // A credential issued by one platform is never sent to another (a dev override set or cleared since sign-in).
        if (!string.Equals(state.Origin, _issuer, StringComparison.Ordinal)) return SignedOut("origin-changed");
        if (_keys.Open(state.KeyName) is not { } key) return SignedOut("key-missing");

        try
        {
            var lease = await _rotation.CallWithAccessAsync(state, key, (access, c) => _client.RenewLeaseAsync(key, access, c), ct).ConfigureAwait(false);

            MachineMe? me = null;
            try
            {
                me = await _rotation.CallWithAccessAsync(state, key, (access, c) => _client.GetMeAsync(key, access, c), ct).ConfigureAwait(false);
            }
            catch (Exception e) when (e is PlatformException or PlatformUnavailableException or OperationCanceledException)
            {
                // Names are best-effort: the lease is what matters, and it is already in hand.
            }

            try
            {
                var jwks = await _client.FetchJwksAsync(ct).ConfigureAwait(false);
                if (jwks.Keys.Count > 0) _store.SaveJwksCache(jwks);
            }
            catch (Exception e) when (e is PlatformException or OperationCanceledException)
            {
                // The bundled keys and the previous cache still verify; the next renewal tries again.
            }

            if (VerifyLease(lease.Lease, state, key) is not { } claims) return new Renewal(Outcome(RenewalResult.Refused, "lease-invalid"), null);

            // On the stored state, under the rotation's gate: the credential written back is the one the rotation just saved.
            using var save = new CancellationTokenSource(TimeSpan.FromSeconds(10));
            var saved = await _rotation.UpdateAccountAsync(s => s with
            {
                Lease = lease.Lease,
                Org = me is not null && me.Org.Id == s.Org.Id ? new AccountOrg(me.Org.Id, me.Org.Name) : s.Org,
                Show = me is null ? s.Show : me.Machine.Show is { } show ? new AccountShow(show.Id, show.Name, show.Slug) : null,
            }, save.Token).ConfigureAwait(false);

            var outcome = Outcome(RenewalResult.Renewed, null);
            return new Renewal(outcome, FromAccount(saved, claims, lease.Reason) with { LastRenewal = outcome });
        }
        catch (SignedOutException e)
        {
            return SignedOut(e.Reason);
        }
        catch (PlatformUnavailableException e)
        {
            return new Renewal(Outcome(RenewalResult.Quarantined, e.Reason), null);
        }
        catch (PlatformException e) when (e.MeansSignedOut)
        {
            return SignedOut(e.Code);
        }
        catch (PlatformException e) when (e.Transport || e.Status >= 500)
        {
            return new Renewal(Outcome(RenewalResult.Unreachable, e.Code), null);
        }
        catch (PlatformException e)
        {
            return new Renewal(Outcome(RenewalResult.Refused, e.Code), null);
        }
        catch (AccountLockedException)
        {
            return new Renewal(Outcome(RenewalResult.AccountLocked, "account-locked"), null);
        }
        catch (OperationCanceledException)
        {
            throw;
        }
        catch (Exception)
        {
            return new Renewal(Outcome(RenewalResult.Failed, "internal-error"), null);
        }
    }

    /// <summary>Applies a renewal's outcome to the snapshot and the loop's schedule, then raises <see cref="Changed"/>.</summary>
    private RenewalOutcome Apply(RenewalOutcome outcome, LicenceSnapshot? renewed)
    {
        lock (_gate)
        {
            var next = renewed ?? _current with { LastRenewal = outcome };
            switch (outcome.Result)
            {
                case RenewalResult.Renewed:
                    _failures = 0;
                    if (_loopWanted && !_loopStopped) ScheduleTickLocked(TickDelay());
                    break;
                case RenewalResult.SignedOut:
                    // The running tier stays (spec 8.2); the lease file stays for the next launch to decide.
                    next = next with { SignedIn = false, SignedOutReason = outcome.Reason };
                    StopLoopLocked();
                    break;
                case RenewalResult.NotSignedIn:
                    next = next with { SignedIn = false };
                    if (_loopWanted && !_loopStopped) ScheduleTickLocked(TickDelay());
                    break;
                case RenewalResult.AccountLocked:
                    break;
                default:
                    _failures++;
                    if (_loopWanted && !_loopStopped) ScheduleTickLocked(Backoff[Math.Min(_failures, Backoff.Count) - 1]);
                    break;
            }
            SetLocked(next);
        }
        return outcome;
    }

    private async Task OnTickAsync(object token)
    {
        lock (_gate)
        {
            if (!ReferenceEquals(_tickToken, token) || !_loopWanted || _loopStopped || _disposed != 0) return;
            _tick = null;
        }
        try
        {
            if (ShouldRenew())
            {
                await RenewAsync(CancellationToken.None).ConfigureAwait(false);
                return; // Apply rescheduled
            }
            lock (_gate)
            {
                if (_loopWanted && !_loopStopped && _disposed == 0 && _tick is null) ScheduleTickLocked(TickDelay());
            }
        }
        catch (Exception)
        {
            // The loop never throws out (disposal cancels it; anything else backs off).
            lock (_gate)
            {
                if (_loopWanted && !_loopStopped && _disposed == 0 && _tick is null) ScheduleTickLocked(Backoff[0]);
            }
        }
    }

    private bool ShouldRenew()
    {
        lock (_gate)
        {
            var s = _current;
            if (!s.SignedIn || !HoldsAccountLock) return false;
            return _failures > 0 || s.LeaseTier != LicenceTier.Licensed || s.RenewAfter is not { } renewAfter || _now() >= renewAfter;
        }
    }

    private TimeSpan TickDelay() => TickInterval + TickJitter * (Math.Clamp(_random(), 0, 1) * 2 - 1);

    private void ScheduleTickLocked(TimeSpan delay)
    {
        _tick?.Dispose();
        var token = new object();
        _tickToken = token;
        _tick = _scheduler.Schedule(delay, () => OnTickAsync(token));
    }

    private void StopLoopLocked()
    {
        _loopStopped = true;
        _tickToken = null;
        _tick?.Dispose();
        _tick = null;
    }

    // ---- sign-in --------------------------------------------------------------------------------------------------------------

    /// <summary>
    /// Starts a device sign-in: detects the cloud, deletes the old key and account, refreshes the JWKS cache, creates a new key and
    /// runs R37. <see cref="DeviceSignIn.Completion"/> polls R38 at the platform's interval and saves the account when approved.
    /// Throws <see cref="AccountLockedException"/> without the lock, <see cref="PlatformException"/> when R37 fails.
    /// </summary>
    public async Task<DeviceSignIn> BeginDeviceSignInAsync(CancellationToken ct)
    {
        ThrowIfDisposed();
        var detection = await PrepareSignInAsync(ct).ConfigureAwait(false);
        var key = _keys.Create();
        DeviceCodeAnswer code;
        try
        {
            code = await _client.RequestDeviceCodeAsync(key, Product, MachineInfo.ForThisMachine(detection.Cloud ? "cloud" : "venue"), ct).ConfigureAwait(false);
        }
        catch
        {
            _keys.Delete(key.Name);
            throw;
        }

        var cancel = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
        var flow = new DeviceSignIn(code.UserCode, code.VerificationUri, code.VerificationUriComplete, _now().AddSeconds(code.ExpiresIn), cancel);
        lock (_gate) _signIn = flow;
        flow.Completion = Task.Run(() => CompleteDeviceSignInAsync(flow, key, code, cancel));
        return flow;
    }

    private async Task<SignInResult> CompleteDeviceSignInAsync(DeviceSignIn flow, IMachineKey key, DeviceCodeAnswer code, CancellationTokenSource cancel)
    {
        var signedIn = false;
        try
        {
            var poll = await _client.PollUntilDoneAsync(key, code, DelayAsync, cancel.Token).ConfigureAwait(false);
            switch (poll)
            {
                case DevicePoll.Granted g:
                    var result = await CommitAsync(key, g.Grant, "device", cancel.Token).ConfigureAwait(false);
                    signedIn = result.Succeeded;
                    return result;
                case DevicePoll.Denied:
                    return new SignInResult(SignInStatus.Denied, "access_denied");
                case DevicePoll.Expired:
                    return new SignInResult(SignInStatus.Expired, "expired_token");
                case DevicePoll.Failed f:
                    // invalid_grant here means the code was already used, not a sign-out (PollDeviceTokenAsync).
                    return new SignInResult(SignInStatus.Failed, f.Error.Code);
                default:
                    return new SignInResult(SignInStatus.Failed, "unexpected-answer");
            }
        }
        catch (OperationCanceledException)
        {
            return new SignInResult(SignInStatus.Cancelled, null);
        }
        catch (PlatformException e)
        {
            return new SignInResult(SignInStatus.Failed, e.Code);
        }
        catch (AccountLockedException)
        {
            return new SignInResult(SignInStatus.Failed, "account-locked");
        }
        catch (Exception)
        {
            return new SignInResult(SignInStatus.Failed, "internal-error");
        }
        finally
        {
            if (!signedIn) _keys.Delete(key.Name);
            lock (_gate)
            {
                if (ReferenceEquals(_signIn, flow)) _signIn = null;
            }
            cancel.Dispose();
        }
    }

    /// <summary>
    /// Enrols this machine with an enrolment token (R39). Same preparation as device sign-in; the kind hint is <c>cloud</c> when
    /// detected, else null. Throws <see cref="AccountLockedException"/> without the lock; platform failures are results.
    /// </summary>
    public async Task<SignInResult> EnrolAsync(string token, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(token);
        ThrowIfDisposed();
        var detection = await PrepareSignInAsync(ct).ConfigureAwait(false);
        var key = _keys.Create();
        var signedIn = false;
        try
        {
            var grant = await _client.EnrolAsync(key, token, MachineInfo.ForThisMachine(detection.Cloud ? "cloud" : null), ct).ConfigureAwait(false);
            var result = await CommitAsync(key, grant, "enrolment", ct).ConfigureAwait(false);
            signedIn = result.Succeeded;
            return result;
        }
        catch (PlatformException e)
        {
            return new SignInResult(SignInStatus.Failed, e.Code);
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested || _lifetime.IsCancellationRequested)
        {
            return new SignInResult(SignInStatus.Cancelled, null);
        }
        finally
        {
            if (!signedIn) _keys.Delete(key.Name);
        }
    }

    /// <summary>The cloud check, then (under the lock) the old key and account deleted, then R1 into the JWKS cache.</summary>
    private async Task<CloudDetection> PrepareSignInAsync(CancellationToken ct)
    {
        RequireLock();
        CancelSignIn();
        var detection = await _detector.DetectAsync(ct).ConfigureAwait(false);

        await _op.WaitAsync(ct).ConfigureAwait(false);
        try
        {
            if (_store.Load().State is { } old) _keys.Delete(old.KeyName);
            _store.Clear();
            lock (_gate)
            {
                StopLoopLocked();
                _failures = 0;
                SetLocked(SignedOutSnapshot(null) with { LastRenewal = _current.LastRenewal });
            }
        }
        finally
        {
            _op.Release();
        }

        try
        {
            _store.SaveJwksCache(await _client.FetchJwksAsync(ct).ConfigureAwait(false));
        }
        catch (PlatformException)
        {
            // The bundled keys still verify; the first renewal fetches R1 again.
        }
        return detection;
    }

    /// <summary>Saves a fresh grant as the account (a new account, not a change to a stored one), caches its access token, starts the loop.</summary>
    private async Task<SignInResult> CommitAsync(IMachineKey key, MachineGrant grant, string signedInBy, CancellationToken ct)
    {
        await _op.WaitAsync(ct).ConfigureAwait(false);
        try
        {
            var state = _store.WithRefresh(new AccountState(
                V: AccountState.CurrentVersion,
                Origin: _issuer,
                Issuer: _issuer,
                MachineId: grant.MachineId,
                Org: new AccountOrg(grant.Org.Id, grant.Org.Name),
                Show: grant.Show is { } s ? new AccountShow(s.Id, s.Name, s.Slug) : null,
                Kind: grant.Kind,
                Product: Product,
                KeyName: key.Name,
                SignedInBy: signedInBy,
                Lease: grant.Lease,
                Refresh: null,
                RefreshInFlight: null), grant.RefreshToken);
            _store.Save(state);
            _rotation.UseAccessToken(grant.MachineId, grant.AccessToken, grant.ExpiresIn);
            var claims = VerifyLease(grant.Lease, state, key);
            lock (_gate)
            {
                _failures = 0;
                _loopStopped = false;
                SetLocked(FromAccount(state, claims, trialReason: null) with { LastRenewal = _current.LastRenewal });
                if (_loopWanted) ScheduleTickLocked(TickDelay());
            }
            return new SignInResult(SignInStatus.SignedIn, null);
        }
        finally
        {
            _op.Release();
        }
    }

    private void CancelSignIn()
    {
        DeviceSignIn? flow;
        lock (_gate)
        {
            flow = _signIn;
            _signIn = null;
        }
        flow?.Cancel();
    }

    /// <summary>The device-flow poll interval on the scheduler (fake in tests).</summary>
    private async Task DelayAsync(TimeSpan delay, CancellationToken ct)
    {
        var done = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        using var timer = _scheduler.Schedule(delay, () =>
        {
            done.TrySetResult();
            return Task.CompletedTask;
        });
        using var registration = ct.Register(() => done.TrySetCanceled(ct));
        await done.Task.ConfigureAwait(false);
    }

    // ---- sign-out -------------------------------------------------------------------------------------------------------------

    /// <summary>
    /// <c>force: false</c> runs R42 within <see cref="RenewalBudget"/>: on success the key and the account are deleted; when the platform
    /// cannot be reached the result is <see cref="SignOutStatus.Unreachable"/> with the lease expiry and nothing changes, so the UI can
    /// offer Retry or "Sign out anyway". <c>force: true</c> clears locally without the platform (the seat stays taken until the lease
    /// ends or an admin releases it). Throws <see cref="AccountLockedException"/> without the lock.
    /// </summary>
    public async Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct)
    {
        ThrowIfDisposed();
        RequireLock();
        CancelSignIn();
        if (force)
        {
            await _op.WaitAsync(ct).ConfigureAwait(false);
            try
            {
                return ClearLocal("signed-out");
            }
            finally
            {
                _op.Release();
            }
        }

        using var budget = CancellationTokenSource.CreateLinkedTokenSource(ct, _lifetime.Token);
        using var timer = _scheduler.Schedule(RenewalBudget, () => Cancel(budget));
        var expires = Current.LeaseExpires;
        var entered = false;
        try
        {
            await _op.WaitAsync(budget.Token).ConfigureAwait(false);
            entered = true;
            var load = _store.Load();
            if (load.State is not { } state) return ClearLocal("signed-out");
            if (!string.Equals(state.Origin, _issuer, StringComparison.Ordinal)) return new SignOutResult(SignOutStatus.Failed, expires, "origin-changed");
            if (_keys.Open(state.KeyName) is not { } key) return new SignOutResult(SignOutStatus.Failed, expires, "key-missing");
            await _rotation.CallWithAccessAsync(state, key, async (access, c) =>
            {
                await _client.SignOutAsync(key, access, c).ConfigureAwait(false);
                return true;
            }, budget.Token).ConfigureAwait(false);
            return ClearLocal("signed-out");
        }
        catch (SignedOutException)
        {
            return ClearLocal("signed-out"); // the platform no longer knows the machine either
        }
        catch (PlatformException e) when (e.MeansSignedOut)
        {
            return ClearLocal("signed-out");
        }
        catch (PlatformUnavailableException e)
        {
            return new SignOutResult(SignOutStatus.Unreachable, expires, e.Reason);
        }
        catch (PlatformException e) when (e.Transport || e.Status >= 500)
        {
            return new SignOutResult(SignOutStatus.Unreachable, expires, e.Code);
        }
        catch (PlatformException e)
        {
            return new SignOutResult(SignOutStatus.Failed, expires, e.Code);
        }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested && !_lifetime.IsCancellationRequested)
        {
            return new SignOutResult(SignOutStatus.Unreachable, expires, "timeout");
        }
        finally
        {
            if (entered) _op.Release();
        }
    }

    /// <summary>Deletes the key, the account and the JWKS cache, and stops the loop. Under <see cref="_op"/>.</summary>
    private SignOutResult ClearLocal(string reason)
    {
        if (_store.Load().State is { } state) _keys.Delete(state.KeyName);
        _store.Clear();
        lock (_gate)
        {
            StopLoopLocked();
            _failures = 0;
            SetLocked(SignedOutSnapshot(reason) with { LastRenewal = _current.LastRenewal });
        }
        return new SignOutResult(SignOutStatus.SignedOut, null, reason);
    }

    // ---- snapshots ------------------------------------------------------------------------------------------------------------

    /// <summary>The snapshot of the stored account at construction. Never throws.</summary>
    private LicenceSnapshot ReadStored()
    {
        try
        {
            var load = _store.Load();
            if (load.Unreadable is not null) return SignedOutSnapshot("account-unreadable");
            if (load.State is not { } state) return SignedOutSnapshot(null);
            if (!string.Equals(state.Origin, _issuer, StringComparison.Ordinal)) return SignedOutSnapshot("origin-changed");
            if (state.Refresh is null) return SignedOutSnapshot("signed-out");
            if (_keys.Open(state.KeyName) is not { } key) return SignedOutSnapshot("key-missing");
            return FromAccount(state, VerifyLease(state.Lease, state, key), trialReason: null);
        }
        catch (Exception)
        {
            return SignedOutSnapshot("account-unreadable");
        }
    }

    private LicenceSnapshot FromAccount(AccountState state, LeaseClaims? claims, string? trialReason) => new(
        SignedIn: true,
        Org: new OrgRef(state.Org.Id, state.Org.Name),
        Show: state.Show is { } s ? new ShowRef(s.Id, s.Name, s.Slug) : null,
        Kind: state.Kind,
        LeaseTier: claims is null ? LicenceTier.None : claims.Licensed ? LicenceTier.Licensed : LicenceTier.Trial,
        LeaseExpires: claims is null ? null : DateTimeOffset.FromUnixTimeSeconds(claims.Expires),
        RenewAfter: claims is null ? null : DateTimeOffset.FromUnixTimeSeconds(claims.RenewAfter),
        LastRenewal: null,
        SignedOutReason: null,
        TrialReason: claims is { Licensed: false } && trialReason is "no-free-seats" or "seats-over-limit" ? trialReason : null,
        NonProductionOrigin: _nonProduction);

    private LicenceSnapshot SignedOutSnapshot(string? reason) =>
        new(false, null, null, null, LicenceTier.None, null, null, null, reason, null, _nonProduction);

    /// <summary>
    /// The lease verified offline on this clock against the bundled keys plus the cached JWKS (C2), with its product, machine and org
    /// checked against the account. Null when it does not verify (the reason is the launch gate's to name).
    /// </summary>
    private LeaseClaims? VerifyLease(string lease, AccountState state, IMachineKey key)
    {
        try
        {
            var claims = LeaseVerifier.Verify(lease, Jwks.Merge(Jwks.Bundled(), _store.LoadJwksCache()), _issuer, _now().ToUnixTimeSeconds(), key.Thumbprint);
            return claims.Product == Product && claims.Machine == state.MachineId && claims.Org == state.Org.Id ? claims : null;
        }
        catch (Exception)
        {
            return null;
        }
    }

    private void SetLocked(LicenceSnapshot next)
    {
        Volatile.Write(ref _current, next);
        Publish(next);
    }

    /// <summary>Queues <see cref="Changed"/> on the thread pool behind the previous one: in order, never inline, never awaited.</summary>
    private void Publish(LicenceSnapshot snapshot)
    {
        lock (_eventGate)
        {
            _events = _events.ContinueWith(_ =>
            {
                try
                {
                    Changed?.Invoke(snapshot);
                }
                catch (Exception)
                {
                    // A subscriber's failure is its own; the next event still goes.
                }
            }, CancellationToken.None, TaskContinuationOptions.DenyChildAttach, TaskScheduler.Default);
        }
    }

    /// <summary>Test seam: completes when every <see cref="Changed"/> raised so far has run.</summary>
    internal Task FlushEventsAsync()
    {
        lock (_eventGate) return _events;
    }

    // ---- plumbing -------------------------------------------------------------------------------------------------------------

    private RenewalOutcome Outcome(RenewalResult result, string? reason) => new(_now(), result, reason);

    private Renewal SignedOut(string reason) => new(Outcome(RenewalResult.SignedOut, reason), null);

    private static Task Cancel(CancellationTokenSource cts)
    {
        try
        {
            cts.Cancel();
        }
        catch (ObjectDisposedException)
        {
        }
        return Task.CompletedTask;
    }

    private void RequireLock()
    {
        if (!HoldsAccountLock) throw new AccountLockedException();
    }

    private void ThrowIfDisposed() => ObjectDisposedException.ThrowIf(Volatile.Read(ref _disposed) != 0, this);

    /// <summary>Stops the loop and any sign-in, lets the running operation end, and releases the account lock.</summary>
    public async ValueTask DisposeAsync()
    {
        if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
        lock (_gate) StopLoopLocked();
        CancelSignIn();
        _lifetime.Cancel();
        var entered = await _op.WaitAsync(TimeSpan.FromSeconds(5)).ConfigureAwait(false);
        try
        {
            _lock?.Dispose();
        }
        finally
        {
            if (entered) _op.Release();
        }
    }

    private sealed record Renewal(RenewalOutcome Outcome, LicenceSnapshot? Snapshot);
}
