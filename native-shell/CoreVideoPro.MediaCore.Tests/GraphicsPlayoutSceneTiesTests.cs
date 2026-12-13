using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P3 Task 6: playout sends scene ties on create and as a separate metadata update, arms "only in" rows as hidden
/// instances once per (epoch, ties), shows tie cues on the strip and maps the core's "@scene" hold to its label. Playout never decides visibility.</summary>
public sealed partial class GraphicsPlayoutSceneTiesTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-ties-" + Guid.NewGuid().ToString("N"));
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private int _capacity = 8;
    private string? _refuseCutTies;
    private string? _refuseCreate;
    private string? _refuseContentUpdate;
    private DateTime? _now;

    private static NativeGraphicsTemplate Template(string id, string family, string runtime, params string[] fields) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = runtime, ManifestHash = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(id))).ToLowerInvariant(),
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1 }),
        Fields = fields.Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string", Default = JsonSerializer.SerializeToElement("") }).ToArray() };

    private NativeGraphicsState _state = new() {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = [Template("compact-solid", "lower-third", "compatibility"), Template("centered-title", "title", "declarative", "heading", "subtitle"), Template("corner-logo", "bug", "declarative")]
    };

    private static GraphicsSceneTies Only(params string[] ids) => new() { Mode = GraphicsSceneTies.Only, Scenes = ids.Select(i => new GraphicsSceneTie(i, i)).ToArray() };
    private static GraphicsSceneTies Except(params string[] ids) => new() { Mode = GraphicsSceneTies.Except, Scenes = ids.Select(i => new GraphicsSceneTie(i, i)).ToArray() };
    private static GraphicsPlaylistRow Title(string id = "title", GraphicsSceneTies? ties = null) =>
        new() { Id = id, Kind = GraphicsPlaylistRow.Title, Name = "Show title " + id, TemplateId = "centered-title", TemplateVersion = 1, SceneTies = ties };
    private static GraphicsPlaylistRow Logo(GraphicsSceneTies? ties = null) =>
        new() { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", TemplateId = "corner-logo", TemplateVersion = 1, Slot = GraphicsSlots.Free, SceneTies = ties };
    private static GraphicsPlaylistRow GuestRow(GraphicsSceneTies? ties = null) =>
        new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", TemplateId = "compact-solid", TemplateVersion = 1, SceneTies = ties };

    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }
    private NativeGraphicsState? Observe() => _state;
    private (string Action, JsonElement Body)[] Commands { get { lock (_commands) return [.. _commands]; } }
    private void Clear() { lock (_commands) _commands.Clear(); }

    /// <summary>I4: a create of these instance ids lands at once but its reply waits for <c>Release</c>.</summary>
    private readonly Dictionary<string, (TaskCompletionSource Reached, TaskCompletionSource Release)> _heldCreates = new(StringComparer.Ordinal);
    private (TaskCompletionSource Reached, TaskCompletionSource Release) HoldCreate(string instanceId) =>
        _heldCreates[instanceId] = (new(TaskCreationOptions.RunContinuationsAsynchronously), new(TaskCreationOptions.RunContinuationsAsynchronously));

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        var reply = InvokeNow(action, body);
        var id = JsonDocument.Parse(body).RootElement.TryGetProperty("instanceId", out var rawId) ? rawId.GetString()! : "";
        if (action == "graphics.instance.create" && _heldCreates.TryGetValue(id, out var hold)) {
            hold.Reached.TrySetResult();
            return hold.Release.Task.ContinueWith(_ => reply.Result, TaskScheduler.Default);
        }
        return reply;
    }

    private Task<NativeGraphicsOperationResult> InvokeNow(string action, string body)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); lock (_commands) _commands.Add((action, input));
        var id = input.TryGetProperty("instanceId", out var rawId) ? rawId.GetString()! : "";
        long revision = 1;
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        static string[] Ids(JsonElement e, string name) => e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Array ? v.EnumerateArray().Select(x => x.GetString()!).ToArray() : [];
        switch (action) {
            case "graphics.cut.ties":
                if (_refuseCutTies is not null) return Task.FromResult(new NativeGraphicsOperationResult { Reason = _refuseCutTies });
                break;
            case "graphics.instance.create":
                if (_state.Instances.Count >= _capacity) return Task.FromResult(new NativeGraphicsOperationResult { Reason = "instance-capacity" });
                if (_refuseCreate is not null) return Task.FromResult(new NativeGraphicsOperationResult { Reason = _refuseCreate });
                _state = _state with { Instances = [.. _state.Instances, new() { InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!,
                    TemplateVersion = input.GetProperty("templateVersion").GetInt32(), Scope = input.GetProperty("scope").GetString()!,
                    SceneIds = Ids(input, "sceneIds"), ExceptSceneIds = Ids(input, "exceptSceneIds"), FollowScene = input.TryGetProperty("followScene", out var f) && f.GetBoolean(),
                    TieOrder = input.TryGetProperty("tieOrder", out var o) ? o.GetInt32() : 0,
                    Palette = input.TryGetProperty("palette", out var pal) ? pal.Clone() : null,
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Json)!,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Json)!,
                    Slot = input.TryGetProperty("slot", out var slot) ? slot.GetString()! : GraphicsSlots.Free }] };
                break;
            case "graphics.instance.update":
                if (input.TryGetProperty("scope", out var scope)) {
                    // Tie metadata never bumps the revision (graphics-scene-tie-updated).
                    revision = _state.Instances.Single(i => i.InstanceId == id).Revision;
                    _state = _state with { Instances = Map(i => i with { Scope = scope.GetString()!, SceneIds = Ids(input, "sceneIds"), ExceptSceneIds = Ids(input, "exceptSceneIds"),
                        FollowScene = input.TryGetProperty("followScene", out var ff) && ff.GetBoolean(), TieOrder = input.TryGetProperty("tieOrder", out var oo) ? oo.GetInt32() : 0 }) };
                    return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "graphics-scene-tie-updated" });
                }
                if (input.TryGetProperty("slot", out var newSlot)) {
                    revision = _state.Instances.Single(i => i.InstanceId == id).Revision;
                    _state = _state with { Instances = Map(i => i with { Slot = newSlot.GetString()! }) };
                    return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "graphics-slot-metadata-updated" });
                }
                if (_refuseContentUpdate is not null) return Task.FromResult(new NativeGraphicsOperationResult { Reason = _refuseContentUpdate });
                revision = _state.Instances.Single(i => i.InstanceId == id).Revision + 1;
                _state = _state with { Instances = Map(i => i with { Revision = revision, Fields = input.TryGetProperty("fields", out var fields) ? JsonSerializer.Deserialize<NativeGraphicsFields>(fields, Json)! : i.Fields,
                    Palette = input.TryGetProperty("palette", out var newPalette) ? newPalette.Clone() : i.Palette }) };
                break;
            case "graphics.instance.cue":
                var expected = input.GetProperty("expectedRevision").GetInt64();
                _state = _state with { Instances = Map(i => i with { CueRevision = expected, CuePending = false, Cued = true }) };
                break;
            case "graphics.instance.remove":
                _state = _state with { Instances = _state.Instances.Where(i => i.InstanceId != id).ToArray() };
                break;
            case "graphics.instance.trigger":
                // Show lands on Program; Hide starts the exit (a test finishes it by setting "hidden").
                _state = input.GetProperty("action").GetString() switch {
                    "show" => _state with { Instances = Map(i => i with { ProgramRevision = i.Revision, Visibility = "visible", CueRevision = 0, Cued = false }) },
                    "hide" => _state with { Instances = Map(i => i with { Visibility = "exiting" }) },
                    _ => _state };
                break;
        }
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" });
    }

    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service)> Build(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession(Invoke, Observe); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        var service = new GraphicsPlayoutService(library, Invoke, Observe, (_, _) => Task.CompletedTask, () => _now ?? DateTime.UtcNow, slotsEnabled: true);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        Clear();
        return (library, service);
    }
    private static string IdOf(GraphicsPlaylistRow row) => GraphicsPlayoutService.InstanceIdFor(GraphicsPlayoutService.EntryFor(row));
    private static NativeGraphicsInstance Existing(GraphicsPlaylistRow row, string templateId, string scope = "global", long revision = 3) => new() {
        InstanceId = IdOf(row), TemplateId = templateId, TemplateVersion = 1, Revision = revision, Scope = scope, Slot = GraphicsSlots.Free, Animations = GraphicsPlayoutService.Motion };

    [Fact] public async Task CreateCarriesTiesOnlyWhenTheRowHasThem()
    {
        var row = Title(ties: Only("interview"));
        var (_, service) = await Build(row);
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        var create = Commands.Single(c => c.Action == "graphics.instance.create").Body;
        Assert.Equal("scene", create.GetProperty("scope").GetString());
        Assert.Equal(["interview"], create.GetProperty("sceneIds").EnumerateArray().Select(e => e.GetString()).ToArray());
        Assert.True(create.GetProperty("followScene").GetBoolean());
        Assert.Equal("", create.GetProperty("sceneId").GetString());
    }

    [Fact] public async Task CreateWithoutTiesIsUnchanged()
    {
        var row = Title();
        var (_, service) = await Build(row);
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        var create = Commands.Single(c => c.Action == "graphics.instance.create").Body;
        Assert.False(create.TryGetProperty("sceneIds", out _));
        Assert.False(create.TryGetProperty("exceptSceneIds", out _));
        Assert.False(create.TryGetProperty("followScene", out _));
        Assert.Equal("global", create.GetProperty("scope").GetString());
    }

    [Fact] public async Task TieChangeIsSentAloneBeforeOtherUpdates()
    {
        var row = Title(ties: Only("interview", "panel"));
        // A slot that differs as well, so both metadata updates are due.
        _state = _state with { Instances = [Existing(row, "centered-title") with { Slot = GraphicsSlots.LowerThird }] };
        var (_, service) = await Build(row);
        var result = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.True(result.Accepted, result.Reason);
        var commands = Commands.Where(c => c.Action.StartsWith("graphics.instance.", StringComparison.Ordinal)).ToArray();
        Assert.Equal("graphics.instance.update", commands[0].Action);
        var tie = commands[0].Body;
        Assert.Equal(["clientId", "coreEpoch", "exceptSceneIds", "expectedRevision", "followScene", "instanceId", "requestId", "sceneIds", "schemaVersion", "scope", "target", "tieOrder"],
            tie.EnumerateObject().Select(p => p.Name).Order(StringComparer.Ordinal).ToArray());
        Assert.Equal("cue", tie.GetProperty("target").GetString());
        Assert.Equal("scene", tie.GetProperty("scope").GetString());
        Assert.Equal(["interview", "panel"], tie.GetProperty("sceneIds").EnumerateArray().Select(e => e.GetString()).ToArray());
        Assert.Empty(tie.GetProperty("exceptSceneIds").EnumerateArray());
        Assert.True(tie.GetProperty("followScene").GetBoolean());
        Assert.Equal(3, tie.GetProperty("expectedRevision").GetInt64());
        Assert.Equal("graphics.instance.update", commands[1].Action);
        Assert.True(commands[1].Body.TryGetProperty("slot", out _));
        Assert.False(commands[1].Body.TryGetProperty("scope", out _));
        Assert.Contains(commands.Skip(2), c => c.Action == "graphics.instance.cue");
        Assert.DoesNotContain(commands.Skip(1), c => c.Body.TryGetProperty("scope", out _));
    }

    [Fact] public async Task UntieSendsGlobalWithNoExceptions()
    {
        var row = Title();
        _state = _state with { Instances = [Existing(row, "centered-title", scope: "scene") with { SceneIds = ["interview"], FollowScene = true }] };
        var (_, service) = await Build(row);
        Assert.True((await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        var tie = Commands.First(c => c.Action == "graphics.instance.update").Body;
        Assert.Equal("global", tie.GetProperty("scope").GetString());
        Assert.Empty(tie.GetProperty("sceneIds").EnumerateArray());
        Assert.Empty(tie.GetProperty("exceptSceneIds").EnumerateArray());
        Assert.False(tie.GetProperty("followScene").GetBoolean());
    }

    [Fact] public async Task AMatchingTieSendsNoMetadataUpdate()
    {
        var row = Title(ties: Only("interview"));
        var (_, service) = await Build(row);
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        Clear();
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        Assert.DoesNotContain(Commands, c => c.Body.TryGetProperty("scope", out _));
    }

    [Fact] public async Task ArmCreatesHiddenInstancesForOnlyRowsOncePerEpoch()
    {
        var tied = Title("title", Only("interview")); var plain = Logo();
        var (_, service) = await Build(tied, plain);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Single(Commands, c => c.Action == "graphics.instance.create");
        Assert.Equal(IdOf(tied), Commands.Single(c => c.Action == "graphics.instance.create").Body.GetProperty("instanceId").GetString());
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
        var armed = Assert.Single(_state.Instances);
        Assert.Equal(0, armed.ProgramRevision); Assert.Equal(0, armed.CueRevision);
        // A respawned core starts empty under a new epoch: armed again.
        _state = _state with { CoreEpoch = "core-b", Instances = [] };
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(2, Commands.Count(c => c.Action == "graphics.instance.create"));
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
    }

    [Fact] public async Task ArmRunsAgainWhenTheTiesChange()
    {
        var tied = Title("title", Only("interview"));
        var (library, service) = await Build(tied);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Clear();
        Assert.True(await library.SavePlaylistAsync([tied with { SceneTies = Only("interview", "panel") }]), library.Status);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        var tie = Assert.Single(Commands, c => c.Action == "graphics.instance.update").Body;
        Assert.Equal(["interview", "panel"], tie.GetProperty("sceneIds").EnumerateArray().Select(e => e.GetString()).ToArray());
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger" or "graphics.instance.create");
    }

    [Fact] public async Task ArmCreatesNothingForExceptRowsWithoutAnInstance()
    {
        var guest = GuestRow(Except("slides"));
        var (_, service) = await Build(guest, Title("title", Only("interview")));
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Single(Commands, c => c.Action == "graphics.instance.create");
    }

    [Fact] public async Task ArmReportsCapacityRefusalOnTheRow()
    {
        _capacity = 0;
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        var raised = new List<string>(); service.RefusalChanged += raised.Add;
        await service.ArmTiedRowsAsync();
        Assert.Equal(GraphicsOperateWords.NotArmed, service.Refusal("title"));
        Assert.Contains("title", raised);
        Assert.Equal("Not armed: the core holds 32 graphics. Remove one or untie a row.", GraphicsOperateWords.NotArmed);
        Assert.Contains($"holds {GraphicsOperateWords.CoreGraphicsCapacity} graphics", GraphicsOperateWords.NotArmed);
    }

    [Fact] public async Task ArmSyncsExistingInstancesWithoutCueingOrShowing()
    {
        var logo = Logo(Except("slides"));
        _state = _state with { Instances = [Existing(logo, "corner-logo")] };
        var (_, service) = await Build(logo);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        var tie = Assert.Single(Commands, c => c.Action == "graphics.instance.update").Body;
        Assert.Equal("global", tie.GetProperty("scope").GetString());
        Assert.Equal(["slides"], tie.GetProperty("exceptSceneIds").EnumerateArray().Select(e => e.GetString()).ToArray());
        Assert.False(tie.GetProperty("followScene").GetBoolean());
        Assert.False(tie.TryGetProperty("fields", out _));
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger" or "graphics.instance.create");
    }

    [Fact] public async Task TiePreviewInstancesAreOnPreviewWithScene()
    {
        var row = Title("title", Only("interview"));
        var (_, service) = await Build(row);
        _state = _state with { Instances = [Existing(row, "centered-title", "scene") with { SceneIds = ["interview"], FollowScene = true, TiePreview = true }] };
        service.Observe(_state);
        var chip = Assert.Single(service.Strip.OnPreview);
        Assert.True(chip.WithScene);
        Assert.Empty(service.Strip.OnProgram);
        // An operator-cued instance is not "with the scene".
        _state = _state with { Instances = [_state.Instances[0] with { TiePreview = false, CueRevision = 3 }] };
        service.Observe(_state);
        Assert.False(Assert.Single(service.Strip.OnPreview).WithScene);
    }

    [Fact] public async Task SceneHoldIsHeldInThisScene()
    {
        var row = Logo(Except("slides"));
        var (_, service) = await Build(row);
        _state = _state with { Instances = [Existing(row, "corner-logo") with { ProgramRevision = 3, Visibility = "visible", SuspendedBy = ["@scene"] }] };
        service.Observe(_state);
        Assert.Empty(service.Strip.OnProgram);
        var held = Assert.Single(service.Strip.Held);
        Assert.Equal("suspended", held.Held);
        Assert.Equal("hidden in this scene", held.HeldBy);
        Assert.Equal(GraphicsOperateWords.HiddenInThisScene, held.HeldBy);
    }

    [Fact] public async Task StripSignatureChangesWhenTiePreviewChanges()
    {
        var row = Title("title", Only("interview"));
        var (_, service) = await Build(row);
        var changes = 0; service.StripChanged += (_, _) => changes++;
        var instance = Existing(row, "centered-title", "scene") with { SceneIds = ["interview"], FollowScene = true, TiePreview = true };
        _state = _state with { Instances = [instance] }; service.Observe(_state);
        Assert.Equal(1, changes);
        service.Observe(_state);
        Assert.Equal(1, changes);
        _state = _state with { Instances = [instance with { TiePreview = false }] }; service.Observe(_state);
        Assert.Equal(2, changes);
        // A hold alone changes nothing a chip shows, but the rail's row note reads it: the signature carries it.
        _state = _state with { Instances = [instance with { TiePreview = false, TieHold = "hidden-until-entry" }] }; service.Observe(_state);
        Assert.Equal(3, changes);
    }

    [Fact] public async Task TieHoldIsAHintOnTheRow()
    {
        var row = Title("title", Only("interview"));
        var (_, service) = await Build(row);
        _state = _state with { Instances = [Existing(row, "centered-title", "scene") with { SceneIds = ["interview"], FollowScene = true, TieHold = "hidden-until-entry" }] };
        service.Observe(_state);
        Assert.Equal("hidden until the next cut into its scenes", service.HintOf(GraphicsPlayoutService.EntryFor(row)));
        Assert.Equal(GraphicsOperateWords.HiddenUntilNextCut, service.HintOf(GraphicsPlayoutService.EntryFor(row)));
        Assert.Equal("with Interview", GraphicsOperateWords.WithScene("Interview"));
    }

    private static NativeGraphicsInstance Filler(int n) => new() { InstanceId = "design-" + n, TemplateId = "centered-title", TemplateVersion = 1, Revision = 1, Scope = "global" };
    private void FillCore() => _state = _state with { Instances = Enumerable.Range(0, 8).Select(Filler).ToArray() };
    private int Creates => Commands.Count(c => c.Action == "graphics.instance.create");

    [Fact] public async Task ARacingArmReportsTheRefusalNotSuccess()
    {
        FillCore();
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        // The save's own Changed arm and the control handler's arm race: whichever runs second must not report success.
        var results = await Task.WhenAll(service.ArmTiedRowsAsync(), service.ArmTiedRowsAsync());
        Assert.All(results, r => { Assert.False(r.Accepted); Assert.Equal(GraphicsOperateWords.NotArmed, r.Reason); });
        Assert.Equal(1, Creates);
        // And later callers keep getting the truth while the row is still not armed.
        var again = await service.ArmTiedRowsAsync();
        Assert.False(again.Accepted);
        Assert.Equal(1, Creates);
    }

    [Fact] public async Task NotArmedIsALastingNoteNotASixSecondFlash()
    {
        FillCore();
        _now = new DateTime(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        await service.ArmTiedRowsAsync();
        Assert.Equal(GraphicsOperateWords.NotArmed, service.Refusal("title"));
        _now += TimeSpan.FromMinutes(10);
        Assert.Equal(GraphicsOperateWords.NotArmed, service.Refusal("title"));
        Assert.Equal(GraphicsOperateWords.NotArmed, service.NotArmedReason("title"));
    }

    [Fact] public async Task FreeingACoreSlotArmsTheRowAndClearsTheNote()
    {
        FillCore();
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        var raised = new List<string>(); service.RefusalChanged += raised.Add;
        Assert.False((await service.ArmTiedRowsAsync()).Accepted);
        raised.Clear();
        _state = _state with { Instances = _state.Instances.Skip(1).ToArray() }; // the operator removed one graphic: the core holds 7
        var result = await service.ArmTiedRowsAsync();
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(2, Creates);
        Assert.Contains(_state.Instances, i => i.InstanceId == IdOf(tied));
        Assert.Null(service.NotArmedReason("title"));
        Assert.Null(service.Refusal("title"));
        Assert.Contains("title", raised);
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
    }

    [Fact] public async Task AStillFullCoreIsNotRetriedInALoop()
    {
        FillCore();
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        for (var i = 0; i < 5; i++) { service.Observe(_state); Assert.False((await service.ArmTiedRowsAsync()).Accepted); }
        Assert.Equal(1, Creates);
        // A graphic swapped for another keeps the count at 8: still no new attempt.
        _state = _state with { Instances = [.. _state.Instances.Skip(1), Filler(99)] };
        Assert.False((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(1, Creates);
        // A new epoch is a new core: tried again.
        _state = _state with { CoreEpoch = "core-b", Instances = Enumerable.Range(0, 8).Select(Filler).ToArray() };
        Assert.False((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(2, Creates);
    }

    private static GraphicsPlaylistRow QuestionRow(string text) => Title("qa", Only("interview")) with { Feed = GraphicsPlaylistRow.QuestionFeed,
        Fields = new Dictionary<string, JsonElement> { ["name"] = JsonSerializer.SerializeToElement(text) } };

    [Fact] public async Task AnEmptyTiedQuestionRowWithdrawsItsArmAndShowsTheNote()
    {
        var armed = QuestionRow("What is next?");
        _state = _state with { Instances = [Existing(armed, "centered-title", scope: "scene") with { SceneIds = ["interview"], FollowScene = true }] };
        var (_, service) = await Build(QuestionRow(""));
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        var tie = Commands.Single(c => c.Action == "graphics.instance.update").Body;
        Assert.False(tie.GetProperty("followScene").GetBoolean());
        Assert.Equal("global", tie.GetProperty("scope").GetString());
        Assert.DoesNotContain(_state.Instances, i => i.FollowScene);
        Assert.Equal(GraphicsSceneTieRules.NoQuestionLoaded, service.Refusal("qa"));
        Assert.Equal("No question loaded; the question stays off on the next cut.", service.NotArmedReason("qa"));
        // With no armed instance at all, nothing is created for it.
        _state = _state with { Instances = [] }; Clear();
        service.Observe(_state);
        await service.ArmTiedRowsAsync();
        Assert.Equal(0, Creates);
    }

    [Fact] public async Task TheStatusLineShowsTheNoQuestionNoteUntilTheRowIsFilled()
    {
        var (library, service) = await Build(QuestionRow(""));
        await service.ArmTiedRowsAsync();
        Assert.Equal(GraphicsSceneTieRules.NoQuestionLoaded, service.NewestRefusal());
        Assert.True(await library.SavePlaylistAsync([QuestionRow("Who pays?")]), library.Status);
        Assert.Null(service.NewestRefusal());
    }

    [Fact] public async Task ApprovingAQuestionArmsTheTiedRow()
    {
        var (library, service) = await Build(QuestionRow(""));
        await service.ArmTiedRowsAsync();
        Assert.Equal(0, Creates);
        Assert.NotNull(service.NotArmedReason("qa"));
        Assert.True(await library.SavePlaylistAsync([QuestionRow("Who pays?")]), library.Status);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(1, Creates);
        Assert.True(_state.Instances.Single().FollowScene);
        Assert.Null(service.NotArmedReason("qa"));
        Assert.Null(service.Refusal("qa"));
    }

    [Fact] public async Task UntyingANotArmedRowClearsItsNote()
    {
        FillCore();
        var tied = Title("title", Only("interview"));
        var (library, service) = await Build(tied);
        await service.ArmTiedRowsAsync();
        Assert.NotNull(service.NotArmedReason("title"));
        Assert.True(await library.SavePlaylistAsync([tied with { SceneTies = null }]), library.Status);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Null(service.NotArmedReason("title"));
    }

    private static NativeGraphicsInstance OnAirTied(GraphicsPlaylistRow row, bool stays, params string[] scenes) =>
        Existing(row, "centered-title", "scene") with { SceneIds = scenes, FollowScene = true, ProgramRevision = 3, Visibility = "visible", TieStays = stays };

    [Fact] public async Task TiedRowsTheCoreSaysStayGetAPreviewChipToo()
    {
        var staying = Title("staying", Only("interview", "panel")); var leaving = Title("leaving", Only("interview")); var entering = Title("entering", Only("panel"));
        var (_, service) = await Build(staying, leaving, entering);
        _state = _state with {
            SceneTies = new NativeGraphicsSceneTies("interview", "panel", null, null),
            Instances = [OnAirTied(staying, true, "interview", "panel"), OnAirTied(leaving, false, "interview"),
                Existing(entering, "centered-title", "scene") with { SceneIds = ["panel"], FollowScene = true, TiePreview = true }] };
        service.Observe(_state);
        Assert.Equal(2, service.Strip.OnProgram.Count);
        var chips = service.Strip.OnPreview;
        Assert.Equal(2, chips.Count);
        Assert.All(chips, c => Assert.True(c.WithScene));
        Assert.True(chips.Single(c => c.InstanceId == IdOf(staying)).Stays);
        Assert.False(chips.Single(c => c.InstanceId == IdOf(entering)).Stays);
        Assert.DoesNotContain(chips, c => c.InstanceId == IdOf(leaving));
    }

    [Fact] public async Task TheShellNeverDerivesStaysFromTheScenes()
    {
        // On air, tied to both the Program and the Preview scene, but the core does not say it stays (a PlayOutOthers layout or a rider
        // takes it out): no chip. The shell reads tieStays and decides nothing.
        var row = Title("title", Only("interview", "panel"));
        var (_, service) = await Build(row);
        _state = _state with { SceneTies = new NativeGraphicsSceneTies("interview", "panel", null, null), Instances = [OnAirTied(row, false, "interview", "panel")] };
        service.Observe(_state);
        Assert.Empty(service.Strip.OnPreview);
        // And a stay the core reports is drawn even when the shell could not have derived it from the scene ids.
        _state = _state with { SceneTies = null, Instances = [OnAirTied(row, true, "interview")] };
        service.Observe(_state);
        Assert.True(Assert.Single(service.Strip.OnPreview).Stays);
    }

    [Fact] public async Task StayingChipsChangeTheSignature()
    {
        var row = Title("title", Only("interview", "panel"));
        var (_, service) = await Build(row);
        var changes = 0; service.StripChanged += (_, _) => changes++;
        _state = _state with { Instances = [OnAirTied(row, false, "interview", "panel")] };
        service.Observe(_state); Assert.Equal(1, changes);
        _state = _state with { Instances = [OnAirTied(row, true, "interview", "panel")] };
        service.Observe(_state); Assert.Equal(2, changes);
        Assert.True(Assert.Single(service.Strip.OnPreview).Stays);
    }

    private static async Task Until(Func<bool> done) { for (var i = 0; i < 100 && !done(); i++) await Task.Delay(20); }

    [Fact] public async Task ACoreSnapshotWithFewerInstancesReArmsAnUnarmedRow()
    {
        FillCore();
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        Assert.False((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(1, Creates);
        // Nothing but snapshots from here on: the same count never retries (bounded), a smaller count does.
        service.Observe(_state); service.Observe(_state);
        _state = _state with { Instances = [.. _state.Instances.Skip(1).Take(6), Filler(98), Filler(99)] }; // swapped graphics, still 8
        service.Observe(_state);
        await Task.Delay(150);
        Assert.Equal(1, Creates);
        // A hidden, uncued graphic is removed from outside the playlist (the strip signature does not change): the core holds 7.
        _state = _state with { Instances = _state.Instances.Skip(1).ToArray() };
        service.Observe(_state);
        await Until(() => service.NotArmedReason("title") is null);
        Assert.Equal(2, Creates);
        Assert.Null(service.NotArmedReason("title"));
        Assert.Contains(_state.Instances, i => i.InstanceId == IdOf(tied));
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
    }

    [Fact] public async Task ASnapshotWithFewerInstancesDoesNothingWhenEveryRowIsArmed()
    {
        var tied = Title("title", Only("interview"));
        var (_, service) = await Build(tied);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Clear();
        _state = _state with { Instances = [] };
        service.Observe(_state);
        await Task.Delay(150);
        Assert.Empty(Commands);
    }

    [Fact] public async Task NotArmedRowIdsListsOnlyTheRowsTheCoreRefused()
    {
        FillCore();
        var a = Title("a", Only("interview")); var b = Logo(null);
        var (_, service) = await Build(a, b);
        await service.ArmTiedRowsAsync();
        Assert.Equal(["a"], service.NotArmedRowIds());
    }

    // ---- P3 Task 8: layouts reconcile with ties (PlayOutOthers wins for its Take) ----
    private async Task<NativeGraphicsOperationResult> CueLayout(GraphicsPlayoutService service, GraphicsWorkspaceLibrary library, ShotLayout layout, List<string> trace)
    {
        Assert.True(await library.SaveShotLayoutsAsync([layout]), library.Status);
        return await service.CueLayoutAsync(layout.Id, (scene, _) => { lock (_commands) _commands.Add(("scene-select:" + scene, default)); trace.Add(scene); return Task.FromResult(true); }, null);
    }

    [Fact] public async Task CueLayoutWithPlayOutOthersArmsSuppressionForItsScene()
    {
        var title = Title("title", Only("intro"));
        var (library, service) = await Build(title);
        var result = await CueLayout(service, library, new ShotLayout { Id = "clean-intro", Name = "Clean intro", SceneId = "intro", RowIds = [], PlayOutOthers = true }, []);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal("scene-select:intro", Commands[0].Action);
        Assert.Equal("graphics.cut.ties", Commands[1].Action);
        Assert.Equal("intro", Commands[1].Body.GetProperty("sceneId").GetString());
        Assert.True(Commands[1].Body.GetProperty("suppressEntries").GetBoolean());
    }

    [Fact] public async Task CueLayoutWithoutPlayOutOthersClearsSuppression()
    {
        var plain = Title("plain");
        var (library, service) = await Build(plain);
        var result = await CueLayout(service, library, new ShotLayout { Id = "open", Name = "Open", SceneId = "intro", RowIds = ["plain"] }, []);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal("graphics.cut.ties", Commands[1].Action);
        Assert.False(Commands[1].Body.GetProperty("suppressEntries").GetBoolean());
        // Before any cue of its own rows.
        Assert.True(Array.FindIndex(Commands, c => c.Action == "graphics.cut.ties") < Array.FindIndex(Commands, c => c.Action == "graphics.instance.cue"));
    }

    [Fact] public async Task LayoutWithoutASceneSendsNoCutTies()
    {
        var plain = Title("plain");
        var (library, service) = await Build(plain);
        var result = await CueLayout(service, library, new ShotLayout { Id = "keep", Name = "Keep", SceneId = "", RowIds = ["plain"], PlayOutOthers = true }, []);
        Assert.True(result.Accepted, result.Reason);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.cut.ties");
    }

    [Fact] public async Task ARefusedCutTiesRefusesTheLayoutBeforeAnyCue()
    {
        var plain = Title("plain");
        var (library, service) = await Build(plain);
        _refuseCutTies = "invalid-cut-ties";
        var result = await CueLayout(service, library, new ShotLayout { Id = "open", Name = "Open", SceneId = "intro", RowIds = ["plain"] }, []);
        Assert.False(result.Accepted);
        Assert.Equal("Open: could not set the scene's tied graphics for this Take: invalid-cut-ties", result.Reason);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.cue");
    }

    // ---- P3 final review fixes --------------------------------------------------------------

    private static GraphicsPlaylistRow WithHeading(GraphicsPlaylistRow row, string heading) =>
        row with { Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["heading"] = JsonSerializer.SerializeToElement(heading) } };
    private string? HeadingOf(string instanceId) =>
        _state.Instances.Single(i => i.InstanceId == instanceId).Fields is { } fields ? JsonSerializer.SerializeToElement(fields, Json).GetProperty("heading").GetString() : null;

    [Fact] public async Task AnOffAirEditReachesTheArmedHiddenInstanceBeforeTheNextCut()
    {
        // C2: the core enters a tied row from its instance's draft; an edit made while it is off air must reach that draft.
        var row = WithHeading(Title("title", Only("interview")), "Guest");
        var (library, service) = await Build(row);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal("Guest", HeadingOf(IdOf(row)));
        Clear();
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, "Ada Lovelace")]), library.Status);
        service.Observe(_state);
        var armed = await service.ArmTiedRowsAsync();
        Assert.True(armed.Accepted, armed.Reason);
        var update = Commands.Single(c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("fields", out _)).Body;
        Assert.Equal("cue", update.GetProperty("target").GetString());
        Assert.Equal("Ada Lovelace", update.GetProperty("fields").GetProperty("heading").GetString());
        Assert.Equal("Ada Lovelace", HeadingOf(IdOf(row)));  // the draft a cut into Interview enters
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
        // Same content again: nothing sent.
        Clear(); service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.update");
    }

    [Fact] public async Task AnArmedInstanceOnProgramOrCuedIsNotRefreshedByTheArm()
    {
        // Program changes only through Show or Update on air; a cue only through Cue.
        var row = WithHeading(Title("title", Only("interview")), "Guest");
        var (library, service) = await Build(row);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        _state = _state with { Instances = _state.Instances.Select(i => i with { ProgramRevision = i.Revision, Visibility = "on-air" }).ToArray() };
        Clear();
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, "Ada Lovelace")]), library.Status);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("fields", out _));
        Assert.Equal("Guest", HeadingOf(IdOf(row)));
    }

    [Fact] public async Task TiedRowsCarryTheirRailOrderAndAMoveResendsIt()
    {
        // I1: B's instance exists first (shown earlier in the show), A is armed later. The core orders entering ties by tieOrder, so A
        // (top of the rail) must carry 0 and B 1, whatever the creation order; Manage's conflict line names the same row.
        var a = Title("a", Only("interview")); var b = Title("b", Only("interview"));
        _state = _state with { Instances = [Existing(b, "centered-title", scope: "scene") with { SceneIds = ["interview"], FollowScene = true }] };
        var (library, service) = await Build(a, b);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(0, _state.Instances.Single(i => i.InstanceId == IdOf(a)).TieOrder);
        Assert.Equal(1, _state.Instances.Single(i => i.InstanceId == IdOf(b)).TieOrder);
        var lines = GraphicsSceneTieRules.Conflicts([a, b], _ => GraphicsSlots.LowerThird, false);
        Assert.Contains(lines, l => l.EndsWith($"only {a.Name} enters.", StringComparison.Ordinal));
        // The operator moves B to the top: the next arm re-sends both orders.
        Clear();
        Assert.True(await library.SavePlaylistAsync([b, a]), library.Status);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(0, _state.Instances.Single(i => i.InstanceId == IdOf(b)).TieOrder);
        Assert.Equal(1, _state.Instances.Single(i => i.InstanceId == IdOf(a)).TieOrder);
        Assert.All(Commands.Where(c => c.Action == "graphics.instance.update"), c => Assert.True(c.Body.TryGetProperty("tieOrder", out _)));
        lines = GraphicsSceneTieRules.Conflicts([b, a], _ => GraphicsSlots.LowerThird, false);
        Assert.Contains(lines, l => l.EndsWith($"only {b.Name} enters.", StringComparison.Ordinal));
    }

    [Fact] public async Task ASavedRowThatFailsToArmForAnotherReasonIsRecordedForTheReply()
    {
        // T6: not capacity, so not "Not armed"; the ties.set reply reads it per row.
        var row = Title("title", Only("interview"));
        var (_, service) = await Build(row);
        _refuseCreate = "graphics-preparation-failed";
        service.Observe(_state);
        Assert.False((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal("graphics-preparation-failed", service.ArmFailure(row.Id));
        Assert.Equal((row.Name, "graphics-preparation-failed"), service.SavedRowArmFailure(row.Id));
        Assert.Empty(service.NotArmedRowIds());
        _refuseCreate = null;
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Null(service.ArmFailure(row.Id));
    }

    [Fact] public async Task AddingANamesListToAnOnlyInRowIsRefusedWithTheReason()
    {
        // I3: the generic "invalid or duplicate row" told the operator nothing.
        var row = Title("title", Only("interview"));
        var (library, _) = await Build(row);
        var listed = row with { Variants = [new GraphicsPlaylistVariant { Id = "ada", Name = "Ada" }] };
        Assert.False(await library.SavePlaylistAsync([listed]));
        Assert.Contains(GraphicsSceneTieRules.NamesListNeedsExcept, library.Status);
        Assert.Equal("Rows with a names list can only use All except. Change the scenes first.", GraphicsSceneTieRules.NamesListNeedsExcept);
        Assert.Same(row.SceneTies, library.Document.Playlist.Single().SceneTies);  // nothing saved
        // With All except it saves.
        Assert.True(await library.SavePlaylistAsync([listed with { SceneTies = Except("slides") }]), library.Status);
    }

    // ---- P3 residual: an edit made while the tied row is drawn reaches its instance once it is undrawn ----

    private void SetProgram(string instanceId, bool onProgram, string visibility) =>
        _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == instanceId
            ? i with { ProgramRevision = onProgram ? i.Revision : 0, Visibility = visibility } : i).ToArray() };

    private async Task<bool> Eventually(Func<bool> condition)
    {
        for (var i = 0; i < 200; i++) { if (condition()) return true; await Task.Delay(10); }
        return condition();
    }

    [Fact] public async Task AnOnAirEditWithoutUpdateEntersOnTheNextCutBackIntoTheScene()
    {
        var row = WithHeading(Title("title", Only("interview")), "Ada");
        var (library, service) = await Build(row);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        var id = IdOf(row);
        // Program cuts into Interview: the row is on air. The operator types the next name and does not press Update on air.
        SetProgram(id, true, "on-air");
        service.Observe(_state);
        Clear();
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, "Ada Lovelace")]), library.Status);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal("Ada", HeadingOf(id));  // Program is untouched while on air: the row stays amber for Update on air
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("fields", out _));
        // Cut away: the row plays its exit. Still drawn, so still nothing is sent.
        _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == id ? i with { Visibility = "exiting" } : i).ToArray() };
        service.Observe(_state);
        await Task.Delay(50);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("fields", out _));
        // The exit ends: undrawn. One arm refreshes the draft the next cut into Interview enters.
        SetProgram(id, false, "hidden");
        service.Observe(_state);
        Assert.True(await Eventually(() => HeadingOf(id) == "Ada Lovelace"), "the entering plate carries the edit");
        var update = Commands.Single(c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("fields", out _)).Body;
        Assert.Equal("cue", update.GetProperty("target").GetString());
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
        // Bounded: later snapshots send nothing more.
        Clear();
        service.Observe(_state); service.Observe(_state);
        await Task.Delay(50);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.update");
    }

    [Fact] public async Task AnUnchangedOnAirRowIsNotMarkedForRefresh()
    {
        // The arm skips an on-air instance whose draft already has the row's content; it closes normally and nothing is re-sent later.
        var row = WithHeading(Title("title", Only("interview")), "Ada");
        var (_, service) = await Build(row);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        var id = IdOf(row);
        SetProgram(id, true, "on-air");
        service.Observe(_state);
        Clear();
        SetProgram(id, false, "hidden");
        service.Observe(_state);
        await Task.Delay(50);
        Assert.Empty(Commands);
    }

    // ---- P3 residual-2: a refused stale refresh is tried once per (instance, row content, epoch) ----

    private int ContentUpdates() => Commands.Count(c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("fields", out _));

    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service, GraphicsPlaylistRow Row, string Id)> StaleOffAir(string heading)
    {
        var row = WithHeading(Title("title", Only("interview")), "Ada");
        var (library, service) = await Build(row);
        service.Observe(_state);
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        var id = IdOf(row);
        SetProgram(id, true, "on-air");
        service.Observe(_state);
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, heading)]), library.Status);
        service.Observe(_state);
        await service.ArmTiedRowsAsync();
        Clear();
        return (library, service, row, id);
    }

    [Fact] public async Task ARefusedStaleRefreshIsSentOnceAcrossManySnapshots()
    {
        var (_, service, row, id) = await StaleOffAir("Ada Lovelace");
        _refuseContentUpdate = "graphics-resident-revision-capacity";
        SetProgram(id, false, "hidden");
        for (var i = 0; i < 20; i++) { service.Observe(_state); await Task.Delay(10); }
        Assert.True(await Eventually(() => ContentUpdates() == 1));
        await Task.Delay(100);
        for (var i = 0; i < 10; i++) { service.Observe(_state); await Task.Delay(10); }
        Assert.Equal(1, ContentUpdates());
        // A later arm for an unrelated reason does not retry it either.
        await service.ArmTiedRowsAsync();
        Assert.Equal(1, ContentUpdates());
        // The row says so, with the core's reason.
        Assert.Equal(GraphicsPlayoutService.RefreshRefusedNote("graphics-resident-revision-capacity"), service.NotArmedReason(row.Id));
        Assert.Equal("Ada", HeadingOf(id));
    }

    [Fact] public async Task AContentChangeRetriesARefusedRefreshOnceAndSuccessClearsTheNote()
    {
        var (library, service, row, id) = await StaleOffAir("Ada Lovelace");
        _refuseContentUpdate = "template-version-not-installed";
        SetProgram(id, false, "hidden");
        service.Observe(_state);
        Assert.True(await Eventually(() => ContentUpdates() == 1));
        // The operator edits again: one more try (and only one).
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, "Ada King")]), library.Status);
        service.Observe(_state);
        await service.ArmTiedRowsAsync();
        for (var i = 0; i < 10; i++) { service.Observe(_state); await Task.Delay(10); }
        Assert.Equal(2, ContentUpdates());
        // The core accepts the next try: the draft carries the edit and the note ends.
        _refuseContentUpdate = null;
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, "Ada Lovelace")]), library.Status);
        service.Observe(_state);
        await service.ArmTiedRowsAsync();
        Assert.True(await Eventually(() => HeadingOf(id) == "Ada Lovelace"));
        Assert.Null(service.NotArmedReason(row.Id));
    }

    [Fact] public async Task AStaleRowThatStopsBeingArmableLosesItsMarkAndNote()
    {
        var (library, service, row, id) = await StaleOffAir("Ada Lovelace");
        _refuseContentUpdate = "source-identity-changed";
        SetProgram(id, false, "hidden");
        service.Observe(_state);
        Assert.True(await Eventually(() => service.NotArmedReason(row.Id) is not null));
        // Untied ("All scenes"): nothing to refresh for the next cut any more.
        Assert.True(await library.SavePlaylistAsync([WithHeading(row, "Ada Lovelace") with { SceneTies = null }]), library.Status);
        service.Observe(_state);
        await service.ArmTiedRowsAsync();
        Assert.Null(service.NotArmedReason(row.Id));
        var before = ContentUpdates();
        for (var i = 0; i < 10; i++) { service.Observe(_state); await Task.Delay(10); }
        Assert.Equal(before, ContentUpdates());
    }

    /// <summary>Programme final review I4: the arm takes the playout gate one step at a time, so an operator press issued during a long arm
    /// runs between two arm steps instead of waiting for the whole loop.</summary>
    [Fact] public async Task AnOperatorPressDuringALongArmRunsBetweenArmStepsNotAfterTheWholeArm()
    {
        _capacity = 32;
        var a = Title("a", Only("interview")); var b = Title("b", Only("interview")); var logo = Logo();
        var (_, service) = await Build(a, b, logo);
        var holdA = HoldCreate(IdOf(a)); var holdB = HoldCreate(IdOf(b));
        var arm = service.ArmTiedRowsAsync();
        await holdA.Reached.Task.WaitAsync(TimeSpan.FromSeconds(5));
        var press = service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(logo));
        holdA.Release.SetResult();
        // The arm's next step (row b) is held, so the arm cannot finish; the press must still complete.
        var pressed = await press.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(pressed.Accepted, pressed.Reason);
        Assert.False(arm.IsCompleted);
        holdB.Release.SetResult();
        var armed = await arm.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(armed.Accepted, armed.Reason);
        Assert.Contains(_state.Instances, i => i.InstanceId == IdOf(b));
    }

    /// <summary>I4: repeated arm requests while one runs are coalesced: they share one further pass, never one pass each.</summary>
    [Fact] public async Task ArmRequestsDuringARunningArmAreCoalescedIntoOneMorePass()
    {
        _capacity = 32;
        var a = Title("a", Only("interview"));
        var (library, service) = await Build(a);
        var holdA = HoldCreate(IdOf(a));
        var first = service.ArmTiedRowsAsync();
        await holdA.Reached.Task.WaitAsync(TimeSpan.FromSeconds(5));
        var b = Title("b", Only("interview"));
        Assert.True(await library.SavePlaylistAsync([a, b]), library.Status);
        var more = Enumerable.Range(0, 5).Select(_ => service.ArmTiedRowsAsync()).ToArray();
        holdA.Release.SetResult();
        var results = await Task.WhenAll([first, .. more]).WaitAsync(TimeSpan.FromSeconds(5));
        Assert.All(results, r => Assert.True(r.Accepted, r.Reason));
        // The coalesced pass armed the row saved during the first pass, and every caller got that outcome.
        Assert.Equal(1, Commands.Count(c => c.Action == "graphics.instance.create" && c.Body.GetProperty("instanceId").GetString() == IdOf(b)));
        Assert.Equal(1, Commands.Count(c => c.Action == "graphics.instance.create" && c.Body.GetProperty("instanceId").GetString() == IdOf(a)));
    }
}
