using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The show graphics import planner (P5 Task 4). Packages go through the real writer and reader in a temp dir;
/// target documents are in memory.</summary>
public sealed class GraphicsShowImportPlannerTests : IDisposable
{
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-showplanner-" + Guid.NewGuid().ToString("N"));
    private int _hex;

    public GraphicsShowImportPlannerTests() => Directory.CreateDirectory(_dir);
    public void Dispose() { try { Directory.Delete(_dir, true); } catch { } }

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();
    private static string Hex(byte[] b) => Convert.ToHexString(SHA256.HashData(b)).ToLowerInvariant();

    // As the real core lists it: a curated look carries no builtIn flag and no pack (final review C2).
    private static readonly NativeGraphicsTemplate CenteredTitle = GraphicsWireCatalog.Curated("centered-title");
    private static readonly NativeGraphicsTemplate PackTitle = new()
    {
        TemplateId = "ns-title", TemplateVersion = 1, Runtime = "declarative", BuiltIn = true, Pack = new NativeGraphicsTemplatePack { Id = "news-signal", Name = "News Signal" },
    };

    private static GraphicsShowExportContext ExportContext() => new(
        [CenteredTitle, PackTitle], [new NativeGraphicsPackStatus { Id = "news-signal", Version = "1.0.0", State = "ready" }],
        new Dictionary<string, string> { ["scene-a"] = "Main", ["scene-w"] = "Wide" }, GraphicsPalette.Default, "1.2.3",
        new DateTimeOffset(2026, 11, 29, 0, 0, 0, TimeSpan.Zero));

    private async Task<GraphicsShowPackage> Pkg(GraphicsShowDocument source, IReadOnlyCollection<string>? rowIds = null)
    {
        var plan = GraphicsShowExport.Select(source, new GraphicsShowExportOptions("Test show", rowIds), ExportContext());
        Assert.Null(plan.Refusal);
        var path = Path.Combine(_dir, Guid.NewGuid().ToString("N")[..8] + ".cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        return await GraphicsShowPackageReader.ReadAsync(path);
    }

    private GraphicsShowImportTarget Target(GraphicsShowDocument? doc = null, IReadOnlyList<NativeGraphicsTemplate>? catalog = null,
        params (string Id, string Name)[] scenes) => new(doc ?? new GraphicsShowDocument(), catalog ?? [CenteredTitle, PackTitle],
        scenes.ToDictionary(s => s.Id, s => s.Name), () => (++_hex).ToString("x6"), []);

    private static GraphicsPlaylistRow Row(string id, string name, string template = "centered-title", int version = 1) =>
        new() { Id = id, Name = name, TemplateId = template, TemplateVersion = version };

    private static GraphicsDesign Design(string name, string templateId, int version = 1, string marker = "a", string designId = "d-guest") =>
        new(designId, name, "lower-third", templateId, version,
            Json("{\"templateId\":\"" + templateId + "\",\"templateVersion\":" + version + ",\"marker\":\"" + marker + "\",\"layers\":[]}"), [], DateTimeOffset.UnixEpoch);

    private static GraphicsLocalData Data(string cell) => new([new("id", "text")], [new(cell, [cell])]);

    private static GraphicsShowDocument FullShow() => new()
    {
        Playlist =
        [
            new GraphicsPlaylistRow
            {
                Id = "a", Name = "Alpha", TemplateId = "centered-title", TemplateVersion = 1, Hotkey = "F1",
                SceneTies = new GraphicsSceneTies { Mode = "only", Scenes = [new("scene-a", "Main")] },
            },
            Row("b", "Bravo"),
            Row("c", "Charlie", "design-guest-abc123"),
            new GraphicsPlaylistRow
            {
                Id = "d", Name = "Delta", TemplateId = "centered-title", TemplateVersion = 1,
                DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1),
            },
        ],
        ShotLayouts = [new ShotLayout { Id = "lay", Name = "Opening", SceneId = "scene-a", RowIds = ["a", "b"], Hotkey = "Shift+F1" }],
        Designs = [Design("Guest card", "design-guest-abc123")],
        DataSources = [new GraphicsDataSource("scores", "Scores", 1, DateTimeOffset.UnixEpoch, Data("a"))],
        Palette = GraphicsPalette.Default.With(GraphicsPalette.Primary, "#102030FF"),
        SlotSettings = new GraphicsSlotSettings { LowerThirdSuspendsTileNames = false },
    };

    private static GraphicsShowImportItem Item(GraphicsShowImportPlan plan, string key) => plan.Items.Single(i => i.Key == key);

    private static GraphicsShowDocument Apply(GraphicsShowImportPlan plan)
    {
        Assert.Empty(plan.Blocking);
        return Assert.IsType<GraphicsShowDocument>(plan.Result);
    }

