namespace CoreVideoPro.Licensing;

/// <summary>
/// The access token and the refresh credential's rotation (R40), under the platform's reuse rules (platform-api.md "Refresh client
/// rules"; Review Focus 1). It keeps only the credential from the answer to its latest request, retries an ambiguous answer once with
/// the same credential inside the window, never retries twice in a row, and sends one R40 at a time.
///
/// <para><b>The lock (ruling, Task 3).</b> The rotation never takes or releases the account folder's lock: the app holds it for its
/// lifetime (contract P1) and hands the rotation a store that holds it. Every path that touches the credential or the account file
/// begins with <see cref="AccountStore.ReadRefresh"/>, which throws <see cref="AccountLockedException"/> when the lock is not held,
/// so a missing lock fails loudly before anything is written or sent. Only the in-memory access token is served without the lock: it
/// is not the credential, and spending it cannot revoke the machine.</para>
///
/// <para>The algorithm:</para>
/// <list type="bullet">
/// <item>Before the send, <c>refresh_in_flight = {sent_at: now, retry_used: false}</c> is saved.</item>
/// <item>Success: the new credential is saved, the mark and any quarantine cleared.</item>
/// <item>An answer after which the platform may already have rotated (<see cref="MayHaveRotated"/>: no answer, any 5xx, a 2xx the
/// client cannot use; fix round 1 ruling): within <see cref="RetryWindow"/> of <c>sent_at</c> and with the retry unused, the mark is
/// saved with <c>retry_used</c>, then the same credential goes once more with a new proof (the platform's one allowed retry). The
/// retry is abandoned at <c>sent_at</c> + <see cref="RetryDeadline"/>, so one still connecting then cannot reach the platform past
/// its 120 s.</item>
/// <item><b>Quarantine (fix round 2 ruling).</b> Ambiguous again, the retry answered with anything but success or sign-out, the
/// retry deadline passed, or a mark found past the window or with its retry used: the credential is <b>kept</b> and marked
/// <see cref="AccountState.PossiblySpent"/>, and <see cref="PlatformUnavailableException"/> (<c>refresh-quarantined</c>) is thrown.
/// The machine stays signed in on its current lease. A quarantined credential is presented again only by a later call, only after
/// <see cref="PlatformClient.ProbeAsync"/> answers, and once per probe (never twice in a row without a reachable probe between). It
/// is never presented while the platform is unreachable. Its outcomes: success clears the quarantine; <c>invalid_grant</c> means it
/// had been spent and the platform revoked the machine (<c>refresh-reuse</c>, signed out); ambiguous again stays quarantined (with
/// an in-window mark the next probed attempt may use as the platform's allowed retry).</item>
/// <item><c>invalid_grant</c>, 403 <c>machine-revoked</c>, 403 <c>org-suspended</c>: the credential is dropped (signed out).</item>
/// <item>Any other 4xx to a first send (429, 400 <c>invalid_request</c>, a refused proof, 409): the Worker refuses these before it
/// rotates; the mark is cleared and the credential kept (still quarantined if it was).</item>
/// <item>A mark found later (a crash or a cancelled call after the send): one retry if still inside the window and unused, else
/// quarantine without presenting.</item>
/// </list>
/// <see cref="RetryWindow"/> is 110 s, not the platform's 120 s, to leave margin for clock and transit.
///
/// <para>R40 is serialised per <see cref="AccountStore"/>, not per rotation: every rotation over one store shares one gate, so a
/// second rotation (a second view model, a harness) cannot send the same credential at once. Worst cases (pass your own token for a
/// tighter budget): <see cref="GetAccessTokenAsync"/> about two client timeouts (send, then one retry; or probe, then one
/// presentation); <see cref="CallWithAccessAsync"/> about four (call, refresh with retry, call).</para>
/// </summary>
public sealed class RefreshRotation(AccountStore store, PlatformClient client, Func<DateTimeOffset> now)
{
    public static readonly TimeSpan RetryWindow = TimeSpan.FromSeconds(110);

    /// <summary>A retry still waiting at <c>sent_at</c> + this is abandoned (and the credential quarantined): 5 s inside the platform's 120 s.</summary>
    public static readonly TimeSpan RetryDeadline = TimeSpan.FromSeconds(115);

    /// <summary>A cached access token is used until this long before it expires.</summary>
    public static readonly TimeSpan AccessMargin = TimeSpan.FromSeconds(60);

    public const string Quarantined = "refresh-quarantined";

    private static readonly System.Runtime.CompilerServices.ConditionalWeakTable<AccountStore, SemaphoreSlim> Gates = new();

