using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Finish task F.0: the graphics template catalog by revision. A core this shell opted in to (handshake
/// <c>"graphicsCatalog":"fetch"</c>) sends a summary row per template (<c>{templateId, templateVersion, revision, builtIn?, tileName?}</c>)
/// and <c>templatesRevision</c> in every snapshot instead of the ~184 KB catalog. This cache fetches the full rows whose revision moved
/// (<c>graphics-template-catalog-fetch</c>, at most 8 per request) and puts them back into <see cref="NativeGraphicsState.Templates"/>
/// before any consumer (Designer, Builder, packs, export/import, tile names, playout) sees the state, so every consumer reads the full
/// catalog exactly as before.
/// <list type="bullet">
/// <item><see cref="Apply"/> never blocks and never waits for a fetch: it answers from the cache and, when a row is missing or stale,
/// starts one background loop.</item>
/// <item>A row whose revision moved keeps its previous full row until the new one arrives. A row never fetched yet is left out until it
/// arrives (as a template the core is still loading would be), never shown without its fields and layers. A row the summary no longer
/// lists is gone at once.</item>
/// <item>The loop is cosmetic: it does not send while an operator command is waiting or in flight (<c>yieldTo</c>), and operator
/// commands never wait for it. The core answers it without coreMutex or a response-assembly slot.</item>
/// <item>A failed fetch retries after 1, 4 and 16 s, then every 16 s (logged once); the catalog must not stay incomplete.</item>
/// <item>A new core epoch drops the cache: the new core numbers revisions afresh.</item>
/// </list></summary>
public sealed class GraphicsTemplateCatalogCache
{
    /// <summary>One page; matches the core's GraphicsTemplateRegistry::kMaxCatalogFetch (~0.22 ms of command-thread serialization).</summary>
    public const int MaxFetchTemplates = 8;
    public static readonly IReadOnlyList<TimeSpan> RetryDelays = [TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)];
    public static readonly TimeSpan YieldDelay = TimeSpan.FromMilliseconds(20);

    public delegate Task<NativeGraphicsTemplateCatalogFetchResult> FetchCatalog(IReadOnlyList<NativeGraphicsTemplateKey> keys,
        CancellationToken cancellationToken);

    private readonly object _gate = new();
    private readonly FetchCatalog _fetch;
    private readonly Func<bool> _yieldTo;
    private readonly Func<TimeSpan, Task> _delay;
    private readonly Action<string>? _log;
    private readonly Dictionary<NativeGraphicsTemplateKey, (long Revision, NativeGraphicsTemplate Template)> _rows = new();
    // Keys the core said it no longer lists, with the summary revision they were asked at: not asked again until that moves.
    private readonly Dictionary<NativeGraphicsTemplateKey, long> _missing = new();
    private IReadOnlyList<NativeGraphicsTemplate> _summary = [];
    private string _epoch = "";
    private long _generation, _summaryRevision = -1, _fetches;
    private bool _running;
    private Task _loop = Task.CompletedTask;

    /// <param name="fetch">The transport (<see cref="MediaCoreSupervisor.FetchGraphicsTemplateCatalogAsync"/>).</param>
    /// <param name="yieldTo">True while an operator command is waiting or in flight; the loop does not send then.</param>
    /// <param name="delay">Test seam for the yield and retry waits.</param>
    public GraphicsTemplateCatalogCache(FetchCatalog fetch, Func<bool>? yieldTo = null, Func<TimeSpan, Task>? delay = null, Action<string>? log = null)
        => (_fetch, _yieldTo, _delay, _log) = (fetch, yieldTo ?? (() => false), delay ?? (wait => Task.Delay(wait)), log);

    /// <summary>Raised (off the caller's thread, outside the lock) when fetched rows were stored, so the bridge can republish promptly.</summary>
    public event Action? CatalogArrived;

    /// <summary>Fetch requests sent (diagnostics and tests).</summary>
    public long FetchCount => Interlocked.Read(ref _fetches);

    /// <summary>The running loop, or a completed task (tests).</summary>
    public Task Idle { get { lock (_gate) return _loop; } }

    /// <summary>The state with the full catalog rows in place of the summary. A state that already carries the full catalog (an older
    /// core, a core this shell did not opt in to, the contract fixtures) is returned unchanged. Never blocks.</summary>
    public NativeGraphicsState? Apply(NativeGraphicsState? state)
    {
        if (state is not { TemplatesByFetch: true }) return state;
        List<NativeGraphicsTemplate> templates;
        lock (_gate)
        {
            if (state.CoreEpoch != _epoch) DropLocked(state.CoreEpoch);
            _summary = state.Templates;
            if (state.TemplatesRevision != _summaryRevision)
            {
                _summaryRevision = state.TemplatesRevision;
                var listed = _summary.Select(Key).ToHashSet();
                foreach (var key in _rows.Keys.Where(key => !listed.Contains(key)).ToList()) _rows.Remove(key);
                foreach (var key in _missing.Keys.Where(key => !listed.Contains(key)).ToList()) _missing.Remove(key);
            }
            templates = new List<NativeGraphicsTemplate>(_summary.Count);
            foreach (var row in _summary)
                if (_rows.TryGetValue(Key(row), out var cached)) templates.Add(cached.Template);
            if (!_running && WantedLocked().Count > 0)
            {
                _running = true;
                _loop = Task.Run(LoopAsync);
            }
        }
        // The rows are full now: a second Apply (or a consumer that re-reads the flag) treats them as the catalog.
        return state with { Templates = templates, TemplatesByFetch = false };
    }

    /// <summary>Forgets everything (the core stopped). A running loop finds nothing wanted and ends.</summary>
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
        _summary = [];
        _summaryRevision = -1;
    }

    private static NativeGraphicsTemplateKey Key(NativeGraphicsTemplate row) => new(row.TemplateId, row.TemplateVersion);

    // Rows never fetched first (they are hidden until they arrive), then rows whose revision moved (shown stale meanwhile).
    private List<NativeGraphicsTemplateKey> WantedLocked()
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
        absent.AddRange(stale);
        return absent;
    }

    private long SummaryRevisionLocked(NativeGraphicsTemplateKey key) =>
        _summary.FirstOrDefault(row => Key(row) == key)?.Revision ?? 0;

    private async Task LoopAsync()
    {
        var failures = 0;
        while (true)
        {
            List<NativeGraphicsTemplateKey> batch;
            long generation;
            lock (_gate)
            {
                var wanted = WantedLocked();
                if (wanted.Count == 0) { _running = false; return; }
                batch = wanted.Take(MaxFetchTemplates).ToList();
                generation = _generation;
            }
            // Cosmetic lane: an operator command waiting or in flight goes first.
            if (_yieldTo()) { await _delay(YieldDelay).ConfigureAwait(false); continue; }
            NativeGraphicsTemplateCatalogFetchResult result;
            try
            {
                Interlocked.Increment(ref _fetches);
                result = await _fetch(batch, CancellationToken.None).ConfigureAwait(false);
            }
            catch (Exception ex) { result = NativeGraphicsTemplateCatalogFetchResult.Refuse("template-catalog-fetch-failed: " + ex.Message); }
            var arrived = false;
            lock (_gate)
            {
                if (generation != _generation) { failures = 0; continue; }
                if (result.Accepted)
                {
                    failures = 0;
                    foreach (var entry in result.Templates)
                        if (!_rows.TryGetValue(entry.Key, out var old) || old.Revision <= entry.Revision)
                        { _rows[entry.Key] = (entry.Revision, entry.Template); arrived = true; }
                    // A key the core no longer lists, or one it neither returned nor named, is not asked again until its row moves.
                    foreach (var key in batch)
                        if (!result.Templates.Any(entry => entry.Key == key)) _missing[key] = SummaryRevisionLocked(key);
                }
            }
            if (arrived)
            {
                try { CatalogArrived?.Invoke(); }
                catch (Exception ex) { _log?.Invoke("graphics template catalog: arrival handler failed: " + ex.Message); }
            }
            if (!result.Accepted)
            {
                var wait = RetryDelays[Math.Min(failures, RetryDelays.Count - 1)];
                if (failures == RetryDelays.Count - 1)
                    _log?.Invoke($"graphics template catalog fetch keeps failing ({result.Reason}); retrying every {wait.TotalSeconds:0} s");
                failures++;
                await _delay(wait).ConfigureAwait(false);
            }
        }
    }
}
