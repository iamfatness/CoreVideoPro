using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>W3 Task 3.4: the linked full and compact Tile names designs. Open, switch, save to the row; every place that collects a row's
/// templates (reinstall after a core restart, Delete's "Used by", library eviction, export and import) includes the compact pin.</summary>
public sealed class GraphicsTileNamesDesignsTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-tile-designs-" + Guid.NewGuid().ToString("N"));
    private readonly List<(string Action, JsonElement Body)> _sent = [];
    private readonly Dictionary<string, long> _bytes = new(StringComparer.Ordinal) { ["full"] = 1_000_000, ["compact"] = 500_000 };
    private int _hex;
    private static readonly string[] BuiltIns = ["compact-solid", "minimal-accent", "broadcast", "centered-title", "corner-logo", "clock-panel"];
    private static readonly string[] Packs = ["news-signal-tile-name", "news-signal-tile-name-compact"];
    private NativeGraphicsState _state;
    private readonly GraphicsWorkspaceSession _session;
    private readonly GraphicsWorkspaceLibrary _library;
    private readonly GraphicsDesignService service;
    private readonly GraphicsDesignWorkflow _workflow;
    private readonly GraphicsTileNamesDesigns designs;

    public GraphicsTileNamesDesignsTests()
    {
        _state = new NativeGraphicsState {
            CoreEpoch = "core-a", SchemaVersion = 1,
            Templates = [.. BuiltIns.Select(id => Installed(JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1, name = id, family = id == "centered-title" ? "title" : "lower-third" }))),
                PackPlate("news-signal-tile-name", "full", 120, 1_362_108), PackPlate("news-signal-tile-name-compact", "compact", 50, 614_332)],
        };
        _session = new GraphicsWorkspaceSession(Invoke, Observe); _session.Observe(_state);
        _library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), _session);
        service = new GraphicsDesignService(_library, Invoke, Observe, (_, _) => Task.CompletedTask, () => DateTime.UtcNow, () => (++_hex).ToString("x6"));
        _workflow = new GraphicsDesignWorkflow(service, _session, _library, Observe);
        designs = new GraphicsTileNamesDesigns(service, _workflow, _session, _library, Observe);
        var row = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "news-signal-tile-name", TemplateVersion = 1, Slot = GraphicsSlots.TileNames };
        Assert.True(_library.SavePlaylistAsync([row]).GetAwaiter().GetResult(), _library.Status);
    }

    public void Dispose() { try { Directory.Delete(_directory, true); } catch { } }

    // ---- fake core -------------------------------------------------------------------------------
    private static JsonElement PlateManifest(string id, int version, string variant, double height, bool withName = true) => JsonSerializer.SerializeToElement(new {
        templateId = id, templateVersion = version, name = id, family = "lower-third",
        canvas = new { width = 1920, height = 1080 }, bounds = new { x = 0, y = 0, width = 600, height },
        fields = withName ? new object[] { new { id = "name", type = "string", required = true }, new { id = "title", type = "string" } } : [new { id = "title", type = "string" }],
        metadata = new { tileName = variant },
        layers = Array.Empty<object>() });

    private static NativeGraphicsTemplate PackPlate(string id, string variant, double height, long bytes) => Installed(PlateManifest(id, 1, variant, height)) with {
        TileName = variant, PlateAdmissionBytes = bytes, BuiltIn = true, Pack = new NativeGraphicsTemplatePack { Id = "news-signal", Name = "News Signal" } };

    private static NativeGraphicsTemplate Installed(JsonElement definition, string packageRoot = "") => new() {
        TemplateId = definition.GetProperty("templateId").GetString()!, TemplateVersion = definition.GetProperty("templateVersion").GetInt32(),
        Name = definition.TryGetProperty("name", out var name) ? name.GetString()! : "", Family = definition.TryGetProperty("family", out var family) ? family.GetString()! : "",
        Runtime = "declarative", ManifestHash = Hash(definition.GetRawText()), Definition = definition.Clone(), PackageRoot = packageRoot,
        Animations = GraphicsTemplateEditor.GraphicMotion(NativeGraphicsScratch.From(definition)) };
    private static string Hash(string text) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

    private NativeGraphicsState? Observe() => _state;
    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); _sent.Add((action, input));
        var requestId = input.TryGetProperty("requestId", out var r) ? r.GetString()! : "";
        switch (action) {
            case "graphics.template.install": {
                var definition = JsonDocument.Parse(input.GetProperty("manifest").GetString()!).RootElement.Clone();
                if (_state.Templates.Count >= 16) {
                    _state = _state with { TemplateInstalls = [.. _state.TemplateInstalls, new() { RequestId = requestId, ClientId = input.GetProperty("clientId").GetString()!, State = "failed", Reason = "template-library-capacity" }] };
                    return Done(requestId, true, "template-install-queued");
                }
                var variant = definition.TryGetProperty("metadata", out var m) && m.TryGetProperty("tileName", out var t) ? t.GetString() ?? "" : "";
                var installed = Installed(definition, input.GetProperty("packageRoot").GetString()!) with { TileName = variant, PlateAdmissionBytes = _bytes.GetValueOrDefault(variant) };
                _state = _state with { Templates = [.. _state.Templates, installed], TemplateInstalls = [.. _state.TemplateInstalls, new() { RequestId = requestId, State = "installed" }] };
                return Done(requestId, true, "template-install-queued");
            }
            case "graphics.template.remove": {
                var id = input.GetProperty("templateId").GetString()!; var version = input.GetProperty("templateVersion").GetInt32();
                if (BuiltIns.Contains(id) || Packs.Contains(id)) return Done(requestId, false, "template-built-in");
                if (_state.Instances.Any(i => i.TemplateId == id && i.TemplateVersion == version)) return Done(requestId, false, "template-in-use");
                if (!_state.Templates.Any(x => x.TemplateId == id && x.TemplateVersion == version)) return Done(requestId, false, "template-not-found");
                _state = _state with { Templates = _state.Templates.Where(x => !(x.TemplateId == id && x.TemplateVersion == version)).ToArray() };
                return Done(requestId, true, "template-removed");
            }
        }
        return Done(requestId, true, "accepted");
    }
    private static Task<NativeGraphicsOperationResult> Done(string requestId, bool accepted, string reason) =>
        Task.FromResult(new NativeGraphicsOperationResult { RequestId = requestId, Accepted = accepted, Reason = reason });

    private IReadOnlyList<(string Action, JsonElement Body)> Sent => _sent;
    private GraphicsShowDocument Doc => _library.Document;
    private GraphicsPlaylistRow Row(string id) => Doc.Playlist.Single(r => r.Id == id);
    private GraphicsDesign Full => Doc.Designs.Single(d => d.TileName?.Variant == "full");
    private GraphicsDesign Compact => Doc.Designs.Single(d => d.TileName?.Variant == "compact");
    private bool IsInstalled(string id, int version) => _state.Templates.Any(t => t.TemplateId == id && t.TemplateVersion == version);
    private void RestartCore() => _state = _state with { CoreEpoch = "core-b", Templates = _state.Templates.Where(t => BuiltIns.Contains(t.TemplateId) || Packs.Contains(t.TemplateId)).ToArray(), TemplateInstalls = [], Instances = [] };

    /// <summary>Edit the open draft's template: rename it, or replace its fields.</summary>
    private void EditDraft(Action<JsonObject> change)
    {
        var draft = _session.Draft!;
        var manifest = JsonNode.Parse(_session.TemplateDocument!.Manifest)!.AsObject();
        change(manifest);
        _session.Edit(draft with { Scratch = NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(manifest)) });
        Assert.NotNull(_session.Draft!.Scratch);
    }

    // ---- open and switch -------------------------------------------------------------------------
    [Fact] public async Task OpenCreatesBothLinkedDesignsFromTheCurrentPackPairAndLeavesTheRowAlone()
    {
        var result = await designs.OpenAsync("tile-names");
        Assert.True(result.Ok, result.Message);
        var full = Doc.Designs.Single(d => d.TileName?.Variant == "full"); var compact = Doc.Designs.Single(d => d.TileName?.Variant == "compact");
        Assert.Equal(compact.DesignId, full.TileName!.PartnerDesignId); Assert.Equal(full.DesignId, compact.TileName!.PartnerDesignId);
        Assert.Equal("Tile names plate", full.Name); Assert.Equal("Tile names plate (compact)", compact.Name);
        Assert.Equal("full", full.Definition.GetProperty("metadata").GetProperty("tileName").GetString());
        Assert.Equal("compact", compact.Definition.GetProperty("metadata").GetProperty("tileName").GetString());
        Assert.Equal(50, compact.Definition.GetProperty("bounds").GetProperty("height").GetDouble()); // copied from the pack's compact plate
        Assert.Equal("news-signal-tile-name", Row("tile-names").TemplateId);   // unchanged until Save to Tile names
        Assert.Null(Row("tile-names").TileCompact);
        Assert.Equal(full.TemplateId, _session.Draft!.TemplateId);
        Assert.Equal("full", designs.CurrentVariant);
    }

    [Fact] public async Task OpenTwiceReusesThePair()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        var result = await designs.OpenAsync("tile-names", "compact");
        Assert.True(result.Ok, result.Message);
        Assert.Equal(2, Doc.Designs.Count);
        Assert.Equal("compact", designs.CurrentVariant);
        Assert.Equal(Compact.TemplateId, _session.Draft!.TemplateId);
    }

    [Fact] public async Task OpenRefusesARowThatIsNotTileNames()
    {
        var result = await designs.OpenAsync("nope");
        Assert.False(result.Ok);
        Assert.Empty(Doc.Designs);
    }

    [Fact] public async Task SwitchOpensThePartnerAndKeepsTheUnsavedEditsOfTheDesignLeft()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        EditDraft(m => m["name"] = "Edited full");
        var switched = await designs.SwitchAsync("compact");
        Assert.True(switched.Ok, switched.Message);
        Assert.Equal("compact", designs.CurrentVariant);
        Assert.True((await designs.SwitchAsync("full")).Ok);
        Assert.Equal("full", designs.CurrentVariant);
        Assert.Contains("Edited full", _session.Draft!.Scratch!.Manifest);
    }

    [Fact] public void CurrentVariantIsNullWithoutALinkedDraft() => Assert.Null(designs.CurrentVariant);

    // ---- save to the row -------------------------------------------------------------------------
    [Fact] public async Task SaveToRowPinsBothCurrentVersions()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        EditDraft(m => m["name"] = "Tile names plate v2");
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.True(result.Ok, result.Message);
        Assert.Equal(GraphicsTileNamesDesigns.SavedNotOnAir, result.Message);
        var row = Row("tile-names");
        Assert.Equal(GraphicsPlaylistRow.TileNames, row.Kind);
        Assert.Equal((Full.TemplateId, Full.TemplateVersion), (row.TemplateId, row.TemplateVersion));
        Assert.Equal(2, row.TemplateVersion);
        Assert.Equal(new GraphicsTemplateRef(Compact.TemplateId, Compact.TemplateVersion), row.TileCompact);
        Assert.Equal(GraphicsSlots.TileNames, row.Slot);
    }

    [Fact] public async Task SaveToRowWithoutEditsPinsThePairAsCreated()
    {
        Assert.True((await designs.OpenAsync("tile-names", "compact")).Ok);
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.True(result.Ok, result.Message);
        Assert.Equal((Full.TemplateId, 1), (Row("tile-names").TemplateId, Row("tile-names").TemplateVersion));
        Assert.Equal(new GraphicsTemplateRef(Compact.TemplateId, 1), Row("tile-names").TileCompact);
    }

    [Fact] public async Task SaveToRowRefusesABrokenContractAndRemovesTheInstalledVersion()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        EditDraft(m => m["fields"] = new JsonArray(new JsonObject { ["id"] = "title", ["type"] = "string" }));   // no "name" field
        var before = Doc; var fullId = Full.TemplateId;
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.False(result.Ok); Assert.StartsWith("Tile names: the plate needs a text variable called name", result.Message);
        Assert.Contains(Sent, c => c.Action == "graphics.template.remove" && c.Body.GetProperty("templateId").GetString() == fullId && c.Body.GetProperty("templateVersion").GetInt32() == 2);
        Assert.False(IsInstalled(fullId, 2));                                    // the just-installed version is gone
        Assert.Equal(before, Doc);                                               // nothing stored
        Assert.NotNull(_session.Draft!.Scratch);                                 // the edits stay in the Designer
    }

    [Fact] public async Task SaveToRowRefusesATooTallCompactPlate()
    {
        Assert.True((await designs.OpenAsync("tile-names", "compact")).Ok);
        EditDraft(m => m["bounds"]!["height"] = 80);
        var before = Doc;
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.False(result.Ok);
        Assert.StartsWith("Tile names: the compact plate is 80 px tall", result.Message);
        Assert.Equal(before, Doc);
    }

    [Fact] public async Task SaveToRowRefusesOverBudget()
    {
        _bytes["full"] = 3_000_000; _bytes["compact"] = 2_000_000;
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        EditDraft(m => m["name"] = "Heavy");
        var before = Doc;
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.False(result.Ok);
        // 16 x 5,000,000 B = 76.3 MiB (the brief's 75.4 is an arithmetic slip, as recorded by Task 3.3).
        Assert.StartsWith("Tile names: these plates would need 76.3 MiB", result.Message);
        Assert.Equal(before, Doc);
        Assert.Equal("news-signal-tile-name", Row("tile-names").TemplateId);
    }

    /// <summary>W3 Task 3.5 (coordinator carry-over): a plate the core has not measured (plateAdmissionBytes absent = 0) never passes the
    /// 64 MiB budget silently. Save refuses honestly and pins nothing, for either plate of the pair.</summary>
    [Theory, InlineData("full"), InlineData("compact")]
    public async Task SaveToRowRefusesAnUnmeasuredPlateAndPinsNothing(string unmeasured)
    {
        _bytes[unmeasured] = 0;
        Assert.True((await designs.OpenAsync("tile-names", unmeasured)).Ok);
        EditDraft(m => m["name"] = "Unmeasured");
        var before = Doc;
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.False(result.Ok);
        Assert.Equal("Tile names: the core has not measured this plate yet. Try Save again in a moment. Nothing was saved.", result.Message);
        Assert.Equal(before, Doc);
        Assert.Equal("news-signal-tile-name", Row("tile-names").TemplateId);
        Assert.Null(Row("tile-names").TileCompact);
    }

    /// <summary>W3 Task 3.7 (carry-over c): with no edits the workflow's own "No design changes to save." is an intermediate step; Save to
    /// Tile names answers once, with the final result only, so the Designer's status line never shows the Ok text before the refusal.</summary>
    [Fact] public async Task SaveToRowWithNoEditsAnswersOnlyTheFinalRefusal()
    {
        _bytes["full"] = 0;
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        Assert.Null(_session.Draft!.Scratch);
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.False(result.Ok);
        Assert.Equal("Tile names: the core has not measured this plate yet. Try Save again in a moment. Nothing was saved.", result.Message);
        Assert.DoesNotContain("No design changes", result.Message);
        Assert.Null(Row("tile-names").TileCompact);
    }

    [Fact] public async Task SaveToRowInstallsThePartnerFirstWhenTheCoreLacksIt()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        var compact = Compact;
        Assert.True(await service.ReleaseAsync(compact.TemplateId));                // nothing references it: the compact leaves the core
        Assert.False(IsInstalled(compact.TemplateId, 1));
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.True(result.Ok, result.Message);
        Assert.True(IsInstalled(compact.TemplateId, 1));
        Assert.Equal(new GraphicsTemplateRef(compact.TemplateId, 1), Row("tile-names").TileCompact);
    }

    [Fact] public async Task SaveToRowSendsNoProgramCommand()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        EditDraft(m => m["name"] = "v2");
        Assert.True((await designs.SaveToRowAsync("tile-names")).Ok);
        Assert.DoesNotContain(Sent, c => c.Body.GetRawText().Replace(" ", "").Contains("\"target\":\"program\""));
        Assert.DoesNotContain(Sent, c => c.Action is "graphics.group.trigger" or "graphics.instance.trigger" or "graphics.instance.update");
    }

    [Fact] public async Task SaveWhileOnAirSaysShowAgain()
    {
        _state = _state with { Instances = [new() { InstanceId = GraphicsPlayoutService.InstanceIdFor("tile-names", "zoom:1"), SlotGroup = "tile-names",
            TemplateId = "news-signal-tile-name", TemplateVersion = 1, ProgramTemplateVersion = 1, Revision = 3, ProgramRevision = 3, Visibility = "visible",
            Tile = new NativeGraphicsTile("news-signal-tile-name-compact", 1, "shown", "full", true) }] };
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.True(result.Ok, result.Message);
        Assert.Equal(GraphicsOperateWords.TileNamesLookShowAgain, result.Message);
        Assert.Equal(Full.TemplateId, Row("tile-names").TemplateId);
    }

    [Fact] public async Task SaveToRowRefusesWithoutALinkedDesignOpen()
    {
        var result = await designs.SaveToRowAsync("tile-names");
        Assert.False(result.Ok);
        Assert.Equal("news-signal-tile-name", Row("tile-names").TemplateId);
    }

    // ---- references include the compact pin ------------------------------------------------------
    private async Task PinPair()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        Assert.True((await designs.SaveToRowAsync("tile-names")).Ok);
    }

    [Fact] public async Task DeleteRefusesADesignPinnedAsTheTileNamesCompact()
    {
        await PinPair();
        var compactId = Compact.DesignId;
        Assert.Equal("This design is in the playlist. Used by: Tile names.", (await service.DeleteAsync(compactId)).Message);
        Assert.Equal(2, Doc.Designs.Count);
    }

    [Fact] public async Task DeleteOfAnUnpinnedLinkedDesignFreesItsPartnerInTheSameWrite()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        var compact = Compact; var fullId = Full.DesignId;
        var deleted = await service.DeleteAsync(compact.DesignId);
        Assert.True(deleted.Ok, deleted.Message);
        var reloaded = await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).LoadAsync();
        var left = Assert.Single(reloaded.Document.Designs);
        Assert.Equal(fullId, left.DesignId);
        Assert.Null(left.TileName);
    }

    [Fact] public async Task DuplicateOfALinkedDesignIsAFreeDesign()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        var copy = await service.DuplicateAsync(Full.DesignId, "Spare plate");
        Assert.True(copy.Ok, copy.Message);
        Assert.Null(copy.Design!.TileName);
        Assert.False(copy.Design.Definition.TryGetProperty("metadata", out var metadata) && metadata.TryGetProperty("tileName", out _));
        Assert.Single(Doc.Designs, d => d.TileName?.Variant == "full");
    }

    [Fact] public async Task EnsureInstalledReinstallsTheTileNamesCompactDesign()
    {
        await PinPair();
        var (full, compact) = (Full, Compact);
        RestartCore(); _sent.Clear();
        var result = await service.EnsureInstalledForPlaylistAsync();
        Assert.True(result.Ok, result.Message);
        var installs = Sent.Where(c => c.Action == "graphics.template.install").Select(c => JsonDocument.Parse(c.Body.GetProperty("manifest").GetString()!).RootElement.GetProperty("templateId").GetString()).ToArray();
        Assert.Contains(full.TemplateId, installs);
        Assert.Contains(compact.TemplateId, installs);
        Assert.True(IsInstalled(compact.TemplateId, compact.TemplateVersion));
    }

    [Fact] public async Task EvictionKeepsTheCompactPin()
    {
        await PinPair();
        var compact = Compact;
        Assert.True((await designs.OpenAsync("tile-names", "full")).Ok);        // the draft is the full design, not the compact
        Assert.Contains((compact.TemplateId, compact.TemplateVersion), GraphicsDesignEviction.InUse(Doc, _state));
        await GraphicsDesignEviction.EvictUnusedAsync(_library, _state,
            (action, body, ct) => { body["requestId"] = "evict"; return Invoke(action, JsonSerializer.Serialize(body), ct); }, (_, _) => Task.CompletedTask, CancellationToken.None);
        Assert.True(IsInstalled(compact.TemplateId, compact.TemplateVersion));
        Assert.Contains(Doc.Templates, t => t.TemplateId == compact.TemplateId && t.TemplateVersion == compact.TemplateVersion);   // the pin is kept in the document too
    }

    [Fact] public async Task DesignerSaveToPlaylistNeverRepinsTheTileNamesRow()
    {
        Assert.True((await designs.OpenAsync("tile-names")).Ok);
        EditDraft(m => m["name"] = "v2");
        var rows = Doc.Playlist;
        var result = await _workflow.SaveToPlaylistAsync();
        Assert.False(result.Ok);
        Assert.Contains("Save to Tile names", result.Message);
        Assert.Equal(rows, Doc.Playlist);
        Assert.Equal("news-signal-tile-name", Row("tile-names").TemplateId);
    }

    // ---- import never keeps a compact pin it cannot vouch for (review ruling 1) -----------------------
    private async Task<GraphicsShowPackage> ExportPair()
    {
        await PinPair();
        var context = new GraphicsShowExportContext(_state.Templates, [new NativeGraphicsPackStatus { Id = "news-signal", Version = "1.0.0", State = "ready" }],
            new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3", DateTimeOffset.UnixEpoch);
        var plan = GraphicsShowExport.Select(Doc, new GraphicsShowExportOptions("Show", null), context);
        Assert.Null(plan.Refusal);
        var path = Path.Combine(_directory, Guid.NewGuid().ToString("N")[..8] + ".cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        return await GraphicsShowPackageReader.ReadAsync(path);
    }

    private GraphicsShowImportPlan Import(GraphicsShowPackage package, GraphicsShowDocument target, IReadOnlyDictionary<string, string>? items = null) =>
        GraphicsShowImportPlanner.Plan(package, new GraphicsShowImportTarget(target, _state.Templates, new Dictionary<string, string>(), () => "fedcba", []),
            new GraphicsShowImportChoices { Items = items ?? new Dictionary<string, string>() });

    /// <summary>The imported Tile names row falls back to the pack's compact look, says so, and never blocks a later playlist save.</summary>
    private static void AssertCompactDropped(GraphicsShowImportPlan plan, string note = GraphicsShowFileWords.TileCompactNotImported)
    {
        Assert.Empty(plan.Blocking);
        var result = Assert.IsType<GraphicsShowDocument>(plan.Result);
        var row = result.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Null(row.TileCompact);
        Assert.True(row.IsValid);
        Assert.Contains(note, plan.Notes);
        Assert.Null(GraphicsTileNamesEdits.SaveRefusal(result.Playlist, result.Playlist.Select(r => r with { Hotkey = "F9" }).ToArray(), [], result.Designs));
    }

    [Fact] public async Task ImportSkippingASameContentUnlinkedCompactDropsThePinWithANote()
    {
        var package = await ExportPair();
        var unlinked = Compact with { TileName = null };       // same name and content, but no link (its partner was deleted)
        AssertCompactDropped(Import(package, new GraphicsShowDocument { Designs = [unlinked] }));
    }

    [Fact] public async Task ImportSkippingANewCompactDropsThePinWithANote()
    {
        var package = await ExportPair();
        var compactKey = "design:" + package.Content.Designs.Single(d => d.TileName?.Variant == "compact").DesignId;
        AssertCompactDropped(Import(package, new GraphicsShowDocument(), new Dictionary<string, string> { [compactKey] = "skip" }));
    }

    [Fact] public async Task ImportReplacingOnlyTheCompactDropsAnUnvouchedPinWithANote()
    {
        var package = await ExportPair();
        var full = Full with { TileName = null };              // same content: skipped, so the full is not written by the import
        var compact = Compact with { TileName = null, Definition = JsonSerializer.SerializeToElement(new { templateId = Compact.TemplateId, templateVersion = 1, family = "lower-third", marker = "older" }) };
        var compactKey = "design:" + package.Content.Designs.Single(d => d.TileName?.Variant == "compact").DesignId;
        AssertCompactDropped(Import(package, new GraphicsShowDocument { Designs = [full, compact] }, new Dictionary<string, string> { [compactKey] = "replace" }));
    }

    [Fact] public async Task ImportWithTheCompactDesignMissingFromTheFileDropsThePinWithANote()
    {
        var package = await ExportPair();
        var missing = package with { Content = package.Content with { Designs = package.Content.Designs.Where(d => d.TileName?.Variant != "compact").ToArray() } };
        AssertCompactDropped(Import(missing, new GraphicsShowDocument()), GraphicsShowFileWords.TileCompactMissing);
    }

    [Fact] public async Task ExportAndImportCarryTheCompactPinAndTheLink()
    {
        await PinPair();
        var context = new GraphicsShowExportContext(_state.Templates, [new NativeGraphicsPackStatus { Id = "news-signal", Version = "1.0.0", State = "ready" }],
            new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3", DateTimeOffset.UnixEpoch);
        var plan = GraphicsShowExport.Select(Doc, new GraphicsShowExportOptions("Show", null), context);
        Assert.Null(plan.Refusal);
        Assert.Equal(2, plan.Content.Designs.Count);
        Directory.CreateDirectory(_directory);
        var path = Path.Combine(_directory, "show.cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        var target = new GraphicsShowImportTarget(new GraphicsShowDocument(), _state.Templates, new Dictionary<string, string>(), () => "fedcba", []);
        var imported = GraphicsShowImportPlanner.Plan(package, target, null);
        Assert.Empty(imported.Blocking);
        var result = Assert.IsType<GraphicsShowDocument>(imported.Result);
        var row = result.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames);
        var full = result.Designs.Single(d => d.TileName?.Variant == "full"); var compact = result.Designs.Single(d => d.TileName?.Variant == "compact");
        Assert.Equal((full.TemplateId, full.TemplateVersion), (row.TemplateId, row.TemplateVersion));
        Assert.Equal(new GraphicsTemplateRef(compact.TemplateId, compact.TemplateVersion), row.TileCompact);
        Assert.Equal(compact.DesignId, full.TileName!.PartnerDesignId);
        Assert.Equal(full.DesignId, compact.TileName!.PartnerDesignId);
        Assert.True(row.IsValid);
        Assert.Null(GraphicsTileNamesEdits.SaveRefusal(result.Playlist, result.Playlist, [], result.Designs));
    }

    // ---- format version and the dropped-link note (3.6) ----------------------------------------------
    [Fact] public async Task TheFileCarryingThePairIsTheOneShippedFormat()
    {
        var package = await ExportPair();
        Assert.Equal(GraphicsShowPackageFormat.Version, package.Manifest.FormatVersion);
        Assert.Equal(1, GraphicsShowPackageFormat.Version);
    }

    [Fact] public async Task ImportingOnlyOnePlateOfThePairDropsTheLinkWithItsOwnNote()
    {
        var package = await ExportPair();
        var compactKey = "design:" + package.Content.Designs.Single(d => d.TileName?.Variant == "compact").DesignId;
        var plan = Import(package, new GraphicsShowDocument(), new Dictionary<string, string> { [compactKey] = "skip" });
        var result = Assert.IsType<GraphicsShowDocument>(plan.Result);
        var full = result.Designs.Single();
        Assert.Null(full.TileName);
        Assert.Contains(GraphicsShowFileWords.TileLinkNotImported(full.Name), plan.Notes);
    }

    [Fact] public async Task ImportingTheWholePairAddsNoLinkNote()
    {
        var plan = Import(await ExportPair(), new GraphicsShowDocument());
        Assert.DoesNotContain(plan.Notes, n => n.Contains("Tile names"));
    }
}