    private readonly AccountStore _store = store ?? throw new ArgumentNullException(nameof(store));
    private readonly PlatformClient _client = client ?? throw new ArgumentNullException(nameof(client));
    private readonly Func<DateTimeOffset> _now = now ?? throw new ArgumentNullException(nameof(now));
    // Shared by every rotation over this store: serialises R40 and every account write made through a rotation (review Minor 2).
    private readonly SemaphoreSlim _gate = Gates.GetValue(store ?? throw new ArgumentNullException(nameof(store)), static _ => new SemaphoreSlim(1, 1));
    private readonly object _cacheGate = new();
    private CachedAccess? _access;
    private object? _latestRequest;

    /// <summary>
    /// The cached access token until <see cref="AccessMargin"/> before it expires; otherwise a refresh (one at a time, however many
    /// callers ask at once). Throws <see cref="SignedOutException"/>, <see cref="PlatformUnavailableException"/> (quarantined:
    /// retryable, keep the lease), <see cref="PlatformException"/> (the credential kept), <see cref="AccountLockedException"/>, or
    /// <see cref="OperationCanceledException"/> (any in-flight mark stays on disk).
    /// </summary>
    public async Task<string> GetAccessTokenAsync(AccountState state, IMachineKey key, CancellationToken ct)
    {
        ArgumentNullException.ThrowIfNull(state);
        ArgumentNullException.ThrowIfNull(key);
        if (Cached(state.MachineId) is { } hit) return hit;
        await _gate.WaitAsync(ct).ConfigureAwait(false);
        try
        {
            if (Cached(state.MachineId) is { } again) return again;
            var current = Current(state);
            var refresh = _store.ReadRefresh(current); // the lock check: throws before anything is written or sent
            if (refresh is null) throw SignedOut("signed-out");
            if (current.PossiblySpent) return await PresentQuarantinedAsync(current, refresh, key, ct).ConfigureAwait(false);
            if (current.RefreshInFlight is not null) return await ResumeAsync(current, refresh, key, ct).ConfigureAwait(false);

            current = current with { RefreshInFlight = new RefreshInFlight(_now(), RetryUsed: false) };
            _store.Save(current); // before the send
            return await PresentAsync(current, refresh, key, isRetry: false, ct).ConfigureAwait(false);
        }
        finally
        {
            _gate.Release();
        }
    }

    /// <summary>
    /// Runs once at launch, before the first refresh: settles an R40 the last run sent without saving its answer (one retry inside
    /// the window, else quarantine without presenting, which throws <see cref="PlatformUnavailableException"/>). Does nothing when no
    /// mark is stored or the credential is already quarantined (a quarantined credential waits for a probed refresh). Requires the lock.
    /// </summary>
    public async Task RecoverAfterLaunchAsync(AccountState state, IMachineKey key, CancellationToken ct)
    {
        ArgumentNullException.ThrowIfNull(state);
        ArgumentNullException.ThrowIfNull(key);
        await _gate.WaitAsync(ct).ConfigureAwait(false);
        try
        {
            var current = Current(state);
            var refresh = _store.ReadRefresh(current); // the lock check
            if (current.RefreshInFlight is null || current.PossiblySpent) return;
            if (refresh is null)
            {
                _store.Save(current with { RefreshInFlight = null, SignedOutReason = current.SignedOutReason ?? "signed-out" });
                throw SignedOut(current.SignedOutReason ?? "signed-out");
            }
            await ResumeAsync(current, refresh, key, ct).ConfigureAwait(false);
        }
        finally
        {
            _gate.Release();
        }
    }

    /// <summary>
    /// Runs <paramref name="call"/> with the access token. A <c>401 invalid_token</c> (the token expired early, or the platform
    /// forgot it) drops the cached token, refreshes, and runs the call once more; a second 401 is thrown.
    /// </summary>
    public async Task<T> CallWithAccessAsync<T>(AccountState state, IMachineKey key, Func<string, CancellationToken, Task<T>> call, CancellationToken ct)
    {
        ArgumentNullException.ThrowIfNull(call);
        var token = await GetAccessTokenAsync(state, key, ct).ConfigureAwait(false);
        try
        {
            return await call(token, ct).ConfigureAwait(false);
        }
        catch (PlatformException e) when (e is { Status: 401, Code: "invalid_token" })
        {
            ForgetAccessToken(token);
            token = await GetAccessTokenAsync(state, key, ct).ConfigureAwait(false);
            return await call(token, ct).ConfigureAwait(false);
        }
    }

    /// <summary>Caches the access token of a fresh grant (R38, R39), so the first machine call needs no refresh. Memory only.</summary>
    public void UseAccessToken(string machineId, string accessToken, int expiresIn)
    {
        ArgumentException.ThrowIfNullOrEmpty(machineId);
        ArgumentException.ThrowIfNullOrEmpty(accessToken);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(expiresIn);
        lock (_cacheGate) _access = new CachedAccess(machineId, accessToken, _now().AddSeconds(expiresIn));
    }

