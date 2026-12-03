using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Finish task F.0: the graphics template catalog by revision. A core this shell opted in to (handshake
/// <c>"graphicsCatalog":"fetch"</c>) sends a summary row per template (<c>{templateId, templateVersion, revision, tileName?,
/// plateAdmissionBytes?}</c>, plus <c>builtIn: false</c> on the rare row whose id a pack lists at another version; a row a ready pack lists
/// is built in, Task 8.2)
/// and <c>templatesRevision</c> in every snapshot instead of the ~184 KB catalog. This cache fetches the full rows whose revision moved
/// (<c>graphics-template-catalog-fetch</c>, at most 8 per request) and hands consumers three things on every state:
/// <list type="bullet">
/// <item><see cref="NativeGraphicsState.TemplateSummary"/>: every template the core lists now (fix I1). It is always current, so "is it
/// installed / built in / a tile-name template / which pack" never depends on the fetch. A row the shell has fetched is the full row;
/// otherwise it is a summary-only row whose pack comes from the snapshot's <c>templatePacks</c>.</item>
/// <item><see cref="NativeGraphicsState.Templates"/>: full rows, published as a whole. Rows added since the last complete fill (cold start,
/// respawn, install, pack load) join only once every added row has arrived, so a consumer never sees part of a pack. A row whose revision
/// moved keeps its previous full row until the new one arrives. A row the summary drops is gone at once.</item>
/// <item><see cref="NativeGraphicsState.TemplatesComplete"/>: every listed row is fetched at its current revision.</item>
/// </list>
/// <see cref="Apply"/> never blocks and never waits for a fetch. The loop is cosmetic: it does not send while an operator command is
/// waiting or in flight (<c>yieldTo</c>), and operator commands never wait for it; the core answers it without coreMutex or a
/// response-assembly slot. A failed fetch is logged, then retried after 1, 4 and 16 s and every 16 s after that. A new core epoch drops
/// the cache and cancels any wait (the new core numbers revisions afresh).</summary>
public sealed class GraphicsTemplateCatalogCache
{
    /// <summary>One page; matches the core's GraphicsTemplateRegistry::kMaxCatalogFetch (~0.22 ms of command-thread serialization).</summary>
    public const int MaxFetchTemplates = 8;
    public static readonly IReadOnlyList<TimeSpan> RetryDelays = [TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)];
    public static readonly TimeSpan YieldDelay = TimeSpan.FromMilliseconds(20);
    private static readonly IReadOnlySet<string> Compatibility = new HashSet<string>(StringComparer.Ordinal) { "compact-solid", "minimal-accent", "broadcast" };

    public delegate Task<NativeGraphicsTemplateCatalogFetchResult> FetchCatalog(IReadOnlyList<NativeGraphicsTemplateKey> keys,
        CancellationToken cancellationToken);

    private readonly object _gate = new();
    private readonly FetchCatalog _fetch;
    private readonly Func<bool> _yieldTo;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private readonly Action<string>? _log;
    private readonly Dictionary<NativeGraphicsTemplateKey, (long Revision, NativeGraphicsTemplate Template)> _rows = new();
    // Keys the core said it no longer lists, with the summary revision they were asked at: not asked again until that moves.
    private readonly Dictionary<NativeGraphicsTemplateKey, long> _missing = new();
    // The keys Templates publishes: the last complete set, minus rows the summary dropped.
    private List<NativeGraphicsTemplateKey> _published = [];
    private IReadOnlyList<NativeGraphicsTemplate> _summary = [];
    private string _epoch = "";
    private long _generation, _summaryRevision = -1, _fetches;
    private bool _running;
    private Task _loop = Task.CompletedTask;
    private CancellationTokenSource _waits = new();

    /// <param name="fetch">The transport (<see cref="MediaCoreSupervisor.FetchGraphicsTemplateCatalogAsync"/>).</param>
    /// <param name="yieldTo">True while an operator command is waiting or in flight; the loop does not send then.</param>
    /// <param name="delay">Test seam for the yield and retry waits; cancelled when the cache is dropped.</param>
    public GraphicsTemplateCatalogCache(FetchCatalog fetch, Func<bool>? yieldTo = null, Func<TimeSpan, CancellationToken, Task>? delay = null,
        Action<string>? log = null)
        => (_fetch, _yieldTo, _delay, _log) = (fetch, yieldTo ?? (() => false), delay ?? ((wait, token) => Task.Delay(wait, token)), log);

    /// <summary>Raised (off the caller's thread, outside the lock) once a fetch run has stored rows and nothing more is wanted, so the
    /// bridge republishes once per fill rather than once per page.</summary>
    public event Action? CatalogArrived;

    /// <summary>Fetch requests sent (diagnostics and tests).</summary>
    public long FetchCount => Interlocked.Read(ref _fetches);

    /// <summary>The running loop, or a completed task (tests).</summary>
    public Task Idle { get { lock (_gate) return _loop; } }

    /// <summary>The state with <see cref="NativeGraphicsState.TemplateSummary"/>, the published full rows and
    /// <see cref="NativeGraphicsState.TemplatesComplete"/>. A state that already carries the full catalog (an older core, a core this shell
    /// did not opt in to, the contract fixtures) is returned unchanged. Never blocks.</summary>
    public NativeGraphicsState? Apply(NativeGraphicsState? state)
    {
        if (state is not { TemplatesByFetch: true }) return state;
        List<NativeGraphicsTemplate> templates, summary;
        bool complete;
        lock (_gate)
        {
            if (state.CoreEpoch != _epoch) DropLocked(state.CoreEpoch);
            _summary = state.Templates;
            var listed = _summary.Select(Key).ToHashSet();
            if (state.TemplatesRevision != _summaryRevision)
            {
                _summaryRevision = state.TemplatesRevision;
                foreach (var key in _rows.Keys.Where(key => !listed.Contains(key)).ToList()) _rows.Remove(key);
                foreach (var key in _missing.Keys.Where(key => !listed.Contains(key)).ToList()) _missing.Remove(key);
            }
            var (absent, stale) = WantedLocked();
            // Added rows join Templates together, once every one of them has arrived.
            _published = absent.Count == 0
                ? _summary.Select(Key).Where(_rows.ContainsKey).ToList()
                : _published.Where(key => listed.Contains(key) && _rows.ContainsKey(key)).ToList();
            var order = _summary.Select(Key).ToList();
            var published = _published.ToHashSet();
            templates = order.Where(published.Contains).Select(key => _rows[key].Template).ToList();
            var packs = PackOf(state);
            summary = _summary.Select(row => _rows.TryGetValue(Key(row), out var cached) ? cached.Template : SummaryRow(row, packs)).ToList();
            complete = absent.Count == 0 && stale.Count == 0;
            if (!_running && !complete)
            {
                _running = true;
                _loop = Task.Run(LoopAsync);
            }
        }
        // The rows are full now: a second Apply (or a consumer that re-reads the flag) treats them as the catalog.
        return state with { Templates = templates, TemplateSummary = summary, TemplatesComplete = complete, TemplatesByFetch = false };
    }

    /// <summary>Forgets everything (the core stopped). A running loop finds nothing wanted and ends; a wait in progress is cancelled.</summary>
    public void Reset()
    {
        lock (_gate) DropLocked("");
    }

    private void DropLocked(string epoch)
    {
        _epoch = epoch;
        _generation++;
        _rows.Clear();
        _missing.Clear();
        _published = [];
        _summary = [];
        _summaryRevision = -1;
        _waits.Cancel();
        _waits = new CancellationTokenSource();
    }

    private static NativeGraphicsTemplateKey Key(NativeGraphicsTemplate row) => new(row.TemplateId, row.TemplateVersion);

    // A built-in pack template's pack, from the snapshot's templatePacks (each ready pack lists its template ids).
    private static Dictionary<string, NativeGraphicsTemplatePack> PackOf(NativeGraphicsState state)
    {
        var map = new Dictionary<string, NativeGraphicsTemplatePack>(StringComparer.Ordinal);
        foreach (var pack in state.TemplatePacks ?? [])
            if (pack.State == "ready")
                foreach (var id in pack.Templates) map.TryAdd(id, new() { Id = pack.Id, Name = pack.Name, Genre = pack.Genre });
        return map;
    }

    // Task 8.2: built in = a ready pack lists the id, unless the row says builtIn: false (another version of a pack template's id). An
    // older core still says builtIn: true on its pack rows, which agrees.
    private static NativeGraphicsTemplate SummaryRow(NativeGraphicsTemplate row, Dictionary<string, NativeGraphicsTemplatePack> packs)
    {
        var listed = packs.TryGetValue(row.TemplateId, out var pack);
        var builtIn = row.BuiltInWire ?? listed;
        return row with
        {
            Name = row.Name.Length > 0 ? row.Name : row.TemplateId,
            Runtime = Compatibility.Contains(row.TemplateId) && row.TemplateVersion == 1 ? "compatibility" : "declarative",
            BuiltIn = builtIn,
            Pack = builtIn && listed ? pack : null,
            SummaryOnly = true
        };
    }

    // Rows never fetched (they hold back the added set), then rows whose revision moved (shown stale meanwhile).
    private (List<NativeGraphicsTemplateKey> Absent, List<NativeGraphicsTemplateKey> Stale) WantedLocked()
    {
        var absent = new List<NativeGraphicsTemplateKey>();
        var stale = new List<NativeGraphicsTemplateKey>();
        foreach (var row in _summary)
        {
            var key = Key(row);
            if (_missing.TryGetValue(key, out var askedAt) && askedAt >= row.Revision) continue;
            if (!_rows.TryGetValue(key, out var cached)) absent.Add(key);
            else if (cached.Revision < row.Revision) stale.Add(key);
        }
        return (absent, stale);
    }

    private long SummaryRevisionLocked(NativeGraphicsTemplateKey key) =>
        _summary.FirstOrDefault(row => Key(row) == key)?.Revision ?? 0;

    private async Task WaitAsync(TimeSpan wait, CancellationToken token)
    {
        try { await _delay(wait, token).ConfigureAwait(false); }
        catch (OperationCanceledException) { }
    }

    private async Task LoopAsync()
    {
        var failures = 0;
        var stored = false;
        long lastGeneration = -1;
        while (true)
        {
            List<NativeGraphicsTemplateKey> batch;
            long generation;
            CancellationToken waits;
            lock (_gate)
            {
                var (absent, stale) = WantedLocked();
                if (absent.Count + stale.Count == 0) { _running = false; break; }
                batch = absent.Concat(stale).Take(MaxFetchTemplates).ToList();
                generation = _generation;
                waits = _waits.Token;
            }
            // A new core (or a reset) while the loop slept: its backoff starts again at 1 s (programme final review, F.0 M1).
            if (generation != lastGeneration) { failures = 0; lastGeneration = generation; }
            // Cosmetic lane: an operator command waiting or in flight goes first.
            if (_yieldTo()) { await WaitAsync(YieldDelay, waits).ConfigureAwait(false); continue; }
            NativeGraphicsTemplateCatalogFetchResult result;
            try
            {
                Interlocked.Increment(ref _fetches);
                result = await _fetch(batch, CancellationToken.None).ConfigureAwait(false);
            }
            catch (Exception ex) { result = NativeGraphicsTemplateCatalogFetchResult.Refuse("template-catalog-fetch-failed: " + ex.Message); }
            lock (_gate)
            {
                if (generation != _generation) { failures = 0; stored = false; continue; }
                if (result.Accepted)
                {
                    failures = 0;
                    foreach (var entry in result.Templates)
                        if (!_rows.TryGetValue(entry.Key, out var old) || old.Revision <= entry.Revision)
                        { _rows[entry.Key] = (entry.Revision, entry.Template); stored = true; }
                    // A key the core no longer lists, or one it neither returned nor named, is not asked again until its row moves.
                    foreach (var key in batch)
                        if (!result.Templates.Any(entry => entry.Key == key)) _missing[key] = SummaryRevisionLocked(key);
                    // The added set is all in: it is the published catalog now, even if no snapshot is applied before the next change.
                    if (WantedLocked().Absent.Count == 0) _published = _summary.Select(Key).Where(_rows.ContainsKey).ToList();
                }
            }
            if (!result.Accepted)
            {
                var wait = RetryDelays[Math.Min(failures, RetryDelays.Count - 1)];
                if (failures == 0 || failures == RetryDelays.Count - 1)
                    _log?.Invoke($"graphics template catalog fetch failed ({result.Reason}); retrying in {wait.TotalSeconds:0} s" +
                        (failures == 0 ? "" : ", then every 16 s"));
                failures++;
                await WaitAsync(wait, waits).ConfigureAwait(false);
            }
        }
        if (stored)
        {
            try { CatalogArrived?.Invoke(); }
            catch (Exception ex) { _log?.Invoke("graphics template catalog: arrival handler failed: " + ex.Message); }
        }
    }
}
