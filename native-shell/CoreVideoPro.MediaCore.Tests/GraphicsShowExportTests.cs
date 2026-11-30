using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsShowExportTests
{
    private const string Guid32 = "0123456789abcdef0123456789abcdef";
    private static readonly string Hash1 = new('a', 64), Hash2 = new('b', 64);

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();

    private static NativeGraphicsTemplate PackTemplate(string id, string packId, string font) => new()
    {
        TemplateId = id, TemplateVersion = 1, Name = id, Runtime = "declarative", BuiltIn = true,
        Pack = new NativeGraphicsTemplatePack { Id = packId, Name = packId, Genre = "news" },
        Definition = Json($$"""{"templateId":"{{id}}","templateVersion":1,"layers":[{"type":"text","font":"{{font}}"}]}"""),
    };

    private static GraphicsShowExportContext Context(IReadOnlyDictionary<string, string>? live = null, IReadOnlyList<NativeGraphicsTemplate>? extra = null) => new(
        [PackTemplate("news-signal-lower-third", "news-signal", "Barlow Semi Condensed"),
         GraphicsWireCatalog.Curated("centered-title"),
         .. extra ?? []],
        [new NativeGraphicsPackStatus { Id = "news-signal", Version = "1.0.0", State = "ready" }],
        live ?? new Dictionary<string, string>(), new GraphicsPalette(), "1.2.3", new DateTimeOffset(2026, 11, 29, 0, 0, 0, TimeSpan.Zero));

    private static GraphicsPlaylistRow Row(string id, string template = "news-signal-lower-third", int version = 1) => new()
    {
        Id = id, Name = "Row " + id, TemplateId = template, TemplateVersion = version,
    };

    private static GraphicsDesign Design(string id, params string[] hashes) => new(
        "d-" + id, "Design " + id, "lower-third", id, 1,
        Json("{\"templateId\":\"" + id + "\",\"templateVersion\":1,\"assets\":[" +
            string.Join(",", hashes.Select(h => "{\"file\":\"assets/" + h + ".png\",\"sha256\":\"" + h + "\"}")) +
            "],\"layers\":[{\"font\":\"Segoe UI\"},{\"font\":\"Comic Neue\"},{\"font\":{\"token\":\"brand.fontBody\"}}]}"),
        hashes.Select(h => new GraphicsDesignAsset("a-" + h[..4], h, "assets/" + h + ".png")).ToList(), DateTimeOffset.UnixEpoch);

    private static GraphicsShowExportPlan Select(GraphicsShowDocument doc, IReadOnlyCollection<string>? rowIds = null, GraphicsShowExportContext? context = null,
        IReadOnlyDictionary<string, bool>? leaveOut = null) =>
        GraphicsShowExport.Select(doc, new GraphicsShowExportOptions("My show", rowIds, leaveOut), context ?? Context());

    [Fact]
    public void WholeShowCarriesEveryRowLayoutPaletteAndSlotSettings()
    {
        var doc = new GraphicsShowDocument
        {
            Playlist = [Row("one"), Row("two")],
            ShotLayouts = [new ShotLayout { Id = "lay", Name = "Layout", RowIds = ["one"] }],
        };
        var plan = Select(doc);
        Assert.Null(plan.Refusal);
        Assert.Equal(["one", "two"], plan.Content.Rows.Select(r => r.Id));
        Assert.Single(plan.Content.ShotLayouts);
        Assert.NotNull(plan.Content.Palette);
        Assert.NotNull(plan.Content.SlotSettings);
        Assert.Empty(plan.Manifest.Entries);
        Assert.Contains(plan.Manifest.Items, i => i.Key == "palette");
        Assert.Contains(plan.Manifest.Items, i => i.Key == "slotSettings");
        Assert.Contains(plan.Manifest.Items, i => i.Key == "layout:lay");
    }

    [Fact]
    public void PickedRowsCarryTheirDesignAndAssetsButNoLayouts()
    {
        var doc = new GraphicsShowDocument
        {
            Playlist = [Row("one", "design-x-abc123"), Row("two")],
            Designs = [Design("design-x-abc123", Hash1, Hash2)],
            ShotLayouts = [new ShotLayout { Id = "lay", Name = "Layout", RowIds = ["one"] }],
        };
        var plan = Select(doc, ["one"]);
        Assert.Null(plan.Refusal);
        Assert.Single(plan.Content.Rows);
        Assert.Single(plan.Content.Designs);
        Assert.Equal(2, plan.Assets.Count);
        Assert.Contains(plan.Assets, a => a.Path == $"assets/{Hash1}.png");
        Assert.Empty(plan.Content.ShotLayouts);
        Assert.Single(plan.Definitions);
        Assert.Equal("templates/design-x-abc123-v1.json", plan.Definitions[0].Path);
    }

    [Fact]
    public void UnknownPickedRowIsRefused()
    {
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("one")] }, ["nope"]);
        Assert.Equal("That playlist row does not exist: nope.", plan.Refusal);
    }

    [Fact]
    public void BuiltInPackTemplatesAreReferencedNeverCopied()
    {
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("one")] });
        Assert.Equal([new GraphicsShowTemplateRef("news-signal-lower-third", 1, "news-signal", "1.0.0")], plan.Manifest.BuiltInTemplates);
        Assert.Empty(plan.Definitions);
        Assert.Empty(plan.Content.Templates);
    }

    [Fact]
    public void PinnedTemplatesAreCopiedWithTheirAssets()
    {
        var pin = new GraphicsSavedTemplate("custom-card", 2, "mh", Json($$"""{"assets":[{"file":"assets/{{Hash1}}.jpeg","sha256":"{{Hash1}}"}]}"""), "C:/pkg");
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("one", "custom-card", 2)], Templates = [pin] });
        Assert.Equal("templates/custom-card-v2.json", plan.Content.Templates.Single().DefinitionPath);
        var asset = plan.Assets.Single();
        Assert.Equal($"assets/{Hash1}.jpeg", asset.Path);
        Assert.Equal($"assets/{Hash1}.jpeg", asset.SourcePath);
        // The definition text is untouched and every reference in it resolves to a package entry.
        var definition = plan.Definitions.Single().Definition;
        Assert.Equal($"assets/{Hash1}.jpeg", definition.GetProperty("assets")[0].GetProperty("file").GetString());
        Assert.All(definition.GetProperty("assets").EnumerateArray(), a => Assert.Contains(plan.Assets, x => x.Path == a.GetProperty("file").GetString()));
        Assert.Equal("C:/pkg", plan.Assets.Single().PackageRoot);
        Assert.Contains(plan.Manifest.Items, i => i.Key == "template:custom-card@2");
    }

    [Fact]
    public void FeedCredentialAndEnabledAreStripped()
    {
        var feed = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/scores", "id", true) { CredentialReference = Guid32 };
        var row = Row("one") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) };
        var doc = new GraphicsShowDocument
        {
            Playlist = [row], Feeds = [feed],
            DataSources = [new GraphicsDataSource("scores", "Scores", 1, DateTimeOffset.UnixEpoch, new GraphicsLocalData([], []))],
        };
        var plan = Select(doc);
        var exported = Assert.Single(plan.Content.Feeds).ToDefinition();
        Assert.Null(exported.CredentialReference);
        Assert.False(exported.Enabled);
        var serialized = JsonSerializer.Serialize(plan.Content, GraphicsDocumentStore.JsonOptions) + JsonSerializer.Serialize(plan.Manifest, GraphicsDocumentStore.JsonOptions);
        Assert.DoesNotContain(Guid32, serialized);
        Assert.DoesNotContain("credentialReference", serialized, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("Authorize Scores on the other PC.", plan.Notes);
        Assert.True(Assert.Single(plan.Content.Feeds).HadSignIn);
        Assert.Contains("hadSignIn", serialized);
        Assert.Contains("Scores: the address api.example.com is included; its sign-in is not.", plan.Notes);
        Assert.Single(plan.Content.DataSources);
    }

    [Theory]
    [InlineData("https://api.example.com/scores", false)]
    [InlineData("https://docs.google.com/spreadsheets/d/abc/pub?output=csv", false)]
    [InlineData("https://api.example.com/x?page=2&format=json", false)]
    [InlineData("https://user:pass@api.example.com/x", true)]
    [InlineData("https://user@api.example.com/x", true)]
    [InlineData("https://api.example.com/x?api_key=123", true)]
    [InlineData("https://api.example.com/x?apikey=123", true)]
    [InlineData("https://api.example.com/x?Token=abc", true)]
    [InlineData("https://api.example.com/x?a=1&client_secret=abc", true)]
    [InlineData("https://api.example.com/x?sig=abc", true)]
    [InlineData("https://api.example.com/x?Authorization=abc", true)]
    [InlineData("https://api.example.com/x?password=abc", true)]
    [InlineData("https://api.example.com/x?access_token=abc", true)]
    [InlineData("https://api.example.com/x?q=token", false)]
    [InlineData("not a url", true)]
    public void FeedAddressDetection(string endpoint, bool expected) =>
        Assert.Equal(expected, GraphicsShowFeedAddresses.ShouldLeaveOut(endpoint));

    [Fact]
    public void AddressWithASecretIsLeftOutByDefaultAndMarked()
    {
        var feed = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/x?api_key=TOPSECRET", "id", true) { CredentialReference = Guid32 };
        var open = new GraphicsFeedDefinition("news", "News", "rss", "https://example.com/rss", "id");
        var rows = new[] { Row("one") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) },
            Row("two") with { DataBinding = new GraphicsDataBinding("news", "id", ["a"], null, 5, 1) } };
        var doc = new GraphicsShowDocument { Playlist = rows, Feeds = [feed, open] };
        var plan = Select(doc);
        var scores = plan.Content.Feeds.Single(f => f.Id == "scores");
        Assert.True(scores.AddressLeftOut);
        Assert.Null(scores.Endpoint);
        Assert.False(plan.Content.Feeds.Single(f => f.Id == "news").AddressLeftOut);
        var serialized = JsonSerializer.Serialize(plan.Content, GraphicsDocumentStore.JsonOptions);
        Assert.DoesNotContain("TOPSECRET", serialized);
        Assert.DoesNotContain("api.example.com", serialized);
        Assert.Contains("\"addressLeftOut\":true", serialized.Replace(" ", "").Replace("\n", "").Replace("\r", ""));
        Assert.Contains(plan.FeedAddresses, a => a.FeedId == "scores" && a.LeaveOutAddress && a.Address.Contains("TOPSECRET"));
        Assert.Contains(plan.FeedAddresses, a => a.FeedId == "news" && !a.LeaveOutAddress);
        Assert.Equal(GraphicsShowFileWords.AddressNeeded, "address needed");
        Assert.Null(scores.ToDefinition().CredentialReference);
        Assert.False(scores.ToDefinition().Enabled);
    }

    [Fact]
    public void LeaveOutAddressCanBeOverriddenEitherWay()
    {
        var secret = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/x?token=abc", "id");
        var plain = new GraphicsFeedDefinition("news", "News", "rss", "https://example.com/rss", "id");
        var rows = new[] { Row("one") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) },
            Row("two") with { DataBinding = new GraphicsDataBinding("news", "id", ["a"], null, 5, 1) } };
        var plan = Select(new GraphicsShowDocument { Playlist = rows, Feeds = [secret, plain] }, null, null,
            new Dictionary<string, bool> { ["scores"] = false, ["news"] = true });
        Assert.False(plan.Content.Feeds.Single(f => f.Id == "scores").AddressLeftOut);
        Assert.Equal("https://api.example.com/x?token=abc", plan.Content.Feeds.Single(f => f.Id == "scores").Endpoint);
        Assert.True(plan.Content.Feeds.Single(f => f.Id == "news").AddressLeftOut);
    }

    [Fact]
    public void ImagePathIsNeverExported()
    {
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("one") with { ImagePath = @"C:\Users\owner\logo.png" }] });
        Assert.Null(plan.Content.Rows.Single().ImagePath);
        Assert.DoesNotContain("owner", JsonSerializer.Serialize(plan.Content, GraphicsDocumentStore.JsonOptions));
    }

    [Fact]
    public void DataBindingBringsItsDatasetAndPushFeedPair()
    {
        var row = Row("one") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) };
        var doc = new GraphicsShowDocument
        {
            Playlist = [row, Row("two")],
            DataSources = [new("scores", "Scores", 1, DateTimeOffset.UnixEpoch, new GraphicsLocalData([], [])), new("other", "Other", 1, DateTimeOffset.UnixEpoch, new GraphicsLocalData([], []))],
            Feeds = [new("scores", "Scores", "wss", "wss://example.com/live", "id"), new("other", "Other", "rss", "https://example.com/rss", "id")],
        };
        var plan = Select(doc);
        Assert.Equal("scores", plan.Content.DataSources.Single().Id);
        Assert.Equal("scores", plan.Content.Feeds.Single().Id);
        Assert.Contains(plan.Manifest.Items, i => i.Key == "dataset:scores");
        Assert.Contains(plan.Manifest.Items, i => i.Key == "feed:scores");
    }

    [Fact]
    public void SourceMappingsBringTheirColumns()
    {
        var row = Row("one") with { SourceMappings = new Dictionary<string, string> { ["name"] = "team" } };
        var doc = new GraphicsShowDocument
        {
            Playlist = [row],
            SourceColumns = [new("team", "Team", new Dictionary<int, string> { [1] = "A" }), new("unused", "Unused", new Dictionary<int, string>())],
        };
        var plan = Select(doc);
        Assert.Equal("team", plan.Content.SourceColumns.Single().Id);
        Assert.Contains(plan.Manifest.Items, i => i.Key == "sourceColumn:team");
    }

    [Fact]
    public void SceneTableUsesLiveNamesThenStoredNames()
    {
        var tied = Row("one") with { SceneTies = new GraphicsSceneTies { Scenes = [new("s1", "Old one"), new("s2", "Stored two")] } };
        var doc = new GraphicsShowDocument
        {
            Playlist = [tied],
            ShotLayouts = [new ShotLayout { Id = "lay", Name = "L", SceneId = "s3" }, new ShotLayout { Id = "lay2", Name = "L2", SceneId = "s1" }],
        };
        var plan = Select(doc, null, Context(new Dictionary<string, string> { ["s1"] = "Live one" }));
        Assert.Equal([new("s1", "Live one"), new("s2", "Stored two"), new("s3", "")], plan.Manifest.Scenes);
    }

    [Fact]
    public void FontsAreClassifiedPackWindowsOrLeftOut()
    {
        var doc = new GraphicsShowDocument { Playlist = [Row("one", "design-x-abc123")], Designs = [Design("design-x-abc123")] };
        var plan = Select(doc);
        Assert.Equal(["Comic Neue", "Segoe UI"], plan.Manifest.Fonts.Select(f => f.Family));
        Assert.Equal("left-out", plan.Manifest.Fonts[0].Source);
        Assert.Equal("windows", plan.Manifest.Fonts[1].Source);
        Assert.DoesNotContain(plan.Manifest.Fonts, f => f.Family.Contains("brand"));
        var pack = GraphicsShowFonts.Classify([Json("""{"layers":[{"font":"Barlow Semi Condensed"}]}""")], Context().Catalog, Context().Packs);
        Assert.Equal(new GraphicsShowFontRef("Barlow Semi Condensed", "pack", "news-signal", "1.0.0"), pack.Single());
    }

    [Fact]
    public void MissingTemplateRefusesWithTheRowName()
    {
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("one", "gone-template", 3)] });
        Assert.Equal("Row one uses a template this PC no longer has (gone-template v3). Re-pin the row first.", plan.Refusal);
    }

    // ------------------------------------------------------------------ final review C2, I1: built-ins as the real core lists them

    private static GraphicsShowExportContext WireContext() => new(
        [.. GraphicsWireCatalog.Core(), GraphicsWireCatalog.Pack("news-signal-lower-third", "news-signal")],
        [new NativeGraphicsPackStatus { Id = "news-signal", Version = "1.0.0", State = "ready" }],
        new Dictionary<string, string>(), new GraphicsPalette(), "1.2.3", new DateTimeOffset(2026, 11, 29, 0, 0, 0, TimeSpan.Zero));

    private static GraphicsSavedTemplate PinOf(NativeGraphicsTemplate t) => new(t.TemplateId, t.TemplateVersion, t.ManifestHash, t.Definition!.Value, t.PackageRoot);

    [Theory]
    [InlineData("minimal-accent")]
    [InlineData("compact-solid")]
    [InlineData("broadcast")]
    public void CompatibilityPresetsWithNoDefinitionAreReferenced(string preset)
    {
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("guest", preset)] }, null, WireContext());
        Assert.Null(plan.Refusal);
        Assert.Equal([new GraphicsShowTemplateRef(preset, 1, null, null)], plan.Manifest.BuiltInTemplates);
        Assert.Empty(plan.Definitions);
    }

    [Fact]
    public void CuratedLooksWithoutBuiltInFlagAreReferencedNotCopied()
    {
        var catalog = GraphicsWireCatalog.Core();
        var doc = new GraphicsShowDocument
        {
            Playlist = [Row("title", "centered-title"), Row("logo", "corner-logo"), Row("clock", "clock-panel")],
            // An ordinary playlist save pins every installed template with a definition, curated looks included.
            Templates = [PinOf(catalog.Single(t => t.TemplateId == "centered-title")), PinOf(catalog.Single(t => t.TemplateId == "corner-logo"))],
        };
        var plan = Select(doc, null, WireContext());
        Assert.Null(plan.Refusal);
        Assert.Equal(["centered-title", "clock-panel", "corner-logo"], plan.Manifest.BuiltInTemplates.Select(r => r.TemplateId).Order());
        Assert.All(plan.Manifest.BuiltInTemplates, r => Assert.Null(r.PackId));
        Assert.Empty(plan.Definitions);
        Assert.Empty(plan.Content.Templates);
        Assert.Empty(plan.Assets);
    }

    [Fact]
    public void PinnedPackTemplateIsReferencedWithItsPack()
    {
        var pack = GraphicsWireCatalog.Pack("news-signal-lower-third", "news-signal");
        var plan = Select(new GraphicsShowDocument { Playlist = [Row("one")], Templates = [PinOf(pack)] }, null, WireContext());
        Assert.Null(plan.Refusal);
        Assert.Equal([new GraphicsShowTemplateRef("news-signal-lower-third", 1, "news-signal", "1.0.0")], plan.Manifest.BuiltInTemplates);
        Assert.Empty(plan.Content.Templates);
        Assert.Empty(plan.Definitions);
        Assert.DoesNotContain(plan.Manifest.Items, i => i.Kind == "template");
    }

    [Fact]
    public void NoCatalogRefusesWithTheCoreReasonNotTemplateGone()
    {
        var empty = WireContext() with { Catalog = [] };
        foreach (var row in new[] { Row("guest", "minimal-accent"), Row("title", "centered-title"), Row("pinned", "custom-card", 2) })
        {
            var doc = new GraphicsShowDocument { Playlist = [row], Templates = [new GraphicsSavedTemplate("custom-card", 2, "mh", Json("{}"), "")] };
            var plan = Select(doc, null, empty);
            Assert.Equal(GraphicsShowFileWords.CoreNeededForExport, plan.Refusal);
            Assert.DoesNotContain("Re-pin", plan.Refusal);
        }
        // A show of designs only carries its own definitions and needs no core.
        var designs = new GraphicsShowDocument { Playlist = [Row("one", "design-x-abc123")], Designs = [Design("design-x-abc123")] };
        Assert.Null(Select(designs, null, empty).Refusal);
        // Picked rows: only the picked rows count.
        var mixed = designs with { Playlist = [Row("one", "design-x-abc123"), Row("two", "centered-title")] };
        Assert.Null(Select(mixed, ["one"], empty).Refusal);
        Assert.Equal(GraphicsShowFileWords.CoreNeededForExport, Select(mixed, ["two"], empty).Refusal);
    }

    [Fact]
    public void BuiltInListsMatchTheNativeRegistry()
    {
        // The core's GraphicsTemplateRegistry::builtIn names the compatibility presets and GraphicsTemplate::curated(); the shell's list must match.
        var native = Path.Combine(ControlRepoPaths.Root, "native", "src", "graphics");
        var registry = File.ReadAllText(Path.Combine(native, "GraphicsTemplateRegistry.cpp"));
        var builtIn = registry[registry.IndexOf("bool GraphicsTemplateRegistry::builtIn", StringComparison.Ordinal)..];
        builtIn = builtIn[..builtIn.IndexOf("return false;", StringComparison.Ordinal)];
        var compatibility = System.Text.RegularExpressions.Regex.Matches(builtIn, "templateId == \"([a-z0-9-]+)\"").Select(m => m.Groups[1].Value).ToHashSet();
        Assert.Equal(compatibility.Order(), GraphicsBuiltInTemplates.Compatibility.Order());
        var curatedSource = File.ReadAllText(Path.Combine(native, "GraphicsCuratedTemplates.cpp"));
        var template = File.ReadAllText(Path.Combine(native, "GraphicsTemplate.cpp"));
        var corporate = template[template.IndexOf("GraphicsTemplate::corporateLowerThird()", StringComparison.Ordinal)..];
        var curated = System.Text.RegularExpressions.Regex.Matches(curatedSource, "\"templateId\":\"([a-z0-9-]+)\",\"templateVersion\":1").Select(m => m.Groups[1].Value)
            .Append(System.Text.RegularExpressions.Regex.Match(corporate, "\"templateId\":\"([a-z0-9-]+)\",\"templateVersion\":1").Groups[1].Value).ToHashSet();
        Assert.Equal(curated.Order(), GraphicsBuiltInTemplates.Curated.Order());
    }

    [Fact]
    public void SafeFileNames()
    {
        Assert.Equal("_CON", GraphicsShowFileNames.Safe("CON"));
        Assert.Equal("_nul.txt", GraphicsShowFileNames.Safe("nul.txt"));
        Assert.Equal("a-b-c", GraphicsShowFileNames.Safe("a/b:c?"));
        Assert.Equal("Show graphics", GraphicsShowFileNames.Safe("  ..  "));
        Assert.Equal("Show graphics", GraphicsShowFileNames.Safe(""));
        Assert.Equal(80, GraphicsShowFileNames.Safe(new string('x', 200)).Length);
        Assert.Equal("My show", GraphicsShowFileNames.Safe("  My show. "));
    }

    [Fact]
    public void ItemHashIgnoresRowIdAndKeyOrder()
    {
        var a = Row("one") with { Name = "Same", Fields = new Dictionary<string, JsonElement> { ["x"] = Json("1"), ["y"] = Json("\"2\"") } };
        var b = Row("two") with { Name = "Same", Fields = new Dictionary<string, JsonElement> { ["y"] = Json("\"2\""), ["x"] = Json("1") } };
        Assert.Equal(GraphicsShowPackageHash.ItemHash(a, "id"), GraphicsShowPackageHash.ItemHash(b, "id"));
        Assert.NotEqual(GraphicsShowPackageHash.ItemHash(a), GraphicsShowPackageHash.ItemHash(b));
        Assert.Equal(GraphicsShowPackageHash.Sha256Hex("abc"u8), GraphicsShowPackageHash.Sha256Hex("abc"u8));
        Assert.Equal("""{"a":1,"b":{"c":2,"d":3}}""", System.Text.Encoding.UTF8.GetString(GraphicsShowPackageHash.Canonical(Json("""{ "b": {"d":3,"c":2}, "a": 1 }"""))));
    }

    [Fact]
    public void TileNamesRowsPassThroughTheExtensionPoint()
    {
        var row = new GraphicsPlaylistRow { Id = "tiles", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", Slot = GraphicsSlots.TileNames };
        Assert.Equal(row, GraphicsShowPackageRows.ForExport(row));
        Assert.Equal(row, GraphicsShowPackageRows.ForImport(row));
        var withPath = Row("one") with { ImagePath = "C:/x.png" };
        Assert.Null(GraphicsShowPackageRows.ForExport(withPath).ImagePath);
        Assert.Null(GraphicsShowPackageRows.ForImport(withPath).ImagePath);
    }

    [Fact]
    public async Task EveryImportedFeedRoundTripsThroughTheDocumentStore()
    {
        var dir = Path.Combine(Path.GetTempPath(), "cvp-p5-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var open = new GraphicsFeedDefinition("news", "News", "rss", "https://example.com/rss", "id");
            var secret = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/x?api_key=K", "id", true) { CredentialReference = Guid32 };
            var rows = new[] { Row("one") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) },
                Row("two") with { DataBinding = new GraphicsDataBinding("news", "id", ["a"], null, 5, 1) } };
            var plan = Select(new GraphicsShowDocument { Playlist = rows, Feeds = [open, secret] });
            var imported = plan.Content.Feeds.Select(f => f.ToDefinition()).ToList();
            Assert.All(imported, f => { Assert.True(f.Valid()); Assert.False(f.Enabled); Assert.Null(f.CredentialReference); });
            Assert.True(imported.Single(f => f.Id == "scores").AddressNeeded);
            Assert.False(imported.Single(f => f.Id == "news").AddressNeeded);
            var path = Path.Combine(dir, "graphics.json");
            var store = new GraphicsDocumentStore(path);
            await store.LoadAsync();
            await store.SaveAsync(new GraphicsShowDocument { Feeds = imported });
            var loaded = (await new GraphicsDocumentStore(path).LoadAsync()).Document;
            Assert.Equal(2, loaded.Feeds.Count);
            var back = loaded.Feeds.Single(f => f.Id == "scores");
            Assert.True(back.AddressNeeded);
            Assert.Equal("", back.Endpoint);
            // An address-needed feed can never be enabled, and a feed with an address is no longer address-needed.
            Assert.False((back with { Enabled = true }).Valid());
            Assert.False((back with { Endpoint = "https://example.com/x" }).Valid());
        }
        finally { Directory.Delete(dir, true); }
    }
}