    /// <summary>
    /// Changes the stored account (a renewed lease, say) under the rotation's gate, on the stored state as it is now, so a write never
    /// races a refresh or puts back a credential the rotation replaced. The change may not touch the credential, the in-flight mark,
    /// the quarantine or the machine. Requires the lock.
    /// </summary>
    public async Task<AccountState> UpdateAccountAsync(Func<AccountState, AccountState> change, CancellationToken ct)
    {
        ArgumentNullException.ThrowIfNull(change);
        await _gate.WaitAsync(ct).ConfigureAwait(false);
        try
        {
            var load = _store.Load();
            if (load.Unreadable is not null) throw SignedOut("account-unreadable");
            var current = load.State ?? throw SignedOut("no-account");
            _ = _store.ReadRefresh(current); // the lock check
            var next = change(current) ?? throw new InvalidOperationException("the account change returned nothing");
            if (next.Refresh != current.Refresh || next.RefreshInFlight != current.RefreshInFlight || next.PossiblySpent != current.PossiblySpent ||
                next.SignedOutReason != current.SignedOutReason || next.MachineId != current.MachineId || next.KeyName != current.KeyName)
            {
                throw new InvalidOperationException("the refresh credential, its in-flight mark, its quarantine and the machine change only through the rotation");
            }
            _store.Save(next);
            return next;
        }
        finally
        {
            _gate.Release();
        }
    }

    /// <summary>
    /// Drops the stored credential with <paramref name="reason"/> under the rotation's gate (L1 landing fix I2): a 403
    /// <c>machine-revoked</c> or <c>org-suspended</c> from R41 or R43 signs the machine out exactly as the same answer to R40 does, so
    /// the file agrees with the snapshot and the next launch never presents it. Requires the lock. Does nothing without an account.
    /// </summary>
    public async Task DropCredentialAsync(string reason, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(reason);
        await _gate.WaitAsync(ct).ConfigureAwait(false);
        try
        {
            var load = _store.Load();
            if (load.State is not { } current) return;
            _ = _store.ReadRefresh(current); // the lock check
            Drop(current, reason);
        }
        finally
        {
            _gate.Release();
        }
    }

    // ---- the algorithm -----------------------------------------------------------------------------------------------------

    /// <summary>A mark is on disk with no answer saved: one retry if allowed, else quarantine without presenting.</summary>
    private async Task<string> ResumeAsync(AccountState current, string refresh, IMachineKey key, CancellationToken ct)
    {
        var mark = current.RefreshInFlight!;
        if (!RetryAllowed(mark)) throw Quarantine(current);
        current = current with { RefreshInFlight = mark with { RetryUsed = true } };
        _store.Save(current); // before the retry is sent
        return await PresentAsync(current, refresh, key, isRetry: true, ct).ConfigureAwait(false);
    }

    /// <summary>
    /// A quarantined credential: probe first (unreachable: nothing presented), then exactly one presentation in this call. A mark left
    /// by an earlier probed presentation, still inside the window, makes this presentation the platform's allowed retry.
    /// </summary>
    private async Task<string> PresentQuarantinedAsync(AccountState current, string refresh, IMachineKey key, CancellationToken ct)
    {
        if (!await _client.ProbeAsync(ct).ConfigureAwait(false)) throw Unavailable();
        var mark = current.RefreshInFlight;
        var isRetry = mark is not null && RetryAllowed(mark);
        current = current with { RefreshInFlight = isRetry ? mark! with { RetryUsed = true } : new RefreshInFlight(_now(), RetryUsed: false) };
        _store.Save(current); // before the send
        return await PresentAsync(current, refresh, key, isRetry, ct, quarantined: true).ConfigureAwait(false);
    }

