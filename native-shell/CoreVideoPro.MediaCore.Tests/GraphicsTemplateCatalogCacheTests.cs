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
        public Task<NativeGraphicsTemplateCatalogFetchResult> Fetch(IReadOnlyList<NativeGraphicsTemplateKey> keys, CancellationToken _)
        {
            Fetches.Enqueue(keys);
            if (Refusals.TryDequeue(out var refusal)) return Task.FromResult(refusal);
            var found = keys.Where(key => Rows.ContainsKey(key.TemplateId)).Select(key =>
                new NativeGraphicsTemplateCatalogEntry(key, Rows[key.TemplateId].Revision, Template(key.TemplateId, 1, Rows[key.TemplateId].Name))).ToList();
            return Task.FromResult(new NativeGraphicsTemplateCatalogFetchResult
            {
                Accepted = true, Templates = found, Missing = keys.Where(key => !Rows.ContainsKey(key.TemplateId)).ToList()
            });
        }
    }

    private static readonly List<TimeSpan> NoDelays = [];
    private static GraphicsTemplateCatalogCache CacheFor(FakeCore core, Func<bool>? yieldTo = null, List<TimeSpan>? waits = null) =>
        new(core.Fetch, yieldTo, wait => { (waits ?? NoDelays).Add(wait); return Task.Delay(1); });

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
        Assert.All(waits.ToArray(), wait => Assert.Equal(GraphicsTemplateCatalogCache.YieldDelay, wait));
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
        var cache = new GraphicsTemplateCatalogCache(core.Fetch, delay: wait => { waits.Add(wait); return Task.CompletedTask; }, log: logged.Add);
        cache.Apply(Summary("e", 1, ("a", 1)));
        await cache.Idle;
        Assert.Equal(new[] { 1.0, 4, 16, 16 }, waits.Select(wait => wait.TotalSeconds));
        Assert.Single(logged);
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