    [Fact]
    public async Task CleanTargetImportsEverythingAsNewWithPaletteReplace()
    {
        var source = FullShow();
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(source), Target(null, null, ("s-main", "main")), null);
        Assert.Empty(plan.Blocking);
        Assert.All(plan.Items, i => { Assert.Equal("new", i.Status); Assert.Equal("add", i.Choice); Assert.Null(i.Refusal); });
        Assert.Equal(6, plan.Items.Count);
        Assert.Equal("replace", plan.Palette.Choice);
        Assert.Equal("replace", plan.SlotSettings.Choice);
        var result = Apply(plan);
        Assert.Equal(["a", "b", "c", "d"], result.Playlist.Select(r => r.Id));
        Assert.Equal("F1", result.Playlist[0].Hotkey);
        var tie = Assert.Single(result.Playlist[0].SceneTies!.Scenes);
        Assert.Equal(("s-main", "main"), (tie.SceneId, tie.SceneName));
        var layout = Assert.Single(result.ShotLayouts);
        Assert.Equal("s-main", layout.SceneId);
        Assert.Equal(["a", "b"], layout.RowIds);
        Assert.Equal("Shift+F1", layout.Hotkey);
        Assert.Equal(source.Palette!.Colors, result.Palette!.Colors);
        Assert.False(result.SlotSettings!.LowerThirdSuspendsTileNames);
        Assert.Equal("design-guest-abc123", Assert.Single(result.Designs).TemplateId);
        Assert.Single(result.DataSources);
        Assert.Equal(6 + 2, plan.Changes);
        var match = Assert.Single(plan.Scenes, s => s.PackageSceneId == "scene-a");
        Assert.Equal("s-main", match.MatchedSceneId);
    }

    [Fact]
    public async Task SameFileTwiceIsAllSameContentAndChangesNothing()
    {
        var package = await Pkg(FullShow());
        var scenes = new[] { ("s-main", "main") };
        var first = Apply(GraphicsShowImportPlanner.Plan(package, Target(null, null, scenes), null));
        var second = GraphicsShowImportPlanner.Plan(package, Target(first, null, scenes), null);
        Assert.Empty(second.Blocking);
        Assert.All(second.Items, i => { Assert.Equal("same-content", i.Status); Assert.Equal("skip", i.Choice); });
        Assert.Equal(("same-content", "keep"), (second.Palette.Status, second.Palette.Choice));
        Assert.Equal(("same-content", "keep"), (second.SlotSettings.Status, second.SlotSettings.Choice));
        Assert.Equal(0, second.Changes);
        Assert.Empty(second.AssetsToStage);
        var again = Apply(second);
        Assert.Equal(first.Playlist.Count, again.Playlist.Count);
        Assert.Equal(first.Designs.Count, again.Designs.Count);
        Assert.Equal(first.DataSources.Count, again.DataSources.Count);
    }

    [Fact]
    public async Task SameNameDifferentContentAddsARenamedCopy()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("guest", "Guest") with { PlayOutAfterMs = 8000 }] });
        var target = new GraphicsShowDocument { Playlist = [Row("guest", "Guest")] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        var item = Item(plan, "row:guest");
        Assert.Equal(("same-name", "add", "Guest (2)"), (item.Status, item.Choice, item.ResultName));
        Assert.Equal(["add", "replace", "skip"], item.Allowed.Order());
        var result = Apply(plan);
        Assert.Equal(["Guest", "Guest (2)"], result.Playlist.Select(r => r.Name));
        Assert.Equal("guest", result.Playlist[0].Id);
        Assert.NotEqual("guest", result.Playlist[1].Id);
        Assert.Equal(8000, result.Playlist[1].PlayOutAfterMs);
    }

    [Fact]
    public async Task ReplaceKeepsTargetIdAndPosition()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("in", "Guest") with { PlayOutAfterMs = 8000 }] });
        var target = new GraphicsShowDocument { Playlist = [Row("x", "X"), Row("keep-me", "Guest"), Row("y", "Y")] };
        var choices = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["row:in"] = "replace" } };
        var result = Apply(GraphicsShowImportPlanner.Plan(package, Target(target), choices));
        Assert.Equal(["x", "keep-me", "y"], result.Playlist.Select(r => r.Id));
        Assert.Equal(8000, result.Playlist[1].PlayOutAfterMs);
    }

    [Fact]
    public async Task RowIdClashWithoutNameClashMintsANewId()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("guest", "Guest")] });
        var target = new GraphicsShowDocument { Playlist = [Row("guest", "Host")] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        Assert.Equal("new", Item(plan, "row:guest").Status);
        var result = Apply(plan);
        Assert.Equal(["guest", "guest-2"], result.Playlist.Select(r => r.Id));
        Assert.Equal(["Host", "Guest"], result.Playlist.Select(r => r.Name));
    }

    [Fact]
    public async Task HotkeyClashClearsTheIncomingKeyWithANote()
    {
        var package = await Pkg(new GraphicsShowDocument
        {
            Playlist = [Row("n", "New") with { Hotkey = "F3" }],
            ShotLayouts = [new ShotLayout { Id = "l", Name = "Incoming", Hotkey = "Shift+F2" }],
        });
        var target = new GraphicsShowDocument
        {
            Playlist = [Row("o", "Other") with { Hotkey = "F3" }],
            ShotLayouts = [new ShotLayout { Id = "t", Name = "Held", Hotkey = "Shift+F2" }],
        };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        var result = Apply(plan);
        Assert.Equal("F3", result.Playlist.Single(r => r.Id == "o").Hotkey);
        Assert.Equal("", result.Playlist.Single(r => r.Name == "New").Hotkey);
        Assert.Equal("", result.ShotLayouts.Single(l => l.Name == "Incoming").Hotkey);
        Assert.Contains(GraphicsShowFileWords.NoHotkey("New", "F3", "Other"), plan.Notes);
        Assert.Contains(GraphicsShowFileWords.NoHotkey("Incoming", "Shift+F2", "Held"), plan.Notes);
    }

    [Fact]
    public async Task MissingPackRefusesOnlyItsRows()
    {
        var package = await Pkg(new GraphicsShowDocument
        {
            Playlist = [Row("p", "Pack row", "ns-title"), Row("q", "Plain")],
            ShotLayouts = [new ShotLayout { Id = "l", Name = "Both", RowIds = ["p", "q"] }],
        });
        var plan = GraphicsShowImportPlanner.Plan(package, Target(null, [CenteredTitle]), null);
        var refused = Item(plan, "row:p");
        Assert.Equal("Needs style pack news-signal 1.0.0, which this CoreVideo Pro doesn't have.", refused.Refusal);
        Assert.Equal(("skip", 0), (refused.Choice, refused.Allowed.Count));
        Assert.Null(Item(plan, "row:q").Refusal);
        var result = Apply(plan);
        Assert.Equal(["Plain"], result.Playlist.Select(r => r.Name));
        Assert.Equal(["q"], Assert.Single(result.ShotLayouts).RowIds);
        Assert.Contains(plan.Notes, n => n.Contains("Both") && n.Contains("Pack row"));
    }

    [Fact]
    public async Task ConflictingPinnedTemplateRefusesDependentRows()
    {
        var pin = new GraphicsSavedTemplate("lower-pin", 2, new string('c', 64), Json("{\"templateId\":\"lower-pin\",\"templateVersion\":2,\"layers\":[]}"), "");
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("a", "Pinned", "lower-pin", 2), Row("b", "Free")], Templates = [pin] });
        var conflicting = new GraphicsShowDocument { Templates = [pin with { ManifestHash = new string('d', 64) }] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(conflicting), null);
        Assert.Equal("A different template lower-pin v2 is installed here.", Item(plan, "row:a").Refusal);
        Assert.Null(Item(plan, "row:b").Refusal);
        Assert.Equal(["Free"], Apply(plan).Playlist.Select(r => r.Name));

        var same = GraphicsShowImportPlanner.Plan(package, Target(new GraphicsShowDocument { Templates = [pin] }), null);
        Assert.Null(Item(same, "row:a").Refusal);
        Assert.Single(Apply(same).Templates);

        var absent = Apply(GraphicsShowImportPlanner.Plan(package, Target(), null));
        Assert.Equal("lower-pin", Assert.Single(absent.Templates).TemplateId);
    }

    [Fact]
    public async Task DesignSameContentIsReusedAndRowsRemapped()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("c", "Charlie", "design-guest-abc123")], Designs = [Design("Guest card", "design-guest-abc123")] });
        var target = new GraphicsShowDocument { Designs = [Design("guest CARD", "design-guest-ffffff", 3, designId: "t-guest")] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        var item = Item(plan, "design:d-guest");
        Assert.Equal(("same-content", "skip"), (item.Status, item.Choice));
        var result = Apply(plan);
        Assert.Single(result.Designs);
        var row = Assert.Single(result.Playlist);
        Assert.Equal(("design-guest-ffffff", 3), (row.TemplateId, row.TemplateVersion));
    }

    [Fact]
    public async Task DesignAddOnIdClashMintsANewDesignId()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("c", "Charlie", "design-guest-abc123")], Designs = [Design("Guest card", "design-guest-abc123")] });
        var target = new GraphicsShowDocument { Designs = [Design("Other look", "design-guest-abc123", marker: "z", designId: "t-other")] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        Assert.Equal(("new", "add"), (Item(plan, "design:d-guest").Status, Item(plan, "design:d-guest").Choice));
        var result = Apply(plan);
        var added = result.Designs.Single(d => d.Name == "Guest card");
        Assert.Equal("design-guest-card-000001", added.TemplateId);
        Assert.Equal((added.TemplateId, 1), (added.DesignId, added.TemplateVersion));
        Assert.Equal(added.TemplateId, added.Definition.GetProperty("templateId").GetString());
        Assert.Equal(1, added.Definition.GetProperty("templateVersion").GetInt32());
        Assert.Equal((added.TemplateId, 1), (result.Playlist[0].TemplateId, result.Playlist[0].TemplateVersion));
        Assert.Equal("design-guest-abc123", result.Designs.Single(d => d.Name == "Other look").TemplateId);
    }

    [Fact]
    public async Task DesignReplaceBumpsVersionAndRepinsTargetRows()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("c", "Charlie", "design-guest-abc123")], Designs = [Design("Guest card", "design-guest-abc123", marker: "new")] });
        var target = new GraphicsShowDocument
        {
            Designs = [Design("Guest card", "design-guest-abc123", marker: "old", designId: "t-guest")],
            Playlist = [Row("z", "Zulu", "design-guest-abc123"), Row("k", "Keep")],
        };
        var choices = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["design:d-guest"] = "replace" } };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target, [CenteredTitle, new() { TemplateId = "design-guest-abc123", TemplateVersion = 4, BuiltIn = false }]), choices);
        Assert.Equal("same-name", Item(plan, "design:d-guest").Status);
        var result = Apply(plan);
        var design = Assert.Single(result.Designs);
        Assert.Equal(("t-guest", "design-guest-abc123", 5), (design.DesignId, design.TemplateId, design.TemplateVersion));
        Assert.Equal("new", design.Definition.GetProperty("marker").GetString());
        Assert.Equal(5, design.Definition.GetProperty("templateVersion").GetInt32());
        Assert.Equal(5, result.Playlist.Single(r => r.Id == "z").TemplateVersion);
        Assert.Equal(1, result.Playlist.Single(r => r.Id == "k").TemplateVersion);
        Assert.Equal(5, result.Playlist.Single(r => r.Name == "Charlie").TemplateVersion);
    }

    [Fact]
    public async Task SkippingANeededDesignBlocks()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("c", "Charlie", "design-guest-abc123")], Designs = [Design("Guest card", "design-guest-abc123")] });
        var choices = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["design:d-guest"] = "skip" } };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(), choices);
        Assert.Contains(GraphicsShowFileWords.NeedsTemplate("Charlie", "Guest card"), plan.Blocking);
        Assert.Null(plan.Result);

        // Skipping the row too makes the design unneeded.
        var both = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["design:d-guest"] = "skip", ["row:c"] = "skip" } };
        Assert.Empty(GraphicsShowImportPlanner.Plan(package, Target(), both).Blocking);
    }

    [Fact]
    public async Task DatasetWithDifferentContentIsAddedAsACopyAndBindingRewritten()
    {
        var package = await Pkg(FullShow());
        var target = new GraphicsShowDocument { DataSources = [new GraphicsDataSource("scores", "Scores", 7, DateTimeOffset.UnixEpoch, Data("other"))] };
        var result = Apply(GraphicsShowImportPlanner.Plan(package, Target(target, null, ("s", "Main")), null));
        Assert.Equal(["scores", "scores-2"], result.DataSources.Select(d => d.Id));
        Assert.Equal("scores-2", result.Playlist.Single(r => r.Name == "Delta").DataBinding!.SourceId);
        Assert.Equal(7, result.DataSources[0].Revision);
    }

    [Fact]
    public async Task ScenesMatchByNameIgnoringCaseAndAmbiguousIsUnmatched()
    {
        var source = new GraphicsShowDocument
        {
            Playlist = [Row("a", "Alpha") with { SceneTies = new GraphicsSceneTies { Mode = "only", Scenes = [new("scene-a", "Main"), new("scene-w", "Wide")] } }],
        };
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(source), Target(null, null, ("t1", " MAIN "), ("t2", "Wide"), ("t3", "wide")), null);
        var main = plan.Scenes.Single(s => s.PackageSceneId == "scene-a");
        Assert.Equal(("t1", "t1"), (main.MatchedSceneId, main.Choice));
        var wide = plan.Scenes.Single(s => s.PackageSceneId == "scene-w");
        Assert.Equal((null, "drop"), (wide.MatchedSceneId, wide.Choice));
        Assert.Equal(["Alpha"], wide.UsedBy);
        var tie = Assert.Single(Apply(plan).Playlist[0].SceneTies!.Scenes);
        Assert.Equal(("t1", " MAIN "), (tie.SceneId, tie.SceneName));
    }

    [Fact]
    public async Task UnmatchedSceneDefaultsToDropAndUntiesTheRowWithANote()
    {
        var source = new GraphicsShowDocument
        {
            Playlist = [Row("a", "Alpha") with { SceneTies = new GraphicsSceneTies { Mode = "only", Scenes = [new("scene-w", "Wide")] } }],
            ShotLayouts = [new ShotLayout { Id = "l", Name = "Wide shot", SceneId = "scene-w" }],
        };
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(source), Target(null, null, ("t1", "Other")), null);
        var scene = Assert.Single(plan.Scenes);
        Assert.Equal("drop", scene.Choice);
        Assert.Equal(["Alpha", "Wide shot"], scene.UsedBy.Order());
        var result = Apply(plan);
        Assert.Null(result.Playlist[0].SceneTies);
        Assert.Equal("", result.ShotLayouts[0].SceneId);
        Assert.Contains(GraphicsShowFileWords.TieDropped("Alpha"), plan.Notes);
        Assert.Contains(GraphicsShowFileWords.LayoutSceneDropped("Wide shot"), plan.Notes);
    }

    [Fact]
    public async Task MappedSceneRewritesTieIdAndName()
    {
        var source = new GraphicsShowDocument
        {
            Playlist = [Row("a", "Alpha") with { SceneTies = new GraphicsSceneTies { Mode = "except", Scenes = [new("scene-w", "Wide")] } }],
            ShotLayouts = [new ShotLayout { Id = "l", Name = "Wide shot", SceneId = "scene-w" }],
        };
        var choices = new GraphicsShowImportChoices { Scenes = new Dictionary<string, string> { ["scene-w"] = "t2" } };
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(source), Target(null, null, ("t2", "Cam two")), choices);
        var result = Apply(plan);
        var tie = Assert.Single(result.Playlist[0].SceneTies!.Scenes);
        Assert.Equal(("t2", "Cam two"), (tie.SceneId, tie.SceneName));
        Assert.Equal("except", result.Playlist[0].SceneTies!.Mode);
        Assert.Equal("t2", result.ShotLayouts[0].SceneId);
    }

    [Fact]
    public async Task TwoIncomingRowsWithOneNameDoNotBothReplaceOneTargetRow()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("p1", "Guest") with { PlayOutAfterMs = 8000 }, Row("p2", "guest") with { PlayOutAfterMs = 15000 }] });
        var target = new GraphicsShowDocument { Playlist = [Row("mine", "Guest")] };
        var choices = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["row:p1"] = "replace", ["row:p2"] = "replace" } };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), choices);
        Assert.Equal("replace", Item(plan, "row:p1").Choice);
        Assert.Equal(("add", "guest (2)"), (Item(plan, "row:p2").Choice, Item(plan, "row:p2").ResultName));
        Assert.Contains(GraphicsShowFileWords.ReplacedAlready("guest"), plan.Notes);
        var result = Apply(plan);
        Assert.Equal(2, result.Playlist.Count);
        Assert.Equal(8000, result.Playlist.Single(r => r.Id == "mine").PlayOutAfterMs);
    }

    [Fact]
    public async Task HotkeyMatchingIgnoresCase()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("n", "New") with { Hotkey = "F3" }] });
        var target = new GraphicsShowDocument { Playlist = [Row("o", "Other") with { Hotkey = "f3" }] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        Assert.Contains(GraphicsShowFileWords.NoHotkey("New", "F3", "Other"), plan.Notes);
    }

    [Fact]
    public async Task ImportedFeedThatHadASignInGetsAnAuthorizeNote()
    {
        var feed = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/scores", "id", true, 15, 3) { CredentialReference = "0123456789abcdef0123456789abcdef" };
        var source = new GraphicsShowDocument
        {
            Playlist = [Row("d", "Delta") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) }],
            DataSources = [new GraphicsDataSource("scores", "Scores", 1, DateTimeOffset.UnixEpoch, Data("a"))], Feeds = [feed],
        };
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(source), Target(), null);
        Assert.Contains(GraphicsShowFileWords.AuthorizeFeed("Scores"), plan.Notes);
        var imported = Assert.Single(Apply(plan).Feeds);
        Assert.Null(imported.CredentialReference);
        Assert.False(imported.Enabled);
    }

    [Fact]
    public async Task ChoiceNamingAMissingSceneBlocks()
    {
        var source = new GraphicsShowDocument { ShotLayouts = [new ShotLayout { Id = "l", Name = "Wide shot", SceneId = "scene-w" }] };
        var choices = new GraphicsShowImportChoices { Scenes = new Dictionary<string, string> { ["scene-w"] = "nope" } };
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(source), Target(null, null, ("t1", "Other")), choices);
        Assert.Contains("Scene nope is not in this show.", plan.Blocking);
        Assert.Null(plan.Result);
    }

    [Fact]
    public async Task LayoutRowIdsFollowTheRowMapAndDropSkippedRows()
    {
        var package = await Pkg(new GraphicsShowDocument
        {
            Playlist = [Row("a", "A"), Row("b", "B"), Row("c", "C")],
            ShotLayouts = [new ShotLayout { Id = "l", Name = "All three", RowIds = ["a", "b", "c"] }],
        });
        var target = new GraphicsShowDocument { Playlist = [Row("b-target", "B")] };
        var choices = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["row:c"] = "skip" } };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), choices);
        Assert.Equal("same-content", Item(plan, "row:b").Status);
        var result = Apply(plan);
        Assert.Equal(["a", "b-target"], Assert.Single(result.ShotLayouts).RowIds);
        Assert.Contains(GraphicsShowFileWords.LayoutLostRow("All three", "C"), plan.Notes);
    }

    [Fact]
    public async Task TargetNearLimitsBlocksWithTheCount()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = Enumerable.Range(1, 8).Select(i => Row("n" + i, "New " + i)).ToList() });
        var target = new GraphicsShowDocument { Playlist = Enumerable.Range(1, 60).Select(i => Row("t" + i, "Target " + i)).ToList() };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        Assert.Contains("This import would give the show 68 rows; a show holds 64. Skip 4.", plan.Blocking);
        Assert.Null(plan.Result);
    }

    [Fact]
    public async Task AssetCacheLimitBlocksBeforeAnythingIsStaged()
    {
        var png = Encoding.UTF8.GetBytes("planner-asset-bytes");
        var sha = Hex(png);
        var assetPath = "assets/" + sha + ".png";
        var root = Path.Combine(_dir, "root");
        Directory.CreateDirectory(Path.Combine(root, "assets"));
        File.WriteAllBytes(Path.Combine(root, assetPath), png);
        var design = new GraphicsDesign("d-img", "Image look", "lower-third", "design-image-look-abc123", 1,
            Json("{\"templateId\":\"design-image-look-abc123\",\"templateVersion\":1,\"assets\":[{\"file\":\"" + assetPath + "\",\"sha256\":\"" + sha + "\"}],\"layers\":[]}"),
            [new GraphicsDesignAsset("a-1", sha, assetPath)], DateTimeOffset.UnixEpoch) { PackageRoot = root };
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("i", "Image row", "design-image-look-abc123")], Designs = [design] });

        var full = Target() with { CachedAssets = Enumerable.Range(0, 256).Select(i => "assets/" + new string('0', 60) + i.ToString("x4") + ".png").ToList() };
        var blocked = GraphicsShowImportPlanner.Plan(package, full, null);
        Assert.Contains(GraphicsShowFileWords.CacheFull(257), blocked.Blocking);
        Assert.Null(blocked.Result);

        var room = Target() with { CachedAssets = Enumerable.Range(0, 10).Select(i => "assets/" + new string('0', 60) + i.ToString("x4") + ".png").ToList() };
        var ok = GraphicsShowImportPlanner.Plan(package, room, null);
        Assert.Empty(ok.Blocking);
        Assert.Equal([assetPath], ok.AssetsToStage);

        var already = Target() with { CachedAssets = Enumerable.Range(0, 255).Select(i => "assets/" + new string('0', 60) + i.ToString("x4") + ".png").Append(assetPath).ToList() };
        Assert.Empty(GraphicsShowImportPlanner.Plan(package, already, null).Blocking);
    }

    [Fact]
    public async Task PaletteKeepWhenTargetHasOne()
    {
        var package = await Pkg(new GraphicsShowDocument { Palette = GraphicsPalette.Default, SlotSettings = new GraphicsSlotSettings { LowerThirdSuspendsTileNames = true } });
        var mine = GraphicsPalette.Default.With(GraphicsPalette.Primary, "#112233FF");
        var target = new GraphicsShowDocument { Palette = mine, SlotSettings = new GraphicsSlotSettings { LowerThirdSuspendsTileNames = false } };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        Assert.Equal(("different", "keep"), (plan.Palette.Status, plan.Palette.Choice));
        Assert.Equal(("different", "keep"), (plan.SlotSettings.Status, plan.SlotSettings.Choice));
        Assert.Equal(0, plan.Changes);
        Assert.Equal(mine.Colors, Apply(plan).Palette!.Colors);

        var replace = new GraphicsShowImportChoices { Palette = "replace", SlotSettings = "replace" };
        var swapped = GraphicsShowImportPlanner.Plan(package, Target(target), replace);
        Assert.Equal(2, swapped.Changes);
        Assert.Equal(GraphicsPalette.Default.Colors, Apply(swapped).Palette!.Colors);
        Assert.True(swapped.Result!.SlotSettings!.LowerThirdSuspendsTileNames);

        Assert.Equal("replace", GraphicsShowImportPlanner.Plan(package, Target(), null).Palette.Choice);
    }

    [Fact]
    public async Task UnknownChoiceKeyBlocks()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("a", "A")] });
        var badKey = GraphicsShowImportPlanner.Plan(package, Target(), new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["row:nope"] = "add" } });
        Assert.Contains("Unknown import choice: row:nope.", badKey.Blocking);
        Assert.Null(badKey.Result);
        var badValue = GraphicsShowImportPlanner.Plan(package, Target(), new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["row:a"] = "merge" } });
        Assert.Contains("Unknown import choice: row:a.", badValue.Blocking);
        var badPalette = GraphicsShowImportPlanner.Plan(package, Target(), new GraphicsShowImportChoices { Palette = "maybe" });
        Assert.Contains("Unknown import choice: palette.", badPalette.Blocking);
        var badScene = GraphicsShowImportPlanner.Plan(package, Target(), new GraphicsShowImportChoices { Scenes = new Dictionary<string, string> { ["zzz"] = "drop" } });
        Assert.Contains("Unknown import choice: zzz.", badScene.Blocking);
    }

    [Fact]
    public async Task ResultNeverTouchesCuesRulesOrStyles()
    {
        var package = await Pkg(FullShow());
        var target = new GraphicsShowDocument
        {
            ShowId = "my-show", Authority = "volt", TileNamesMigrated = true, SceneTieOfferDismissed = true, NameEachTileMigrated = true, PackMotionMigrated = true,
            StylePresets = new Dictionary<string, LowerThirdAppearance> { ["p1"] = new() },
            Brand = Json("{\"x\":1}"), SourceOverrides = Json("{\"y\":2}"),
            Metadata = new Dictionary<string, JsonElement> { ["future"] = Json("true") },
        };
        var result = Apply(GraphicsShowImportPlanner.Plan(package, Target(target), null));
        Assert.Equal(("my-show", "volt", true, true), (result.ShowId, result.Authority, result.TileNamesMigrated, result.SceneTieOfferDismissed));
        Assert.True(result.NameEachTileMigrated);   // P4 Task 10: excluded from show files; an import keeps this show's flag
        Assert.True(result.PackMotionMigrated);     // #1420 O1: likewise
        Assert.Same(target.Cues, result.Cues);
        Assert.Same(target.AutomationRules, result.AutomationRules);
        Assert.Same(target.StylePresets, result.StylePresets);
        Assert.Same(target.TemplateStyles, result.TemplateStyles);
        Assert.Same(target.Metadata, result.Metadata);
        Assert.Equal(target.Brand!.Value.GetRawText(), result.Brand!.Value.GetRawText());
        Assert.Equal(target.SourceOverrides!.Value.GetRawText(), result.SourceOverrides!.Value.GetRawText());
        Assert.Null(result.StudioLowerThird);
    }

    // ------------------------------------------------------------------ final review C2: built-ins as the real core lists them

    [Fact]
    public async Task PinnedPackTemplateTravelsAsAReferenceAndAMissingPackRefusesItsRow()
    {
        var pack = GraphicsWireCatalog.Pack("ns-title", "news-signal");
        var source = new GraphicsShowDocument
        {
            Playlist = [Row("p", "Pack row", "ns-title"), Row("q", "Plain")],
            // What an ordinary playlist save leaves behind: the pack template pinned in the document.
            Templates = [new GraphicsSavedTemplate("ns-title", 1, pack.ManifestHash, pack.Definition!.Value, pack.PackageRoot)],
        };
        var exportContext = ExportContext() with { Catalog = [.. GraphicsWireCatalog.Core(), pack] };
        var plan = GraphicsShowExport.Select(source, new GraphicsShowExportOptions("Pack show", null), exportContext);
        Assert.Null(plan.Refusal);
        Assert.Empty(plan.Content.Templates);
        Assert.Contains(new GraphicsShowTemplateRef("ns-title", 1, "news-signal", "1.0.0"), plan.Manifest.BuiltInTemplates);
        var path = Path.Combine(_dir, "pack.cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        var package = await GraphicsShowPackageReader.ReadAsync(path);

        var lacking = GraphicsShowImportPlanner.Plan(package, Target(null, GraphicsWireCatalog.Core()), null);
        Assert.Equal(GraphicsShowFileWords.NeedsPack("news-signal", "1.0.0"), Item(lacking, "row:p").Refusal);
        Assert.Null(Item(lacking, "row:q").Refusal);
        var result = Apply(lacking);
        Assert.Equal(["Plain"], result.Playlist.Select(r => r.Name));
        Assert.Empty(result.Templates);   // never installed as a user template under the pack's id

        var having = GraphicsShowImportPlanner.Plan(package, Target(null, [.. GraphicsWireCatalog.Core(), pack]), null);
        Assert.Null(Item(having, "row:p").Refusal);
    }

    [Fact]
    public async Task CuratedAndCompatibilityReferencesAreFoundInARealCatalog()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("g", "Guest", "minimal-accent"), Row("t", "Title", "centered-title"), Row("l", "Logo", "corner-logo")] });
        Assert.Equal(3, package.Manifest.BuiltInTemplates.Count);
        var plan = GraphicsShowImportPlanner.Plan(package, Target(null, GraphicsWireCatalog.Core()), null);
        Assert.Empty(plan.Blocking);
        Assert.All(plan.Items.Where(i => i.Kind == "row"), i => Assert.Null(i.Refusal));
        Assert.Equal(3, Apply(plan).Playlist.Count);
    }

    // ------------------------------------------------------------------ final review I2: one row drives one graphic

    private static GraphicsPlaylistRow Caption(string id, string name) => new() { Id = id, Kind = GraphicsPlaylistRow.Caption, Name = name };
    private static GraphicsPlaylistRow WebPage(string id, string name, string source) => new() { Id = id, Kind = GraphicsPlaylistRow.WebPage, Name = name, BrowserSourceId = source };
    private static GraphicsPlaylistRow TileNames(string id, string name) => new() { Id = id, Kind = GraphicsPlaylistRow.TileNames, Name = name };
    private static GraphicsPlaylistRow FeedRow(string id, string name) => Row(id, name) with { Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed };

    public static IEnumerable<object[]> OneOfAKind() =>
    [
        ["caption", Caption("captions", "Captions"), Caption("live-captions", "Live captions"), "a Caption row"],
        ["tile names", TileNames("tile-names", "Tile names"), TileNames("plates", "Name plates"), "a Tile names row"],
        ["web page", WebPage("web", "Scoreboard", "browser-1"), WebPage("web-2", "Scores page", "browser-1"), "a Web page row for browser source browser-1"],
        ["feed", FeedRow("qa", "Q&A question"), FeedRow("question", "Audience question"), "a row for the feed ohg.question"],
    ];

    [Theory]
    [MemberData(nameof(OneOfAKind))]
    public async Task AnIncomingRowForAGraphicTheShowAlreadyDrivesCanOnlyReplaceOrSkip(string kind, GraphicsPlaylistRow existing, GraphicsPlaylistRow incoming, string what)
    {
        _ = kind;
        var package = await Pkg(new GraphicsShowDocument { Playlist = [incoming, Row("other", "Other")] });
        var target = new GraphicsShowDocument { Playlist = [existing] };

        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        Assert.Empty(plan.Blocking);
        var item = Item(plan, $"row:{incoming.Id}");
        Assert.Equal("same-graphic", item.Status);
        Assert.Equal(["replace", "skip"], item.Allowed);
        Assert.Equal("skip", item.Choice);
        var note = GraphicsShowFileWords.OneRowDrivesGraphic(incoming.Name, what, existing.Name);
        Assert.Contains(note, plan.Notes);
        var skipped = Apply(plan);
        Assert.Null(GraphicsPlaylistRules.Refusal(skipped.Playlist));
        Assert.Equal([existing.Id, "other"], skipped.Playlist.Select(r => r.Id));

        // Add is never allowed: it would put two rows on one graphic.
        var added = GraphicsShowImportPlanner.Plan(package, Target(target), new GraphicsShowImportChoices { Items = new Dictionary<string, string> { [$"row:{incoming.Id}"] = "add" } });
        Assert.Contains(note, added.Blocking);
        Assert.Null(added.Result);

        // Replace takes the existing row's place and id.
        var replaced = GraphicsShowImportPlanner.Plan(package, Target(target), new GraphicsShowImportChoices { Items = new Dictionary<string, string> { [$"row:{incoming.Id}"] = "replace" } });
        Assert.Empty(replaced.Blocking);
        var result = Apply(replaced);
        Assert.Null(GraphicsPlaylistRules.Refusal(result.Playlist));
        Assert.Equal(incoming.Name, result.Playlist.Single(r => r.Id == existing.Id).Name);
        Assert.Equal(2, result.Playlist.Count);
    }

    // Owner bug 2026-11-30: a Title row that happens to be called "Tile names" must never replace (and so convert) the Tile names row.
    [Fact]
    public async Task AnIncomingRowOfAnotherKindNamedLikeTheTileNamesRowArrivesAsNewAndNeverReplacesIt()
    {
        var package = await Pkg(new GraphicsShowDocument { Playlist = [Row("tile-names", "Tile names") with { Kind = GraphicsPlaylistRow.Title }] });
        var target = new GraphicsShowDocument { Playlist = [TileNames("tile-names", "Tile names")] };
        var plan = GraphicsShowImportPlanner.Plan(package, Target(target), null);
        var item = Item(plan, "row:tile-names");
        Assert.Equal("new", item.Status);
        Assert.DoesNotContain("replace", item.Allowed);
        var result = Apply(plan);
        Assert.Equal(GraphicsPlaylistRow.TileNames, result.Playlist.Single(r => r.Id == "tile-names").Kind);
        Assert.Equal(2, result.Playlist.Count);
    }

    [Theory]
    [MemberData(nameof(OneOfAKind))]
    public async Task TwoIncomingRowsForOneGraphicRefuseTheSecond(string kind, GraphicsPlaylistRow first, GraphicsPlaylistRow second, string what)
    {
        _ = kind;
        // Such a pair reaches a file only from an older build or a hand edit; it must still never import both.
        var plan = GraphicsShowImportPlanner.Plan(await Pkg(new GraphicsShowDocument { Playlist = [first, second] }), Target(), null);
        Assert.Null(Item(plan, $"row:{first.Id}").Refusal);
        Assert.Equal(GraphicsShowFileWords.OneRowInImport(what), Item(plan, $"row:{second.Id}").Refusal);
        Assert.Equal([first.Id], Apply(plan).Playlist.Select(r => r.Id));
    }

    [Fact]
    public async Task SameCaptionRowTwiceIsSameContentAndOnlySkip()
    {
        var caption = Caption("captions", "Captions");
        var package = await Pkg(new GraphicsShowDocument { Playlist = [caption] });
        var plan = GraphicsShowImportPlanner.Plan(package, Target(new GraphicsShowDocument { Playlist = [caption with { Id = "cc" }] }), null);
        var item = Item(plan, "row:captions");
        Assert.Equal("same-content", item.Status);
        Assert.Equal(["skip"], item.Allowed);
        Assert.Equal(["cc"], Apply(plan).Playlist.Select(r => r.Id));
    }

    [Fact]
    public void PlaylistRulesNameEachBrokenRule()
    {
        Assert.Null(GraphicsPlaylistRules.Refusal([Caption("a", "A"), TileNames("b", "B"), WebPage("c", "C", "s1"), WebPage("d", "D", "s2"), FeedRow("e", "E")]));
        Assert.StartsWith("The playlist has two Caption rows.", GraphicsPlaylistRules.Refusal([Caption("a", "A"), Caption("b", "B")]));
        Assert.StartsWith("The playlist has two Tile names rows.", GraphicsPlaylistRules.Refusal([TileNames("a", "A"), TileNames("b", "B")]));
        Assert.StartsWith("Two Web page rows use the same browser source.", GraphicsPlaylistRules.Refusal([WebPage("a", "A", "s"), WebPage("b", "B", "s")]));
        Assert.Equal("Two playlist rows carry the same feed.", GraphicsPlaylistRules.Refusal([FeedRow("a", "A"), FeedRow("b", "B")]));
    }
}
