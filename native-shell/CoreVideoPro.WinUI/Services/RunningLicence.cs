using System.Globalization;
using CoreVideoPro.Licensing;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One consistent read of <see cref="RunningLicence"/>: the tier this process runs with, the warning (null: none; empty: a
/// sign-out with no reason sentence), the core's watermark fact (null until a core reported one) and the fact when it contradicts the
/// tier (null: no mismatch).</summary>
public sealed record RunningLicenceState(LaunchTier Tier, string? Warning, string? WatermarkFact, string? WatermarkMismatch, string Enforcement)
{
    /// <summary><c>licensed</c>, <c>trial</c>, or null when not enforced (contract P3 <c>account.runningTier</c>).</summary>
    public string? RunningTierName => Tier switch
    {
        LaunchTier.Licensed => "licensed",
        LaunchTier.Trial => "trial",
        _ => null,
    };
}

/// <summary>
/// The licence of the running app (platform phase 2, Task 11; docs/reference/cvp-licence.md "While running"). It starts at the tier the
/// launch gate decided and only ever improves:
/// <list type="bullet">
/// <item>Trial → Licensed when the service's snapshot carries a licensed lease that verified (a renewal, or a sign-in while running).
/// The output watermark is then cleared once, fire and forget on the thread pool; a failure is logged and retried on the next core
/// snapshot that still says <c>on</c> (so is the supervisor's own failed clear, <see cref="ReportClearFailed"/>). Only a failed clear is
/// ever resent: a core still marked after a clear that answered is a mismatch, named once.</item>
/// <item>Licensed never goes back to Trial while running (spec 8.2). A trial lease, an expired lease, a sign-out or a revocation only
/// sets <see cref="Warning"/>, a reason sentence the Studio's licence bar shows after <c>Sign in again before your next launch.</c></item>
/// <item><see cref="LaunchTier.NotEnforced"/> (a dev build) never warns and never clears.</item>
/// </list>
/// The watermark it reports is the core's fact (<c>compositor.outputWatermark.state</c>), never the shell's intent. A contradiction (a
/// trial whose core is not <c>on</c>; a licensed or dev run whose core is <c>on</c> once any clear has settled, one lagging snapshot debounced) is logged loudly, one line per change, and
/// named in <see cref="WatermarkMismatch"/>.
/// Nothing here runs on a UI, render, output, audio or Zoom path: <see cref="ObserveOutputWatermark"/> only compares two strings on the
/// bridge's thread and hands any work to the thread pool; the service's events already arrive there.
/// </summary>
public sealed class RunningLicence : IDisposable
{
    /// <summary>After a clear the core answered, snapshots may still say <c>on</c> for this long before it counts as a mismatch.</summary>
    public static readonly TimeSpan ClearSettle = TimeSpan.FromSeconds(2);

    /// <summary>One clear attempt never waits longer than this (the supervisor has its own command timeout inside it).</summary>
    public static readonly TimeSpan ClearBudget = TimeSpan.FromSeconds(15);

    /// <summary>A failed clear is retried this long after the failed attempt ended, doubling per failure up to <see cref="MaxRetryDelay"/>.</summary>
    public static readonly TimeSpan FirstRetryDelay = TimeSpan.FromSeconds(2);

    public static readonly TimeSpan MaxRetryDelay = TimeSpan.FromSeconds(60);

    public const string SeatsSentence = "Your organisation has more machines than seats. This PC will start as a trial next time.";
    public const string RevokedSentence = "This PC was signed out at manage.corevideo.io.";
    public const string SuspendedSentence = "Your organisation is suspended.";
    public const string UnconfirmedSentence = "CoreVideo could not confirm this PC's sign-in.";

    private readonly object _gate = new();
    private readonly IAccountLicence? _service;
    private readonly Func<CancellationToken, Task> _clear;
    private readonly Action<string> _log;
    private readonly Action<Action> _schedule;
    private readonly Func<DateTimeOffset> _now;
    private readonly TimeZoneInfo _zone;
    private readonly CultureInfo _culture;
    private readonly CancellationTokenSource _closing = new();
    private readonly string _enforcement;

    private RunningLicenceState _state;
    private string? _observed;          // the latest fact handed in (any thread)
    private bool _recheck;              // repeated "on" snapshots still matter: a resend is due, or the mismatch is undecided
    private bool _clearWanted;
    private bool _clearInFlight;
    private bool _clearFailed;          // the last clear threw, or the supervisor said its clear failed: resend on the next "on"
    private bool _markedAfterClear;     // the core still says on after a clear: the mismatch, latched until the fact changes
    private int _onAfterSettle;         // "on" snapshots seen after ClearSettle; one alone is a lagging snapshot (debounced)
    private int _failures;              // consecutive failed clears: the back-off step and the log's count
    private DateTimeOffset? _clearEndedAt;
    private int _disposed;

    /// <summary>The app's constructor: the one <see cref="LicenceService"/> and the core bridge's clear.</summary>
    public RunningLicence(LaunchLicence launch, LicenceService service, Func<CancellationToken, Task> clearWatermark, Action<string>? log = null)
        : this(launch, new LicenceServiceAccount(service ?? throw new ArgumentNullException(nameof(service))), clearWatermark, log)
    {
    }

    /// <param name="service">Null when no licence service could be built: the tier then never changes.</param>
    /// <param name="schedule">Runs work off the caller's thread (the thread pool in the app; inline in tests).</param>
    internal RunningLicence(LaunchLicence launch, IAccountLicence? service, Func<CancellationToken, Task> clearWatermark, Action<string>? log = null,
        Action<Action>? schedule = null, Func<DateTimeOffset>? now = null, TimeZoneInfo? zone = null, CultureInfo? culture = null,
        string? enforcement = null)
    {
        ArgumentNullException.ThrowIfNull(launch);
        _clear = clearWatermark ?? throw new ArgumentNullException(nameof(clearWatermark));
        _service = service;
        _log = log ?? (_ => { });
        _schedule = schedule ?? (action => ThreadPool.UnsafeQueueUserWorkItem(static a => a(), action, preferLocal: false));
        _now = now ?? (() => DateTimeOffset.UtcNow);
        _zone = zone ?? TimeZoneInfo.Local;
        _culture = culture ?? CultureInfo.CurrentCulture;
        _enforcement = enforcement ?? BuildLicencePolicy.Enforcement;
        _state = new RunningLicenceState(launch.Tier, null, null, null, _enforcement);
        if (service is null) return;
        service.Changed += OnLicenceChanged;
        // The first look runs off the caller's thread too (the app builds this on the UI thread): no licence decision there.
        _schedule(() => OnLicenceChanged(service.Current));
    }

    public RunningLicenceState Current => Volatile.Read(ref _state);

    public LaunchTier Tier => Current.Tier;

    /// <summary>The reason sentence for the licence warning bar; null when there is nothing to warn about.</summary>
    public string? Warning => Current.Warning;

    /// <summary>The core's last <c>compositor.outputWatermark.state</c>; null until a core reported one.</summary>
    public string? WatermarkFact => Current.WatermarkFact;

    /// <summary>The core's fact when it contradicts the running tier; null when it agrees (or is unknown).</summary>
    public string? WatermarkMismatch => Current.WatermarkMismatch;

    /// <summary>Raised once, on the thread pool, when Trial became Licensed.</summary>
    public event Action? TierImproved;

    /// <summary>Raised off the UI thread after any change of <see cref="Current"/>. Marshal it yourself.</summary>
    public event Action? Changed;

    /// <summary>
    /// The core's watermark fact from a snapshot (the bridge's thread). Returns at once: when the fact is unchanged and no clear is
    /// waiting on the core, it does nothing; otherwise the evaluation runs on the thread pool.
    /// </summary>
    public void ObserveOutputWatermark(string? state)
    {
        if (Volatile.Read(ref _disposed) != 0) return;
        if (string.Equals(state, Volatile.Read(ref _observed), StringComparison.Ordinal) && !Volatile.Read(ref _recheck)) return;
        Volatile.Write(ref _observed, state);
        _schedule(EvaluateFact);
    }

    /// <summary>
    /// The supervisor's clear failed after this process's call returned (<c>MediaCoreSupervisor.OutputWatermarkClearFailedStatus</c>:
    /// the clear was due right after an in-flight trial handshake). The core stays marked: the mismatch is named and the clear is sent
    /// again on the next snapshot that says <c>on</c>. Any thread; returns at once.
    /// </summary>
    public void ReportClearFailed()
    {
        if (Volatile.Read(ref _disposed) != 0) return;
        bool changed;
        int failures;
        RunningLicenceState before, after;
        lock (_gate)
        {
            if (!_clearWanted) return;
            _clearFailed = true;
            failures = ++_failures;
            _clearEndedAt = _now();
            if (_state.WatermarkFact == "on") _markedAfterClear = true;
            Volatile.Write(ref _recheck, true);
            before = _state;
            after = Next(before);
            changed = after != before;
            _state = after;
        }
        if (LogsFailure(failures))
            _log($"licence: output watermark clear failed (supervisor) (x{failures}); retrying with back-off while the core says on");
        LogMismatch(before, after);
        if (changed) Raise(Changed);
    }

    private void OnLicenceChanged(LicenceSnapshot snapshot)
    {
        if (Volatile.Read(ref _disposed) != 0) return;
        bool improved, changed;
        string? warningLog = null;
        RunningLicenceState before, after;
        lock (_gate)
        {
            before = _state;
            var tier = before.Tier;
            // Belt and braces: a licensed lease whose end has passed never improves anything.
            improved = tier == LaunchTier.Trial && snapshot is { SignedIn: true, LeaseTier: LicenceTier.Licensed, LeaseProblem: null } &&
                snapshot.LeaseExpires is { } leaseEnds && leaseEnds > _now();
            if (improved)
            {
                tier = LaunchTier.Licensed;
                _clearWanted = true;
                _clearInFlight = true;
                Volatile.Write(ref _recheck, true);
            }
            var warning = WarningFor(tier, snapshot, _now(), _zone, _culture);
            if (!string.Equals(warning, before.Warning, StringComparison.Ordinal))
                warningLog = warning is null
                    ? "licence: licence warning cleared"
                    : $"licence: licence warning while running {Name(tier)}: {(warning.Length > 0 ? warning : "signed out")}";
            after = Next(before with { Tier = tier, Warning = warning });
            changed = after != before;
            _state = after;
        }
        if (improved) _log("licence: licensed while running; clearing the output watermark");
        if (warningLog is not null) _log(warningLog);
        LogMismatch(before, after);
        if (changed) Raise(Changed);
        if (improved)
        {
            Raise(TierImproved);
            StartClear();
        }
    }

    private void EvaluateFact()
    {
        if (Volatile.Read(ref _disposed) != 0) return;
        bool retry, changed, firstRetry;
        RunningLicenceState before, after;
        lock (_gate)
        {
            before = _state;
            var fact = Volatile.Read(ref _observed);
            var settled = _clearEndedAt is { } ended && _now() - ended >= ClearSettle;
            if (fact != "on")
            {
                _onAfterSettle = 0;
                _markedAfterClear = false;
            }
            else if (_clearWanted && !_clearInFlight && !_clearFailed && settled && !_markedAfterClear && ++_onAfterSettle >= 2)
            {
                // Still marked past the settle time, twice in a row: a mismatch. It is named, never resent (the supervisor sends a
                // core one clear; only a failure is retried).
                _markedAfterClear = true;
            }
            // Never gives up while the core says on and the PC is licensed; spaced by RetryDelay from the failed attempt's end.
            retry = fact == "on" && _clearWanted && !_clearInFlight && _clearFailed &&
                (_clearEndedAt is not { } failedAt || _now() - failedAt >= RetryDelay(_failures));
            if (retry) _clearInFlight = true;
            firstRetry = retry && _failures <= 1;
            Volatile.Write(ref _recheck, Recheck(fact));
            after = Next(before with { WatermarkFact = fact });
            changed = after != before;
            _state = after;
        }
        LogMismatch(before, after);
        if (changed) Raise(Changed);
        if (retry)
        {
            if (firstRetry) _log("licence: output watermark still on after a failed clear; clearing again with back-off");
            StartClear();
        }
    }

    /// <summary>Fire and forget on the thread pool, bounded by <see cref="ClearBudget"/>. Never throws.</summary>
    private void StartClear() => _schedule(() => _ = ClearAsync());

    private async Task ClearAsync()
    {
        Exception? failure = null;
        try
        {
            using var budget = CancellationTokenSource.CreateLinkedTokenSource(_closing.Token);
            budget.CancelAfter(ClearBudget);
            await _clear(budget.Token).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            failure = ex;
        }
        if (Volatile.Read(ref _disposed) != 0) return;
        bool changed;
        int failures;
        RunningLicenceState before, after;
        lock (_gate)
        {
            _clearInFlight = false;
            _clearFailed = failure is not null;
            failures = _failures = failure is null ? 0 : _failures + 1;
            _clearEndedAt = _now();
            _onAfterSettle = 0;
            if (_clearFailed && _state.WatermarkFact == "on") _markedAfterClear = true;
            Volatile.Write(ref _recheck, Recheck(_state.WatermarkFact));
            before = _state;
            after = Next(before);
            changed = after != before;
            _state = after;
        }
        if (failure is null) _log("licence: output watermark clear sent; later cores start clean");
        else if (LogsFailure(failures))
            _log($"licence: output watermark clear failed ({failure.GetType().Name}) (x{failures}); retrying with back-off while the core says on");
        LogMismatch(before, after);
        if (changed) Raise(Changed);
    }

    /// <summary>The wait after the <paramref name="failures"/>th consecutive failure: 2 s, doubling, at most 60 s.</summary>
    internal static TimeSpan RetryDelay(int failures)
    {
        if (failures <= 1) return FirstRetryDelay;
        var seconds = FirstRetryDelay.TotalSeconds * Math.Pow(2, Math.Min(failures - 1, 16));
        return seconds >= MaxRetryDelay.TotalSeconds ? MaxRetryDelay : TimeSpan.FromSeconds(seconds);
    }

    /// <summary>A failing clear logs its first failure and then every 10th, with the count.</summary>
    private static bool LogsFailure(int failures) => failures == 1 || failures % 10 == 0;

    /// <summary>Whether a repeated <c>on</c> still needs an evaluation: a resend is due, or the mismatch after a clear is undecided.
    /// Call under <c>_gate</c>.</summary>
    private bool Recheck(string? fact) => _clearWanted && fact == "on" && (_clearFailed || !_markedAfterClear);

    /// <summary><paramref name="s"/> with the mismatch recomputed. Call under <c>_gate</c>.</summary>
    private RunningLicenceState Next(RunningLicenceState s) => s with { WatermarkMismatch = Mismatch(s.Tier, s.WatermarkFact) };

    private string? Mismatch(LaunchTier tier, string? fact)
    {
        if (fact is null) return null;
        if (tier == LaunchTier.Trial) return fact == "on" ? null : fact;
        if (fact != "on") return null;
        // Licensed or dev with the core marked. A licensed launch or a dev build never asked for it: a mismatch at once. After an
        // improvement the clear is given its time (in flight, the settle after it answered, one lagging snapshot past that); a failed
        // clear, or a core still marked after that, is named until the fact changes.
        if (!_clearWanted) return fact;
        return _markedAfterClear ? fact : null;
    }

    private void LogMismatch(RunningLicenceState before, RunningLicenceState after)
    {
        if (string.Equals(before.WatermarkMismatch, after.WatermarkMismatch, StringComparison.Ordinal) && before.Tier == after.Tier) return;
        if (after.WatermarkMismatch is { } fact)
            _log($"licence: WATERMARK MISMATCH: running {Name(after.Tier)}, core reports {fact}");
        else if (before.WatermarkMismatch is not null)
            _log($"licence: watermark mismatch resolved: running {Name(after.Tier)}, core reports {after.WatermarkFact ?? "nothing"}");
    }

    /// <summary>
    /// The reason sentence for a licence warning while running (null: none). Only enforced tiers warn. A sign-out names its reason; an
    /// expired lease names its end; a licensed process whose lease turned into a trial names the seats.
    /// </summary>
    internal static string? WarningFor(LaunchTier tier, LicenceSnapshot? s, DateTimeOffset now, TimeZoneInfo zone, CultureInfo culture)
    {
        if (tier == LaunchTier.NotEnforced || s is null) return null;
        if (!s.SignedIn)
        {
            return s.SignedOutReason switch
            {
                null or "loading" => null,
                "invalid_grant" or "machine-revoked" or "revoked" or "refresh-reuse" => RevokedSentence,
                "org-suspended" => SuspendedSentence,
                "refresh-lost" or "refresh-interrupted" => UnconfirmedSentence,
                _ => "",
            };
        }
        // A trial lease is no licence: its end never reads as one ended (a licensed process on one gets the seats sentence below).
        if (s.LeaseTier != LicenceTier.Trial && (s.LeaseEnded ?? s.LeaseExpires) is { } ended &&
            (s.LeaseProblem == "lease-expired" || ended <= now))
            return $"Your licence ended on {TimeZoneInfo.ConvertTime(ended, zone).ToString("d MMMM yyyy", culture)}.";
        if (tier == LaunchTier.Licensed && s.LeaseTier == LicenceTier.Trial) return SeatsSentence;
        return null;
    }

    private static string Name(LaunchTier tier) => tier switch
    {
        LaunchTier.Licensed => "licensed",
        LaunchTier.Trial => "trial",
        _ => "not enforced",
    };

    private void Raise(Action? handler)
    {
        if (handler is null) return;
        foreach (var subscriber in handler.GetInvocationList())
        {
            try
            {
                ((Action)subscriber)();
            }
            catch (Exception ex)
            {
                _log($"licence: running licence listener failed ({ex.GetType().Name})");
            }
        }
    }

    public void Dispose()
    {
        if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
        if (_service is not null) _service.Changed -= OnLicenceChanged;
        try
        {
            _closing.Cancel();
        }
        catch (ObjectDisposedException)
        {
        }
    }
}
