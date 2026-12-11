using System.Buffers.Binary;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P2 Task 10: the shell asks the core for each row's thumbnail once per content, remembers refusals,
/// re-asks after a core restart, and only ever shows the picture of the key the core accepted.</summary>
public sealed class GraphicsRowThumbnailsTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-row-thumbnails-" + Guid.NewGuid().ToString("N"));
    private readonly List<(string Action, JsonElement Body)> _sent = [];
    private readonly Queue<NativeGraphicsOperationResult> _replies = new();
    private readonly List<TimeSpan> _delays = [];
    private readonly List<string[]> _retains = [];
    private TimeSpan _clock = TimeSpan.FromHours(1);   // the injected clock: the fake delay advances it
    private Func<TimeSpan, CancellationToken, Task>? _delayOverride;
    private NativeGraphicsState _state = StateOf("core-a");
    // Task 12: the fake core's thumbnail cache. Snapshots carry metadata only; pixels come from the fetch.
    private readonly Dictionary<string, byte[]> _pixels = new(StringComparer.Ordinal);
    private readonly Dictionary<string, long> _keyRevision = new(StringComparer.Ordinal);
    private readonly List<string[]> _fetches = [];
    private readonly Queue<NativeGraphicsThumbnailFetchResult> _fetchReplies = new();
    private long _revision, _pictures;

    private static NativeGraphicsTemplate Template(string id, string runtime, params string[] fields) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = runtime, ManifestHash = id,
        Fields = fields.Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string" }).ToArray() };

    private static NativeGraphicsState StateOf(string epoch) => new() {
        CoreEpoch = epoch, SchemaVersion = 1,
        Templates = [Template("compact-solid", "compatibility"), Template("centered-title", "declarative", "heading", "subtitle")] };

    private static readonly GraphicsPlaylistRow Guest = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", TemplateId = "compact-solid", TemplateVersion = 1, FollowSources = true };
    private static readonly GraphicsPlaylistRow Title = new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", TemplateId = "centered-title", TemplateVersion = 1,
        Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Welcome") } };

    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static string Hash(string body) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(body))).ToLowerInvariant();

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone();
        if (input.TryGetProperty("retainSubjects", out var retain))
        {
            lock (_sent) _retains.Add(retain.EnumerateArray().Select(e => e.GetString()!).ToArray());
            return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = GraphicsRowThumbnails.RetainedReason });
        }
        lock (_sent) _sent.Add((action, input));
        if (_replies.Count > 0) return Task.FromResult(_replies.Dequeue());
        // The key stands for the content hash: identical template, fields, style and palette give the same key.
        var content = string.Join('|', new[] { "templateId", "templateVersion", "fields", "style", "palette", "image" }.Select(k => input.TryGetProperty(k, out var v) ? v.GetRawText() : ""));
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = "thumbnail-queued", ThumbnailKey = Hash(content) });
    }

    private Action? _onFetch;

    private Task<NativeGraphicsThumbnailFetchResult> Fetch(IReadOnlyList<string> keys, CancellationToken cancellation)
    {
        lock (_sent) _fetches.Add([.. keys]);
        _onFetch?.Invoke();
        if (_fetchReplies.Count > 0) return Task.FromResult(_fetchReplies.Dequeue());
        var found = keys.Where(_pixels.ContainsKey).ToArray();
        return Task.FromResult(new NativeGraphicsThumbnailFetchResult { Accepted = true,
            Thumbnails = found.Select(k => new NativeGraphicsThumbnailPixels { Key = k, Revision = _keyRevision[k], Width = 160, Height = 90, Backend = "cpu", PngBase64 = Convert.ToBase64String(_pixels[k]) }).ToArray(),
            Missing = keys.Except(found).ToArray() });
    }

    /// <summary>The core state with these row thumbnails, under a new thumbnailsRevision (as the core bumps it on every change).</summary>
    private NativeGraphicsState With(IReadOnlyList<NativeGraphicsInstanceThumbnail> rows) => _state with { Thumbnails = rows, ThumbnailsRevision = ++_revision };

    private async Task<GraphicsRowThumbnails> Build(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        return new GraphicsRowThumbnails(library, Invoke, () => _state, (span, ct) => {
            if (_delayOverride is { } custom) return custom(span, ct);
            lock (_delays) { _delays.Add(span); _clock += span; }
            return Task.CompletedTask;
        }, () => { lock (_delays) return _clock; }, Fetch);
    }

    private static string KeyOfBody(JsonElement input) => Hash(string.Join('|', new[] { "templateId", "templateVersion", "fields", "style", "palette", "image" }.Select(k => input.TryGetProperty(k, out var v) ? v.GetRawText() : "")));
    private (string Action, JsonElement Body)[] Sent { get { lock (_sent) return [.. _sent]; } }
    private string[][] Retains { get { lock (_sent) return [.. _retains]; } }
    private string[][] Fetches { get { lock (_sent) return [.. _fetches]; } }
    private TimeSpan[] Backoffs { get { lock (_delays) return _delays.Where(d => d != GraphicsRowThumbnails.Debounce).ToArray(); } }

    private static byte[] Png(int width, int height)
    {
        var bytes = new byte[33];
        new byte[] { 137, 80, 78, 71, 13, 10, 26, 10 }.CopyTo(bytes, 0);
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(8, 4), 13); "IHDR"u8.CopyTo(bytes.AsSpan(12, 4));
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(16, 4), (uint)width); BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(20, 4), (uint)height);
        return bytes;
    }
    /// <summary>A ready row as the core publishes it (no pixels); the picture goes into the fake core's cache for the fetch. The same key keeps
    /// its picture revision unless a new picture is given.</summary>
    private NativeGraphicsInstanceThumbnail Ready(string subject, string key, byte[]? png = null)
    {
        lock (_sent)
        {
            if (png is not null || !_keyRevision.ContainsKey(key)) { _pixels[key] = png ?? Png(160, 90); _keyRevision[key] = 1000 + ++_pictures; }
            return new() { SubjectId = subject, Key = key, State = "ready", Width = 160, Height = 90, PngBytes = _pixels[key].Length, Revision = _keyRevision[key] };
        }
    }

    [Fact]
    public async Task RequestCarriesTheRowsTemplateFieldsAndPalette()
    {
        await Build(Title, Guest);
        var document = new GraphicsShowDocument();
        var palette = new Dictionary<string, string> { ["brand.primary"] = "#112233FF" };

        var declarative = GraphicsRowThumbnails.RequestFor(Title, _state, document, palette)!;
        Assert.Equal("row-title", declarative["subjectId"]);
        Assert.Equal("centered-title", declarative["templateId"]);
        Assert.Equal(1, declarative["templateVersion"]);
        Assert.Equal("Welcome", ((JsonElement)declarative["fields"]!).GetProperty("heading").GetString());
        Assert.Equal("#112233FF", ((IReadOnlyDictionary<string, string>)declarative["palette"]!)["brand.primary"]);
        Assert.False(declarative.ContainsKey("style"));   // a declarative look draws from the palette

        // A compatibility look carries its style and no palette; its text is the Guest row's first routed entry.
        var entries = new[] { new GraphicsPlaylistEntry("guest", "zoom:7", "Ada Lovelace", "Analyst") };
        var compatibility = GraphicsRowThumbnails.RequestFor(Guest, _state, document, palette, entries)!;
        Assert.True(compatibility.ContainsKey("style"));
        Assert.False(compatibility.ContainsKey("palette"));
        var fields = (JsonElement)compatibility["fields"]!;
        Assert.Equal("Ada Lovelace", fields.GetProperty("name").GetString());
        Assert.Equal("Analyst", fields.GetProperty("title").GetString());
    }

    [Fact]
    public async Task RepresentativeEntryIsTheGuestsFirstRoutedEntryOrTheFirstNameInAList()
    {
        var entries = new[] { new GraphicsPlaylistEntry("other", "zoom:1", "Other", ""), new GraphicsPlaylistEntry("guest", "zoom:7", "Ada", ""), new GraphicsPlaylistEntry("guest", "zoom:8", "Bo", "") };
        Assert.Equal("Ada", GraphicsRowThumbnails.Representative(Guest, entries).Bindings["name"]);
        Assert.Equal("", GraphicsRowThumbnails.Representative(Guest, []).SourceId);
        var names = Title with { Variants = [new() { Id = "a", Name = "First", Title = "One" }, new() { Id = "b", Name = "Second", Title = "Two" }] };
        Assert.Equal("First", GraphicsRowThumbnails.Representative(names, entries).Bindings["name"]);
        await Task.CompletedTask;
    }

    [Fact]
    public async Task NoRequestForCaptionWebPageOrTemplatelessRows()
    {
        var thumbnails = await Build(Title);
        var caption = new GraphicsPlaylistRow { Id = "caption", Kind = GraphicsPlaylistRow.Caption, Name = "Caption" };
        var web = new GraphicsPlaylistRow { Id = "web", Kind = GraphicsPlaylistRow.WebPage, Name = "Web page", BrowserSourceId = "browser:1" };
        var sponsor = new GraphicsPlaylistRow { Id = "sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card" };
        var tiles = new GraphicsPlaylistRow { Id = "tiles", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" };
        var unknown = new GraphicsPlaylistRow { Id = "unknown", Kind = GraphicsPlaylistRow.Title, Name = "Not installed", TemplateId = "not-in-core", TemplateVersion = 1 };
        foreach (var row in new[] { caption, web, sponsor, tiles, unknown })
            Assert.Null(GraphicsRowThumbnails.RequestFor(row, _state, new GraphicsShowDocument(), null));

        thumbnails.Request([caption, web, sponsor, tiles, unknown]);
        await thumbnails.WhenIdleAsync();
        Assert.Empty(Sent);
    }

    [Fact]
    public async Task UnchangedRowsAreNotRequestedAgain()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var send = Assert.Single(Sent);
        Assert.Equal("graphics.template.thumbnail", send.Action);
        Assert.Equal("row-title", send.Body.GetProperty("subjectId").GetString());
        Assert.Equal("graphics-thumbnails", send.Body.GetProperty("clientId").GetString());
        Assert.Equal("core-a", send.Body.GetProperty("coreEpoch").GetString());
    }

    [Fact]
    public async Task EditingAFieldRequestsANewKey()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var edited = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Tonight") } };
        thumbnails.Request([edited]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Sent.Length);
        Assert.Equal("Tonight", Sent[1].Body.GetProperty("fields").GetProperty("heading").GetString());
        // A different content is a different key: the picture of the first key is not the edited row's picture.
        Assert.NotEqual(KeyOfBody(Sent[0].Body), KeyOfBody(Sent[1].Body));
        thumbnails.Observe(With([Ready("row-title", KeyOfBody(Sent[0].Body))])); await thumbnails.WhenIdleAsync();
        Assert.Null(thumbnails.Bytes("title"));
        Assert.Empty(Fetches);   // a key the row does not show is never fetched
        thumbnails.Observe(With([Ready("row-title", KeyOfBody(Sent[1].Body))])); await thumbnails.WhenIdleAsync();
        Assert.NotNull(thumbnails.Bytes("title"));
    }

    [Fact]
    public async Task FieldOrderDoesNotMakeANewRequest()
    {
        var a = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("A"), ["subtitle"] = JsonSerializer.SerializeToElement("B") } };
        var b = Title with { Fields = new Dictionary<string, JsonElement> { ["subtitle"] = JsonSerializer.SerializeToElement("B"), ["heading"] = JsonSerializer.SerializeToElement("A") } };
        var thumbnails = await Build(a);
        thumbnails.Request([a]); await thumbnails.WhenIdleAsync();
        thumbnails.Request([b]); await thumbnails.WhenIdleAsync();
        Assert.Single(Sent);
    }

    [Fact]
    public async Task ANewCoreEpochRequestsEveryRowOnce()
    {
        var thumbnails = await Build(Title, Guest);
        thumbnails.Observe(_state);
        thumbnails.Request([Title, Guest]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Sent.Length);

        _state = StateOf("core-b");
        thumbnails.Observe(_state); await thumbnails.WhenIdleAsync();
        Assert.Equal(4, Sent.Length);
        Assert.All(Sent.Skip(2), s => Assert.Equal("core-b", s.Body.GetProperty("coreEpoch").GetString()));
        thumbnails.Observe(_state); thumbnails.Observe(_state); await thumbnails.WhenIdleAsync();
        Assert.Equal(4, Sent.Length);
    }

    [Fact]
    public async Task BytesComeOnlyFromTheAcceptedKeyAndDecodeOnce()
    {
        var thumbnails = await Build(Title);
        var raised = new List<string>(); thumbnails.ThumbnailChanged += raised.Add;
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);

        // A stale-key entry (another look of the same subject) is never shown.
        thumbnails.Observe(With([Ready("row-title", "0000-stale")]));
        Assert.Null(thumbnails.Bytes("title")); Assert.Empty(raised);
        // A pending entry for the right key has no picture yet.
        thumbnails.Observe(With([new() { SubjectId = "row-title", Key = key, State = "pending" }]));
        Assert.Null(thumbnails.Bytes("title")); Assert.Empty(raised);

        var ready = With([Ready("row-title", key)]);
        thumbnails.Observe(ready); await thumbnails.WhenIdleAsync();
        var bytes = Assert.IsType<byte[]>(thumbnails.Bytes("title"));
        Assert.Equal(Png(160, 90), bytes);
        Assert.Equal(["title"], raised);
        Assert.Equal(key, thumbnails.KeyOf("title"));

        // The same key again: no new fetch, no new decode, no event, and the very same array.
        thumbnails.Observe(ready); thumbnails.Observe(ready); await thumbnails.WhenIdleAsync();
        Assert.Equal(["title"], raised);
        Assert.Equal([key], Assert.Single(Fetches));
        Assert.Same(bytes, thumbnails.Bytes("title"));
        // The core dropping the entry from its carried list does not blank a picture the shell already decoded.
        thumbnails.Observe(_state);
        Assert.Same(bytes, thumbnails.Bytes("title"));
    }

    // The core's wire shape (graphics.thumbnails, metadata only since Task 12, plus graphics.thumbnailsRevision) reads into Thumbnails,
    // and a state with none serializes without either key (the graphics-shell vectors and the Mac shell see no new field).
    [Fact]
    public void TheCoresThumbnailListReadsFromTheWireAndAnEmptyOneIsNotWritten()
    {
        var web = new JsonSerializerOptions(JsonSerializerDefaults.Web);
        var wire = JsonSerializer.Deserialize<NativeGraphicsState>("{\"coreEpoch\":\"c\",\"thumbnailsRevision\":42,\"thumbnails\":[{\"subjectId\":\"row-guest\",\"key\":\"abc\",\"state\":\"ready\",\"reason\":\"\",\"width\":160,\"height\":90,\"pngBytes\":1234,\"revision\":7}]}", web)!;
        var entry = Assert.Single(wire.Thumbnails);
        Assert.Equal(("row-guest", "abc", "ready", 160, 90, 1234, 7L), (entry.SubjectId, entry.Key, entry.State, entry.Width, entry.Height, entry.PngBytes, entry.Revision));
        Assert.Equal(42, wire.ThumbnailsRevision);
        Assert.DoesNotContain("pngBase64", JsonSerializer.Serialize(entry, web));   // no pixels on the snapshot model
        Assert.DoesNotContain("thumbnails", JsonSerializer.Serialize(new NativeGraphicsState { CoreEpoch = "c" }, web));
        Assert.Contains("thumbnails", JsonSerializer.Serialize(wire, web));
        // The fetch reply carries the pixels.
        var fetched = JsonSerializer.Deserialize<NativeGraphicsThumbnailFetchResult>("{\"ok\":true,\"thumbnails\":[{\"key\":\"abc\",\"revision\":7,\"width\":160,\"height\":90,\"backend\":\"cpu\",\"pngBase64\":\"AA==\"}],\"missing\":[\"def\"]}", web)!;
        Assert.Equal(("abc", 7L, "AA=="), (fetched.Thumbnails[0].Key, fetched.Thumbnails[0].Revision, fetched.Thumbnails[0].PngBase64));
        Assert.Equal(["def"], fetched.Missing);
        var result = JsonSerializer.Deserialize<NativeGraphicsOperationResult>("{\"accepted\":true,\"thumbnailKey\":\"abc\"}", new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.Equal("abc", result.ThumbnailKey);
    }

    [Fact]
    public async Task AnInvalidPngIsNotShown()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        var bad = With([Ready("row-title", key, Png(10, 10))]);   // header says 10x10, entry says 160x90
        thumbnails.Observe(bad); await thumbnails.WhenIdleAsync();
        Assert.Null(thumbnails.Bytes("title"));
        // The honest placeholder stays: the same picture revision is not fetched again in a storm.
        for (var i = 0; i < 5; i++) { thumbnails.Observe(With(bad.Thumbnails)); await thumbnails.WhenIdleAsync(); }
        Assert.Single(Fetches);
    }

    [Fact]
    public async Task ARefusedBodyIsRememberedNotAskedInAStormAndItsOldPictureGoes()
    {
        var thumbnails = await Build(Title);
        var refusals = new List<(string, string)>(); thumbnails.Refused += (row, reason) => refusals.Add((row, reason));
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        thumbnails.Observe(With([Ready("row-title", key)])); await thumbnails.WhenIdleAsync();
        Assert.NotNull(thumbnails.Bytes("title"));
        var raised = new List<string>(); thumbnails.ThumbnailChanged += raised.Add;

        _replies.Enqueue(new() { Accepted = false, Reason = "thumbnail-budget-refused" });
        var edited = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Over budget") } };
        thumbnails.Request([edited]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Sent.Length);
        Assert.Null(thumbnails.Bytes("title"));           // the old picture is not this content
        Assert.Equal(["title"], raised);
        Assert.Equal([("title", "thumbnail-budget-refused")], refusals);

        // The same body again, any number of times, is not re-asked (a permanent refusal waits for a content change).
        for (var i = 0; i < 5; i++) { thumbnails.Request([edited]); await thumbnails.WhenIdleAsync(); thumbnails.Observe(_state); }
        Assert.Equal(2, Sent.Length);
        // Changing the content asks again at once.
        var changedAgain = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Smaller") } };
        thumbnails.Request([changedAgain]); await thumbnails.WhenIdleAsync();
        Assert.Equal(3, Sent.Length);
        // No timer re-asks it either: any number of later snapshots, however long after, leave it alone.
        for (var i = 0; i < 20; i++) thumbnails.Observe(_state);
        await thumbnails.WhenIdleAsync();
        Assert.Equal(3, Sent.Length);
    }

    // Final review I5: a busy refusal is retried on a real bounded backoff (1 s, 4 s, 16 s), then parked, never a loop.
    [Theory]
    [InlineData("template-library-busy")]
    [InlineData("graphics-command-overloaded")]
    [InlineData("thumbnail-queue-full")]
    [InlineData(GraphicsCommandGateway.ThumbnailYielded)]
    public async Task BusyRefusalsBackOffOneFourSixteenSecondsThenPark(string reason)
    {
        var thumbnails = await Build(Title);
        var refusals = new List<(string, string)>(); thumbnails.Refused += (row, why) => { lock (refusals) refusals.Add((row, why)); };
        for (var i = 0; i < 20; i++) _replies.Enqueue(new() { Accepted = false, Reason = reason });
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        Assert.Equal(1 + GraphicsRowThumbnails.TransientBackoff.Count, Sent.Length);
        Assert.Equal([TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)], Backoffs);
        Assert.Equal([("title", reason)], refusals);   // logged once, when it parks
        // Parked: neither the same rows again nor any number of steady snapshots re-ask it.
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        for (var i = 0; i < 20; i++) thumbnails.Observe(_state);
        await thumbnails.WhenIdleAsync();
        Assert.Equal(4, Sent.Length);
        // A content change asks at once.
        var second = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Second") } };
        _replies.Clear();
        thumbnails.Request([second]); await thumbnails.WhenIdleAsync();
        Assert.Equal(5, Sent.Length);
    }

    [Fact]
    public async Task ABusyRowThatComesUpOnARetryIsAcceptedAndNotParked()
    {
        var thumbnails = await Build(Title);
        var refusals = new List<(string, string)>(); thumbnails.Refused += (row, why) => refusals.Add((row, why));
        _replies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Sent.Length);
        Assert.Equal([TimeSpan.FromSeconds(1)], Backoffs);
        Assert.Empty(refusals);
        thumbnails.Observe(With([Ready("row-title", KeyOfBody(Sent[1].Body))])); await thumbnails.WhenIdleAsync();
        Assert.NotNull(thumbnails.Bytes("title"));
    }

    // The cold-start scenario of the final review: 16 rows, the core queues 8 and refuses 8 as queue-full while the packs load.
    [Fact]
    public async Task ColdStartQueueFullRowsGetTheirPictureOnTheBackoff()
    {
        var rows = Enumerable.Range(0, 16).Select(i => Title with { Id = "row" + i, Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("H" + i) } }).ToArray();
        var thumbnails = await Build(rows);
        for (var i = 0; i < 8; i++) _replies.Enqueue(new() { Accepted = true, Reason = "thumbnail-queued", ThumbnailKey = "k" + i });
        for (var i = 8; i < 16; i++) _replies.Enqueue(new() { Accepted = false, Reason = "thumbnail-queue-full" });
        thumbnails.Request(rows); await thumbnails.WhenIdleAsync();
        Assert.Equal(24, Sent.Length);   // rows 9-16 were asked again after 1 s and accepted
        Assert.Equal([TimeSpan.FromSeconds(1)], Backoffs);
        Assert.Equal(Enumerable.Range(8, 8).Select(i => "row-row" + i), Sent.Skip(16).Select(s => s.Body.GetProperty("subjectId").GetString()));
    }

    [Fact]
    public async Task TheLibraryBecomingReadyOrANewEpochReArmsParkedBusyRowsOnce()
    {
        var thumbnails = await Build(Title);
        thumbnails.Observe(_state);
        for (var i = 0; i < 4; i++) _replies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        Assert.Equal(4, Sent.Length);   // parked

        // An install job running and finishing: one more round, and this time the worker is free.
        var installing = _state with { TemplateInstalls = [new() { ClientId = "c", RequestId = "r", State = "validating" }] };
        thumbnails.Observe(installing); await thumbnails.WhenIdleAsync();
        Assert.Equal(4, Sent.Length);   // still busy: nothing re-arms while the job runs
        var done = _state with { TemplateInstalls = [new() { ClientId = "c", RequestId = "r", State = "installed" }] };
        thumbnails.Observe(done); await thumbnails.WhenIdleAsync();
        Assert.Equal(5, Sent.Length);
        thumbnails.Observe(done); thumbnails.Observe(done); await thumbnails.WhenIdleAsync();
        Assert.Equal(5, Sent.Length);   // once, not on every snapshot

        // Built-in packs finishing loading also re-arms (the cold-start case).
        var fresh = await Build(Title);
        fresh.Observe(_state);
        for (var i = 0; i < 4; i++) _replies.Enqueue(new() { Accepted = false, Reason = "thumbnail-queue-full" });
        fresh.Request([Title]); await fresh.WhenIdleAsync();
        Assert.Equal(9, Sent.Length);
        fresh.Observe(_state with { TemplatePacks = [new() { Id = "p", State = "ready" }] }); await fresh.WhenIdleAsync();
        Assert.Equal(10, Sent.Length);

        // A new epoch forgets everything: a parked row is asked again.
        for (var i = 0; i < 4; i++) _replies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });
        var third = await Build(Title);
        third.Observe(_state);
        third.Request([Title]); await third.WhenIdleAsync();
        Assert.Equal(14, Sent.Length);
        _state = StateOf("core-b");
        third.Observe(_state); await third.WhenIdleAsync();
        Assert.Equal(15, Sent.Length);
    }

    [Fact]
    public async Task NewWorkWakesABackoffWait()
    {
        var thumbnails = await Build(Title);
        var waiting = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        _delayOverride = (span, ct) => {
            if (span < TimeSpan.FromSeconds(1)) return Task.CompletedTask;
            waiting.TrySetResult();
            return Task.Delay(Timeout.Infinite, ct);   // a real backoff wait: only new work (or Dispose) ends it early
        };
        _replies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });
        thumbnails.Request([Title]);
        await waiting.Task.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Single(Sent);
        var edited = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Edited") } };
        thumbnails.Request([edited]);
        await thumbnails.WhenIdleAsync().WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal(2, Sent.Length);
        Assert.Equal("Edited", Sent[1].Body.GetProperty("fields").GetProperty("heading").GetString());
    }

    // Final review I1: rows that leave the list leave the core's snapshot too.
    [Fact]
    public async Task RowsThatLeaveTheListArePrunedFromTheCoresSnapshot()
    {
        var thumbnails = await Build(Title, Guest);
        thumbnails.Request([Title, Guest]); await thumbnails.WhenIdleAsync();
        Assert.Empty(Retains);   // nothing stale yet
        _state = With([Ready("row-title", KeyOfBody(Sent[0].Body)), Ready("row-guest", KeyOfBody(Sent[1].Body))]);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        Assert.Equal(["row-title"], Assert.Single(Retains));
        // A show with no thumbnailable rows prunes everything.
        thumbnails.Request([]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Retains.Length);
        Assert.Empty(Retains[1]);
        // Once the core dropped them, nothing more is sent.
        _state = With([]);
        thumbnails.Request([]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Retains.Length);
    }

    // The core accepted the new content but its render failed: the old content's picture must not stay.
    [Theory]
    [InlineData("budget-refused")]
    [InlineData("unavailable")]
    [InlineData("unsupported")]
    public async Task AFailedRenderOfTheCurrentContentClearsTheOldPictureOnce(string failedState)
    {
        var thumbnails = await Build(Title);
        var raised = new List<string>(); thumbnails.ThumbnailChanged += raised.Add;
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        thumbnails.Observe(With([Ready("row-title", KeyOfBody(Sent[0].Body))])); await thumbnails.WhenIdleAsync();
        Assert.NotNull(thumbnails.Bytes("title")); raised.Clear();

        var edited = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Heavier") } };
        thumbnails.Request([edited]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[1].Body);
        // Pending: the old picture stays (smooth), nothing raised.
        thumbnails.Observe(With([new() { SubjectId = "row-title", Key = key, State = "pending" }]));
        Assert.Empty(raised);
        var failed = With([new() { SubjectId = "row-title", Key = key, State = failedState, Reason = "no" }]);
        thumbnails.Observe(failed);
        Assert.Equal(["title"], raised);
        Assert.Null(thumbnails.Bytes("title")); Assert.Null(thumbnails.KeyOf("title"));
        thumbnails.Observe(failed); thumbnails.Observe(failed);
        Assert.Equal(["title"], raised);
        Assert.Equal(2, Sent.Length);   // and the failed key is not re-asked
    }

    [Fact]
    public async Task AtMostSixteenRowsAreAsked()
    {
        var rows = Enumerable.Range(0, 20).Select(i => Title with { Id = "row" + i }).ToArray();
        var thumbnails = await Build(rows);
        thumbnails.Request(rows); await thumbnails.WhenIdleAsync();
        Assert.Equal(GraphicsRowThumbnails.MaxRows, Sent.Length);
    }

    [Fact]
    public async Task NothingIsSentBeforeTheCoreState()
    {
        _state = new() { SchemaVersion = 0 };
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        Assert.Empty(Sent);
        _state = StateOf("core-a");
        thumbnails.Observe(_state); await thumbnails.WhenIdleAsync();
        Assert.Single(Sent);
    }

    // Task 12: pixels ride their own fetch, and only when thumbnailsRevision moved AND a shown row's key became ready with a new revision.
    [Fact]
    public async Task PixelsAreFetchedOnlyWhenARowsKeyBecomesReadyWithANewRevision()
    {
        var twin = Title with { Id = "twin" };   // the same content as Title, so the same key
        var thumbnails = await Build(Title, Guest, twin);
        thumbnails.Request([Title, Guest, twin]); await thumbnails.WhenIdleAsync();
        var (title, guest) = (KeyOfBody(Sent[0].Body), KeyOfBody(Sent[1].Body));
        Assert.Equal(title, KeyOfBody(Sent[2].Body));

        thumbnails.Observe(With([new() { SubjectId = "row-title", Key = title, State = "pending" }, new() { SubjectId = "row-guest", Key = guest, State = "pending" }]));
        await thumbnails.WhenIdleAsync();
        Assert.Empty(Fetches);   // nothing ready: nothing fetched

        var titleReady = Ready("row-title", title);
        var pendingGuest = new NativeGraphicsInstanceThumbnail { SubjectId = "row-guest", Key = guest, State = "pending" };
        var once = With([titleReady, pendingGuest, titleReady with { SubjectId = "row-twin" }]);
        thumbnails.Observe(once); await thumbnails.WhenIdleAsync();
        Assert.Equal([title], Assert.Single(Fetches));   // one key, once, although two rows show it
        Assert.NotNull(thumbnails.Bytes("title"));
        Assert.Same(thumbnails.Bytes("title"), thumbnails.Bytes("twin"));   // decoded once, cached by key

        // The same revision any number of times, and a newer thumbnailsRevision that changed nothing for this key: no fetch.
        thumbnails.Observe(once); thumbnails.Observe(once); await thumbnails.WhenIdleAsync();
        thumbnails.Observe(With(once.Thumbnails)); await thumbnails.WhenIdleAsync();
        Assert.Single(Fetches);

        // The guest key becomes ready: only it is fetched.
        thumbnails.Observe(With([titleReady, Ready("row-guest", guest), titleReady with { SubjectId = "row-twin" }])); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Fetches.Length);
        Assert.Equal([guest], Fetches[1]);
        Assert.NotNull(thumbnails.Bytes("guest"));
        // A re-render of the title key (a new picture revision) is fetched again.
        thumbnails.Observe(With([Ready("row-title", title, Png(160, 90)), Ready("row-guest", guest)])); await thumbnails.WhenIdleAsync();
        Assert.Equal(3, Fetches.Length);
        Assert.Equal([title], Fetches[2]);
    }

    [Fact]
    public async Task AKeyTheFetchNoLongerFindsKeepsThePlaceholderUntilANewRevision()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        var ready = Ready("row-title", key);
        _fetchReplies.Enqueue(new() { Accepted = true, Missing = [key] });   // evicted between the snapshot and the fetch
        thumbnails.Observe(With([ready])); await thumbnails.WhenIdleAsync();
        Assert.Null(thumbnails.Bytes("title"));
        for (var i = 0; i < 5; i++) { thumbnails.Observe(With([ready])); await thumbnails.WhenIdleAsync(); }
        Assert.Single(Fetches);   // not asked again in a storm
        thumbnails.Observe(With([Ready("row-title", key, Png(160, 90))])); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Fetches.Length);
        Assert.NotNull(thumbnails.Bytes("title"));
    }

    [Theory]
    [InlineData(GraphicsCommandGateway.ThumbnailYielded)]
    [InlineData("graphics-command-overloaded")]
    public async Task ABusyFetchBacksOffOneFourSixteenSecondsThenParks(string reason)
    {
        var thumbnails = await Build(Title);
        var refusals = new List<(string, string)>(); thumbnails.Refused += (row, why) => { lock (refusals) refusals.Add((row, why)); };
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        for (var i = 0; i < 4; i++) _fetchReplies.Enqueue(new() { Accepted = false, Reason = reason });
        var ready = With([Ready("row-title", key)]);
        thumbnails.Observe(ready); await thumbnails.WhenIdleAsync();
        Assert.Equal(1 + GraphicsRowThumbnails.TransientBackoff.Count, Fetches.Length);
        Assert.Equal([TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)], Backoffs);
        Assert.Equal([("title", reason)], refusals);   // logged once, when it parks
        Assert.Null(thumbnails.Bytes("title"));
        for (var i = 0; i < 5; i++) thumbnails.Observe(With(ready.Thumbnails));
        await thumbnails.WhenIdleAsync();
        Assert.Equal(4, Fetches.Length);   // parked
        // A new core epoch re-arms it once (the new core re-renders: the shell asks again, then fetches).
        _state = StateOf("core-b") with { Thumbnails = ready.Thumbnails, ThumbnailsRevision = ++_revision };
        thumbnails.Observe(_state); await thumbnails.WhenIdleAsync();
        Assert.Equal(5, Fetches.Length);
        Assert.NotNull(thumbnails.Bytes("title"));
    }

    private static NativeGraphicsTemplate TileTemplate(string id, string kind) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = "declarative", TileName = kind, ManifestHash = id,
        Pack = new() { Id = "talk-studio", Name = "Talk studio" },
        Fields = (kind == "full" ? new[] { "name", "title" } : new[] { "name" }).Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string" }).ToArray() };

    [Fact]
    public async Task TileNamesRowThumbnailsItsTemplateWithTheFirstName()
    {
        _state = _state with { Templates = [.. _state.Templates, TileTemplate("talk-studio-tile-name", "full"), TileTemplate("talk-studio-tile-name-compact", "compact")] };
        var tiles = new GraphicsPlaylistRow { Id = "tiles", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "talk-studio-tile-name", TemplateVersion = 1 };
        var document = new GraphicsShowDocument();
        var plate = new GraphicsTileNamePlate("zoom:ada", 1, "Ada Lovelace", "Analyst", "sources", []);

        var named = GraphicsRowThumbnails.RequestFor(tiles, _state, document, null, firstPlate: plate)!;
        Assert.Equal("row-tiles", named["subjectId"]);
        Assert.Equal("talk-studio-tile-name", named["templateId"]);   // the full template, never the compact one
        var fields = (JsonElement)named["fields"]!;
        Assert.Equal("Ada Lovelace", fields.GetProperty("name").GetString());
        Assert.Equal("Analyst", fields.GetProperty("title").GetString());

        // Nobody routed yet: the sample name, so the row still shows its look.
        var sample = (JsonElement)GraphicsRowThumbnails.RequestFor(tiles, _state, document, null)!["fields"]!;
        Assert.Equal("Ada Otieno", sample.GetProperty("name").GetString());

        // A row that has not chosen a tile name style shows its pack's (here the fallback pack has none installed: no request).
        Assert.Null(GraphicsRowThumbnails.RequestFor(tiles with { TemplateId = "" }, _state, document, null));

        // And the loop asks for it, with the first plate the shell names.
        var thumbnails = await Build(tiles);
        thumbnails.FirstTilePlate = rowId => rowId == "tiles" ? plate : null;
        thumbnails.Request([tiles]); await thumbnails.WhenIdleAsync();
        var send = Assert.Single(Sent);
        Assert.Equal("Ada Lovelace", send.Body.GetProperty("fields").GetProperty("name").GetString());
    }

    [Fact]
    public async Task TimedOutFetchKeepsThePreviousPictureAndBacksOff()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        thumbnails.Observe(With([Ready("row-title", key)])); await thumbnails.WhenIdleAsync();
        var before = thumbnails.Bytes("title");
        Assert.NotNull(before);
        Assert.Single(Fetches);

        // The core re-renders the key (a new picture revision); the next two fetches time out.
        _fetchReplies.Enqueue(new() { Accepted = false, Reason = "thumbnail-fetch-failed: The operation has timed out." });
        _fetchReplies.Enqueue(new() { Accepted = false, Reason = "thumbnail-fetch-failed: The operation has timed out." });
        var refusals = new List<(string, string)>(); thumbnails.Refused += (row, why) => { lock (refusals) refusals.Add((row, why)); };
        thumbnails.Observe(With([Ready("row-title", key, Png(160, 90))]));
        await thumbnails.WhenIdleAsync();

        Assert.Equal(1 + 3, Fetches.Length);   // two timeouts, then the retry that works
        Assert.Equal([TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4)], Backoffs);   // the I5 backoff: 1 s, then 4 s
        Assert.Empty(refusals);   // it never parked, so nothing was logged as refused
        var after = thumbnails.Bytes("title");
        Assert.NotNull(after);   // the picture never blanked
        Assert.NotSame(before, after);   // and the retry brought the new one
    }

    [Fact]
    public async Task TimedOutFetchShowsThePreviousPictureWhileItWaits()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        thumbnails.Observe(With([Ready("row-title", key)])); await thumbnails.WhenIdleAsync();
        var before = thumbnails.Bytes("title");
        var seen = new List<byte[]?>();
        _onFetch = () => { lock (seen) seen.Add(thumbnails.Bytes("title")); };
        for (var i = 0; i < 4; i++) _fetchReplies.Enqueue(new() { Accepted = false, Reason = "thumbnail-fetch-failed: The operation has timed out." });
        thumbnails.Observe(With([Ready("row-title", key, Png(160, 90))])); await thumbnails.WhenIdleAsync();
        Assert.Equal(4, seen.Count);
        Assert.All(seen, picture => Assert.Same(before, picture));   // at every retry the old picture still shows
    }

    // ---- Task 5.2: the program subject and one picture per person ------------------------------------------------

    private static readonly GraphicsPlaylistEntry Ada = new("guest", "zoom:ada", "Ada Lovelace", "Analyst");
    private static readonly GraphicsPlaylistEntry Grace = new("guest", "zoom:grace", "Grace Hopper", "Admiral");

    private static string NameOf(JsonElement body) => body.GetProperty("fields").GetProperty("name").GetString()!;

    [Fact]
    public async Task GuestRowThumbnailsTheProgramSubjectNotTheFirstGuest()
    {
        var thumbnails = await Build(Guest);
        thumbnails.GuestEntries = () => [Ada, Grace];
        thumbnails.ProgramSubject = () => Grace;
        thumbnails.Request([Guest]); await thumbnails.WhenIdleAsync();
        Assert.Equal("Grace Hopper", NameOf(Assert.Single(Sent).Body));

        // A Program subject that belongs to another row changes nothing: the first routed entry shows.
        Assert.Equal("Ada Lovelace", GraphicsRowThumbnails.Representative(Guest, [Ada, Grace], Grace with { RowId = "other" }).Label);
    }

    [Fact]
    public async Task PeopleGetTheirOwnSubjectsAndPictures()
    {
        var thumbnails = await Build(Guest);
        var changed = new List<(string, string)>();
        thumbnails.PersonThumbnailChanged += (row, source) => { lock (changed) changed.Add((row, source)); };
        thumbnails.Request([Guest]);
        thumbnails.RequestPeople([("guest", Ada), ("guest", Grace)]); await thumbnails.WhenIdleAsync();

        var people = Sent.Where(s => s.Body.GetProperty("subjectId").GetString()!.StartsWith("person-", StringComparison.Ordinal)).ToArray();
        Assert.Equal(2, people.Length);
        var adaSubject = GraphicsRowThumbnails.SubjectForPerson("guest", "zoom:ada");
        var graceSubject = GraphicsRowThumbnails.SubjectForPerson("guest", "zoom:grace");
        Assert.Matches("^person-guest-[0-9a-f]{12}$", adaSubject);
        Assert.NotEqual(adaSubject, graceSubject);
        Assert.Equal("Ada Lovelace", NameOf(people.Single(s => s.Body.GetProperty("subjectId").GetString() == adaSubject).Body));
        Assert.Equal("Grace Hopper", NameOf(people.Single(s => s.Body.GetProperty("subjectId").GetString() == graceSubject).Body));

        var adaKey = KeyOfBody(people.Single(s => s.Body.GetProperty("subjectId").GetString() == adaSubject).Body);
        var graceKey = KeyOfBody(people.Single(s => s.Body.GetProperty("subjectId").GetString() == graceSubject).Body);
        thumbnails.Observe(With([Ready(adaSubject, adaKey), Ready(graceSubject, graceKey)])); await thumbnails.WhenIdleAsync();
        Assert.NotNull(thumbnails.PersonBytes("guest", "zoom:ada"));
        Assert.NotNull(thumbnails.PersonBytes("guest", "zoom:grace"));
        Assert.Null(thumbnails.PersonBytes("guest", "zoom:nobody"));
        lock (changed) Assert.Equal([("guest", "zoom:ada"), ("guest", "zoom:grace")], changed.Order().ToArray());
    }

    [Fact]
    public async Task RowsAndPeopleTogetherNeverExceedTheCoreSubjectCap()
    {
        var rows = Enumerable.Range(0, 20).Select(i => Title with { Id = "t" + i }).Append(Guest).ToArray();
        var thumbnails = await Build(rows);
        _state = With([Ready("stale", "stale-key")]);   // something to prune, so the core is told what to retain
        thumbnails.Request(rows);
        thumbnails.RequestPeople(Enumerable.Range(0, 20).Select(i => ("guest", new GraphicsPlaylistEntry("guest", "zoom:" + i, "Person " + i, ""))).ToArray());
        await thumbnails.WhenIdleAsync();

        var subjects = Sent.Select(s => s.Body.GetProperty("subjectId").GetString()!).ToArray();
        Assert.Equal(GraphicsRowThumbnails.MaxRows, subjects.Count(s => s.StartsWith("row-", StringComparison.Ordinal)));
        Assert.Equal(GraphicsRowThumbnails.MaxPeople, subjects.Count(s => s.StartsWith("person-", StringComparison.Ordinal)));
        var retain = Retains[^1];   // the last flush saw rows and people together
        Assert.Equal(32, retain.Length);
        Assert.Equal(subjects.Order(StringComparer.Ordinal), retain);
    }

    [Fact]
    public async Task ATileNamesRowWithNobodyNamedIsASample()
    {
        _state = _state with { Templates = [.. _state.Templates, TileTemplate("talk-studio-tile-name", "full"), TileTemplate("talk-studio-tile-name-compact", "compact")] };
        var tiles = new GraphicsPlaylistRow { Id = "tiles", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "talk-studio-tile-name", TemplateVersion = 1 };
        var thumbnails = await Build(tiles);
        GraphicsTileNamePlate? plate = null;
        thumbnails.FirstTilePlate = _ => plate;
        thumbnails.Request([tiles]); await thumbnails.WhenIdleAsync();
        Assert.True(thumbnails.IsSample("tiles"));
        Assert.Equal("Ada Otieno", NameOf(Assert.Single(Sent).Body));

        plate = new GraphicsTileNamePlate("zoom:ada", 1, "Ada Lovelace", "Analyst", "sources", []);
        thumbnails.Request([tiles]); await thumbnails.WhenIdleAsync();
        Assert.False(thumbnails.IsSample("tiles"));
        Assert.Equal(2, Sent.Length);
        Assert.Equal("Ada Lovelace", NameOf(Sent[1].Body));
        Assert.False(thumbnails.IsSample("nobody"));
    }

    [Fact]
    public async Task ARenameOfTheProgramSubjectRequestsANewKey()
    {
        var thumbnails = await Build(Guest);
        var subject = Grace;
        thumbnails.ProgramSubject = () => subject;
        thumbnails.Request([Guest]); await thumbnails.WhenIdleAsync();
        subject = Grace with { Bindings = new Dictionary<string, string> { ["name"] = "Grace Murray Hopper", ["title"] = "Admiral" } };
        thumbnails.Request([Guest]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Sent.Length);
        Assert.Equal("Grace Murray Hopper", NameOf(Sent[1].Body));
        Assert.NotEqual(KeyOfBody(Sent[0].Body), KeyOfBody(Sent[1].Body));
    }

    [Fact]
    public async Task PeopleLeavingProgramArePruned()
    {
        var thumbnails = await Build(Guest);
        var changed = new List<(string, string)>();
        thumbnails.PersonThumbnailChanged += (row, source) => { lock (changed) changed.Add((row, source)); };
        thumbnails.Request([Guest]); thumbnails.RequestPeople([("guest", Ada)]); await thumbnails.WhenIdleAsync();
        var subject = GraphicsRowThumbnails.SubjectForPerson("guest", "zoom:ada");
        var key = KeyOfBody(Sent.Single(s => s.Body.GetProperty("subjectId").GetString() == subject).Body);
        _state = With([Ready(subject, key)]); thumbnails.Observe(_state); await thumbnails.WhenIdleAsync();
        Assert.NotNull(thumbnails.PersonBytes("guest", "zoom:ada"));
        lock (changed) changed.Clear();

        thumbnails.RequestPeople([]); await thumbnails.WhenIdleAsync();
        Assert.Null(thumbnails.PersonBytes("guest", "zoom:ada"));
        Assert.DoesNotContain(subject, Retains[^1]);
        lock (changed) Assert.Equal([("guest", "zoom:ada")], changed.ToArray());
    }

    [Fact]
    public async Task ThirtyTwoPicturesAreFetchedInBatchesTheCoreAnswers()
    {
        var rows = Enumerable.Range(0, 16).Select(i => Title with { Id = "t" + i, Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Title " + i) } }).Append(Guest).ToArray();
        var thumbnails = await Build(rows);
        thumbnails.Request(rows);
        thumbnails.RequestPeople(Enumerable.Range(0, 16).Select(i => ("guest", new GraphicsPlaylistEntry("guest", "zoom:" + i, "Person " + i, ""))).ToArray());
        await thumbnails.WhenIdleAsync();
        _state = With([.. Sent.Select(s => Ready(s.Body.GetProperty("subjectId").GetString()!, KeyOfBody(s.Body)))]);
        thumbnails.Observe(_state); await thumbnails.WhenIdleAsync();

        Assert.All(Fetches, keys => Assert.InRange(keys.Length, 1, GraphicsRowThumbnails.FetchKeyLimit));
        Assert.Equal(Sent.Select(s => KeyOfBody(s.Body)).Distinct().Count(), Fetches.Sum(keys => keys.Length));
        Assert.NotNull(thumbnails.Bytes("t0"));
        Assert.NotNull(thumbnails.PersonBytes("guest", "zoom:15"));
    }

    /// <summary>OH2 Plan 2 Task 1 (ruling 2026-12-08): a row thumbnail sends the same flag value Show does. An undeclared <c>flag-xx</c> id
    /// is "", a declared one is kept, and another image field is never touched.</summary>
    [Fact]
    public void ThumbnailSendsAnUndeclaredFlagEmptyAndKeepsADeclaredOne()
    {
        var definition = JsonSerializer.SerializeToElement(new {
            templateId = "design-flag", templateVersion = 1,
            assets = new object[] { new { id = "flag-no", sha256 = new string('0', 64), file = "flags/no.png" } } });
        var template = Template("design-flag", "declarative", "name", "flag", "logo");
        _state = _state with { Templates = [.. _state.Templates, template with { Definition = definition,
            Fields = template.Fields.Select(f => f.Id is "flag" or "logo" ? f with { Type = "image" } : f).ToArray() }] };
        GraphicsPlaylistRow Row(string flag) => new() { Id = "qa", Kind = GraphicsPlaylistRow.Title, Name = "Q&A", TemplateId = "design-flag", TemplateVersion = 1,
            Fields = new Dictionary<string, JsonElement> { ["name"] = JsonSerializer.SerializeToElement("Q"), ["flag"] = JsonSerializer.SerializeToElement(flag),
                ["logo"] = JsonSerializer.SerializeToElement("logo-undeclared") } };
        JsonElement FieldsOf(string flag) => (JsonElement)GraphicsRowThumbnails.RequestFor(Row(flag), _state, new GraphicsShowDocument(), null)!["fields"]!;
        Assert.Equal("", FieldsOf("flag-us").GetProperty("flag").GetString());
        Assert.Equal("flag-no", FieldsOf("flag-no").GetProperty("flag").GetString());
        Assert.Equal("logo-undeclared", FieldsOf("flag-us").GetProperty("logo").GetString());
    }
}
