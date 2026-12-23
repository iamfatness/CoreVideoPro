namespace CoreVideoPro.Licensing;

/// <summary>
/// The app's licence (Task 4): sign-in, the background renewal loop, sign-out, and the <see cref="Current"/> snapshot.
///
/// <para><b>Off the caller's thread (fix round 1, I2).</b> The constructor only stores its arguments. Every file, DPAPI and CNG
/// operation (taking the lock, reading the account, opening keys, verifying leases) runs on the thread pool: in
/// <see cref="InitializeAsync"/> (started by <see cref="StartBackground"/> or by the first public call), and inside every public async
/// method, each of which hands its whole body to the thread pool before doing anything. A caller on the UI thread gets its task back
/// at once, and no continuation is posted back to its context. Until initialisation finishes, <see cref="Current"/> is signed out
/// with the reason <c>loading</c>.</para>
///
/// <para><b>The lock.</b> Initialisation takes the account folder's lock and holds it until disposed (contract P1). When another
/// process holds it, or the folder cannot be used, <see cref="HoldsAccountLock"/> is false and the service says so:
/// <see cref="LicenceSnapshot.LastRenewal"/> is <see cref="RenewalResult.AccountLocked"/> (<c>account-locked</c> or
/// <c>account-folder-unusable</c>), renewals return that outcome without touching the network, sign-in and sign-out throw
/// <see cref="AccountLockedException"/>, and the loop never runs. It never refreshes without the lock.</para>
///
/// <para><b>One rotation.</b> Every refresh and every account change goes through the service's one <see cref="RefreshRotation"/>;
/// leases and names are saved with <see cref="RefreshRotation.UpdateAccountAsync"/> on the stored state, never from a copy, so a
/// superseded refresh credential is never written back. The only direct save writes a brand-new account at sign-in.</para>
///
/// <para><b>The loop.</b> A tick every <see cref="TickInterval"/> ± <see cref="TickJitter"/>. It renews when the lease is a trial (a
/// granted seat is noticed within 5 min), when there is no verified lease, when <c>now &gt;= renew_after</c>, or while backing off.
/// A renewal is R40 as needed, R41, R43 best-effort for names, then R1 into the JWKS cache (on a trial, R43 and R1 at most every
/// <see cref="ExtrasInterval"/>, and R1 at once if the new lease's key is unknown); the new lease is verified and stored whatever its
/// tier. Failures back off 1, 2, 4, 8, 16, then 30 min; success resets; <see cref="RenewalResult.Busy"/> is not a failure. A
/// <see cref="SignedOutException"/> (or a sign-out code from the platform) sets <see cref="LicenceSnapshot.SignedIn"/> false with its
/// reason and stops the loop; the lease file stays for the next launch to decide. A quarantined credential is a renewal failure, not
/// a sign-out. The loop never throws.</para>
///
/// <para><b>Re-sign-in (fix round 1 ruling, deviating from the brief).</b> A sign-in never destroys a working licence before the new
/// one exists. The old key and account stay, and keep renewing, until the new device flow or enrolment returns a grant and the new
/// account is saved. Only then is the old machine signed out at the platform (R42, best-effort, with its own key and access token, so
/// its seat is freed) and its key deleted. If R42 fails, the old key is still deleted and the snapshot says
/// <see cref="LicenceSnapshot.PreviousSeatHeld"/> until its lease ends or an admin releases it. A cancelled, expired, denied or failed
/// sign-in leaves the old account exactly as it was.</para>
///
/// <para><b>Never on air (spec 8.2).</b> Each renewal and sign-out is bounded by <see cref="RenewalBudget"/> on the scheduler,
/// separate from the client's per-call timeout, so a black-holed platform gives up in time (a scheduler-time bound: a starved thread
/// pool can fire it late, while each HTTP call stays bounded by the client's own timeout). A clock passing the lease's expiry changes
/// no tier; only a renewal's answer does. <see cref="Changed"/> is raised in order on the thread pool, never on the caller's thread,
/// and nothing waits for a subscriber. <see cref="LicenceSnapshot.LeaseTier"/> is the stored lease's tier, not the running tier.</para>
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

    /// <summary>On a trial (renewing every tick), R43 names and R1 keys are fetched at most this often.</summary>
    public static readonly TimeSpan ExtrasInterval = TimeSpan.FromHours(1);

    public static readonly IReadOnlyList<TimeSpan> Backoff =
    [
        TimeSpan.FromMinutes(1), TimeSpan.FromMinutes(2), TimeSpan.FromMinutes(4), TimeSpan.FromMinutes(8), TimeSpan.FromMinutes(16), TimeSpan.FromMinutes(30),
    ];

    /// <summary>The lease save after R41 is deliberately outside the budget (a lease in hand is not thrown away), but bounded by this.</summary>
    private static readonly TimeSpan SaveBound = TimeSpan.FromSeconds(10);

    private readonly AccountStore _store;
    private readonly IMachineKeyStore _keys;
    private readonly PlatformClient _client;
    private readonly CloudKindDetector _detector;
    private readonly Func<DateTimeOffset> _now;
    private readonly ITimerScheduler _scheduler;
    private readonly Func<double> _random;
    private readonly Action<string>? _log;
    private readonly RefreshRotation _rotation;
    private readonly string _issuer;
    private readonly bool _nonProduction;
    private readonly CancellationTokenSource _lifetime = new();
    private readonly SemaphoreSlim _op = new(1, 1); // one renewal, sign-in commit or sign-out at a time
    private readonly object _gate = new();
    private readonly object _eventGate = new();

    private IDisposable? _lock;
    private string? _lockFailure;
    private Task? _init;
    private Task<LaunchDecision>? _launch;
    private bool _initialized;
    private LicenceSnapshot _current;
    private Task _events = Task.CompletedTask;
    private bool _loopWanted;
    private bool _loopStopped;
    private int _failures;
    private IDisposable? _tick;
    private object? _tickToken;
    private DeviceSignIn? _signIn;
    private DateTimeOffset? _lastExtras;
    private bool _previousSeatHeld;
    private DateTimeOffset? _previousSeatHeldUntil;
    private int _disposed;

    /// <summary>Stores its arguments; does no I/O (call <see cref="InitializeAsync"/> or <see cref="StartBackground"/>).</summary>
    public LicenceService(AccountStore store, IMachineKeyStore keys, PlatformClient client, CloudKindDetector detector, Func<DateTimeOffset> now,
        ITimerScheduler scheduler, Func<double>? random = null, Action<string>? log = null)
    {
        _store = store ?? throw new ArgumentNullException(nameof(store));
        _keys = keys ?? throw new ArgumentNullException(nameof(keys));
        _client = client ?? throw new ArgumentNullException(nameof(client));
        _detector = detector ?? throw new ArgumentNullException(nameof(detector));
        _now = now ?? throw new ArgumentNullException(nameof(now));
        _scheduler = scheduler ?? throw new ArgumentNullException(nameof(scheduler));
        _random = random ?? Random.Shared.NextDouble;
        _log = log;
        _rotation = new RefreshRotation(store, client, now);
        _issuer = client.Origin.GetLeftPart(UriPartial.Authority);
        _nonProduction = !string.Equals(_issuer, ProductionOrigin, StringComparison.Ordinal);
        _current = SignedOutSnapshot("loading");
    }

    /// <summary>The licence as the app knows it now.</summary>
    public LicenceSnapshot Current => Volatile.Read(ref _current);

    /// <summary>Raised on the thread pool, in order, after every change of <see cref="Current"/>. Marshal to the UI yourself.</summary>
    public event Action<LicenceSnapshot>? Changed;

    /// <summary>
    /// False until initialisation took the account folder's lock, and for good when another process holds it (or the folder cannot be
    /// used): this process then never refreshes.
    /// </summary>
    public bool HoldsAccountLock => Volatile.Read(ref _lock) is not null;

    /// <summary>The service's one rotation over its store (the launch gate settles an interrupted refresh through it).</summary>
    internal RefreshRotation Rotation => _rotation;

    /// <summary>
    /// Takes the lock and reads the stored account, on the thread pool. Idempotent; every public call starts it. Never faults: a lock
    /// it cannot take, or an account it cannot read, is a state of <see cref="Current"/>.
    /// </summary>
    public Task InitializeAsync()
    {
        ThrowIfDisposed();
        return Task.Run(EnsureInitialized);
    }

    /// <summary>
    /// The first initialisation (once), then, while this process does not hold the lock, one more try at taking it (fix round 2, N3:
    /// another process may have exited, or the folder may have become usable). Call only from the thread pool. Never faults.
    /// </summary>
    private async Task EnsureInitialized()
    {
        Task init;
        lock (_gate) init = _init ??= Task.Run(InitializeCoreAsync);
        await init.ConfigureAwait(false);
        if (!HoldsAccountLock && Volatile.Read(ref _disposed) == 0) await RetryLockAsync().ConfigureAwait(false);
    }

    /// <summary>Takes the lock, or names why not. Never throws: any failure that is not another process is <c>account-folder-unusable</c>.</summary>
    private IDisposable? TryAcquireLock(out string? failure)
    {
        failure = null;
        try
        {
            return _store.AcquireLock();
        }
        catch (AccountLockedException)
        {
            failure = "account-locked";
        }
        catch (Exception)
        {
            failure = "account-folder-unusable";
        }
        return null;
    }

    private async Task RetryLockAsync()
    {
        var held = TryAcquireLock(out var failure);
        if (held is null)
        {
            lock (_gate) _lockFailure = failure;
            return;
        }
        var recovery = await RecoverInterruptedRefreshAsync().ConfigureAwait(false);
        var snapshot = ReadStored() with { LastRenewal = recovery };
        lock (_gate)
        {
            if (_disposed != 0 || _lock is not null)
            {
                held.Dispose();
                return;
            }
            Volatile.Write(ref _lock, held);
            _lockFailure = null;
            _loopStopped = false;
            if (recovery is not null) _failures = 1;
            SetLocked(snapshot);
            if (_loopWanted) ScheduleTickLocked(TickDelay());
        }
    }

    private async Task InitializeCoreAsync()
    {
        var held = TryAcquireLock(out var failure);
        // Before the first tick or any refresh (L1 landing fix I1): an R40 that a close or crash interrupted gets its one allowed
        // retry now, while it may still be inside the platform's window.
        var recovery = held is not null ? await RecoverInterruptedRefreshAsync().ConfigureAwait(false) : null;
        var snapshot = ReadStored();
        if (recovery is not null) snapshot = snapshot with { LastRenewal = recovery };
        lock (_gate)
        {
            if (_disposed != 0)
            {
                held?.Dispose();
                return;
            }
            Volatile.Write(ref _lock, held);
            _lockFailure = failure;
            if (failure is not null) snapshot = snapshot with { LastRenewal = new RenewalOutcome(_now(), RenewalResult.AccountLocked, failure) };
            if (recovery is not null) _failures = 1; // the loop's first tick retries
            _initialized = true;
            SetLocked(snapshot);
            if (_loopWanted && held is not null && !_loopStopped) ScheduleTickLocked(TickDelay());
        }
    }

    /// <summary>
    /// Settles an R40 the last run sent without saving its answer (<see cref="RefreshRotation.RecoverAfterLaunchAsync"/>: one retry
    /// with the same credential inside the window, else quarantine without presenting). Runs with the lock held, before anything
    /// else may refresh. Null when there was nothing to settle or it settled; otherwise the outcome to show. A sign-out it causes is
    /// persisted by the rotation, so the stored account read after it says so. Never throws.
    /// </summary>
    private async Task<RenewalOutcome?> RecoverInterruptedRefreshAsync()
    {
        try
        {
            var load = _store.Load();
            if (load.State is not { RefreshInFlight: not null, PossiblySpent: false } state) return null;
            if (state.Refresh is null || !string.Equals(state.Origin, _issuer, StringComparison.Ordinal)) return null;
            if (_keys.Open(state.KeyName) is not { } key) return null;
            using var budget = new Budget(this, CancellationToken.None);
            await _op.WaitAsync(budget.Token).ConfigureAwait(false);
            try
            {
                await _rotation.RecoverAfterLaunchAsync(state, key, budget.Token).ConfigureAwait(false);
                return null;
            }
            finally
            {
                _op.Release();
            }
        }
        catch (SignedOutException)
        {
            return null; // persisted: ReadStored reads the reason from the account
        }
        catch (PlatformUnavailableException e)
        {
            return Outcome(RenewalResult.Quarantined, e.Reason);
        }
        catch (PlatformException e)
        {
            return Outcome(e.Transport || e.Status >= 500 ? RenewalResult.Unreachable : RenewalResult.Refused, e.Code);
        }
        catch (OperationCanceledException)
        {
            return Outcome(RenewalResult.Unreachable, "timeout");
        }
        catch (Exception)
        {
            Log("licence: settling an interrupted refresh at launch failed");
            return Outcome(RenewalResult.Failed, "internal-error");
        }
    }

    // ---- the launch decision (Task 9, contract P4) -----------------------------------------------------------------------------

    /// <summary>
    /// The whole enforced launch decision (initialisation, settling an interrupted R40, and the renewal of
    /// <see cref="LaunchDecision.RenewThenDecide"/> together), on the scheduler. P4: the gate tries for up to 10 s, never longer.
    /// </summary>
    public static readonly TimeSpan LaunchBudget = TimeSpan.FromSeconds(10);

    /// <summary>
    /// The licence decision at launch (contract P4), made once per process: every call returns the first call's task.
    /// <list type="bullet">
    /// <item>Not <paramref name="enforced"/> (a dev build): <c>Start(NotEnforced)</c> at once. Nothing is initialised, locked or read.</item>
    /// <item>Enforced, on the thread pool and within ONE <see cref="LaunchBudget"/>: initialisation (the lock, and an R40 a close or
    /// crash interrupted is settled by <see cref="RefreshRotation.RecoverAfterLaunchAsync"/>), then <see cref="LaunchGate.Decide"/> on
    /// the stored account, the machine key, the bundled keys plus this origin's JWKS cache and this clock;
    /// <see cref="LaunchDecision.RenewThenDecide"/> runs one renewal (the Check now path, through the one <see cref="RefreshRotation"/>)
    /// and decides again. When the budget runs out first, the decision is made at once from what is stored at that moment (a
    /// <c>Start</c> needs a stored lease that verifies with a credential present), and initialisation, with any R40 it is settling,
    /// carries on in the background through the same rotation; no renewal starts for the launch after the budget. A lease that still
    /// does not verify is <see cref="LaunchDecision.SignIn"/> with its reason. Without the lock nothing is renewed.</item>
    /// </list>
    /// <paramref name="checking"/> (Task 10) is called once, on the thread pool, just before that renewal goes to the platform, so the
    /// app can show <c>Checking your licence…</c>; a listener that throws changes nothing. Never faults.
    /// </summary>
    public Task<LaunchDecision> DecideLaunchAsync(bool enforced, CancellationToken ct, Action? checking = null)
    {
        ThrowIfDisposed();
        lock (_gate)
        {
            if (_launch is not null) return _launch;
            if (!enforced) return _launch = Task.FromResult<LaunchDecision>(new LaunchDecision.Start(LaunchLicence.NotEnforced));
            return _launch = StartBoundedDecision(ct, checking);
        }
    }

    /// <summary>
    /// A fresh enforced decision after a sign-in or enrolment in this process (Task 10: the launch sign-in window), made exactly like
    /// the launch decision (one <see cref="LaunchBudget"/>, one renewal when the stored lease does not verify) on the account stored
    /// now. Never <see cref="LaunchDecision.RenewThenDecide"/>. It does not replace the launch decision, which stays the process's
    /// first answer. Never faults.
    /// </summary>
    public Task<LaunchDecision> DecideAfterSignInAsync(CancellationToken ct)
    {
        ThrowIfDisposed();
        lock (_gate) return StartBoundedDecision(ct, checking: null);
    }

    /// <summary>Starts one bounded enforced decision. Under <see cref="_gate"/>: the cap starts now, before any work is queued.</summary>
    private Task<LaunchDecision> StartBoundedDecision(CancellationToken ct, Action? checking)
    {
        var bound = CancellationTokenSource.CreateLinkedTokenSource(ct, _lifetime.Token);
        var expired = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var timer = _scheduler.Schedule(LaunchBudget, () =>
        {
            expired.TrySetResult();
            try
            {
                bound.Cancel();
            }
            catch (ObjectDisposedException)
            {
            }
            return Task.CompletedTask;
        });
        bound.Token.Register(() => expired.TrySetResult()); // the caller's token or closing the app ends the wait the same way
        return Task.Run(() => DecideEnforcedLaunchAsync(bound, expired.Task, timer, checking));
    }

    private async Task<LaunchDecision> DecideEnforcedLaunchAsync(CancellationTokenSource bound, Task expired, IDisposable timer, Action? checking)
    {
        var work = DecideWithinBudgetAsync(bound.Token, checking);
        var first = await Task.WhenAny(work, expired).ConfigureAwait(false);
        var decision = first == work ? await work.ConfigureAwait(false) : await DecideStoredAtCapAsync().ConfigureAwait(false);
        timer.Dispose();
        // The work may still be settling an interrupted R40 (initialisation, on its own budget): the source is disposed only once it ends.
        _ = work.ContinueWith(_ => bound.Dispose(), CancellationToken.None, TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
        return decision is LaunchDecision.RenewThenDecide still ? new LaunchDecision.SignIn(still.Reason) : decision;
    }

    /// <summary>Initialisation, the gate, and the renewal of <see cref="LaunchDecision.RenewThenDecide"/>. Never faults.</summary>
    private async Task<LaunchDecision> DecideWithinBudgetAsync(CancellationToken budget, Action? checking)
    {
        try
        {
            await EnsureInitialized().ConfigureAwait(false);
            var decision = DecideStored();
            if (decision is not LaunchDecision.RenewThenDecide || !HoldsAccountLock || budget.IsCancellationRequested) return decision;
            try
            {
                checking?.Invoke();
            }
            catch (Exception)
            {
                // The listener's failure is its own: the renewal still runs.
            }
            try
            {
                await RenewAsync(budget).ConfigureAwait(false);
            }
            catch (Exception)
            {
                // Out of time, cancelled or closed: the stored account decides.
            }
            return DecideStored();
        }
        catch (Exception)
        {
            return DecideStored();
        }
    }

    /// <summary>Test seam: the bundled signing keys (<see cref="Jwks.Bundled"/>).</summary>
    internal Func<Jwks> BundledJwks { get; set; } = Jwks.Bundled;

    /// <summary>How long the cap waits before reading <c>account.json</c> a second time (landing L3 M-1).</summary>
    internal static readonly TimeSpan CapReadRetryDelay = TimeSpan.FromMilliseconds(75);

    /// <summary>
    /// The decision at the 10 s cap. The initialiser may still be replacing <c>account.json</c> (it runs on its own budget), so a read
    /// that fails with an IOException (a sharing violation) is read once more after <see cref="CapReadRetryDelay"/>; a second failure
    /// is <c>account-unreadable</c>, as before (landing L3 M-1). A damaged file is decided at once.
    /// </summary>
    private async Task<LaunchDecision> DecideStoredAtCapAsync()
    {
        AccountLoad? first;
        try
        {
            first = _store.Load();
        }
        catch (IOException)
        {
            first = null;
        }
        catch (Exception)
        {
            return DecideStored();
        }
        if (first is { ReadFailed: false }) return DecideStored(() => first);
        Log("licence: account.json was busy at the launch cap; reading it once more");
        await Task.Delay(CapReadRetryDelay).ConfigureAwait(false);
        return DecideStored();
    }

    /// <summary>
    /// <see cref="LaunchGate.Decide"/> (enforced) on what is stored now (or on <paramref name="load"/>, a read already made). Never
    /// throws: a failure reading the keys is <c>account-unreadable</c>, logged with its exception type.
    /// </summary>
    private LaunchDecision DecideStored(Func<AccountLoad>? load = null)
    {
        try
        {
            return LaunchGate.Decide(true, load ?? _store.Load, _keys, BundledJwks(), _store.LoadJwksCache(_issuer), _issuer, _now().ToUnixTimeSeconds());
        }
        catch (Exception ex)
        {
            // A local failure reading the keys (the bundled set or this origin's cache), not a lease problem. The type only.
            Log($"licence: launch decision failed ({ex.GetType().Name})");
            return new LaunchDecision.SignIn("account-unreadable");
        }
    }

    // ---- the loop ------------------------------------------------------------------------------------------------------------

    /// <summary>Starts the background tick (after initialisation, which it starts). Idempotent. Never runs without the lock.</summary>
    public void StartBackground()
    {
        ThrowIfDisposed();
        lock (_gate)
        {
            if (_loopWanted) return;
            _loopWanted = true;
            if (_initialized && HoldsAccountLock && !_loopStopped) ScheduleTickLocked(TickDelay());
        }
        _ = Task.Run(EnsureInitialized);
    }

    /// <summary>
    /// One renewal now (the Check now button, <c>account.renew</c>). Bounded by <see cref="RenewalBudget"/>. Never throws for a
    /// platform or local failure (the outcome says what happened); throws <see cref="OperationCanceledException"/> only for
    /// <paramref name="ct"/> or disposal.
    /// </summary>
    public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct)
    {
        ThrowIfDisposed();
        return Task.Run(async () =>
        {
            await EnsureInitialized().ConfigureAwait(false);
            if (!HoldsAccountLock) return Apply(new RenewalOutcome(_now(), RenewalResult.AccountLocked, _lockFailure), null);
            return await RenewAsync(ct).ConfigureAwait(false);
        });
    }

    private async Task<RenewalOutcome> RenewAsync(CancellationToken ct)
    {
        using var budget = new Budget(this, ct);
        var entered = false;
        try
        {
            await _op.WaitAsync(budget.Token).ConfigureAwait(false);
            entered = true;
            var result = await RenewCoreAsync(budget.Token).ConfigureAwait(false);
            // Applied while still holding the gate (fix round 2, N2): a sign-in commit or sign-out cannot slip in between and have
            // this renewal's snapshot of the old account published over it.
            return Apply(result.Outcome, result.Snapshot);
        }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested && !_lifetime.IsCancellationRequested)
        {
            // Not entered: another operation held the service for the whole budget, and nothing was sent.
            return Apply(entered ? Outcome(RenewalResult.Unreachable, "timeout") : Outcome(RenewalResult.Busy, "busy"), null);
        }
        finally
        {
            if (entered) _op.Release();
        }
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

        bool extras;
        lock (_gate)
        {
            var now = _now();
            extras = _current.LeaseTier != LicenceTier.Trial || _lastExtras is not { } last || now - last >= ExtrasInterval || now < last;
        }

        try
        {
            var lease = await _rotation.CallWithAccessAsync(state, key, (access, c) => _client.RenewLeaseAsync(key, access, c), ct).ConfigureAwait(false);

            MachineMe? me = null;
            var fetchedKeys = false;
            if (extras)
            {
                try
                {
                    me = await _rotation.CallWithAccessAsync(state, key, (access, c) => _client.GetMeAsync(key, access, c), ct).ConfigureAwait(false);
                }
                catch (Exception e) when (e is PlatformUnavailableException or OperationCanceledException || e is PlatformException { MeansSignedOut: false })
                {
                    // Names are best-effort: the lease is what matters, and it is already in hand. A sign-out answer is not a name
                    // failure: it goes on to drop the credential below.
                }
                fetchedKeys = await RefreshJwksAsync(ct).ConfigureAwait(false);
            }

            var check = CheckLease(lease.Lease, state, key);
            if (check.Claims is null && !fetchedKeys && await RefreshJwksAsync(ct).ConfigureAwait(false))
            {
                check = CheckLease(lease.Lease, state, key); // a rotated signing key
            }
            if (check.Claims is not { } claims) return new Renewal(Outcome(RenewalResult.Refused, "lease-invalid"), null);

            // On the stored state, under the rotation's gate: the credential written back is the one the rotation just saved.
            using var save = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
            save.CancelAfter(SaveBound);
            var saved = await _rotation.UpdateAccountAsync(s => s with
            {
                Lease = lease.Lease,
                Org = me is not null && me.Org.Id == s.Org.Id ? new AccountOrg(me.Org.Id, me.Org.Name) : s.Org,
                Show = me is null ? s.Show : me.Machine.Show is { } show ? new AccountShow(show.Id, show.Name, show.Slug) : null,
            }, save.Token).ConfigureAwait(false);

            if (extras)
            {
                lock (_gate) _lastExtras = _now();
            }
            var outcome = Outcome(RenewalResult.Renewed, null);
            return new Renewal(outcome, FromAccount(saved, check, lease.Reason) with { LastRenewal = outcome });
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
            // A 403 machine-revoked or org-suspended from R41 or R43: drop the credential and record why, exactly as the rotation
            // does for the same answer to R40 (L1 landing fix I2), so the next launch reads the same facts.
            await DropCredentialQuietlyAsync(e.Code).ConfigureAwait(false);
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

    private async Task DropCredentialQuietlyAsync(string reason)
    {
        try
        {
            using var bound = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
            bound.CancelAfter(SaveBound);
            await _rotation.DropCredentialAsync(reason, bound.Token).ConfigureAwait(false);
        }
        catch (Exception)
        {
            Log("licence: the signed-out credential could not be dropped from the account file");
        }
    }

    /// <summary>R1 into the JWKS cache, best-effort. True when a new set was stored.</summary>
    private async Task<bool> RefreshJwksAsync(CancellationToken ct)
    {
        try
        {
            var jwks = await _client.FetchJwksAsync(ct).ConfigureAwait(false);
            if (jwks.Keys.Count == 0) return false;
            _store.SaveJwksCache(jwks, _issuer); // the cache belongs to the origin that served it (C1)
            return true;
        }
        catch (Exception e) when (e is PlatformException or OperationCanceledException)
        {
            // The bundled keys and the previous cache still verify; the next renewal tries again.
            return false;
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
                    StopLoopLocked(); // this process may not refresh: say so and stop, never tick on silently
                    break;
                case RenewalResult.Busy:
                    if (_loopWanted && !_loopStopped && _tick is null) ScheduleTickLocked(TickDelay());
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
    /// Starts a device sign-in: detects the cloud, refreshes the JWKS cache, creates a new key and runs R37.
    /// <see cref="DeviceSignIn.Completion"/> polls R38 at the platform's interval; when approved, the new account replaces the old one
    /// and the old machine is signed out best-effort. Until then the old account is untouched. Throws
    /// <see cref="AccountLockedException"/> without the lock, <see cref="PlatformException"/> when R37 fails.
    /// </summary>
    public Task<DeviceSignIn> BeginDeviceSignInAsync(CancellationToken ct)
    {
        ThrowIfDisposed();
        return Task.Run(async () =>
        {
            var detection = await PrepareSignInAsync(ct).ConfigureAwait(false);
            var key = _keys.Create();
            DeviceCodeAnswer code;
            try
            {
                code = await _client.RequestDeviceCodeAsync(key, Product, MachineInfo.ForThisMachine(detection.Cloud ? "cloud" : "venue"), ct).ConfigureAwait(false);
            }
            catch
            {
                DeleteKeyQuietly(key.Name);
                throw;
            }

            var cancel = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
            var flow = new DeviceSignIn(code.UserCode, code.VerificationUri, code.VerificationUriComplete, _now().AddSeconds(code.ExpiresIn), cancel);
            lock (_gate) _signIn = flow;
            flow.Completion = Task.Run(() => CompleteDeviceSignInAsync(flow, key, code, cancel));
            return flow;
        });
    }

    private async Task<SignInResult> CompleteDeviceSignInAsync(DeviceSignIn flow, IMachineKey key, DeviceCodeAnswer code, CancellationTokenSource cancel)
    {
        var signedIn = false;
        var commit = new CommitPoint();
        try
        {
            var poll = await _client.PollUntilDoneAsync(key, code, DelayAsync, cancel.Token).ConfigureAwait(false);
            switch (poll)
            {
                case DevicePoll.Granted g:
                    var result = await CommitAsync(key, g.Grant, "device", commit, cancel.Token).ConfigureAwait(false);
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
        catch (Exception e)
        {
            return commit.Saved ? new SignInResult(SignInStatus.SignedIn, null) : LocalFailure(e);
        }
        finally
        {
            // Once the new account is saved its key is committed: no path may delete it (fix round 2, N0).
            if (!signedIn && !commit.Saved) DeleteKeyQuietly(key.Name);
            lock (_gate)
            {
                if (ReferenceEquals(_signIn, flow)) _signIn = null;
            }
            cancel.Dispose();
        }
    }

    /// <summary>
    /// Enrols this machine with an enrolment token (R39). The kind hint is <c>cloud</c> when detected, else null. As with device
    /// sign-in, the old account stays until the new one is saved. Throws <see cref="AccountLockedException"/> without the lock; every
    /// other failure, platform or local, is a result.
    /// </summary>
    public Task<SignInResult> EnrolAsync(string token, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(token);
        ThrowIfDisposed();
        return Task.Run(async () =>
        {
            var detection = await PrepareSignInAsync(ct).ConfigureAwait(false);
            IMachineKey? key = null;
            var signedIn = false;
            var commit = new CommitPoint();
            try
            {
                key = _keys.Create();
                var grant = await _client.EnrolAsync(key, token, MachineInfo.ForThisMachine(detection.Cloud ? "cloud" : null), ct).ConfigureAwait(false);
                var result = await CommitAsync(key, grant, "enrolment", commit, ct).ConfigureAwait(false);
                signedIn = result.Succeeded;
                return result;
            }
            catch (Exception e)
            {
                return commit.Saved ? new SignInResult(SignInStatus.SignedIn, null) : LocalFailure(e);
            }
            finally
            {
                if (!signedIn && !commit.Saved && key is not null) DeleteKeyQuietly(key.Name);
            }
        });
    }

    private static SignInResult LocalFailure(Exception e) => e switch
    {
        OperationCanceledException => new SignInResult(SignInStatus.Cancelled, null),
        PlatformException p => new SignInResult(SignInStatus.Failed, p.Code),
        AccountLockedException => new SignInResult(SignInStatus.Failed, "account-locked"),
        _ => new SignInResult(SignInStatus.Failed, "internal-error"),
    };

    /// <summary>Initialisation, the lock check, the cloud check, then R1 into the JWKS cache. The old account is not touched.</summary>
    private async Task<CloudDetection> PrepareSignInAsync(CancellationToken ct)
    {
        await EnsureInitialized().ConfigureAwait(false);
        RequireLock();
        CancelSignIn();
        var detection = await _detector.DetectAsync(ct).ConfigureAwait(false);
        await RefreshJwksAsync(ct).ConfigureAwait(false);
        return detection;
    }

    /// <summary>
    /// The two-phase switch (fix round 1 ruling), under <see cref="_op"/> and immune to the flow's cancellation once begun:
    /// <list type="number">
    /// <item>while the old account is still stored, an access token for its R42 (through the rotation, bounded);</item>
    /// <item>the new account saved (a brand-new account, not a change to a stored one) and its access token cached;</item>
    /// <item>R42 for the old machine with its own key and token (best-effort, bounded), then its key deleted whatever R42 said.</item>
    /// </list>
    /// </summary>
    private async Task<SignInResult> CommitAsync(IMachineKey key, MachineGrant grant, string signedInBy, CommitPoint commit, CancellationToken ct)
    {
        // A grant is in hand: closing the dialog no longer abandons it (landing review M1). Only disposal stops the commit.
        _ = ct;
        await _op.WaitAsync(_lifetime.Token).ConfigureAwait(false);
        try
        {
            // 1. The old machine, while it is still the stored account. Best-effort: a broken old key or account never blocks the
            // new sign-in.
            AccountState? old = null;
            IMachineKey? oldKey = null;
            DateTimeOffset? oldExpires = null;
            var released = true;
            string? oldAccess = null;
            try
            {
                old = _store.Load().State;
                released = old is null || old.Refresh is null; // nothing stored, or the platform already dropped it
                oldKey = old is not null && old.KeyName != key.Name ? _keys.Open(old.KeyName) : null;
                var sameOrigin = old is not null && string.Equals(old.Origin, _issuer, StringComparison.Ordinal);
                oldExpires = old is not null && oldKey is not null && sameOrigin ? ToTime(VerifyLease(old.Lease, old, oldKey)?.Expires) : null;
                if (!released && oldKey is not null && sameOrigin && old!.MachineId != grant.MachineId)
                {
                    using var budget = new Budget(this, CancellationToken.None);
                    oldAccess = await _rotation.GetAccessTokenAsync(old, oldKey, budget.Token).ConfigureAwait(false);
                }
            }
            catch (SignedOutException)
            {
                released = true; // the platform already refused the old machine: no seat to free
            }
            catch (Exception)
            {
                // Unreachable, or the old key or account is broken: the old seat stays held until its lease ends or an admin
                // releases it.
                Log("licence: could not reach the previous machine's account before the switch; its seat may stay held");
            }

            // 2. The new account. This is the commit point: from here the new key belongs to the saved account.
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
            commit.Saved = true;

            // Everything after the commit point is best-effort and never throws (fix round 2, N0).
            try
            {
                _rotation.UseAccessToken(grant.MachineId, grant.AccessToken, grant.ExpiresIn);
            }
            catch (Exception)
            {
                Log("licence: the new access token could not be cached; the first renewal will refresh");
            }

            // 3. Free the old seat, then delete the old key whatever R42 said.
            if (oldAccess is not null)
            {
                using var budget = new Budget(this, CancellationToken.None);
                try
                {
                    await _client.SignOutAsync(oldKey!, oldAccess, budget.Token).ConfigureAwait(false);
                    released = true;
                }
                catch (PlatformException e) when (e.MeansSignedOut)
                {
                    released = true;
                }
                catch (Exception)
                {
                    released = false;
                    Log("licence: signing out the previous machine failed after the switch; its seat stays held until its lease ends or an admin releases it");
                }
            }
            if (old is not null && old.KeyName != key.Name && !DeleteKeyQuietly(old.KeyName))
            {
                Log("licence: the previous machine's key could not be deleted");
            }

            var check = new LeaseCheck(null, "lease-invalid");
            try
            {
                check = CheckLease(grant.Lease, state, key);
            }
            catch (Exception)
            {
                // CheckLease does not throw; kept so nothing after the commit point can.
            }
            lock (_gate)
            {
                _failures = 0;
                _loopStopped = false;
                _lastExtras = null;
                _previousSeatHeld = !released;
                _previousSeatHeldUntil = released ? null : oldExpires;
                // A grant whose lease does not verify (its key unknown) is still a good sign-in; the account page says why the tier is
                // unknown, and the first tick renews.
                var last = check.Claims is null ? Outcome(RenewalResult.Refused, "lease-invalid") : _current.LastRenewal;
                SetLocked(FromAccount(state, check, trialReason: null) with { LastRenewal = last });
                if (_loopWanted) ScheduleTickLocked(TickDelay());
            }
            return new SignInResult(SignInStatus.SignedIn, null);
        }
        finally
        {
            _op.Release();
        }
    }

    /// <summary>Set once the new account is saved: the new key is committed and no cleanup may delete it.</summary>
    private sealed class CommitPoint
    {
        public volatile bool Saved;
    }

    /// <summary>A fixed diagnostic line (never a secret) to the host's log, if it gave one. Never throws.</summary>
    private void Log(string message)
    {
        try
        {
            _log?.Invoke(message);
        }
        catch (Exception)
        {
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
    /// <c>force: false</c> runs R42 within <see cref="RenewalBudget"/>: on success the account and the key are deleted; when the platform
    /// cannot be reached the result is <see cref="SignOutStatus.Unreachable"/> with the lease expiry and nothing changes, so the UI can
    /// offer Retry or "Sign out anyway". <c>force: true</c> clears locally without the platform (the seat stays taken until the lease
    /// ends or an admin releases it). Throws <see cref="AccountLockedException"/> without the lock.
    /// </summary>
    public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct)
    {
        ThrowIfDisposed();
        return Task.Run(() => SignOutCoreAsync(force, ct));
    }

    private async Task<SignOutResult> SignOutCoreAsync(bool force, CancellationToken ct)
    {
        await EnsureInitialized().ConfigureAwait(false);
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

        using var budget = new Budget(this, ct);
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
            return new SignOutResult(SignOutStatus.Unreachable, expires, entered ? "timeout" : "busy");
        }
        finally
        {
            if (entered) _op.Release();
        }
    }

    /// <summary>
    /// Clears the account and the JWKS cache, then deletes the key (a key that will not delete is reported, not thrown: the account is
    /// already gone), and stops the loop. Under <see cref="_op"/>.
    /// </summary>
    private SignOutResult ClearLocal(string reason)
    {
        var keyName = _store.Load().State?.KeyName;
        _store.Clear();
        var keyDeleted = keyName is null || DeleteKeyQuietly(keyName);
        lock (_gate)
        {
            StopLoopLocked();
            _failures = 0;
            _previousSeatHeld = false;
            _previousSeatHeldUntil = null;
            SetLocked(SignedOutSnapshot(reason) with { LastRenewal = _current.LastRenewal });
        }
        return new SignOutResult(SignOutStatus.SignedOut, null, keyDeleted ? reason : "key-delete-failed");
    }

    private bool DeleteKeyQuietly(string name)
    {
        try
        {
            _keys.Delete(name);
            return true;
        }
        catch (Exception)
        {
            return false;
        }
    }

    // ---- snapshots ------------------------------------------------------------------------------------------------------------

    /// <summary>The snapshot of the stored account at initialisation. Never throws.</summary>
    private LicenceSnapshot ReadStored()
    {
        try
        {
            var load = _store.Load();
            if (load.Unreadable is not null) return SignedOutSnapshot("account-unreadable");
            if (load.State is not { } state) return SignedOutSnapshot(null);
            // An account saved under another origin is not trusted for anything, its lease included (C1).
            if (!string.Equals(state.Origin, _issuer, StringComparison.Ordinal)) return SignedOutSnapshot("origin-changed");
            var key = _keys.Open(state.KeyName);
            if (state.Refresh is null)
            {
                // Signed out, with the persisted reason, but the same shape as a running sign-out: the lease's tier and expiry stay
                // visible (L1 landing fix I2).
                var reason = PlatformException.IsCode(state.SignedOutReason) ? state.SignedOutReason : "signed-out";
                var check = key is null ? new LeaseCheck(null, null) : CheckLease(state.Lease, state, key);
                return FromAccount(state, check, trialReason: null) with { SignedIn = false, SignedOutReason = reason };
            }
            if (key is null) return SignedOutSnapshot("key-missing");
            return FromAccount(state, CheckLease(state.Lease, state, key), trialReason: null);
        }
        catch (Exception)
        {
            return SignedOutSnapshot("account-unreadable");
        }
    }

    private LicenceSnapshot FromAccount(AccountState state, LeaseCheck check, string? trialReason) =>
        FromAccount(state, check.Claims, trialReason) with { LeaseProblem = check.Problem, LeaseEnded = ToTime(check.EndedAt) };

    private LicenceSnapshot FromAccount(AccountState state, LeaseClaims? claims, string? trialReason) => new(
        SignedIn: true,
        Org: new OrgRef(state.Org.Id, state.Org.Name),
        Show: state.Show is { } s ? new ShowRef(s.Id, s.Name, s.Slug) : null,
        Kind: state.Kind,
        LeaseTier: claims is null ? LicenceTier.None : claims.Licensed ? LicenceTier.Licensed : LicenceTier.Trial,
        LeaseExpires: ToTime(claims?.Expires),
        RenewAfter: ToTime(claims?.RenewAfter),
        LastRenewal: null,
        SignedOutReason: null,
        TrialReason: claims is { Licensed: false } && trialReason is "no-free-seats" or "seats-over-limit" ? trialReason : null,
        NonProductionOrigin: _nonProduction) { SignedInBy = state.SignedInBy };

    private static DateTimeOffset? ToTime(long? unixS) => unixS is { } s ? DateTimeOffset.FromUnixTimeSeconds(s) : null;

    private LicenceSnapshot SignedOutSnapshot(string? reason) =>
        new(false, null, null, null, LicenceTier.None, null, null, null, reason, null, _nonProduction);

    /// <summary>The verified claims, or null; see <see cref="CheckLease"/>.</summary>
    private LeaseClaims? VerifyLease(string lease, AccountState state, IMachineKey key) => CheckLease(lease, state, key).Claims;

    /// <summary>
    /// The lease verified offline on this clock against the bundled keys plus the JWKS cache of this origin only (C2; C1), with its
    /// product, machine and org checked against the account. When it does not verify, the reason in the launch gate's words (P4):
    /// <c>lease-expired</c>, <c>lease-unknown-key</c>, <c>lease-wrong-machine</c> (another machine, org or key), <c>wrong-product</c>,
    /// else <c>lease-invalid</c>. Never throws.
    /// </summary>
    private LeaseCheck CheckLease(string lease, AccountState state, IMachineKey key) =>
        StoredLease.Check(lease, state, key, Jwks.Merge(Jwks.Bundled(), _store.LoadJwksCache(_issuer)), _issuer, _now().ToUnixTimeSeconds());

    /// <summary>Sets <see cref="Current"/> (stamping the previous-seat note on a signed-in snapshot) and raises <see cref="Changed"/>. Under <see cref="_gate"/>.</summary>
    private void SetLocked(LicenceSnapshot next)
    {
        next = next.SignedIn
            ? next with { PreviousSeatHeld = _previousSeatHeld, PreviousSeatHeldUntil = _previousSeatHeldUntil }
            : next with { PreviousSeatHeld = false, PreviousSeatHeldUntil = null };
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

    private void RequireLock()
    {
        if (!HoldsAccountLock) throw new AccountLockedException();
    }

    /// <summary>Test seam: releases the folder lock under the service, as if other code had disposed it.</summary>
    internal void ReleaseLockForTest() => Volatile.Read(ref _lock)?.Dispose();

    private void ThrowIfDisposed() => ObjectDisposedException.ThrowIf(Volatile.Read(ref _disposed) != 0, this);

    /// <summary>Stops the loop and any sign-in, lets the running operation end, and releases the account lock.</summary>
    public async ValueTask DisposeAsync()
    {
        // Off the caller's thread: closing the lock file and cancelling the in-flight calls run on the pool.
        await Task.Run(DisposeCoreAsync).ConfigureAwait(false);
    }

    private async Task DisposeCoreAsync()
    {
        Task? init;
        lock (_gate)
        {
            if (_disposed != 0) return;
            _disposed = 1;
            StopLoopLocked();
            init = _init;
        }
        CancelSignIn();
        if (init is not null) await Task.WhenAny(init, Task.Delay(TimeSpan.FromSeconds(5))).ConfigureAwait(false);
        // An operation already on the wire (an R40 among them) gets up to 5 s to finish and save its answer before it is cancelled
        // (L1 landing fix I1/M2): the platform prefers a received answer to a retry, and the lock stays until then.
        var entered = await _op.WaitAsync(TimeSpan.FromSeconds(5)).ConfigureAwait(false);
        _lifetime.Cancel();
        if (!entered) entered = await _op.WaitAsync(TimeSpan.FromSeconds(5)).ConfigureAwait(false);
        try
        {
            Interlocked.Exchange(ref _lock, null)?.Dispose();
        }
        finally
        {
            if (entered) _op.Release();
        }
    }

    /// <summary>A linked source cancelled by the scheduler after <see cref="RenewalBudget"/> (scheduler time), or by disposal.</summary>
    private sealed class Budget : IDisposable
    {
        private readonly CancellationTokenSource _cts;
        private readonly IDisposable _timer;

        public Budget(LicenceService owner, CancellationToken ct)
        {
            _cts = CancellationTokenSource.CreateLinkedTokenSource(ct, owner._lifetime.Token);
            var cts = _cts;
            _timer = owner._scheduler.Schedule(RenewalBudget, () =>
            {
                try
                {
                    cts.Cancel();
                }
                catch (ObjectDisposedException)
                {
                }
                return Task.CompletedTask;
            });
        }

        public CancellationToken Token => _cts.Token;

        public void Dispose()
        {
            _timer.Dispose();
            _cts.Dispose();
        }
    }

    private sealed record Renewal(RenewalOutcome Outcome, LicenceSnapshot? Snapshot);
}
