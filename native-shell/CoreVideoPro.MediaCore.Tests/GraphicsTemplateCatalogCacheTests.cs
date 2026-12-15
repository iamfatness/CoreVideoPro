using System.Collections.Concurrent;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Finish task F.0: the opted-in core sends a summary row per template and <c>templatesRevision</c>; the bridge's
/// <see cref="GraphicsTemplateCatalogCache"/> fetches the full rows whose revision moved and every consumer reads the full catalog.</summary>
public sealed class GraphicsTemplateCatalogCacheTests
{
    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);

    private static string FullRow(string id, int version, string name) =>
        "{\"schemaVersion\":1,\"templateId\":\"" + id + "\",\"templateVersion\":" + version + ",\"name\":\"" + name + "\"," +
        """ "family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":10,"height":10},"fields":[{"id":"name","type":"string","default":"Ada"}],"layers":[{"id":"r","type":"rect","x":0,"y":0,"width":10,"height":10}],"animations":{"in":{"type":"fade","durationMs":200}},"runtime":"declarative","manifestHash":"ab"}""";

    private static NativeGraphicsTemplate Template(string id, int version, string name) =>
        NativeGraphicsTemplateCatalogConverter.ReadRow(JsonDocument.Parse(FullRow(id, version, name)).RootElement.Clone(), Web);

    private static NativeGraphicsState SummaryWithPacks(string epoch, long revision, object[] packs, params object[] rows) =>
        JsonSerializer.Deserialize<NativeGraphicsState>(JsonSerializer.Serialize(new
        {
            schemaVersion = 1, coreEpoch = epoch, templatesRevision = revision, templatesByFetch = true, templates = rows, templatePacks = packs
        }, Web), Web)!;

    [Fact]
    public void SummaryCanOmitTheDefaultVersionAndKeepNondefaultVersions()
    {
        // The shell reads an omitted version as NativeGraphicsTemplateCatalogConverter.CatalogDefaultVersion (2 since #1420 Task 12).
        var snapshot = SummaryWithPacks("test", 3, [],
            new { templateId = "opener", revision = 3 }, new { templateId = "opener", revision = 3, templateVersion = 1 });
        Assert.Equal(new[] { 2, 1 }, snapshot.Templates.Select(row => row.TemplateVersion));
    }

    private static NativeGraphicsState Summary(string epoch, long revision, params (string Id, long Revision)[] rows) =>
        JsonSerializer.Deserialize<NativeGraphicsState>(JsonSerializer.Serialize(new
        {
            schemaVersion = 1, coreEpoch = epoch, templatesRevision = revision, templatesByFetch = true,
            templates = rows.Select(row => new { templateId = row.Id, templateVersion = 1, revision = row.Revision }).ToArray()
        }, Web), Web)!;

    /// <summary>A fake core catalog: key -> (revision, name). Records every fetch.</summary>
    private sealed class FakeCore
    {
        public readonly ConcurrentDictionary<string, (long Revision, string Name)> Rows = new();
        public readonly ConcurrentQueue<IReadOnlyList<NativeGraphicsTemplateKey>> Fetches = new();
        public readonly ConcurrentQueue<NativeGraphicsTemplateCatalogFetchResult> Refusals = new();
        /// <summary>When set, the fetch with this 1-based number waits for it.</summary>
        public (int Call, TaskCompletionSource Gate)? Hold;
        public async Task<NativeGraphicsTemplateCatalogFetchResult> Fetch(IReadOnlyList<NativeGraphicsTemplateKey> keys, CancellationToken _)
        {
            Fetches.Enqueue(keys);
            if (Hold is { } hold && Fetches.Count == hold.Call) await hold.Gate.Task;
            return Answer(keys);
        }
        private NativeGraphicsTemplateCatalogFetchResult Answer(IReadOnlyList<NativeGraphicsTemplateKey> keys)
        {
            if (Refusals.TryDequeue(out var refusal)) return refusal;
            var found = keys.Where(key => Rows.ContainsKey(key.TemplateId)).Select(key =>
                new NativeGraphicsTemplateCatalogEntry(key, Rows[key.TemplateId].Revision, Template(key.TemplateId, 1, Rows[key.TemplateId].Name))).ToList();
            return new NativeGraphicsTemplateCatalogFetchResult
            {
                Accepted = true, Templates = found, Missing = keys.Where(key => !Rows.ContainsKey(key.TemplateId)).ToList()
            };
        }
    }

    private static readonly List<TimeSpan> NoDelays = [];
    private static GraphicsTemplateCatalogCache CacheFor(FakeCore core, Func<bool>? yieldTo = null, List<TimeSpan>? waits = null) =>
        new(core.Fetch, yieldTo, (wait, _) => { lock (waits ?? NoDelays) (waits ?? NoDelays).Add(wait); return Task.Delay(1); });

    [Fact]
    public void AFullCatalogPassesThroughUntouchedAndNothingIsFetched()
    {
        var core = new FakeCore();
        var cache = CacheFor(core);
        var state = JsonSerializer.Deserialize<NativeGraphicsState>("{\"schemaVersion\":1,\"coreEpoch\":\"e\",\"templates\":[" + FullRow("t", 1, "T") + "]}", Web)!;
        Assert.Same(state, cache.Apply(state));
        Assert.Equal(0, cache.FetchCount);
    }

    [Fact]
    public async Task UnfetchedRowsAreLeftOutThenFetchedInPagesOfEightAndServedInFull()
    {
        var core = new FakeCore();
        var rows = Enumerable.Range(0, 20).Select(i => ($"t{i:00}", 1L)).ToArray();
        foreach (var (id, _) in rows) core.Rows[id] = (1, "Name " + id);
        var cache = CacheFor(core);
        var first = cache.Apply(Summary("e", 1, rows))!;
        Assert.Empty(first.Templates);          // never a row without its fields and layers
        Assert.False(first.TemplatesByFetch);
        await cache.Idle;
        Assert.Equal(new[] { 8, 8, 4 }, core.Fetches.Select(batch => batch.Count));
        var served = cache.Apply(Summary("e", 1, rows))!;
        Assert.Equal(rows.Select(row => row.Item1), served.Templates.Select(t => t.TemplateId));
        Assert.All(served.Templates, t => Assert.Equal("name", Assert.Single(t.Fields).Id));
        Assert.Equal("Name t03", served.Templates[3].Name);
        Assert.NotNull(served.Templates[3].Definition);
        await cache.Idle;
        Assert.Equal(3, cache.FetchCount);       // an unchanged revision fetches nothing
    }

    [Fact]
    public async Task AMovedRowIsRefetchedAloneAndShownStaleMeanwhileAndARemovedRowGoesAtOnce()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1"); core.Rows["b"] = (1, "B1"); core.Rows["c"] = (1, "C1");
        var cache = CacheFor(core);
        cache.Apply(Summary("e", 1, ("a", 1), ("b", 1), ("c", 1)));
        await cache.Idle;
        core.Rows["b"] = (5, "B5");
        var stale = cache.Apply(Summary("e", 5, ("a", 1), ("b", 5)))!;
        Assert.Equal(new[] { "A1", "B1" }, stale.Templates.Select(t => t.Name));   // c removed at once; b stale until fetched
        await cache.Idle;
        Assert.Equal(new[] { "b" }, core.Fetches.Last().Select(key => key.TemplateId));
        Assert.Equal(new[] { "A1", "B5" }, cache.Apply(Summary("e", 5, ("a", 1), ("b", 5)))!.Templates.Select(t => t.Name));
    }

    [Fact]
    public async Task ANewCoreEpochDropsTheCache()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1");
        var cache = CacheFor(core);
        cache.Apply(Summary("e1", 1, ("a", 1)));
        await cache.Idle;
        Assert.Single(cache.Apply(Summary("e1", 1, ("a", 1)))!.Templates);
        core.Rows["a"] = (1, "A-new-core");
        Assert.Empty(cache.Apply(Summary("e2", 1, ("a", 1)))!.Templates);
        await cache.Idle;
        Assert.Equal("A-new-core", Assert.Single(cache.Apply(Summary("e2", 1, ("a", 1)))!.Templates).Name);
    }

    [Fact]
    public async Task TheFetchYieldsWhileAnOperatorCommandIsActive()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1");
        var busy = true;
        var waits = new List<TimeSpan>();
        var cache = CacheFor(core, () => Volatile.Read(ref busy), waits);
        cache.Apply(Summary("e", 1, ("a", 1)));
        var deadline = DateTime.UtcNow.AddSeconds(5);
        while (waits.Count < 3 && DateTime.UtcNow < deadline) await Task.Delay(5);
        Assert.Empty(core.Fetches);                              // nothing sent while the operator lane is busy
        lock (waits) Assert.All(waits.ToArray(), wait => Assert.Equal(GraphicsTemplateCatalogCache.YieldDelay, wait));
        Volatile.Write(ref busy, false);
        await cache.Idle;
        Assert.Single(core.Fetches);
    }

    [Fact]
    public async Task AFailedFetchRetriesAfterOneFourSixteenSecondsThenKeepsRetrying()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1");
        for (var i = 0; i < 4; i++) core.Refusals.Enqueue(NativeGraphicsTemplateCatalogFetchResult.Refuse("template-catalog-fetch-failed: timeout"));
        var waits = new List<TimeSpan>();
        var logged = new List<string>();
        var cache = new GraphicsTemplateCatalogCache(core.Fetch, delay: (wait, _) => { waits.Add(wait); return Task.CompletedTask; }, log: logged.Add);
        cache.Apply(Summary("e", 1, ("a", 1)));
        await cache.Idle;
        Assert.Equal(new[] { 1.0, 4, 16, 16 }, waits.Select(wait => wait.TotalSeconds));
        Assert.Equal(2, logged.Count);   // the first failure, and the switch to every 16 s (review M2)
        Assert.Equal(5, core.Fetches.Count);
        Assert.Single(cache.Apply(Summary("e", 1, ("a", 1)))!.Templates);
    }

    [Fact]
    public async Task AKeyTheCoreNoLongerListsIsNotAskedAgainUntilItsRevisionMoves()
    {
        var core = new FakeCore();
        var cache = CacheFor(core);
        cache.Apply(Summary("e", 1, ("gone", 1)));
        await cache.Idle;
        cache.Apply(Summary("e", 1, ("gone", 1)));
        await cache.Idle;
        Assert.Single(core.Fetches);
        core.Rows["gone"] = (2, "Back");
        Assert.Equal("Back", await ServedAfterFetch(cache, Summary("e", 2, ("gone", 2))));
    }

    private static async Task<string> ServedAfterFetch(GraphicsTemplateCatalogCache cache, NativeGraphicsState summary)
    {
        cache.Apply(summary);
        await cache.Idle;
        return Assert.Single(cache.Apply(summary)!.Templates).Name;
    }

    // ---- F.0 fix I1: the summary is the authority for existence; full rows join as a whole ----

    [Fact]
    public async Task EveryListedTemplateIsInTheSummaryFromTheFirstSnapshotAndCompleteSaysWhenTheRowsAreIn()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1"); core.Rows["b"] = (1, "B1");
        var cache = CacheFor(core);
        var first = cache.Apply(Summary("e", 1, ("a", 1), ("b", 1)))!;
        Assert.Empty(first.Templates);
        Assert.False(first.TemplatesComplete);
        Assert.Equal(new[] { "a", "b" }, first.TemplateSummary.Select(t => t.TemplateId));
        Assert.All(first.TemplateSummary, t => Assert.True(t.SummaryOnly));
        Assert.True(first.HasTemplate("b", 1));
        Assert.Equal("declarative", first.SummaryOf("a", 1)!.Runtime);
        await cache.Idle;
        var done = cache.Apply(Summary("e", 1, ("a", 1), ("b", 1)))!;
        Assert.True(done.TemplatesComplete);
        Assert.All(done.TemplateSummary, t => Assert.False(t.SummaryOnly));
        // A moved row: still listed and published (stale), but the catalog is not complete until it is refetched.
        core.Hold = (core.Fetches.Count + 1, new TaskCompletionSource());
        core.Rows["b"] = (2, "B2");
        var moving = cache.Apply(Summary("e", 2, ("a", 1), ("b", 2)))!;
        Assert.False(moving.TemplatesComplete);
        Assert.Equal(new[] { "A1", "B1" }, moving.Templates.Select(t => t.Name));
        core.Hold.Value.Gate.SetResult();
        await cache.Idle;
        Assert.True(cache.Apply(Summary("e", 2, ("a", 1), ("b", 2)))!.TemplatesComplete);
    }

    [Fact]
    public async Task AddedRowsJoinTheCatalogTogetherSoNoConsumerSeesHalfAPack()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1");
        var cache = CacheFor(core);
        cache.Apply(Summary("e", 1, ("a", 1)));
        await cache.Idle;
        var pack = Enumerable.Range(0, 10).Select(i => ($"news-{i}", 2L)).ToArray();
        foreach (var (id, _) in pack) core.Rows[id] = (2, id);
        var gate = new TaskCompletionSource();
        core.Hold = (core.Fetches.Count + 2, gate);           // the second page of the pack waits
        var summary = Summary("e", 2, [("a", 1), .. pack]);
        cache.Apply(summary);
        var deadline = DateTime.UtcNow.AddSeconds(5);
        while (core.Fetches.Count < 3 && DateTime.UtcNow < deadline) await Task.Delay(5);
        var half = cache.Apply(summary)!;                     // page one (8 rows) is in, page two is not
        Assert.Equal(new[] { "a" }, half.Templates.Select(t => t.TemplateId));
        Assert.Equal(11, half.TemplateSummary.Count);
        Assert.False(half.TemplatesComplete);
        gate.SetResult();
        await cache.Idle;
        var whole = cache.Apply(summary)!;
        Assert.Equal(11, whole.Templates.Count);
        Assert.True(whole.TemplatesComplete);
    }

    [Fact]
    public void SummaryRowsCarryTheirPackSoTileNamesPickTheRowsOwnPackBeforeAnythingIsFetched()
    {
        var core = new FakeCore();
        var gate = new TaskCompletionSource();
        core.Hold = (1, gate);
        var cache = CacheFor(core);
        object Row(string id, string? tileName = null) => tileName is null
            ? new { templateId = id, templateVersion = 1, revision = 1, builtIn = true }
            : new { templateId = id, templateVersion = 1, revision = 1, builtIn = true, tileName };
        var packs = new object[]
        {
            new { id = "news", name = "News", genre = "news", version = "1", state = "ready", templates = new[] { "news-lower-third", "news-tile-name", "news-tile-name-compact" } },
            new { id = "minimal-line", name = "Minimal line", genre = "minimal", version = "1", state = "ready", templates = new[] { "minimal-line-tile-name", "minimal-line-tile-name-compact" } },
        };
        var state = cache.Apply(SummaryWithPacks("e", 1, packs, Row("minimal-line-tile-name", "full"), Row("minimal-line-tile-name-compact", "compact"),
            Row("news-lower-third"), Row("news-tile-name", "full"), Row("news-tile-name-compact", "compact")))!;
        Assert.Empty(state.Templates);
        Assert.Equal("news", state.SummaryOf("news-lower-third", 1)!.Pack!.Id);
        var row = new GraphicsPlaylistRow { Id = "names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "news-lower-third", TemplateVersion = 1 };
        var pair = GraphicsTileNames.Templates(row, state.TemplateSummary, []);
        Assert.Equal(("news-tile-name", "news-tile-name-compact"), (pair.Full, pair.Compact));
        gate.SetResult();
    }

    /// <summary>Task 8.2: the core's summary rows no longer say <c>builtIn: true</c> (about 15 B a pack row on every reply). A row whose id a
    /// ready pack lists is built in and carries that pack; only another version of a pack template's id (an operator import) says
    /// <c>builtIn: false</c>, and it is neither built in nor in the pack.</summary>
    [Fact]
    public void ARowAReadyPackListsIsBuiltInWithoutTheSummarySayingSoAndAnExplicitFalseWins()
    {
        var core = new FakeCore();
        var gate = new TaskCompletionSource();
        core.Hold = (1, gate);
        var cache = CacheFor(core);
        var packs = new object[]
        {
            new { id = "news", name = "News", genre = "news", version = "1", state = "ready", templates = new[] { "news-lower-third", "news-tile-name" } },
            new { id = "broken", name = "Broken", genre = "x", version = "1", state = "invalid", templates = Array.Empty<string>() },
        };
        var state = cache.Apply(SummaryWithPacks("e", 1, packs,
            new { templateId = "news-lower-third", templateVersion = 1, revision = 1 },
            new { templateId = "news-tile-name", templateVersion = 1, revision = 1, tileName = "full" },
            new { templateId = "news-lower-third", templateVersion = 2, revision = 1, builtIn = false },
            new { templateId = "my-design", templateVersion = 1, revision = 1 }))!;
        var pack = state.SummaryOf("news-lower-third", 1)!;
        Assert.True(pack.BuiltIn);
        Assert.Equal("news", pack.Pack!.Id);
        Assert.True(GraphicsBuiltInTemplates.Is(pack));
        Assert.True(state.SummaryOf("news-tile-name", 1)!.BuiltIn);
        var imported = state.SummaryOf("news-lower-third", 2)!;
        Assert.False(imported.BuiltIn);
        Assert.Null(imported.Pack);
        var design = state.SummaryOf("my-design", 1)!;
        Assert.False(design.BuiltIn);
        Assert.Null(design.Pack);
        gate.SetResult();
    }

    [Fact]
    public async Task ANewEpochCancelsARetryWaitSoTheNewCoresCatalogFillsAtOnce()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1");
        for (var i = 0; i < 3; i++) core.Refusals.Enqueue(NativeGraphicsTemplateCatalogFetchResult.Refuse("template-catalog-fetch-failed: timeout"));
        var cache = new GraphicsTemplateCatalogCache(core.Fetch, delay: (wait, token) => Task.Delay(wait == GraphicsTemplateCatalogCache.RetryDelays[0] ? wait : TimeSpan.FromSeconds(60), token));
        cache.Apply(Summary("old", 1, ("a", 1)));
        var deadline = DateTime.UtcNow.AddSeconds(10);
        while (core.Fetches.Count < 2 && DateTime.UtcNow < deadline) await Task.Delay(5);
        Assert.Equal(2, core.Fetches.Count);                  // now in the long (4 s → 60 s here) wait
        while (core.Refusals.TryDequeue(out _)) { }
        var started = DateTime.UtcNow;
        cache.Apply(Summary("new", 1, ("a", 1)));
        await cache.Idle.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.True(DateTime.UtcNow - started < TimeSpan.FromSeconds(5));
        Assert.Single(cache.Apply(Summary("new", 1, ("a", 1)))!.Templates);
    }

    /// <summary>Programme final review (F.0 M1 remainder): a new core epoch also resets the backoff, so the new core's first failure waits
    /// 1 s, not the old core's 16 s.</summary>
    [Fact]
    public async Task ANewEpochResetsTheRetryBackoff()
    {
        var core = new FakeCore();
        core.Rows["a"] = (1, "A1");
        for (var i = 0; i < 4; i++) core.Refusals.Enqueue(NativeGraphicsTemplateCatalogFetchResult.Refuse("template-catalog-fetch-failed: timeout"));
        var waits = new ConcurrentQueue<TimeSpan>();
        var cache = new GraphicsTemplateCatalogCache(core.Fetch, delay: (wait, token) => {
            waits.Enqueue(wait);
            return wait == GraphicsTemplateCatalogCache.RetryDelays[^1] ? Task.Delay(Timeout.Infinite, token) : Task.CompletedTask;
        });
        cache.Apply(Summary("old", 1, ("a", 1)));
        var deadline = DateTime.UtcNow.AddSeconds(10);
        while (waits.Count < 3 && DateTime.UtcNow < deadline) await Task.Delay(5);
        Assert.Equal(new[] { 1.0, 4, 16 }, waits.Select(w => w.TotalSeconds));   // asleep in the 16 s backoff
        cache.Apply(Summary("new", 1, ("a", 1)));                               // the new core's first fetch fails (fourth refusal)
        await cache.Idle.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal(new[] { 1.0, 4, 16, 1 }, waits.Select(w => w.TotalSeconds));
        Assert.Single(cache.Apply(Summary("new", 1, ("a", 1)))!.Templates);
    }

    [Fact]
    public async Task ArrivalIsAnnouncedOncePerFillNotOncePerPage()
    {
        var core = new FakeCore();
        var rows = Enumerable.Range(0, 20).Select(i => ($"t{i:00}", 1L)).ToArray();
        foreach (var (id, _) in rows) core.Rows[id] = (1, id);
        var cache = CacheFor(core);
        var arrivals = 0;
        cache.CatalogArrived += () => Interlocked.Increment(ref arrivals);
        cache.Apply(Summary("e", 1, rows));
        await cache.Idle;
        Assert.Equal(3, core.Fetches.Count);
        Assert.Equal(1, arrivals);
    }

    [Fact]
    public void TheFetchReplyParsesRowsRevisionsAndMissingKeys()
    {
        var reply = "{\"id\":\"1\",\"ok\":true,\"type\":\"graphics-template-catalog-fetch\",\"templatesRevision\":9,\"templates\":[{\"templateId\":\"t\",\"templateVersion\":1,\"revision\":7,\"row\":"
            + FullRow("t", 1, "T") + "}],\"missing\":[{\"templateId\":\"x\",\"templateVersion\":2}]}";
        var result = NativeGraphicsTemplateCatalogFetchResult.Parse(JsonDocument.Parse(reply).RootElement, Web);
        Assert.True(result.Accepted);
        Assert.Equal(9, result.TemplatesRevision);
        var entry = Assert.Single(result.Templates);
        Assert.Equal((new NativeGraphicsTemplateKey("t", 1), 7L, "T"), (entry.Key, entry.Revision, entry.Template.Name));
        Assert.NotNull(entry.Template.Definition);
        Assert.Equal(new NativeGraphicsTemplateKey("x", 2), Assert.Single(result.Missing));
        var refused = NativeGraphicsTemplateCatalogFetchResult.Parse(
            JsonDocument.Parse("{\"id\":\"1\",\"ok\":false,\"error\":{\"code\":\"invalid-template-catalog-fetch\"}}").RootElement, Web);
        Assert.Equal((false, "invalid-template-catalog-fetch"), (refused.Accepted, refused.Reason));
    }

    [Fact]
    public void TheCatalogFetchIsAnObservationThroughTheEngineHost()
    {
        Assert.True(EngineHostWire.IsObservation(JsonSerializer.SerializeToElement(new { type = "graphics-template-catalog-fetch" })));
    }
}
