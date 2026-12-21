namespace CoreVideoPro.Licensing;

/// <summary>
/// The access token and the refresh credential's rotation (R40), under the platform's reuse rules (platform-api.md "Refresh client
/// rules"; Review Focus 1). A client that follows them is never revoked: it keeps only the credential from the answer to its latest
/// request, retries a lost answer once with the same credential inside the window, never retries twice, and sends one R40 at a time.
///
/// <para><b>The lock (ruling, Task 3).</b> The rotation never takes or releases the account folder's lock: the app holds it for its
/// lifetime (contract P1) and hands the rotation a store that holds it. Every path that touches the credential or the account file
/// begins with <see cref="AccountStore.ReadRefresh"/>, which throws <see cref="AccountLockedException"/> when the lock is not held,
/// so a missing lock fails loudly before anything is written or sent. Only the in-memory access token is served without the lock: it
/// is not the credential, and spending it cannot revoke the machine.</para>
///
/// <para>The algorithm (fixed by the platform's reuse rule):</para>
/// <list type="bullet">
/// <item>Before the send, <c>refresh_in_flight = {sent_at: now, retry_used: false}</c> is saved.</item>
/// <item>Success: the new credential is saved and the mark cleared.</item>
/// <item>An answer after which the platform may already have rotated (<see cref="MayHaveRotated"/>: no answer at all, any 5xx, or a
/// 2xx the client cannot use; controller ruling, fix round 1): within <see cref="RetryWindow"/> of <c>sent_at</c> and with the retry
/// unused, the mark is saved with <c>retry_used</c>, then the same credential goes once more with a new proof, which the platform
/// treats as its one allowed retry. The retry is abandoned at <c>sent_at</c> + <see cref="RetryDeadline"/>, so one still connecting
/// then cannot reach the platform past its 120 s. Ambiguous again, or the retry answered with anything but success: the credential
/// is dropped (<c>refresh-lost</c>). It is never presented a third time.</item>
/// <item><c>invalid_grant</c>, 403 <c>machine-revoked</c>, 403 <c>org-suspended</c>: the credential is dropped (signed out).</item>
/// <item>Any other 4xx to the first send (429, 400 <c>invalid_request</c>, a refused proof, 409): the Worker refuses these before it
/// rotates; the mark is cleared and the credential kept.</item>
/// <item>A mark found later (a crash or a cancelled call after the send): one retry if still inside the window and unused, else the
/// credential is dropped without being presented (<c>refresh-interrupted</c>).</item>
/// </list>
/// <see cref="RetryWindow"/> is 110 s, not the platform's 120 s, to leave margin for clock and transit.
///
/// <para>R40 is serialised per <see cref="AccountStore"/>, not per rotation: every rotation over one store shares one gate, so a
/// second rotation (a second view model, a harness) cannot send the same credential at once. Worst cases (pass your own token for a
/// tighter budget): <see cref="GetAccessTokenAsync"/> about two client timeouts (send, then one retry); <see cref="CallWithAccessAsync"/>
/// about four (call, refresh with retry, call).</para>
/// </summary>
public sealed class RefreshRotation(AccountStore store, PlatformClient client, Func<DateTimeOffset> now)
{
    public static readonly TimeSpan RetryWindow = TimeSpan.FromSeconds(110);

    /// <summary>A retry still waiting at <c>sent_at</c> + this is abandoned (and the credential dropped): 5 s inside the platform's 120 s.</summary>
    public static readonly TimeSpan RetryDeadline = TimeSpan.FromSeconds(115);

    private static readonly System.Runtime.CompilerServices.ConditionalWeakTable<AccountStore, SemaphoreSlim> Gates = new();

    /// <summary>A cached access token is used until this long before it expires.</summary>
    public static readonly TimeSpan AccessMargin = TimeSpan.FromSeconds(60);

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
    /// callers ask at once). Throws <see cref="SignedOutException"/>, <see cref="PlatformException"/> (the credential kept),
    /// <see cref="AccountLockedException"/>, or <see cref="OperationCanceledException"/> (any in-flight mark stays on disk).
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
    /// the window, else the credential is dropped unpresented). Does nothing when no mark is stored. Requires the lock.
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
            if (current.RefreshInFlight is null) return;
            if (refresh is null)
            {
                _store.Save(current with { RefreshInFlight = null });
                throw SignedOut("signed-out");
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
    /// races a refresh or puts back a credential the rotation replaced. The change may not touch the credential, the in-flight mark or
    /// the machine. Requires the lock.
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
            if (next.Refresh != current.Refresh || next.RefreshInFlight != current.RefreshInFlight || next.MachineId != current.MachineId || next.KeyName != current.KeyName)
            {
                throw new InvalidOperationException("the refresh credential, its in-flight mark and the machine change only through the rotation");
            }
            _store.Save(next);
            return next;
        }
        finally
        {
            _gate.Release();
        }
    }

    // ---- the algorithm -----------------------------------------------------------------------------------------------------

    /// <summary>A mark is on disk with no answer saved: one retry if allowed, else drop without presenting.</summary>
    private async Task<string> ResumeAsync(AccountState current, string refresh, IMachineKey key, CancellationToken ct)
    {
        var mark = current.RefreshInFlight!;
        if (!RetryAllowed(mark))
        {
            Drop(current);
            throw SignedOut("refresh-interrupted");
        }
        current = current with { RefreshInFlight = mark with { RetryUsed = true } };
        _store.Save(current); // before the retry is sent
        return await PresentAsync(current, refresh, key, isRetry: true, ct).ConfigureAwait(false);
    }

    private async Task<string> PresentAsync(AccountState current, string refresh, IMachineKey key, bool isRetry, CancellationToken ct)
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
            Drop(current); // the retry ran out of window: it may yet arrive, but never again from us
            throw SignedOut("refresh-lost");
        }
        catch (PlatformException e) when (MayHaveRotated(e))
        {
            var mark = current.RefreshInFlight!;
            if (isRetry || !RetryAllowed(mark))
            {
                Drop(current);
                throw SignedOut("refresh-lost");
            }
            current = current with { RefreshInFlight = mark with { RetryUsed = true } };
            _store.Save(current); // before the retry is sent
            return await PresentAsync(current, refresh, key, isRetry: true, ct).ConfigureAwait(false);
        }
        catch (PlatformException e) when (e.MeansSignedOut)
        {
            Drop(current);
            throw SignedOut(e.Code);
        }
        catch (PlatformException) when (isRetry)
        {
            // The first send may have rotated; the retry was not a success, so the credential can never be presented again.
            Drop(current);
            throw SignedOut("refresh-lost");
        }
        catch (PlatformException)
        {
            _store.Save(current with { RefreshInFlight = null }); // a 4xx: the Worker refused before rotating; keep the credential
            throw;
        }
        // OperationCanceledException propagates: the mark stays on disk, and the next call or launch settles it.

        if (!ReferenceEquals(_latestRequest, request))
        {
            // Unreachable while R40 is serialised; kept so a late answer can never be saved.
            throw new InvalidOperationException("an answer to a superseded refresh request was discarded");
        }
        _store.Save(_store.WithRefresh(current, answer.RefreshToken) with { RefreshInFlight = null });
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

    private void Drop(AccountState current)
    {
        _store.Save(_store.WithRefresh(current, null) with { RefreshInFlight = null });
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
