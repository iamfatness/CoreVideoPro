using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsDesignServiceTests : IDisposable
{
    private const string LibraryFull = "The graphics library is full. Remove an unused design or graphic, then try again.";
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-designs-" + Guid.NewGuid().ToString("N"));
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private int _hex, _busyRemoves;
    private bool _coreDown, _cancelRemoves;
    private string? _refuseInstall, _failInstall;
    private GraphicsWorkspaceSession? _session;
    private static readonly string[] BuiltIns = ["compact-solid", "minimal-accent", "broadcast", "centered-title", "corner-logo", "clock-panel"];

    private NativeGraphicsState _state = new() {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = BuiltIns.Select(id => Installed(JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1, name = id, family = id == "centered-title" ? "title" : "lower-third" }))).ToArray()
    };

    private static NativeGraphicsTemplate Installed(JsonElement definition, string packageRoot = "") => new() {
        TemplateId = definition.GetProperty("templateId").GetString()!, TemplateVersion = definition.GetProperty("templateVersion").GetInt32(),
        Name = definition.TryGetProperty("name", out var name) ? name.GetString()! : "", Family = definition.TryGetProperty("family", out var family) ? family.GetString()! : "",
        Runtime = "declarative", ManifestHash = Hash(definition.GetRawText()), Definition = definition.Clone(), PackageRoot = packageRoot,
        Fields = GraphicsTemplateEditor.TemplateFields(NativeGraphicsScratch.From(definition)),
        Animations = GraphicsTemplateEditor.GraphicMotion(NativeGraphicsScratch.From(definition)) };
    private static string Hash(string text) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

    private Action? _onObserve;
    private NativeGraphicsState? Observe() { _onObserve?.Invoke(); return _coreDown ? null : _state; }
    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); _commands.Add((action, input));
        var requestId = input.GetProperty("requestId").GetString()!;
        Assert.Equal(_state.CoreEpoch, input.GetProperty("coreEpoch").GetString());
        switch (action) {
            case "graphics.template.install": {
                var definition = JsonDocument.Parse(input.GetProperty("manifest").GetString()!).RootElement.Clone();
                if (_refuseInstall is { } refused) return Done(requestId, false, refused);
                if (_failInstall is { } failed) {
                    _state = _state with { TemplateInstalls = [.. _state.TemplateInstalls, new() { RequestId = requestId, State = "failed", Reason = failed }] };
                    return Done(requestId, true, "template-install-queued");
                }
                if (_state.Templates.Count >= 16) {
                    _state = _state with { TemplateInstalls = [.. _state.TemplateInstalls, new() { RequestId = requestId, ClientId = input.GetProperty("clientId").GetString()!, State = "failed", Reason = "template-library-capacity" }] };
                } else {
                    _state = _state with { Templates = [.. _state.Templates, Installed(definition, input.GetProperty("packageRoot").GetString()!)],
                        TemplateInstalls = [.. _state.TemplateInstalls, new() { RequestId = requestId, State = "installed" }] };
                }
                return Done(requestId, true, "template-install-queued");
            }
            case "graphics.template.remove": {
                var id = input.GetProperty("templateId").GetString()!; var version = input.GetProperty("templateVersion").GetInt32();
                if (_cancelRemoves) throw new OperationCanceledException();
                if (_busyRemoves > 0) { _busyRemoves--; return Done(requestId, false, "template-library-busy"); }
                if (BuiltIns.Contains(id)) return Done(requestId, false, "template-built-in");
                if (_state.Instances.Any(i => i.TemplateId == id && i.TemplateVersion == version)) return Done(requestId, false, "template-in-use");
                if (!_state.Templates.Any(t => t.TemplateId == id && t.TemplateVersion == version)) return Done(requestId, false, "template-not-found");
                _state = _state with { Templates = _state.Templates.Where(t => !(t.TemplateId == id && t.TemplateVersion == version)).ToArray() };
                return Done(requestId, true, "template-removed");
            }
        }
        return Done(requestId, true, "accepted");
    }
    private static Task<NativeGraphicsOperationResult> Done(string requestId, bool accepted, string reason) =>
        Task.FromResult(new NativeGraphicsOperationResult { RequestId = requestId, Accepted = accepted, Reason = reason });

    private (GraphicsWorkspaceLibrary Library, GraphicsDesignService Service) Build()
    {
        _session = new GraphicsWorkspaceSession(Invoke, Observe); _session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), _session);
        return (library, new GraphicsDesignService(library, Invoke, Observe, (_, _) => Task.CompletedTask, () => DateTime.UtcNow, () => (++_hex).ToString("x6")));
    }
    private IEnumerable<JsonElement> Bodies(string action) => _commands.Where(c => c.Action == action).Select(c => c.Body);
    private bool IsInstalled(string id, int version) => _state.Templates.Any(t => t.TemplateId == id && t.TemplateVersion == version);
    private static NativeGraphicsScratch Edited(GraphicsDesign design, string heading)
    {
        var manifest = JsonNode.Parse(design.Definition.GetRawText())!.AsObject(); manifest["name"] = heading;
        return NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(manifest));
    }
    private async Task PinToPlaylist(GraphicsWorkspaceLibrary library, GraphicsDesign design, string rowName = "Guest name")
    {
        _session!.Observe(_state);
        var row = new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = rowName, TemplateId = design.TemplateId, TemplateVersion = design.TemplateVersion };
        Assert.True(await library.SavePlaylistAsync([row]), library.Status);
    }
    private void RestartCore() => _state = _state with { CoreEpoch = "core-b", Templates = _state.Templates.Where(t => BuiltIns.Contains(t.TemplateId)).ToArray(), TemplateInstalls = [], Instances = [] };

    [Fact]
    public async Task LocalDataDesignSavesInitialRowsAndReinstallsThePinnedTable()
    {
        var (library, service) = Build();
        var workflow = new GraphicsDesignWorkflow(service, _session!, library, Observe);
        var data = GraphicsLocalData.Parse("id,player,score\na,Ada,9\nb,Bob,12", "csv", "id");
        var source = new GraphicsDataSource("scores", "Scores", 1, DateTimeOffset.UtcNow, data);
        var binding = new GraphicsDataBinding("scores", "id", ["player", "score"], "score", 4, 1);
        var created = await workflow.CreateDataTableAsync("Scores", source, binding);
        Assert.True(created.Ok, created.Message);
        Assert.Contains("Bob", _session!.Draft!.Fields.GetProperty("table-row-1").GetString());
        var saved = await workflow.SaveToPlaylistAsync();
        Assert.True(saved.Ok, saved.Message);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal(1, row.DataBinding!.Revision);
        Assert.Contains("Bob", row.Fields["table-row-1"].GetString());
        RestartCore();
        var reinstalled = await service.EnsureInstalledForPlaylistAsync();
        Assert.True(reinstalled.Ok, reinstalled.Message);
        Assert.True(IsInstalled(row.TemplateId, row.TemplateVersion));
    }

    [Fact] public async Task CreateBlankStoresADesignAndInstallsVersionOne()
    {
        var (library, service) = Build();
        var result = await service.CreateBlankAsync("lower-third", "Guest strap");
        Assert.True(result.Ok, result.Message);
        var design = Assert.Single(library.Document.Designs);
        Assert.StartsWith("design-guest-strap-", design.TemplateId);
        Assert.True(GraphicsDesignIds.IsDesignTemplateId(design.TemplateId));
        Assert.Equal(("Guest strap", "lower-third", 1), (design.Name, design.Family, design.TemplateVersion));
        Assert.Equal(design.TemplateId, design.Definition.GetProperty("templateId").GetString());
        Assert.True(IsInstalled(design.TemplateId, 1));
        Assert.Equal(design.TemplateId, result.Template?.TemplateId);
        var reloaded = await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).LoadAsync();
        Assert.Equal(design.DesignId, Assert.Single(reloaded.Document.Designs).DesignId);
    }

    [Fact]
    public async Task SavingAnEditedCrawlToItsRowUpdatesTheBindingAndKeepsLiveFollow()
    {
        var (library, _, workflow) = BuildWorkflow();
        var data = GraphicsLocalData.Parse("item\nAudience questions are open", "csv", null);
        var source = new GraphicsDataSource("headlines", "Headlines", 1, DateTimeOffset.UtcNow, data);
        var binding = new GraphicsDataBinding("headlines", null, ["item"], null, 8, 1) { Crawl = new() };
        var created = await workflow.CreateDataTableAsync("Headlines", source, binding);
        Assert.True(created.Ok, created.Message);
        var first = await workflow.SaveToPlaylistAsync();
        Assert.True(first.Ok, first.Message);
        var row = Assert.Single(library.Document.Playlist);
        // A show import may have remapped the dataset ID on the row, while the template still has the original ID.
        var remapped = await library.SaveLocalDataAsync("headlines-copy", "Imported headlines", data);
        Assert.NotNull(remapped);
        row = row with { DataBinding = row.DataBinding! with { SourceId = remapped.Id, LiveFollow = true } };
        Assert.True(await library.SavePlaylistAsync([row]), library.Status);
        _session!.BrowseRow(first.Template!, row);
        _session.EditTemplate(d => GraphicsTemplateEditor.Set(d, "data-crawl", "mode", JsonSerializer.SerializeToElement("single")));
        var saved = await workflow.SaveToPlaylistAsync(row.Id);
        Assert.True(saved.Ok, saved.Message);
        var updated = Assert.Single(library.Document.Playlist).DataBinding!;
        Assert.Equal("single", updated.Crawl!.Mode);
        Assert.True(updated.LiveFollow);
        Assert.Equal(remapped.Id, updated.SourceId);
        Assert.Equal(row.DataBinding.Revision, updated.Revision);
    }

    [Fact]
    public async Task SavingTheQuestionCardAfterTheQueueAdvancesKeepsTheNewCopy()
    {
        var (library, _, workflow) = BuildWorkflow();
        var look = InstallLook("look-question", "lower-third");
        var queue = new GraphicsQuestionQueue { CurrentId = "first", Items = [
            new() { Id = "first", Text = "First question?", Asker = "Ada" },
            new() { Id = "next", Text = "Next question?" }] };
        GraphicsPlaylistRow Question(GraphicsQuestionQueue q) => new() {
            Id = "questions", Name = "Audience questions", Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed,
            TemplateId = look.TemplateId, TemplateVersion = look.TemplateVersion, Questions = q,
            Fields = GraphicsPlayoutService.QuestionFields(q.Current!.Text, q.Current.Asker ?? "")
                .ToDictionary(p => p.Key, p => JsonSerializer.SerializeToElement(p.Value))
        };
        var row = Question(queue);
        Assert.True(await library.SavePlaylistAsync([row]), library.Status);
        _session!.Observe(_state);
        _session.BrowseRow(look, row);
        _session.EditTemplate(d => GraphicsTemplateEditor.ResizeGraphic(d, 1320, 280));
        var advanced = Question(queue with { CurrentId = "next" });
        Assert.True(await library.SavePlaylistAsync([advanced]), library.Status);

        var saved = await workflow.SaveToPlaylistAsync(row.Id);
        Assert.True(saved.Ok, saved.Message);
        var updated = Assert.Single(library.Document.Playlist);
        Assert.Equal("next", updated.Questions!.CurrentId);
        Assert.Equal("Next question?", updated.Fields["name"].GetString());
        Assert.Equal("", updated.Fields["title"].GetString());
    }

    [Fact] public async Task CreateFromCopiesABuiltInUnderANewIdAndLeavesTheBuiltInAlone()
    {
        var (library, service) = Build();
        var before = _state.Templates.Single(t => t.TemplateId == "centered-title");
        var result = await service.CreateFromAsync("centered-title", 1, "Show title");
        Assert.True(result.Ok, result.Message);
        var design = Assert.Single(library.Document.Designs);
        Assert.NotEqual("centered-title", design.TemplateId);
        Assert.True(GraphicsDesignIds.IsDesignTemplateId(design.TemplateId));
        Assert.Equal("title", design.Family);
        Assert.Equal("Show title", design.Definition.GetProperty("name").GetString());
        Assert.Same(before, _state.Templates.Single(t => t.TemplateId == "centered-title"));
        Assert.Empty(Bodies("graphics.template.remove"));
        Assert.True(IsInstalled(design.TemplateId, 1));
    }

    [Fact] public async Task SaveRefusesADesignWhoseRoleStampIsPending()
    {
        // T14-I1: a first motion edit made before the preview reported layer roles must not be saved as a legacy
        // design (layer motion, no roles), which would silently lose the show's pack motion.
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var layer = GraphicsTemplateEditor.Layers(NativeGraphicsScratch.From(design.Definition))[0].Id;
        var pending = GraphicsTemplateEditor.SetLayerMotion(NativeGraphicsScratch.From(design.Definition), layer, "in", GraphicsMotionModel.DefaultFor("push"));
        var refused = await service.SaveAsync(design.DesignId, pending);
        Assert.False(refused.Ok);
        Assert.Equal(GraphicsDesignService.RolesPendingMessage, refused.Message);
        Assert.Equal(1, Assert.Single(library.Document.Designs).TemplateVersion);
        Assert.False(IsInstalled(design.TemplateId, 2));
        var layout = new NativeGraphicsLayout { Nodes = [new() { Id = layer, Role = "plate", RoleInferred = true }] };
        var saved = await service.SaveAsync(design.DesignId, GraphicsTemplateEditor.CompletePendingRoles(pending, layout));
        Assert.True(saved.Ok, saved.Message);
        Assert.Equal("plate", Assert.Single(library.Document.Designs).Definition.GetProperty("layers")[0].GetProperty("role").GetString());
    }

    [Fact] public async Task SaveInstallsTheNextVersionStoresItAndRemovesTheUnusedOldVersion()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        var saved = await service.SaveAsync(design.DesignId, Edited(design, "Opening title v2"));
        Assert.True(saved.Ok, saved.Message);
        var stored = Assert.Single(library.Document.Designs);
        Assert.Equal(2, stored.TemplateVersion);
        Assert.Equal(2, stored.Definition.GetProperty("templateVersion").GetInt32());
        Assert.Equal("Opening title v2", stored.Definition.GetProperty("name").GetString());
        Assert.True(IsInstalled(design.TemplateId, 2));
        Assert.False(IsInstalled(design.TemplateId, 1));
        Assert.Equal(1, Assert.Single(Bodies("graphics.template.remove")).GetProperty("templateVersion").GetInt32());
    }

    [Fact] public async Task SaveKeepsTheOldVersionWhileAPlaylistRowPinsIt()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        await PinToPlaylist(library, design);
        Assert.True((await service.SaveAsync(design.DesignId, Edited(design, "v2"))).Ok);
        Assert.True(IsInstalled(design.TemplateId, 1));
        Assert.True(IsInstalled(design.TemplateId, 2));
        Assert.Empty(Bodies("graphics.template.remove"));
        Assert.Equal(1, library.Document.Playlist.Single().TemplateVersion);
    }

    [Fact] public async Task SaveKeepsAVersionALiveInstanceOrSavedCueStillUses()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("bug", "Corner bug")).Design!;
        _state = _state with { Instances = [new() { InstanceId = "graphic-a", TemplateId = design.TemplateId, TemplateVersion = 1, Revision = 1 }] };
        Assert.True((await service.SaveAsync(design.DesignId, Edited(design, "v2"))).Ok);
        Assert.True(IsInstalled(design.TemplateId, 1));
        Assert.Empty(Bodies("graphics.template.remove"));
    }

    [Fact] public async Task SaveRetriesARemovalWhileTheLibraryIsBusy()
    {
        var (_, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        _busyRemoves = 2;
        Assert.True((await service.SaveAsync(design.DesignId, Edited(design, "v2"))).Ok);
        Assert.False(IsInstalled(design.TemplateId, 1));
        Assert.Equal(3, Bodies("graphics.template.remove").Count());
    }

    [Fact] public async Task SaveWithARefusingAcceptRemovesTheInstalledVersionAndStoresNothing()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var before = library.Document;
        NativeGraphicsTemplate? judged = null;
        var saved = await service.SaveAsync(design.DesignId, Edited(design, "v2"), accept: template => { judged = template; return "Not this one."; });
        Assert.False(saved.Ok);
        Assert.Equal("Not this one.", saved.Message);
        Assert.Equal((design.TemplateId, 2), (judged!.TemplateId, judged.TemplateVersion));
        Assert.False(IsInstalled(design.TemplateId, 2));
        Assert.True(IsInstalled(design.TemplateId, 1));
        Assert.Equal(2, Assert.Single(Bodies("graphics.template.remove")).GetProperty("templateVersion").GetInt32());
        Assert.Same(before, library.Document);
    }

    [Fact] public async Task SaveWithAnAcceptingAcceptStoresAsBefore()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var saved = await service.SaveAsync(design.DesignId, Edited(design, "v2"), accept: _ => null);
        Assert.True(saved.Ok, saved.Message);
        Assert.Equal(2, Assert.Single(library.Document.Designs).TemplateVersion);
    }

    [Fact] public async Task DeleteIsRefusedWithTheRowNamesWhileAPlaylistRowPinsTheDesign()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        await PinToPlaylist(library, design);
        var result = await service.DeleteAsync(design.DesignId);
        Assert.False(result.Ok);
        Assert.Contains("Used by: Guest name", result.Message);
        Assert.Single(library.Document.Designs);
        Assert.True(IsInstalled(design.TemplateId, 1));
        Assert.Empty(Bodies("graphics.template.remove"));
    }

    [Fact] public async Task DeleteRemovesEveryInstalledVersionAndTheDesign()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        _state = _state with { Instances = [new() { InstanceId = "graphic-a", TemplateId = design.TemplateId, TemplateVersion = 1, Revision = 1 }] };
        Assert.True((await service.SaveAsync(design.DesignId, Edited(design, "v2"))).Ok);
        _state = _state with { Instances = [] };
        var result = await service.DeleteAsync(design.DesignId);
        Assert.True(result.Ok, result.Message);
        Assert.Empty(library.Document.Designs);
        Assert.False(IsInstalled(design.TemplateId, 1));
        Assert.False(IsInstalled(design.TemplateId, 2));
    }

    [Fact] public async Task OpenInstallsTheCurrentVersionWhenTheCoreDoesNotHaveIt()
    {
        var (_, service) = Build();
        var design = (await service.CreateBlankAsync("full-screen", "Holding slate")).Design!;
        RestartCore();
        Assert.False(IsInstalled(design.TemplateId, 1));
        _commands.Clear();
        var opened = await service.OpenAsync(design.DesignId);
        Assert.True(opened.Ok, opened.Message);
        Assert.Equal((design.TemplateId, 1), (opened.Template!.TemplateId, opened.Template.TemplateVersion));
        Assert.True(IsInstalled(design.TemplateId, 1));
        _commands.Clear();
        Assert.True((await service.OpenAsync(design.DesignId)).Ok);
        Assert.Empty(Bodies("graphics.template.install"));
    }

    [Fact] public async Task ACapacityRefusalSurfacesTheLibraryFullMessage()
    {
        var (library, service) = Build();
        _state = _state with { Templates = [.. _state.Templates, .. Enumerable.Range(1, 10).Select(n => Installed(JsonSerializer.SerializeToElement(new { templateId = "look-" + n, templateVersion = 1 })))] };
        var result = await service.CreateBlankAsync("lower-third", "One too many");
        Assert.False(result.Ok);
        Assert.Equal(LibraryFull, result.Message);
        Assert.Empty(library.Document.Designs);
    }

    /// <summary>Fix round 2: the core's refusal codes reach the operator as sentences, whether the core refuses the request at once or the
    /// install fails after it was queued.</summary>
    [Theory]
    [InlineData("template-import-busy", null, "The graphics engine is busy. Try again in a moment.")]
    [InlineData("template-manifest-size", null, "This design is too large to install (the graphics engine takes up to 256 KB per design). Remove layers or images, then try again.")]
    [InlineData(null, "template-version-immutable", "A different copy of this design version is already installed. Save the design again to make a new version.")]
    [InlineData(null, "template-layer-limit", "The design has a setting the graphics engine cannot draw (code: template-layer-limit). Undo the last change, then save again.")]
    public async Task AnInstallRefusalReadsAsASentence(string? refuse, string? fail, string expected)
    {
        var (library, service) = Build();
        _refuseInstall = refuse; _failInstall = fail;
        var result = await service.CreateBlankAsync("lower-third", "Refused");
        Assert.False(result.Ok);
        Assert.Equal(expected, result.Message);
        Assert.Empty(library.Document.Designs);
    }

    [Fact] public async Task EnsureInstalledForPlaylistInstallsOnlyPinnedDesigns()
    {
        var (library, service) = Build();
        var pinned = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var unused = (await service.CreateBlankAsync("title", "Unused title")).Design!;
        await PinToPlaylist(library, pinned);
        RestartCore(); _commands.Clear();
        await service.EnsureInstalledForPlaylistAsync();
        Assert.True(IsInstalled(pinned.TemplateId, 1));
        Assert.False(IsInstalled(unused.TemplateId, 1));
        Assert.Single(Bodies("graphics.template.install"));
    }

    [Fact] public async Task DuplicateMakesANewDesignWithTheSameDefinition()
    {
        var (library, service) = Build();
        var original = (await service.CreateBlankAsync("bug", "Corner bug")).Design!;
        var copy = await service.DuplicateAsync(original.DesignId, "Corner bug copy");
        Assert.True(copy.Ok, copy.Message);
        Assert.Equal(2, library.Document.Designs.Count);
        Assert.NotEqual(original.DesignId, copy.Design!.DesignId);
        Assert.NotEqual(original.TemplateId, copy.Design.TemplateId);
        Assert.Equal(copy.Design.TemplateId, copy.Design.Definition.GetProperty("templateId").GetString());
        Assert.Equal(original.Definition.GetProperty("layers").GetRawText(), copy.Design.Definition.GetProperty("layers").GetRawText());
    }

    [Fact] public async Task OtherLibrarySavesKeepTheDesigns()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        Assert.True(await library.SaveShotLayoutsAsync([]), library.Status);
        Assert.Equal(design.DesignId, Assert.Single(library.Document.Designs).DesignId);
    }

    [Fact] public void TemplateRemovePassesTheGateway()
    {
        var observed = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "test-core" };
        static string Request(string extra) => "{\"schemaVersion\":1,\"requestId\":\"remove-one\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"" + extra + "}";
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.template.remove", Request(",\"templateId\":\"design-strap-a1b2c3\",\"templateVersion\":2"), observed, out var command, out _, out var error), error);
        Assert.Equal("graphics-template-remove", command!.Type);
        Assert.Contains("graphics.template.remove", GraphicsCommandRequest.Actions);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.remove", Request(",\"templateId\":\"design-strap-a1b2c3\""), observed, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.remove", Request(",\"templateId\":\"design-strap-a1b2c3\",\"templateVersion\":0"), observed, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.remove", Request(",\"templateVersion\":2"), observed, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.remove", Request(",\"templateId\":\"Bad Id\",\"templateVersion\":2"), observed, out _, out _, out _));
    }

    [Fact] public async Task ACoreRestartAfterTheNewVersionIsStoredStillReportsTheSaveAsDone()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        _onObserve = () => {
            if (library.Document.Designs.Any(d => d.TemplateVersion == 2)) { _state = _state with { CoreEpoch = "core-b" }; _onObserve = null; }
        };
        var saved = await service.SaveAsync(design.DesignId, Edited(design, "v2"));
        Assert.True(saved.Ok, saved.Message);
        Assert.Contains("restarted", saved.Message);
        Assert.Equal(2, Assert.Single(library.Document.Designs).TemplateVersion);
        Assert.Equal(2, saved.Design!.TemplateVersion);
    }

    [Fact] public async Task OpenReinstallsWithThePinnedPackageRoot()
    {
        var (library, service) = Build();
        _state = _state with { Templates = [.. _state.Templates, Installed(JsonSerializer.SerializeToElement(new { templateId = "package-look", templateVersion = 1, name = "Package look", family = "lower-third" }), @"D:\looks\package")] };
        var design = (await service.CreateFromAsync("package-look", 1, "Package strap")).Design!;
        await PinToPlaylist(library, design);
        Assert.Equal(@"D:\looks\package", library.Document.Templates.Single(t => t.TemplateId == design.TemplateId).PackageRoot);
        RestartCore(); _commands.Clear();
        Assert.True((await service.OpenAsync(design.DesignId)).Ok);
        Assert.Equal(@"D:\looks\package", Assert.Single(Bodies("graphics.template.install")).GetProperty("packageRoot").GetString());
    }

    [Fact] public async Task SaveRefusesAMalformedDraftInsteadOfThrowing()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        var result = await service.SaveAsync(design.DesignId, new NativeGraphicsScratch("{not json", "x"));
        Assert.False(result.Ok);
        Assert.Equal("The design is not a valid template.", result.Message);
        Assert.Equal(1, Assert.Single(library.Document.Designs).TemplateVersion);
    }

    // ---- GraphicsDesignWorkflow (operator steps over the service and the private draft) ----
    private (GraphicsWorkspaceLibrary Library, GraphicsDesignService Service, GraphicsDesignWorkflow Workflow) BuildWorkflow()
    {
        var (library, service) = Build();
        return (library, service, new GraphicsDesignWorkflow(service, _session!, library, Observe));
    }
    private NativeGraphicsTemplate InstallLook(string id, string kind)
    {
        var look = Installed(JsonSerializer.SerializeToElement(GraphicsDesignSeeds.Manifest(kind, id, 1, "Look " + kind)));
        _state = _state with { Templates = [.. _state.Templates, look] }; _session!.Observe(_state);
        return look;
    }
    private static NativeGraphicsTemplate Template(string id, int version, string family) => new() { TemplateId = id, TemplateVersion = version, Family = family, Name = id, Runtime = "declarative" };
    private static NativeGraphicsDraft Draft(string id, int version) => new(id, version, JsonSerializer.SerializeToElement(new { name = "Ada", title = "Host" }), LowerThirdAppearance.FromPreset(id), new());
    private static GraphicsDesign DesignOf(string id, string family) => new(id, "Guest strap", family, id, 2, JsonSerializer.SerializeToElement(new { templateId = id }), [], DateTimeOffset.UtcNow);

    [Fact] public void PlaylistRowForANewLowerThirdTakesTheNextFreeKeyFollowsSourcesAndPlaysOutAfterEightSeconds()
    {
        var rows = new[] { new GraphicsPlaylistRow { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F1", TemplateId = "corner-logo", TemplateVersion = 1 } };
        var row = GraphicsDesignWorkflow.PlaylistRow(DesignOf("design-strap-a1b2c3", "lower-third"), Template("design-strap-a1b2c3", 2, "lower-third"), Draft("design-strap-a1b2c3", 2), rows);
        Assert.Equal(("F2", GraphicsPlaylistRow.Guest, 8000, true, 2), (row.Hotkey, row.Kind, row.PlayOutAfterMs, row.FollowSources, row.TemplateVersion));
        Assert.Equal("Guest strap", row.Name);
        var fullScreen = GraphicsDesignWorkflow.PlaylistRow(DesignOf("design-slate-a1b2c3", "title"), Template("design-slate-a1b2c3", 2, "title"), Draft("design-slate-a1b2c3", 2), rows);
        Assert.Equal((GraphicsPlaylistRow.Title, 0), (fullScreen.Kind, fullScreen.PlayOutAfterMs));
    }

    [Fact] public void PlaylistHotkeyIsTheRowsKeyOrTheNextFree()
    {
        var design = DesignOf("design-strap-a1b2c3", "lower-third");
        GraphicsPlaylistRow Row(string id, string key, string template) => new() { Id = id, Kind = GraphicsPlaylistRow.Title, Name = id, Hotkey = key, TemplateId = template, TemplateVersion = 1 };
        Assert.Equal("F3", GraphicsDesignWorkflow.PlaylistHotkey(design, [Row("logo", "F1", "corner-logo"), Row("strap", "F3", "design-strap-a1b2c3")]));
        Assert.Equal("F6", GraphicsDesignWorkflow.PlaylistHotkey(design, Enumerable.Range(1, 5).Select(n => Row("r" + n, "F" + n, "other-" + n)).ToArray()));
        Assert.Equal("", GraphicsDesignWorkflow.PlaylistHotkey(design, Enumerable.Range(1, 12).Select(n => Row("r" + n, "F" + n, "other-" + n)).ToArray()));
    }

    [Fact] public void PlaylistRowRepinsTheDesignsExistingRowAndKeepsItsKeyNameAndTiming()
    {
        var existing = new GraphicsPlaylistRow { Id = "strap", Kind = GraphicsPlaylistRow.Title, Name = "Opening strap", Hotkey = "F6", PlayOutAfterMs = 15000, TemplateId = "design-strap-a1b2c3", TemplateVersion = 1 };
        var rows = new[] { new GraphicsPlaylistRow { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F1", TemplateId = "corner-logo", TemplateVersion = 1 }, existing };
        var row = GraphicsDesignWorkflow.PlaylistRow(DesignOf("design-strap-a1b2c3", "lower-third"), Template("design-strap-a1b2c3", 2, "lower-third"), Draft("design-strap-a1b2c3", 2), rows);
        Assert.Equal(("strap", "Opening strap", "F6", 15000, false, 2), (row.Id, row.Name, row.Hotkey, row.PlayOutAfterMs, row.FollowSources, row.TemplateVersion));
    }

    [Fact] public async Task OpenMakesTheDesignThePrivateDraftAndSaysSo()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var opened = 0; workflow.Opened += (_, _) => opened++;
        var result = await workflow.OpenAsync(design.DesignId);
        Assert.True(result.Ok, result.Message);
        Assert.Equal((design.TemplateId, 1), (_session!.Draft!.TemplateId, _session.Draft.TemplateVersion));
        Assert.Equal(1, opened);
        Assert.Same(design.DesignId, workflow.DesignFor(_session.Draft)!.DesignId);
    }

    [Fact] public async Task DesignForRowFindsTheRowsDesign()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var designRow = new GraphicsPlaylistRow { Id = "strap", Kind = GraphicsPlaylistRow.Guest, Name = "Strap", TemplateId = design.TemplateId, TemplateVersion = 1 };
        var builtInRow = new GraphicsPlaylistRow { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", TemplateId = "corner-logo", TemplateVersion = 1 };
        Assert.Equal(design.DesignId, workflow.DesignForRow(designRow)?.DesignId);
        Assert.Null(workflow.DesignForRow(builtInRow));
    }

    [Fact] public async Task IsEditingOnlyWhenTheDraftIsTheDesignsCurrentVersion()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        Assert.False(workflow.IsEditing(design));
        Assert.True((await workflow.OpenAsync(design.DesignId)).Ok);
        Assert.True(workflow.IsEditing(design));
        Assert.False(workflow.IsEditing(design with { TemplateVersion = 2 })); // an older version is not the design
    }

    [Fact] public async Task OpenInDesignerKeepsTheDraftWhenTheDesignIsAlreadyOpenAndNeedsNoCore()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        Assert.True((await workflow.OpenAsync(design.DesignId)).Ok);
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        var opened = 0; workflow.Opened += (_, _) => opened++;
        _coreDown = true;
        var result = await workflow.OpenInDesignerAsync(design);
        Assert.True(result.Ok, result.Message);
        Assert.Equal(1, opened); // the Designer is shown
        Assert.Contains("\"location\"", _session.Draft!.Scratch!.Manifest); // unsaved edits kept
    }

    [Fact] public async Task OpeningTheLibraryFromARowRestoresItsOwnDraftWithoutAConnectedCore()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        Assert.True((await workflow.OpenAsync(design.DesignId)).Ok);
        var template = _session!.Template!;
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "libraryfield", "text", 40));
        var libraryDraft = _session.Draft;
        var row = new GraphicsPlaylistRow { Id = "guest", TemplateId = template.TemplateId, TemplateVersion = template.TemplateVersion };
        _session.BrowseRow(template, row);
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "rowfield", "text", 40));
        var rowDraft = _session.Draft;
        Assert.NotEqual(libraryDraft!.Scratch!.Hash, rowDraft!.Scratch!.Hash);
        _coreDown = true;
        Assert.True((await workflow.OpenInDesignerAsync(design)).Ok);
        Assert.Same(libraryDraft, _session.Draft);
        _session.BrowseRow(template, row);
        Assert.Same(rowDraft, _session.Draft);
    }

    [Fact] public async Task OpenForRowOpensTheRowsDesignAndSaysWhyWhenItCannot()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var builtIn = new GraphicsPlaylistRow { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", TemplateId = "corner-logo", TemplateVersion = 1 };
        Assert.Null(await workflow.OpenForRowAsync(builtIn)); // not a design: the builder opens the row
        var row = new GraphicsPlaylistRow { Id = "strap", Kind = GraphicsPlaylistRow.Guest, Name = "Strap", TemplateId = design.TemplateId, TemplateVersion = 1 };
        _coreDown = true;
        var refused = await workflow.OpenForRowAsync(row);
        Assert.False(refused!.Ok);
        Assert.False(string.IsNullOrWhiteSpace(refused.Message));
        _coreDown = false;
        Assert.True((await workflow.OpenForRowAsync(row))!.Ok);
        Assert.True(workflow.IsEditing(design));
    }

    [Fact] public async Task ASecondOpenWhileOneIsRunningIsRefusedNotRunTwice()
    {
        var (_, service, workflow) = BuildWorkflow();
        var first = (await service.CreateBlankAsync("lower-third", "Guest strap")).Design!;
        var second = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        Task<GraphicsDesignResult>? nested = null;
        _onObserve = () => { if (nested is null) nested = workflow.OpenInDesignerAsync(second); };
        var result = await workflow.OpenInDesignerAsync(first);
        _onObserve = null;
        Assert.True(result.Ok, result.Message);
        var refused = await nested!;
        Assert.False(refused.Ok);
        Assert.Equal("Graphics is busy. Try Open design again in a moment.", refused.Message);
        Assert.True(workflow.IsEditing(first));
    }

    [Fact]
    public async Task ReshapingPreservesConcurrentRowPlacementUnlessTheOperatorMovedTheDraft()
    {
        var (library, _, workflow) = BuildWorkflow();
        var look = InstallLook("look-placement", "lower-third");
        var initial = new NativeGraphicsPlacement { Anchor = "lower-left", X = 10, Y = -20 };
        var row = new GraphicsPlaylistRow { Id = "placement", Name = "Placement", Kind = GraphicsPlaylistRow.Title,
            TemplateId = look.TemplateId, TemplateVersion = look.TemplateVersion, Placement = initial };
        Assert.True(await library.SavePlaylistAsync([row]));
        _session!.Observe(_state);
        _session.BrowseRow(look, row);
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "caption", "text", 40));
        var livePlacement = initial with { X = 150 };
        Assert.True(await library.SavePlaylistAsync([row with { Placement = livePlacement }]));
        var save = await workflow.SaveToPlaylistAsync(row.Id);
        Assert.True(save.Ok, save.Message);
        Assert.Equal(livePlacement, library.Document.Playlist.Single().Placement);

        var operatorPlacement = livePlacement with { X = 210, Scale = 1.2 };
        _session.SetPlacement(operatorPlacement);
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        save = await workflow.SaveToPlaylistAsync(row.Id);
        Assert.True(save.Ok, save.Message);
        Assert.Equal(operatorPlacement, library.Document.Playlist.Single().Placement);
        Assert.Equal(operatorPlacement, _session.Draft!.Placement);
    }

    [Fact]
    public async Task RetryingAFailedRowWriteKeepsTheMoveAndTheAlreadySavedDesignVersion()
    {
        var (library, service, workflow) = BuildWorkflow();
        var created = await service.CreateBlankAsync("lower-third", "Guest strap");
        var design = created.Design!;
        await PinToPlaylist(library, design);
        var row = library.Document.Playlist.Single();
        _session!.BrowseRow(created.Template!, row);
        var move = new NativeGraphicsPlacement { Anchor = "lower-center", X = 43, Y = -28 };
        _session.SetPlacement(move);
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "city", "text", 40));

        // Obstruct only the playlist write after the updated design has reopened. This is an
        // isolated fixture store. The already-written show is restored before retrying the save.
        var path = library.DocumentPath;
        void Obstruct(object? sender, EventArgs args)
        {
            if (_session.Draft?.TemplateVersion <= design.TemplateVersion) return;
            workflow.Opened -= Obstruct;
            File.Move(path, path + ".held");
            Directory.CreateDirectory(path);
        }
        workflow.Opened += Obstruct;
        var failed = await workflow.SaveToPlaylistAsync(row.Id);
        Assert.False(failed.Ok);
        Assert.True(Directory.Exists(path));
        Assert.Equal(row.TemplateVersion, library.Document.Playlist.Single().TemplateVersion);
        Assert.Equal(move, _session.Draft!.Placement);
        var savedVersion = _session.Draft.TemplateVersion;
        Assert.True(savedVersion > design.TemplateVersion);
        Directory.Delete(path);
        File.Move(path + ".held", path);

        var retried = await workflow.SaveToPlaylistAsync(row.Id);
        Assert.True(retried.Ok, retried.Message);
        var pinned = library.Document.Playlist.Single();
        Assert.Equal(move, pinned.Placement);
        Assert.Equal(savedVersion, pinned.TemplateVersion);
    }

    [Fact]
    public async Task SavingAnEditedQuestionPinsOnlyItsOriginalRowAndKeepsTheQuestionQueue()
    {
        var (library, _, workflow) = BuildWorkflow();
        var look = InstallLook("look-question", "lower-third");
        var placement = new NativeGraphicsPlacement { Anchor = "lower-center", Y = -40 };
        var question = new GraphicsPlaylistRow {
            Id = "audience", Name = "Audience question", Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed,
            TemplateId = look.TemplateId, TemplateVersion = look.TemplateVersion, Slot = "lower-third", Hotkey = "F3", Stack = true,
            Placement = placement, Questions = new() { Items = [new() { Id = "q-one", Text = "What changes in the second half?", Asker = "Sam" }] }
        };
        var other = question with { Id = "other", Name = "Other title", Hotkey = "", Feed = null, Questions = null };
        Assert.True(await library.SavePlaylistAsync([other, question]), library.Status);
        _session!.Observe(_state);
        _session.Browse(look);
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        var saved = await workflow.SaveToPlaylistAsync(question.Id);
        Assert.True(saved.Ok, saved.Message);
        Assert.Equal(2, library.Document.Playlist.Count);
        Assert.Equal(look.TemplateId, library.Document.Playlist[0].TemplateId);
        var edited = library.Document.Playlist[1];
        Assert.False(_session.CanUndo);
        Assert.Null(_session.Draft!.Scratch);
        _session.SetCompare(true);
        Assert.Equal(edited.Placement, _session.Preview!.Placement);
        foreach (var field in saved.Template!.Fields) {
            var effective = edited.Fields.GetValueOrDefault(field.Id, field.Default ?? default);
            if (effective.ValueKind != JsonValueKind.Undefined)
                Assert.True(JsonElement.DeepEquals(effective, _session.Preview.Fields.GetProperty(field.Id)));
        }
        _session.SetCompare(false);
        Assert.Equal(saved.Design!.TemplateId, edited.TemplateId);
        Assert.Equal(question.Id, edited.Id);
        Assert.Equal(question.Feed, edited.Feed);
        Assert.Equal(question.Questions!.Items[0], Assert.Single(edited.Questions!.Items));
        Assert.Equal(placement, edited.Placement);
        Assert.Equal("F3", edited.Hotkey);
        Assert.True(edited.Stack);

        // Reopening a shared design from a different row must update the requested row only.
        Assert.True(await library.SavePlaylistAsync([other with { TemplateId = edited.TemplateId, TemplateVersion = edited.TemplateVersion }, edited]));
        var priorVersion = edited.TemplateVersion;
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "city", "text", 40));
        Assert.True((await workflow.SaveToPlaylistAsync(question.Id)).Ok);
        Assert.Equal(priorVersion, library.Document.Playlist[0].TemplateVersion);
        Assert.True(library.Document.Playlist[1].TemplateVersion > priorVersion);
        var otherRow = library.Document.Playlist[0];
        var earlierLook = _state.Templates.Single(t => t.TemplateId == otherRow.TemplateId && t.TemplateVersion == priorVersion);
        _session.BrowseRow(earlierLook, otherRow);
        Assert.True((await workflow.SaveToPlaylistAsync(otherRow.Id)).Ok);
        Assert.Equal(priorVersion, library.Document.Playlist[0].TemplateVersion);
        Assert.False((await workflow.SaveToPlaylistAsync("removed")).Ok);
        Assert.Equal(2, library.Document.Playlist.Count);
        // The older row can still be moved or scaled without taking the other row's newer design.
        var moved = placement with { X = 185, Scale = 1.25 };
        _session.SetPlacement(moved);
        _session.SetField("title", JsonSerializer.SerializeToElement("Revised subtitle"));
        Assert.True((await workflow.SaveToPlaylistAsync(otherRow.Id)).Ok);
        var placedOlder = library.Document.Playlist.Single(r => r.Id == otherRow.Id);
        Assert.Equal(priorVersion, placedOlder.TemplateVersion);
        Assert.Equal(moved, placedOlder.Placement);
        Assert.Equal("Revised subtitle", placedOlder.Fields["title"].GetString());
        Assert.Null(_session.Draft!.Scratch);
        Assert.False(_session.CanUndo);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task SavingAnEditedLookToPlaylistKeepsTheBuilderDraft(bool editLayers)
    {
        var (library, _, workflow) = BuildWorkflow();
        var look = InstallLook("look-strap", "lower-third");
        _session!.Observe(_state); _session.Browse(look);
        _session.SetField("name", JsonSerializer.SerializeToElement("Jamie Torres"));
        var position = new NativeGraphicsPlacement { Anchor = "upper-right", X = -72, Y = 110, Scale = .8 };
        _session.SetPlacement(position);
        _session.SetBrandOverride("brand.accent", "#55CCEEFF");
        if (editLayers) _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        var result = await workflow.SaveToPlaylistAsync();
        Assert.True(result.Ok, result.Message);
        var row = Assert.Single(library.Document.Playlist);
        Assert.NotEqual(look.TemplateId, row.TemplateId);
        Assert.Equal("Jamie Torres", row.Fields["name"].GetString());
        Assert.Equal(position, row.Placement);
        Assert.Equal("#55CCEEFF", row.BrandOverrides!["brand.accent"]);
    }

    [Fact] public async Task SaveOnALookMakesOneCopyAndARetryAfterAFailedSaveGoesIntoThatCopy()
    {
        var (library, _, workflow) = BuildWorkflow();
        var look = InstallLook("look-title", "title");
        _state = _state with { Templates = [.. _state.Templates, .. Enumerable.Range(1, 8).Select(n => Installed(JsonSerializer.SerializeToElement(new { templateId = "filler-" + n, templateVersion = 1 })))] };
        _session!.Observe(_state); _session.Browse(look);
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        var failed = await workflow.SaveAsync(); // the copy fills slot 16, so its first save is refused
        Assert.False(failed.Ok);
        Assert.StartsWith("Created Look title copy; your edits were not saved: " + LibraryFull, failed.Message);
        var design = Assert.Single(library.Document.Designs);
        Assert.Equal(design.TemplateId, _session.Draft!.TemplateId);
        Assert.Contains("\"location\"", _session.Draft.Scratch!.Manifest);
        _state = _state with { Templates = _state.Templates.Where(t => t.TemplateId != "filler-1").ToArray() }; _session.Observe(_state);
        var saved = await workflow.SaveAsync();
        Assert.True(saved.Ok, saved.Message);
        Assert.Equal(2, Assert.Single(library.Document.Designs).TemplateVersion);
        Assert.Equal((design.TemplateId, 2), (_session.Draft!.TemplateId, _session.Draft.TemplateVersion));
        Assert.Contains(library.Document.Designs[0].Definition.GetProperty("fields").EnumerateArray(), f => f.GetProperty("id").GetString() == "location");
    }

    [Fact]
    public async Task SaveToPlaylistCarriesTheSavedMotionAndPinsTheNewVersion()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        Assert.Equal(200, _session!.Draft!.Animations.Out.DurationMs);
        _session.EditTemplate(document =>
        {
            // The core's draft layout has arrived, so the first move stamps the inferred roles (T14).
            var layout = new NativeGraphicsLayout { Nodes = [new() { Id = "plate", Role = "plate", RoleInferred = true },
                new() { Id = "name-label", Role = "primary", RoleInferred = true }] };
            var plate = GraphicsTemplateEditor.SetLayerMotion(document, "plate", "in", new("wipe", 0, 350, Direction: "left"), layout);
            return GraphicsTemplateEditor.SetLayerMotion(plate, "name-label", "in", new("rise", 200, 300, Distance: 24), layout);
        });
        Assert.Equal(200, _session.Draft!.Animations.Out.DurationMs);
        var saved = await workflow.SaveToPlaylistAsync();
        Assert.True(saved.Ok, saved.Message);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal(2, row.TemplateVersion);
        Assert.Null(row.Motion);
        var pin = Assert.Single(library.Document.Templates, item => item.TemplateId == row.TemplateId && item.TemplateVersion == row.TemplateVersion);
        var document = NativeGraphicsScratch.From(pin.Definition);
        Assert.Equal("wipe", GraphicsTemplateEditor.LayerMotion(document, "plate", "in")!.Type);
        Assert.Equal(200, GraphicsTemplateEditor.LayerMotion(document, "name-label", "in")!.StartMs);
        Assert.Equal(250, _session.Draft!.Animations.Out.DurationMs);
        Assert.Equal("ease-in", _session.Draft.Animations.Out.Easing);
    }

    [Fact]
    public async Task ImportedSvgIsAnAssetOfTheDesignAndItsSavedPlaylistVersion()
    {
        var (library, service, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        var source = Path.Combine(_directory, "transparent.svg");
        await File.WriteAllTextAsync(source, """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><rect x="2" y="2" width="6" height="6" fill="#FF0000"/></svg>""");
        var cache = Path.Combine(_directory, "graphics-cache");
        var (edited, id) = await GraphicsTemplateEditor.ImportImageAsync(_session!.TemplateDocument!, source, cache);
        Assert.Equal("", _session.EditTemplateSynced(_ => edited));
        Assert.Equal("image", GraphicsTemplateEditor.Layer(edited, id).GetProperty("type").GetString());
        Assert.Equal(cache, _session.Draft!.ForPreview().Scratch!.PackageRoot);
        Assert.Equal("", _session.EditTemplateSynced(scratch => GraphicsTemplateEditor.Rename(scratch, "New graphic")));
        Assert.Equal(cache, _session.Draft!.Scratch!.PackageRoot);
        var saved = await workflow.SaveToPlaylistAsync();
        Assert.True(saved.Ok, saved.Message);
        var design = Assert.Single(library.Document.Designs);
        Assert.Equal(cache, design.PackageRoot);
        var asset = Assert.Single(design.Assets);
        Assert.EndsWith(".png", asset.RelativePath);
        using var image = SkiaSharp.SKBitmap.Decode(Path.Combine(cache, asset.RelativePath));
        Assert.NotNull(image);
        Assert.Equal(0, image.GetPixel(0, 0).Alpha);
        Assert.Equal(255, image.GetPixel(image.Width / 2, image.Height / 2).Red);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Contains(library.Document.Templates, pin => pin.TemplateVersion == row.TemplateVersion && pin.PackageRoot == cache);
        RestartCore();
        Assert.True((await service.EnsureInstalledForPlaylistAsync()).Ok);
        Assert.Equal(cache, _state.Templates.Single(template => template.TemplateId == design.TemplateId).PackageRoot);
    }

    [Fact] public async Task SaveToPlaylistSavesThenPinsOneRowOnTheNextFreeKey()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        var result = await workflow.SaveToPlaylistAsync();
        Assert.True(result.Ok, result.Message);
        Assert.Contains("is in the playlist on F1", result.Message);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal((result.Design!.TemplateId, 2, "F1"), (row.TemplateId, row.TemplateVersion, row.Hotkey));
        Assert.True((await workflow.SaveToPlaylistAsync()).Ok);
        Assert.Single(library.Document.Playlist);
    }

    // ---- Use for Zoom lower thirds: the first Guest row is the one LT, the lower-third hotkeys and automation use ----
    [Fact] public async Task UseForZoomLowerThirdsPutsTheDesignOnTheFirstGuestRow()
    {
        var (library, _, workflow) = BuildWorkflow();
        var guest = new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", Hotkey = "F1", PlayOutAfterMs = 8000, FollowSources = true, TemplateId = "corporate-lower-third", TemplateVersion = 1 };
        var logo = new GraphicsPlaylistRow { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F2", TemplateId = "corner-logo", TemplateVersion = 1 };
        Assert.True(await library.SavePlaylistAsync([guest, logo]), library.Status);
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        var result = await workflow.UseForZoomLowerThirdsAsync();
        Assert.True(result.Ok, result.Message);
        Assert.Contains("Zoom lower third", result.Message);
        var design = Assert.Single(library.Document.Designs);
        Assert.Equal(2, library.Document.Playlist.Count);
        var row = library.Document.Playlist[0];
        Assert.Equal(("guest", "Guest", "F1", GraphicsPlaylistRow.Guest, true, 8000), (row.Id, row.Name, row.Hotkey, row.Kind, row.FollowSources, row.PlayOutAfterMs));
        Assert.Equal((design.TemplateId, design.TemplateVersion), (row.TemplateId, row.TemplateVersion));
        // Later edits: Save to playlist updates that same row, it does not add a second one.
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        Assert.True((await workflow.SaveToPlaylistAsync()).Ok);
        Assert.Equal(2, library.Document.Playlist.Count);
        Assert.Equal(("guest", library.Document.Designs[0].TemplateVersion), (library.Document.Playlist[0].Id, library.Document.Playlist[0].TemplateVersion));
    }

    [Fact] public async Task UseForZoomLowerThirdsAddsAGuestRowWhenThereIsNone()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        Assert.True((await workflow.UseForZoomLowerThirdsAsync()).Ok);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal((GraphicsPlaylistRow.Guest, true), (row.Kind, row.FollowSources));
    }

    [Fact] public async Task UseForZoomLowerThirdsNeedsALowerThirdDesign()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("title", null, 0, "Opening title")).Ok);
        var result = await workflow.UseForZoomLowerThirdsAsync();
        Assert.False(result.Ok);
        Assert.Equal("Only a lower-third design can be the Zoom lower third.", result.Message);
        Assert.Empty(library.Document.Playlist);
    }

    [Fact] public async Task CreateReportsAStoredDesignAsCreatedEvenWhenTheEditorIsBusy()
    {
        var (library, service) = Build();
        var gate = new TaskCompletionSource<NativeGraphicsOperationResult>();
        var busy = new GraphicsWorkspaceSession((_, _, _) => gate.Task, Observe); busy.Observe(_state);
        var workflow = new GraphicsDesignWorkflow(service, busy, library, Observe);
        var pending = busy.RefreshCatalogAsync();
        Assert.True(busy.Busy);
        var result = await workflow.CreateAsync("title", null, 0, "Opening title");
        Assert.True(result.Ok, result.Message);
        Assert.EndsWith("It is stored; open it from Your designs.", result.Message);
        Assert.Single(library.Document.Designs);
        gate.SetResult(new NativeGraphicsOperationResult { Accepted = true }); await pending;
    }

    [Fact] public void ResyncFiresOncePerArmedEpoch()
    {
        var resync = new GraphicsDesignResync();
        NativeGraphicsState Epoch(string e) => new() { CoreEpoch = e, SchemaVersion = 1 };
        Assert.False(resync.Observe(Epoch("a")));      // not armed
        Assert.False(resync.Arm(null));                // armed, no graphics state yet
        Assert.True(resync.Observe(Epoch("a")));
        Assert.False(resync.Observe(Epoch("a")));
        Assert.False(resync.Arm(Epoch("a")));          // re-armed while the old epoch is still reported
        Assert.True(resync.Observe(Epoch("b")));
        Assert.False(resync.Observe(Epoch("c")));      // a new epoch without a new generation does not fire
    }

    // ---- final review fixes ------------------------------------------------------------------
    private int DesignSlots => _state.Templates.Count(t => GraphicsDesignIds.IsDesignTemplateId(t.TemplateId));

    [Fact] public async Task SaveToPlaylistTwentyTimesKeepsOnlyTheReferencedPins()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        for (var i = 0; i < 20; i++) {
            var field = "extra-" + i;
            _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, field, "text", 40));
            var result = await workflow.SaveToPlaylistAsync();
            Assert.True(result.Ok, $"save {i + 1}: {result.Message}");
        }
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal(21, row.TemplateVersion);
        var pin = Assert.Single(library.Document.Templates);
        Assert.Equal((row.TemplateId, row.TemplateVersion), (pin.TemplateId, pin.TemplateVersion));
        var reloaded = await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).LoadAsync();
        Assert.Single(reloaded.Document.Templates);
        Assert.Equal(1, DesignSlots);
    }

    [Fact] public async Task DeletingADesignRemovesItsPins()
    {
        // Written straight to disk so no playlist save prunes the pin first: Delete's own prune must drop it.
        const string id = "design-guest-strap-a1b2c3";
        var definition = JsonSerializer.SerializeToElement(GraphicsDesignSeeds.Manifest("lower-third", id, 1, "Guest strap"));
        var design = new GraphicsDesign(id, "Guest strap", "lower-third", id, 1, definition, [], DateTimeOffset.UtcNow);
        await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).SaveAsync(new GraphicsShowDocument {
            Designs = [design], Templates = [new GraphicsSavedTemplate(id, 1, Hash(definition.GetRawText()), definition)] });
        var (library, service) = Build();
        await library.LoadAsync();
        Assert.Contains(library.Document.Templates, t => t.TemplateId == design.TemplateId); // present before Delete
        Assert.True((await service.DeleteAsync(design.DesignId)).Ok);
        Assert.DoesNotContain(library.Document.Templates, t => t.TemplateId == design.TemplateId);
        var reloaded = await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).LoadAsync();
        Assert.Empty(reloaded.Document.Templates);
    }

    [Fact] public async Task MovingOffADesignKeepsItsTypedValuesStyleAndPlacement()
    {
        var (_, _, workflow) = BuildWorkflow();
        var a = (await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Design!;
        _session!.SetField("title", JsonSerializer.SerializeToElement("London"));
        _session.SetStyle(_session.Draft!.Style with { AccentColor = "#FF8800" });
        var placement = new NativeGraphicsPlacement { Anchor = "lower-right", X = -120, Y = -80, Scale = 1.25 };
        _session.SetPlacement(placement);
        Assert.True((await workflow.CreateAsync("title", null, 0, "Opening title")).Ok);
        Assert.Contains(_commands, c => c.Action == "graphics.template.remove" && c.Body.GetProperty("templateId").GetString() == a.TemplateId); // still released
        Assert.False(IsInstalled(a.TemplateId, 1));
        _session.Observe(_state); // the shell pushes every snapshot: the session sees A's version gone
        Assert.DoesNotContain((a.TemplateId, 1), _session.UnsavedTemplateEdits); // value-only memory never pins a slot
        Assert.True((await workflow.OpenAsync(a.DesignId)).Ok);
        Assert.Equal("London", _session.Draft!.Fields.GetProperty("title").GetString());
        Assert.Equal("#FF8800", _session.Draft.Style.AccentColor);
        Assert.Equal(placement, _session.Draft.Placement);
    }

    [Fact] public async Task ACoreRestartStillClearsRememberedDesignValues()
    {
        var (_, _, workflow) = BuildWorkflow();
        var a = (await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Design!;
        _session!.SetField("title", JsonSerializer.SerializeToElement("London"));
        Assert.True((await workflow.CreateAsync("title", null, 0, "Opening title")).Ok);
        RestartCore(); _session.Observe(_state);
        Assert.True((await workflow.OpenAsync(a.DesignId)).Ok);
        Assert.False(_session.Draft!.Fields.TryGetProperty("title", out var title) && title.GetString() == "London");
    }

    [Fact] public async Task SavingWhileTheOldVersionIsOnAirDoesNotPinItAsUnsaved()
    {
        var (_, service, workflow) = BuildWorkflow();
        var design = (await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Design!;
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        _state = _state with { Instances = [new() { InstanceId = "on-air", TemplateId = design.TemplateId, TemplateVersion = 1, ProgramTemplateVersion = 1, ProgramRevision = 1, Revision = 1 }] };
        _session.Observe(_state);
        var saved = await workflow.SaveAsync();
        Assert.True(saved.Ok, saved.Message);
        Assert.True(IsInstalled(design.TemplateId, 1)); // on air, so the save's tidy keeps it
        Assert.DoesNotContain((design.TemplateId, 1), _session.UnsavedTemplateEdits);
        _state = _state with { Instances = [] }; _session.Observe(_state);
        // 6 built-ins + v1 + v2 + 8 bugs fill the 16 slots; the 9th bug install evicts (the editor stays on v2).
        for (var i = 0; i < 9; i++) {
            var created = await service.CreateBlankAsync("bug", "Bug " + i);
            Assert.True(created.Ok, $"create {i}: {created.Message}");
        }
        Assert.Contains(_commands, c => c.Action == "graphics.template.remove" && c.Body.GetProperty("templateId").GetString() == design.TemplateId && c.Body.GetProperty("templateVersion").GetInt32() == 1);
        Assert.False(IsInstalled(design.TemplateId, 1));
        Assert.True(IsInstalled(design.TemplateId, 2));
    }

    [Fact] public async Task UndoRightAfterSaveKeepsTheCarriedValues()
    {
        var (_, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        _session!.SetField("title", JsonSerializer.SerializeToElement("London"));
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        var saved = await workflow.SaveAsync();
        Assert.True(saved.Ok, saved.Message);
        Assert.False(_session.CanUndo);
        Assert.False(_session.Dirty);
        _session.Undo();
        Assert.Equal("London", _session.Draft!.Fields.GetProperty("title").GetString());
        Assert.Equal(2, _session.Draft.TemplateVersion);
    }

    // M1 (final review): Save re-opens the saved version; the author's selected layer stays selected.
    [Fact] public async Task SaveKeepsTheSelectedLayer()
    {
        var (_, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        _session.SelectLayer("title-label");
        Assert.Equal("title-label", _session.SelectedLayerId);
        var saved = await workflow.SaveAsync();
        Assert.True(saved.Ok, saved.Message);
        Assert.Equal(2, _session.Draft!.TemplateVersion);
        Assert.Equal("title-label", _session.SelectedLayerId);
        // A layer the saved version no longer has is not carried.
        _session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "spare", "text"));
        _session.SelectLayer("not-a-layer");
        Assert.True((await workflow.SaveAsync()).Ok);
        Assert.Equal("", _session.SelectedLayerId);
    }

    [Fact] public async Task SaveToPlaylistKeepsTheValuesTypedIntoTheDraft()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        _session.SetField("location", JsonSerializer.SerializeToElement("London"));
        _session.SetStyle(_session.Draft!.Style with { AccentColor = "#FF8800" });
        var result = await workflow.SaveToPlaylistAsync();
        Assert.True(result.Ok, result.Message);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal("London", row.Fields["location"].GetString());
        Assert.Equal("#FF8800", row.Style.AccentColor);
        Assert.Equal("London", _session.Draft!.Fields.GetProperty("location").GetString());
        Assert.Equal(2, _session.Draft.TemplateVersion);
    }

    // Re-review I1: the Operate row is where the location is typed; a later Save to playlist from the Designer re-pins
    // the row but keeps its non-empty typed text. Empty values and new variables take the draft's; dropped ones go.
    [Fact] public async Task SaveToPlaylistAgainKeepsTheTextTypedOnTheRow()
    {
        var (library, _, workflow) = BuildWorkflow();
        Assert.True((await workflow.CreateAsync("lower-third", null, 0, "Guest strap")).Ok);
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(GraphicsTemplateEditor.AddField(GraphicsTemplateEditor.AddField(d, "location", "text", 40), "venue", "text", 40), "extra", "text"));
        Assert.True((await workflow.SaveToPlaylistAsync()).Ok);
        var typed = GraphicsRowFields.WithText(GraphicsRowFields.WithText(Assert.Single(library.Document.Playlist), "location", "Oslo"), "extra", "gone soon");
        Assert.True(await library.SavePlaylistAsync([typed]), library.Status);
        // Back in the Designer: move a layer, fill venue in the draft, drop extra; Save to playlist again.
        _session.SetLayerNumbers("name-label", new Dictionary<string, double> { ["x"] = 48 });
        _session.SetField("venue", JsonSerializer.SerializeToElement("Main hall"));
        _session.EditTemplate(d => GraphicsTemplateEditor.RemoveField(d, "extra"));
        var again = await workflow.SaveToPlaylistAsync();
        Assert.True(again.Ok, again.Message);
        var row = Assert.Single(library.Document.Playlist);
        Assert.Equal(3, row.TemplateVersion);
        Assert.Equal("Oslo", row.Fields["location"].GetString());
        Assert.Equal("Main hall", row.Fields["venue"].GetString());
        Assert.False(row.Fields.ContainsKey("extra"));
    }

    [Fact] public async Task RepinningFromYourDesignsKeepsOperatorOverridesAndAcceptsAnEditedHouseStrap()
    {
        var (library, _, workflow) = BuildWorkflow();
        var created = await workflow.CreateAsync("title", null, 0, "Round score");
        Assert.True(created.Ok, created.Message);
        var session = _session!;
        session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "score", "number"));
        session.EditTemplate(d => GraphicsTemplateEditor.SetOperatorField(d, "score", "Score", true));
        session.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "featured", "on-off"));
        session.EditTemplate(d => GraphicsTemplateEditor.SetOperatorField(d, "featured", "Featured", true));
        session.EditTemplate(d => GraphicsTemplateEditor.SetOperatorField(d, "subheading", "House strap", false));
        session.SetField("heading", JsonSerializer.SerializeToElement("Opening round"));
        session.SetField("score", JsonSerializer.SerializeToElement(9));
        session.SetField("featured", JsonSerializer.SerializeToElement(true));
        Assert.True((await workflow.SaveToPlaylistAsync()).Ok);

        var row = Assert.Single(library.Document.Playlist);
        var fields = row.Fields.ToDictionary(StringComparer.Ordinal);
        fields["heading"] = JsonSerializer.SerializeToElement("");
        fields["score"] = JsonSerializer.SerializeToElement(0);
        fields["featured"] = JsonSerializer.SerializeToElement(false);
        Assert.True(await library.SavePlaylistAsync([row with { Fields = fields }]), library.Status);

        session.SetField("subheading", JsonSerializer.SerializeToElement("Round two"));
        session.SetLayerNumbers("heading-label", new Dictionary<string, double> { ["x"] = 40 });
        var save = await workflow.SaveToPlaylistAsync();
        Assert.True(save.Ok, save.Message);
        var saved = Assert.Single(library.Document.Playlist);
        Assert.Equal("", saved.Fields["heading"].GetString());
        Assert.Equal(0, saved.Fields["score"].GetInt32());
        Assert.False(saved.Fields["featured"].GetBoolean());
        Assert.Equal("Round two", saved.Fields["subheading"].GetString());
    }

    [Fact] public async Task OpeningTwelveDesignsInSequenceNeverFillsTheLibrary()
    {
        var (library, service, workflow) = BuildWorkflow();
        var ids = new List<string>();
        for (var i = 0; i < 12; i++) {
            var created = await service.CreateBlankAsync("bug", "Bug " + i);
            Assert.True(created.Ok, $"create {i}: {created.Message}");
            ids.Add(created.Design!.DesignId);
        }
        RestartCore(); _session!.Observe(_state);
        foreach (var id in ids) {
            var opened = await workflow.OpenAsync(id);
            Assert.True(opened.Ok, opened.Message);
            Assert.Equal(library.Document.Designs.Single(d => d.DesignId == id).TemplateId, _session.Draft!.TemplateId);
        }
        Assert.Equal(1, DesignSlots);
    }

    [Fact] public async Task ALibraryFullInstallEvictsUnreferencedDesignsButNeverAReferencedOrOpenOne()
    {
        var (library, service, workflow) = BuildWorkflow();
        var pinned = (await service.CreateBlankAsync("lower-third", "Pinned strap")).Design!;
        await PinToPlaylist(library, pinned);
        var open = (await service.CreateBlankAsync("title", "Open title")).Design!;
        Assert.True((await workflow.OpenAsync(open.DesignId)).Ok);
        for (var i = 0; i < 12; i++) {
            var created = await service.CreateBlankAsync("bug", "Bug " + i);
            Assert.True(created.Ok, $"create {i}: {created.Message}");
            Assert.True(IsInstalled(pinned.TemplateId, 1));
            Assert.True(IsInstalled(open.TemplateId, 1));
        }
        Assert.Equal(14, library.Document.Designs.Count);
    }

    [Fact] public async Task ALibraryFullOfReferencedVersionsStillRefusesWithAnActionableMessage()
    {
        var (library, service) = Build();
        var rows = new List<GraphicsPlaylistRow>();
        for (var i = 0; i < 10; i++) {
            var design = (await service.CreateBlankAsync("bug", "Bug " + i)).Design!;
            rows.Add(new() { Id = "bug-" + i, Kind = GraphicsPlaylistRow.Title, Name = "Bug " + i, TemplateId = design.TemplateId, TemplateVersion = 1 });
        }
        _session!.Observe(_state);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        var refused = await service.CreateBlankAsync("bug", "One too many");
        Assert.False(refused.Ok);
        Assert.Equal(LibraryFull, refused.Message);
        Assert.Empty(Bodies("graphics.template.remove"));
    }

    [Fact] public async Task UnsavedEditsOnADesignTheAuthorMovedOffSurviveAFullLibrary()
    {
        var (_, service, workflow) = BuildWorkflow();
        var edited = (await service.CreateBlankAsync("title", "Edited title")).Design!;
        var other = (await service.CreateBlankAsync("bug", "Other bug")).Design!;
        Assert.True((await workflow.OpenAsync(edited.DesignId)).Ok);
        _session!.EditTemplate(d => GraphicsTemplateEditor.AddField(d, "location", "text", 40));
        Assert.True((await workflow.OpenAsync(other.DesignId)).Ok);
        Assert.True(IsInstalled(edited.TemplateId, 1));
        for (var i = 0; i < 12; i++) {
            var created = await service.CreateBlankAsync("bug", "Bug " + i);
            Assert.True(created.Ok, $"create {i}: {created.Message}");
        }
        Assert.True(IsInstalled(edited.TemplateId, 1));
        Assert.True((await workflow.OpenAsync(edited.DesignId)).Ok);
        Assert.Contains("\"location\"", _session.Draft!.Scratch!.Manifest);
    }

    [Fact] public async Task ACoreRestartDuringDeleteCleanupStillReportsTheDelete()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        _onObserve = () => {
            if (library.Document.Designs.Count == 0) { _state = _state with { CoreEpoch = "core-b" }; _onObserve = null; }
        };
        var deleted = await service.DeleteAsync(design.DesignId);
        Assert.True(deleted.Ok, deleted.Message);
        Assert.Contains("restarted", deleted.Message);
        Assert.Empty(library.Document.Designs);
    }

    [Fact] public async Task ACancelDuringCleanupDoesNotReportTheSaveOrDeleteAsCancelled()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        _cancelRemoves = true;
        var saved = await service.SaveAsync(design.DesignId, Edited(design, "v2"));
        Assert.True(saved.Ok, saved.Message);
        Assert.DoesNotContain("cancelled", saved.Message);
        Assert.Equal(2, Assert.Single(library.Document.Designs).TemplateVersion);
        var deleted = await service.DeleteAsync(design.DesignId);
        Assert.True(deleted.Ok, deleted.Message);
        Assert.DoesNotContain("cancelled", deleted.Message);
        Assert.Empty(library.Document.Designs);
    }

    [Fact] public async Task DuplicateAndDeleteWorkWhileTheCoreIsDown()
    {
        var (library, service) = Build();
        var design = (await service.CreateBlankAsync("bug", "Corner bug")).Design!;
        _coreDown = true; _commands.Clear();
        var copy = await service.DuplicateAsync(design.DesignId, "Corner bug copy");
        Assert.True(copy.Ok, copy.Message);
        Assert.Equal(2, library.Document.Designs.Count);
        var deleted = await service.DeleteAsync(design.DesignId);
        Assert.True(deleted.Ok, deleted.Message);
        Assert.Equal(copy.Design!.DesignId, Assert.Single(library.Document.Designs).DesignId);
        Assert.Empty(_commands);
        Assert.False((await service.CreateBlankAsync("bug", "Needs a core")).Ok);
    }

    [Fact] public async Task DeletingTheDesignOpenInTheEditorIsRefused()
    {
        var (library, service, workflow) = BuildWorkflow();
        var design = (await service.CreateBlankAsync("title", "Opening title")).Design!;
        Assert.True((await workflow.OpenAsync(design.DesignId)).Ok);
        var refused = await workflow.DeleteAsync(design.DesignId);
        Assert.False(refused.Ok);
        Assert.Contains("open in the editor", refused.Message);
        Assert.Single(library.Document.Designs);
        Assert.True(IsInstalled(design.TemplateId, 1));
        var other = (await service.CreateBlankAsync("bug", "Corner bug")).Design!;
        Assert.True((await workflow.OpenAsync(other.DesignId)).Ok);
        Assert.True((await workflow.DeleteAsync(design.DesignId)).Ok);
    }

    public void Dispose() { try { Directory.Delete(_directory, true); } catch (IOException) { } }
}
