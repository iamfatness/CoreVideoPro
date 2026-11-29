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
    private NativeGraphicsState _state = StateOf("core-a");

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
        lock (_sent) _sent.Add((action, input));
        if (_replies.Count > 0) return Task.FromResult(_replies.Dequeue());
        // The key stands for the content hash: identical template, fields, style and palette give the same key.
        var content = string.Join('|', new[] { "templateId", "templateVersion", "fields", "style", "palette", "image" }.Select(k => input.TryGetProperty(k, out var v) ? v.GetRawText() : ""));
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = "thumbnail-queued", ThumbnailKey = Hash(content) });
    }

    private async Task<GraphicsRowThumbnails> Build(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        return new GraphicsRowThumbnails(library, Invoke, () => _state, (span, ct) => { lock (_delays) _delays.Add(span); return Task.CompletedTask; });
    }

    private static string KeyOfBody(JsonElement input) => Hash(string.Join('|', new[] { "templateId", "templateVersion", "fields", "style", "palette", "image" }.Select(k => input.TryGetProperty(k, out var v) ? v.GetRawText() : "")));
    private (string Action, JsonElement Body)[] Sent { get { lock (_sent) return [.. _sent]; } }

    private static byte[] Png(int width, int height)
    {
        var bytes = new byte[33];
        new byte[] { 137, 80, 78, 71, 13, 10, 26, 10 }.CopyTo(bytes, 0);
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(8, 4), 13); "IHDR"u8.CopyTo(bytes.AsSpan(12, 4));
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(16, 4), (uint)width); BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(20, 4), (uint)height);
        return bytes;
    }
    private static NativeGraphicsInstanceThumbnail Ready(string subject, string key, byte[]? png = null) =>
        new() { SubjectId = subject, Key = key, State = "ready", Backend = "cpu", Width = 160, Height = 90, PngBase64 = Convert.ToBase64String(png ?? Png(160, 90)) };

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
        thumbnails.Observe(_state with { Thumbnails = [Ready("row-title", KeyOfBody(Sent[0].Body))] });
        Assert.Null(thumbnails.Bytes("title"));
        thumbnails.Observe(_state with { Thumbnails = [Ready("row-title", KeyOfBody(Sent[1].Body))] });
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
        thumbnails.Observe(_state with { Thumbnails = [Ready("row-title", "0000-stale")] });
        Assert.Null(thumbnails.Bytes("title")); Assert.Empty(raised);
        // A pending entry for the right key has no picture yet.
        thumbnails.Observe(_state with { Thumbnails = [new() { SubjectId = "row-title", Key = key, State = "pending" }] });
        Assert.Null(thumbnails.Bytes("title")); Assert.Empty(raised);

        var ready = _state with { Thumbnails = [Ready("row-title", key)] };
        thumbnails.Observe(ready);
        var bytes = Assert.IsType<byte[]>(thumbnails.Bytes("title"));
        Assert.Equal(Png(160, 90), bytes);
        Assert.Equal(["title"], raised);
        Assert.Equal(key, thumbnails.KeyOf("title"));

        // The same key again: no new decode, no event, and the very same array.
        thumbnails.Observe(ready); thumbnails.Observe(ready);
        Assert.Equal(["title"], raised);
        Assert.Same(bytes, thumbnails.Bytes("title"));
        // The core dropping the entry from its carried list does not blank a picture the shell already decoded.
        thumbnails.Observe(_state);
        Assert.Same(bytes, thumbnails.Bytes("title"));
    }

    // The core's wire shape (graphics.thumbnails) reads into Thumbnails, and a state with none serializes without the key (the
    // graphics-shell vectors and the Mac shell see no new field).
    [Fact]
    public void TheCoresThumbnailListReadsFromTheWireAndAnEmptyOneIsNotWritten()
    {
        var wire = JsonSerializer.Deserialize<NativeGraphicsState>("{\"coreEpoch\":\"c\",\"thumbnails\":[{\"subjectId\":\"row-guest\",\"key\":\"abc\",\"state\":\"ready\",\"reason\":\"\",\"backend\":\"cpu\",\"width\":160,\"height\":90,\"pngBase64\":\"AA==\"}]}",
            new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        var entry = Assert.Single(wire.Thumbnails);
        Assert.Equal(("row-guest", "abc", "ready", 160, 90), (entry.SubjectId, entry.Key, entry.State, entry.Width, entry.Height));
        Assert.Equal("ready", entry.ToThumbnail().State);
        Assert.DoesNotContain("thumbnails", JsonSerializer.Serialize(new NativeGraphicsState { CoreEpoch = "c" }, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        Assert.Contains("thumbnails", JsonSerializer.Serialize(wire, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        var result = JsonSerializer.Deserialize<NativeGraphicsOperationResult>("{\"accepted\":true,\"thumbnailKey\":\"abc\"}", new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.Equal("abc", result.ThumbnailKey);
    }

    [Fact]
    public async Task AnInvalidPngIsNotShown()
    {
        var thumbnails = await Build(Title);
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        thumbnails.Observe(_state with { Thumbnails = [Ready("row-title", key, Png(10, 10))] });   // header says 10x10, entry says 160x90
        Assert.Null(thumbnails.Bytes("title"));
    }

    [Fact]
    public async Task ARefusedBodyIsRememberedNotAskedInAStormAndItsOldPictureGoes()
    {
        var thumbnails = await Build(Title);
        var refusals = new List<(string, string)>(); thumbnails.Refused += (row, reason) => refusals.Add((row, reason));
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[0].Body);
        thumbnails.Observe(_state with { Thumbnails = [Ready("row-title", key)] });
        Assert.NotNull(thumbnails.Bytes("title"));
        var raised = new List<string>(); thumbnails.ThumbnailChanged += raised.Add;

        _replies.Enqueue(new() { Accepted = false, Reason = "thumbnail-budget-refused" });
        var edited = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Over budget") } };
        thumbnails.Request([edited]); await thumbnails.WhenIdleAsync();
        Assert.Equal(2, Sent.Length);
        Assert.Null(thumbnails.Bytes("title"));           // the old picture is not this content
        Assert.Equal(["title"], raised);
        Assert.Equal([("title", "thumbnail-budget-refused")], refusals);

        // The same body again, any number of times, is not re-asked until the backoff passes.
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

    [Fact]
    public async Task LibraryBusyIsRetriedAtMostThreeTimesNeverALoop()
    {
        var thumbnails = await Build(Title);
        for (var i = 0; i < 8; i++) _replies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        Assert.Equal(GraphicsRowThumbnails.TransientTries, Sent.Length);
        // Still busy after the bounded tries: given up until the row's content changes, however many snapshots pass.
        thumbnails.Request([Title]); await thumbnails.WhenIdleAsync();
        for (var i = 0; i < 20; i++) thumbnails.Observe(_state);
        await thumbnails.WhenIdleAsync();
        Assert.Equal(GraphicsRowThumbnails.TransientTries, Sent.Length);
        // A busy worker that comes up on the second try is accepted.
        var second = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Second") } };
        _replies.Clear(); _replies.Enqueue(new() { Accepted = false, Reason = "template-library-busy" });
        thumbnails.Request([second]); await thumbnails.WhenIdleAsync();
        Assert.Equal(GraphicsRowThumbnails.TransientTries + 2, Sent.Length);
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
        thumbnails.Observe(_state with { Thumbnails = [Ready("row-title", KeyOfBody(Sent[0].Body))] });
        Assert.NotNull(thumbnails.Bytes("title")); raised.Clear();

        var edited = Title with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Heavier") } };
        thumbnails.Request([edited]); await thumbnails.WhenIdleAsync();
        var key = KeyOfBody(Sent[1].Body);
        // Pending: the old picture stays (smooth), nothing raised.
        thumbnails.Observe(_state with { Thumbnails = [new() { SubjectId = "row-title", Key = key, State = "pending" }] });
        Assert.Empty(raised);
        var failed = _state with { Thumbnails = [new() { SubjectId = "row-title", Key = key, State = failedState, Reason = "no" }] };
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
}