    private async Task<string> PresentAsync(AccountState current, string refresh, IMachineKey key, bool isRetry, CancellationToken ct, bool quarantined = false)
    {
        var request = new object();
        _latestRequest = request;
        var sentAt = _now();
        RefreshAnswer answer;
        // A retry gets a deadline at sent_at + RetryDeadline (review Minor 1): it must not still be on its way when the platform's
        // 120 s from the first send run out.
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(ct);
        if (isRetry)
        {
            var left = current.RefreshInFlight!.SentAt + RetryDeadline - sentAt;
            deadline.CancelAfter(left > TimeSpan.Zero ? left : TimeSpan.Zero);
        }
        try
        {
            answer = await _client.RefreshOnceAsync(key, refresh, deadline.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (isRetry && !ct.IsCancellationRequested)
        {
            throw Quarantine(current); // the retry ran out of window: it may yet arrive, but never again at once from us
        }
        catch (PlatformException e) when (e.MeansSignedOut)
        {
            // A quarantined credential refused with invalid_grant was spent: the platform saw reuse and revoked the machine.
            var reason = quarantined && e.Code == "invalid_grant" ? "refresh-reuse" : e.Code;
            Drop(current, reason);
            throw SignedOut(reason);
        }
        catch (PlatformException e) when (MayHaveRotated(e))
        {
            if (quarantined)
            {
                // Ambiguous again: stay quarantined. Keep a first-send mark (the next probed attempt may use it as the allowed retry).
                _store.Save(current with { RefreshInFlight = isRetry ? null : current.RefreshInFlight });
                throw Unavailable();
            }
            if (isRetry || !RetryAllowed(current.RefreshInFlight!)) throw Quarantine(current);
            current = current with { RefreshInFlight = current.RefreshInFlight! with { RetryUsed = true } };
            _store.Save(current); // before the retry is sent
            return await PresentAsync(current, refresh, key, isRetry: true, ct).ConfigureAwait(false);
        }
        catch (PlatformException) when (isRetry && !quarantined)
        {
            // The first send may have rotated and the retry was refused before rotating: the credential's fate is unknown.
            throw Quarantine(current);
        }
        catch (PlatformException)
        {
            // A 4xx: the Worker refused before rotating; keep the credential (and its quarantine, if any).
            _store.Save(current with { RefreshInFlight = null });
            throw;
        }
        // OperationCanceledException from the caller propagates: the mark stays on disk, and the next call or launch settles it.

        if (!ReferenceEquals(_latestRequest, request))
        {
            // Unreachable while R40 is serialised; kept so a late answer can never be saved.
            throw new InvalidOperationException("an answer to a superseded refresh request was discarded");
        }
        _store.Save(_store.WithRefresh(current, answer.RefreshToken) with { RefreshInFlight = null, PossiblySpent = false, SignedOutReason = null });
        lock (_cacheGate) _access = new CachedAccess(current.MachineId, answer.AccessToken, sentAt.AddSeconds(answer.ExpiresIn));
        return answer.AccessToken;
    }

    /// <summary>
    /// True when the platform may have rotated the credential although the client has no usable answer: no answer (timeout, reset),
    /// any 5xx (a Worker that failed after its commit, or the edge), or a 2xx whose body failed strict parsing or the size cap (a 2xx
    /// proves the rotation). Every 4xx is the Worker refusing before <c>rotate()</c>, so it spent nothing.
    /// </summary>
    internal static bool MayHaveRotated(PlatformException e) => e.Transport || e.Status >= 500 || e.Status is >= 200 and < 300;

    /// <summary>Inside the window and unused. A clock that went backwards (negative age) cannot prove the window: no retry.</summary>
    private bool RetryAllowed(RefreshInFlight mark)
    {
        var age = _now() - mark.SentAt;
        return !mark.RetryUsed && age >= TimeSpan.Zero && age <= RetryWindow;
    }

    /// <summary>Keeps the credential, marks it possibly spent, clears the mark; returns the exception to throw.</summary>
    private PlatformUnavailableException Quarantine(AccountState current)
    {
        _store.Save(current with { RefreshInFlight = null, PossiblySpent = true });
        return Unavailable();
    }

    private PlatformUnavailableException Unavailable()
    {
        lock (_cacheGate) _access = null;
        return new PlatformUnavailableException(Quarantined);
    }

    /// <summary>Drops the credential and records why (<c>signed_out_reason</c>, L1 landing fix I2), so the reason survives a restart.</summary>
    private void Drop(AccountState current, string reason)
    {
        _store.Save(_store.WithRefresh(current, null) with { RefreshInFlight = null, PossiblySpent = false, SignedOutReason = reason });
        lock (_cacheGate) _access = null;
    }

    private SignedOutException SignedOut(string reason)
    {
        lock (_cacheGate) _access = null;
        return new SignedOutException(reason);
    }

    /// <summary>The stored account as it is now (another writer may have changed the lease since the caller read it).</summary>
    private AccountState Current(AccountState expected)
    {
        var load = _store.Load();
        if (load.Unreadable is not null) throw SignedOut("account-unreadable");
        var current = load.State ?? throw SignedOut("no-account");
        if (current.MachineId != expected.MachineId) throw new InvalidOperationException("the stored account belongs to another machine than the caller's");
        return current;
    }

    private string? Cached(string machineId)
    {
        lock (_cacheGate)
        {
            return _access is { } a && a.MachineId == machineId && _now() < a.Expires - AccessMargin ? a.Token : null;
        }
    }

    private void ForgetAccessToken(string token)
    {
        lock (_cacheGate)
        {
            if (_access?.Token == token) _access = null;
        }
    }

    private sealed record CachedAccess(string MachineId, string Token, DateTimeOffset Expires)
    {
        public override string ToString() => $"CachedAccess {{ MachineId = {MachineId}, Token = <redacted>, Expires = {Expires:O} }}";
    }
}
