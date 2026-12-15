using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P4 Task 7: Tile names on air. One plate per person, one group trigger for Show and Hide, joiners shown alone, renames of a
/// drawn plate wait for Update, renames of an armed (undrawn) plate go to Program guarded by whileUndrawn.</summary>
public sealed class GraphicsPlayoutTileNamesTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-tilenames-" + Guid.NewGuid().ToString("N"));
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private string? _refuseProgramWhileUndrawn;
    private int _generation = 1;
    private string _hideVisibility = "hidden";
    private TaskCompletionSource? _blockCreate;
    private Exception? _throwOnCreate;
    private GraphicsWorkspaceLibrary? _library;
    private int _refuseHolds;

    private static NativeGraphicsTemplate Template(string id, string tileName, params string[] fields) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = "declarative", TileName = tileName,
        Pack = new() { Id = "talk-studio", Name = "Talk studio" }, ManifestHash = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(id))).ToLowerInvariant(),
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1 }),
        Fields = fields.Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string", Default = JsonSerializer.SerializeToElement("") }).ToArray() };

    private const string Full = "talk-studio-tile-name", Compact = "talk-studio-tile-name-compact";
    private static readonly GraphicsPlaylistRow Row = new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = Full, TemplateVersion = 1 };

    private NativeGraphicsState _state = new() {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = [Template(Full, "full", "name", "title"), Template(Compact, "compact", "name")],
        Sources = []
    };

    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }
    private NativeGraphicsState? Observe() => _state;
    private (string Action, JsonElement Body)[] Commands { get { lock (_commands) return [.. _commands]; } }
    private (string Action, JsonElement Body)[] Of(string action) => Commands.Where(c => c.Action == action).ToArray();
    private void Clear() { lock (_commands) _commands.Clear(); }

    private static GraphicsTileNameCandidate Person(string name, int slot, string title = "CTO") => new("zoom:" + name.ToLowerInvariant(), slot, true, false, name, title, null);
    private static string PlateId(string name) => GraphicsPlayoutService.InstanceIdFor("tile-names", "zoom:" + name.ToLowerInvariant());

    private void SetSources(params string[] names) => _state = _state with { Sources = [.. names.Select(n => new NativeGraphicsSource {
        VideoOn = true, DisplayName = n, Identity = new() { SourceId = "zoom:" + n.ToLowerInvariant(), InstanceId = "inst-" + n, ProcessEpoch = "pe", Generation = _generation } })] };

    private NativeGraphicsInstance Find(string name) => _state.Instances.Single(i => i.InstanceId == PlateId(name));
    private void Change(string name, Func<NativeGraphicsInstance, NativeGraphicsInstance> change) =>
        _state = _state with { Instances = [.. _state.Instances.Select(i => i.InstanceId == PlateId(name) ? change(i) : i)] };
    private void Draw(string name, bool drawn) => Change(name, i => i with { Tile = i.Tile! with { Drawn = drawn } });

    private async Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        // A one-shot gate on the next create, so a test can hold a sync step in flight.
        if (action == "graphics.instance.create" && Interlocked.Exchange(ref _blockCreate, null) is { } block) await block.Task;
        if (action == "graphics.instance.create" && _throwOnCreate is { } boom) throw boom;
        if (action == "graphics.group.trigger" && body.Contains("\"hold\"", StringComparison.Ordinal) && _refuseHolds > 0) {
            _refuseHolds--; lock (_commands) _commands.Add((action, JsonDocument.Parse(body).RootElement.Clone()));
            return new NativeGraphicsOperationResult { Reason = "graphics-command-overloaded" };
        }
        return await InvokeCore(action, body, cancellation);
    }

    private Task<NativeGraphicsOperationResult> InvokeCore(string action, string body, CancellationToken cancellation)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); lock (_commands) _commands.Add((action, input));
        var id = input.TryGetProperty("instanceId", out var rawId) ? rawId.GetString()! : "";
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        static NativeGraphicsOperationResult Ok(string id, long revision, string reason = "accepted") => new() { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = reason };
        static NativeGraphicsInstance Shown(NativeGraphicsInstance i) => i with {
            ProgramRevision = i.Revision, Visibility = "visible", ProgramFields = i.Fields, ProgramTemplateVersion = i.TemplateVersion, ProgramAnimations = i.Animations,
            ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image, ProgramPalette = i.Palette, ProgramMotionStyle = i.MotionStyle };
        // Like the core (#1420 Task 9): the pack motion style a revision was sent with; absent on an update keeps it.
        static string? StyleOf(JsonElement input, string? current) =>
            input.TryGetProperty("motionStyle", out var ms) ? (ms.ValueKind == JsonValueKind.String ? ms.GetString() : null) : current;
        switch (action) {
            case "graphics.instance.create":
                if (_state.Instances.Count >= 32) return Task.FromResult(new NativeGraphicsOperationResult { Reason = "instance-capacity" });
                _state = _state with { Instances = [.. _state.Instances, new() {
                    InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!, TemplateVersion = input.GetProperty("templateVersion").GetInt32(),
                    Scope = input.TryGetProperty("scope", out var createScope) ? createScope.GetString()! : "global", Palette = input.TryGetProperty("palette", out var pal) ? pal.Clone() : null,
                    SceneIds = Strings(input, "sceneIds"), ExceptSceneIds = Strings(input, "exceptSceneIds"), FollowScene = input.TryGetProperty("followScene", out var createFollow) && createFollow.GetBoolean(), Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Json)!, MotionStyle = StyleOf(input, null),
                    Placement = input.TryGetProperty("placement", out var place) && place.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<NativeGraphicsPlacement>(place, Json) : null,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Json)!,
                    Binding = input.TryGetProperty("binding", out var b) && b.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<SourceInstanceIdentity>(b, Json) : null,
                    Slot = input.TryGetProperty("slot", out var slot) ? slot.GetString()! : GraphicsSlots.Free,
                    SlotGroup = input.TryGetProperty("slotGroup", out var slotGroup) ? slotGroup.GetString()! : "",
                    Tile = input.TryGetProperty("tile", out var t) && t.ValueKind == JsonValueKind.Object
                        ? new NativeGraphicsTile(t.GetProperty("compactTemplateId").GetString()!, t.GetProperty("compactTemplateVersion").GetInt32(), "not-in-scene", "", false) : null }] };
                return Task.FromResult(Ok(id, 1));
            case "graphics.instance.update": {
                if (input.TryGetProperty("scope", out var tieScope)) {
                    // Tie metadata (P3) never bumps the revision and never touches Program (graphics-scene-tie-updated).
                    _state = _state with { Instances = Map(i => i with { Scope = tieScope.GetString()!, SceneIds = Strings(input, "sceneIds"), ExceptSceneIds = Strings(input, "exceptSceneIds"),
                        FollowScene = input.TryGetProperty("followScene", out var tf) && tf.GetBoolean() }) };
                    return Task.FromResult(Ok(id, _state.Instances.Single(i => i.InstanceId == id).Revision, "graphics-scene-tie-updated"));
                }
                if (input.TryGetProperty("slot", out var newSlot) || input.TryGetProperty("slotGroup", out _)) {
                    _state = _state with { Instances = Map(i => i with { Slot = input.TryGetProperty("slot", out var s) ? s.GetString()! : i.Slot, SlotGroup = input.TryGetProperty("slotGroup", out var g) ? g.GetString()! : i.SlotGroup }) };
                    return Task.FromResult(Ok(id, _state.Instances.Single(i => i.InstanceId == id).Revision, "graphics-slot-metadata-updated"));
                }
                var program = input.GetProperty("target").GetString() == "program";
                var guarded = input.TryGetProperty("whileUndrawn", out var w) && w.GetBoolean();
                if (program && guarded && (_refuseProgramWhileUndrawn is not null || _state.Instances.Single(i => i.InstanceId == id).Tile?.Drawn == true))
                    return Task.FromResult(new NativeGraphicsOperationResult { Reason = _refuseProgramWhileUndrawn ?? "graphics-plate-drawn" });
                var revision = _state.Instances.Single(i => i.InstanceId == id).Revision + 1;
                _state = _state with { Instances = Map(i => {
                    var next = i with { Revision = revision,
                        Fields = input.TryGetProperty("fields", out var fields) ? JsonSerializer.Deserialize<NativeGraphicsFields>(fields, Json)! : i.Fields,
                        Binding = input.TryGetProperty("binding", out var nb) && nb.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<SourceInstanceIdentity>(nb, Json) : i.Binding,
                        Palette = input.TryGetProperty("palette", out var np) ? np.Clone() : i.Palette,
                        Placement = input.TryGetProperty("placement", out var nplace) ? (nplace.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<NativeGraphicsPlacement>(nplace, Json) : null) : i.Placement,
                        Animations = input.TryGetProperty("animations", out var na) && na.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<NativeGraphicsAnimations>(na, Json)! : i.Animations,
                        MotionStyle = StyleOf(input, i.MotionStyle),
                        Tile = input.TryGetProperty("tile", out var nt) && nt.ValueKind == JsonValueKind.Object && i.Tile is { } tile
                            ? tile with { CompactTemplateId = nt.GetProperty("compactTemplateId").GetString()!, CompactTemplateVersion = nt.GetProperty("compactTemplateVersion").GetInt32() } : i.Tile };
                    return program ? Shown(next) : next; }) };
                return Task.FromResult(Ok(id, revision));
            }
            case "graphics.group.trigger" when input.GetProperty("action").GetString() == "follow": {
                // Owner defect 2026-12-02: the core applies the group's ties to the Program scene now; the fake enters every member whose ties
                // follow it and clears the rest (the core's own rules are proven by the native GraphicsSceneTies.Follow* tests).
                if (_programScene.Length == 0) return Task.FromResult(new NativeGraphicsOperationResult { Reason = "graphics-group-no-program-scene" });
                var followGroup = input.GetProperty("slotGroup").GetString();
                bool Follows(NativeGraphicsInstance i) => i.FollowScene && (i.SceneIds.Count > 0 ? i.SceneIds.Contains(_programScene) : !i.ExceptSceneIds.Contains(_programScene));
                _state = _state with { Instances = [.. _state.Instances.Select(i => i.SlotGroup != followGroup ? i : Follows(i) ? (i.ProgramRevision > 0 ? i : Shown(i)) : i with { Visibility = "hidden", ProgramRevision = 0 })] };
                return Task.FromResult(Ok("", 0, "graphics-group-followed"));
            }
            case "graphics.group.trigger": {
                var show = input.GetProperty("action").GetString() == "show"; var group = input.GetProperty("slotGroup").GetString();
                var excludedIds = input.TryGetProperty("excludeIds", out var ex) ? ex.EnumerateArray().Select(e => e.GetString()!).ToHashSet() : [];
                _state = _state with { Instances = [.. _state.Instances.Select(i => i.SlotGroup == group ? (show ? (excludedIds.Contains(i.InstanceId) ? i : Shown(i)) : i with { Visibility = _hideVisibility }) : i)] };
                return Task.FromResult(Ok("", 0, "graphics-group-triggered"));
            }
            case "graphics.instance.trigger" when input.GetProperty("action").GetString() == "uncue":
                _state = _state with { Instances = Map(i => i with { CueRevision = 0, Cued = false, CuePending = false, CueOwner = "" }) };
                return Task.FromResult(Ok(id, 1));
            case "graphics.instance.trigger":
                _state = _state with { Instances = Map(i => input.GetProperty("action").GetString() == "show" ? Shown(i) : i with { Visibility = "hidden" }) };
                return Task.FromResult(Ok(id, 1));
            case "graphics.instance.cue": {
                var expected = input.GetProperty("expectedRevision").GetInt64();
                var owner = input.TryGetProperty("cueOwner", out var cueOwner) ? cueOwner.GetString()! : "";
                _state = _state with { Instances = Map(i => i with { CueRevision = expected, CuePending = false, Cued = true, CueOwner = owner }) };
                return Task.FromResult(Ok(id, expected));
            }
            case "graphics.instance.remove":
                _state = _state with { Instances = [.. _state.Instances.Where(i => i.InstanceId != id)] };
                return Task.FromResult(Ok(id, 0));
        }
        return Task.FromResult(Ok(id, 1));
    }

    private string _programScene = "";
    private static string[] Strings(JsonElement e, string name) => e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Array ? v.EnumerateArray().Select(x => x.GetString()!).ToArray() : [];

    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service)> Build(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession(Invoke, Observe); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        _library = library;
        var service = new GraphicsPlayoutService(library, Invoke, Observe, (_, _) => Task.CompletedTask, slotsEnabled: true);
        Assert.True(await library.SavePlaylistAsync(rows.Length == 0 ? [Row] : rows), library.Status);
        service.Observe(_state);
        Clear();
        return (library, service);
    }

    // ---- W6 Task 6.2 fix round 2: an operator Hide's group hold survives a core respawn ----
    private NativeGraphicsState WithHolds(string epoch, params string[] holds) =>
        _state with { CoreEpoch = epoch, SceneTies = new("interview", "", null, null) { GroupHolds = holds } };

    private async Task<bool> Eventually(Func<bool> ready)
    {
        for (var i = 0; i < 200 && !ready(); i++) await Task.Delay(10);
        return ready();
    }

    [Fact] public async Task AGroupHoldTheOldCoreHadIsReassertedOnARespawnedCoreUntilItIsListed()
    {
        var (_, service) = await Build();
        _state = WithHolds("core-a", "tile-names"); service.Observe(_state);
        Assert.Empty(Of("graphics.group.trigger")); // the first core of the session: nothing to re-assert
        _state = WithHolds("core-b"); service.Observe(_state); // respawned: no hold yet
        Assert.True(await Eventually(() => Of("graphics.group.trigger").Length == 1));
        var (_, body) = Of("graphics.group.trigger").Single();
        Assert.Equal(("tile-names", "hold", "core-b"), (body.GetProperty("slotGroup").GetString(), body.GetProperty("action").GetString(), body.GetProperty("coreEpoch").GetString()));
        Assert.False(body.TryGetProperty("excludeIds", out _));
        _state = WithHolds("core-b", "tile-names"); // the core lists it: confirmed, never asked again
        for (var i = 0; i < 5; i++) service.Observe(_state);
        await Task.Delay(50);
        Assert.Single(Of("graphics.group.trigger"));
        // A second respawn re-asserts it again.
        _state = WithHolds("core-c"); service.Observe(_state);
        Assert.True(await Eventually(() => Of("graphics.group.trigger").Length == 2));
    }

    [Fact] public async Task AGroupHoldReassertIsBoundedAndSkipsRowsThatAreNoLongerTileNames()
    {
        var (_, service) = await Build();
        _state = WithHolds("core-a", "tile-names", "deleted-row"); service.Observe(_state);
        _state = WithHolds("core-b");
        for (var i = 0; i < 20; i++) { service.Observe(_state); await Task.Delay(20); }
        var holds = Of("graphics.group.trigger");
        Assert.All(holds, h => Assert.Equal("tile-names", h.Body.GetProperty("slotGroup").GetString()));
        Assert.InRange(holds.Length, 1, GraphicsPlayoutService.HoldReassertAttempts);
    }

    private static bool IsHold((string Action, JsonElement Body) c) => c.Action == "graphics.group.trigger" && c.Body.GetProperty("action").GetString() == "hold";
    private static bool IsGroupShow((string Action, JsonElement Body) c) => c.Action == "graphics.group.trigger" && c.Body.GetProperty("action").GetString() == "show";

    // Review I2 (fix round 3): the operator's Show on the respawned core supersedes an owed re-assert, so no "hold" lands after it.
    [Fact] public async Task AnOperatorShowAfterARespawnSupersedesTheOwedHoldReassert()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        _state = WithHolds("core-a", "tile-names"); service.Observe(_state);
        _refuseHolds = 1; // the first re-assert is refused, so the hold stays owed into the retry window
        _state = WithHolds("core-b"); service.Observe(_state);
        Assert.True(await Eventually(() => Commands.Count(IsHold) == 1));
        Assert.True(await Eventually(() => service.OwedHolds().Count == 1));
        await Task.Delay(30); // the refused attempt is no longer in flight
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Empty(service.OwedHolds());
        var showAt = Array.FindLastIndex(Commands, c => IsGroupShow(c));
        Assert.True(showAt >= 0);
        for (var i = 0; i < 10; i++) { service.Observe(_state); await Task.Delay(15); } // the core still lists no hold
        Assert.DoesNotContain(Commands.Skip(showAt + 1), c => IsHold(c));
        Assert.Equal(1, Commands.Count(IsHold));
    }

    // The operator's Hide on the respawned core supersedes the owed re-assert too: its own Hide sets the hold there.
    [Fact] public async Task AnOperatorHideAfterARespawnSupersedesTheOwedHoldReassert()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        _state = WithHolds("core-a", "tile-names"); service.Observe(_state);
        _refuseHolds = 1;
        _state = WithHolds("core-b") with { Instances = _state.Instances }; service.Observe(_state);
        Assert.True(await Eventually(() => Commands.Count(IsHold) == 1));
        await Task.Delay(30);
        Assert.True((await service.HideTileNamesAsync("tile-names")).Accepted);
        Assert.Empty(service.OwedHolds());
        for (var i = 0; i < 10; i++) { service.Observe(_state); await Task.Delay(15); }
        Assert.Equal(1, Commands.Count(IsHold));
    }

    [Fact] public void HoldsToReassertIsTheOldCoresHoldsTheNewCoreLacks()
    {
        static bool Tile(string id) => id != "gone";
        Assert.Empty(GraphicsPlayoutService.HoldsToReassert("", new HashSet<string> { "t" }, "b", [], Tile));
        Assert.Empty(GraphicsPlayoutService.HoldsToReassert("a", new HashSet<string> { "t" }, "a", [], Tile));
        Assert.Equal(["t"], GraphicsPlayoutService.HoldsToReassert("a", new HashSet<string> { "t", "gone" }, "b", [], Tile));
        Assert.Empty(GraphicsPlayoutService.HoldsToReassert("a", new HashSet<string> { "t" }, "b", ["t"], Tile));
    }

    private async Task<GraphicsPlayoutService> ShownThree(bool drawn = true)
    {
        SetSources("Ada", "Bo", "Cy");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        foreach (var n in new[] { "Ada", "Bo", "Cy" }) Draw(n, drawn);
        service.Observe(_state); Clear();
        return service;
    }

    [Fact] public async Task ShowCreatesOnePlatePerPersonAndSendsOneGroupTrigger()
    {
        SetSources("Ada", "Bo", "Cy");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        var creates = Of("graphics.instance.create");
        Assert.Equal(3, creates.Length);
        foreach (var (_, body) in creates) {
            Assert.Equal("tile-names", body.GetProperty("slot").GetString());
            Assert.Equal("tile-names", body.GetProperty("slotGroup").GetString());
            Assert.Equal(JsonValueKind.Object, body.GetProperty("binding").ValueKind);
            Assert.Equal("talk-studio-tile-name-compact", body.GetProperty("tile").GetProperty("compactTemplateId").GetString());
            Assert.Equal(1, body.GetProperty("tile").GetProperty("compactTemplateVersion").GetInt32());
            Assert.Equal(Full, body.GetProperty("templateId").GetString());
        }
        var all = Commands.Select(c => c.Action).ToArray();
        Assert.Equal("graphics.group.trigger", all[^1]);
        var group = Assert.Single(Of("graphics.group.trigger")).Body;
        Assert.Equal("tile-names", group.GetProperty("slotGroup").GetString()); Assert.Equal("show", group.GetProperty("action").GetString());
        Assert.Empty(Of("graphics.instance.trigger"));
    }

    [Fact] public async Task PersonWithNoTitleGetsTheCompactTemplateAsTheirFullPlate()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "")]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Equal(Full, Find("Ada").TemplateId);
        Assert.Equal(Compact, Find("Bo").TemplateId);
        var bo = Of("graphics.instance.create").Single(c => c.Body.GetProperty("instanceId").GetString() == PlateId("Bo")).Body;
        Assert.False(bo.GetProperty("fields").TryGetProperty("title", out _));
    }

    [Fact] public async Task HideIsOneGroupTrigger()
    {
        var service = await ShownThree();
        var result = await service.HideTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        var group = Assert.Single(Commands);
        Assert.Equal("graphics.group.trigger", group.Action); Assert.Equal("hide", group.Body.GetProperty("action").GetString());
        Assert.Equal("tile-names", group.Body.GetProperty("slotGroup").GetString());
    }

    [Fact] public async Task ToggleWhileArmedHides()
    {
        var service = await ShownThree(drawn: false); // group up, nothing drawn: armed
        Assert.Empty(service.Strip.OnProgram); Assert.Equal(3, service.Strip.Armed.Count);
        var result = await service.ToggleTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        var group = Assert.Single(Commands);
        Assert.Equal("hide", group.Body.GetProperty("action").GetString());
    }

    [Fact] public async Task ToggleWithNothingUpShows()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ToggleTileNamesAsync("tile-names")).Accepted);
        Assert.Equal("show", Assert.Single(Of("graphics.group.trigger")).Body.GetProperty("action").GetString());
    }

    [Fact] public async Task ArmedPlatesAreNotOnProgramForTally()
    {
        var service = await ShownThree(drawn: false);
        Assert.All(_state.Instances, i => Assert.False(GraphicsPlayoutService.IsOnProgram(i)));
        Assert.Empty(service.Strip.OnProgram);
        Assert.Equal(3, service.Strip.Armed.Count);
        Assert.Empty(service.RowUp("tile-names"));
        Assert.NotEmpty(service.ToggleUp("tile-names"));
        Draw("Ada", true); service.Observe(_state);
        Assert.Single(service.Strip.OnProgram); Assert.Equal(2, service.Strip.Armed.Count);
    }

    [Fact] public async Task JoinerWhileUpGetsShownAlone()
    {
        var service = await ShownThree();
        SetSources("Ada", "Bo", "Cy", "Di");
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3), Person("Di", 4)]);
        await service.SyncTileNamesAsync();
        Assert.Single(Of("graphics.instance.create"));
        var show = Assert.Single(Of("graphics.instance.trigger"));
        Assert.Equal(PlateId("Di"), show.Body.GetProperty("instanceId").GetString()); Assert.Equal("show", show.Body.GetProperty("action").GetString());
        Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task RowNotInUseCreatesNothingInTheBackground()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]);
        await service.SyncTileNamesAsync();
        Assert.Empty(Commands);
    }

    [Fact] public async Task RenameOfADrawnPlateWaitsForUpdate()
    {
        var service = await ShownThree();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        Assert.False(service.RowDirtyOnAir("tile-names"));
        service.ObserveTileNames([Person("Ada Lovelace", 1) with { SourceId = "zoom:ada" }, Person("Bo", 2), Person("Cy", 3)]);
        await service.SyncTileNamesAsync();
        var update = Assert.Single(Of("graphics.instance.update"));
        Assert.Equal("cue", update.Body.GetProperty("target").GetString());
        Assert.Equal("Ada Lovelace", update.Body.GetProperty("fields").GetProperty("name").GetString());
        Assert.True(service.RowDirtyOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        var program = Assert.Single(Of("graphics.instance.update"));
        Assert.Equal("program", program.Body.GetProperty("target").GetString());
        Assert.Equal(PlateId("Ada"), program.Body.GetProperty("instanceId").GetString());
        Assert.False(program.Body.TryGetProperty("whileUndrawn", out _));
    }

    [Fact] public async Task RenameOfAnArmedPlateGoesStraightToProgramGuarded()
    {
        var service = await ShownThree(drawn: false);
        service.ObserveTileNames([Person("Ada Lovelace", 1) with { SourceId = "zoom:ada" }, Person("Bo", 2), Person("Cy", 3)]);
        await service.SyncTileNamesAsync();
        var update = Assert.Single(Of("graphics.instance.update"));
        Assert.Equal("program", update.Body.GetProperty("target").GetString());
        Assert.True(update.Body.GetProperty("whileUndrawn").GetBoolean());
        Assert.Equal("Ada Lovelace", update.Body.GetProperty("fields").GetProperty("name").GetString());
    }

    [Fact] public async Task GuardedRenameThatFindsThePlateDrawnFallsBackToTheDraft()
    {
        var service = await ShownThree(drawn: false);
        _refuseProgramWhileUndrawn = "graphics-plate-drawn";
        service.ObserveTileNames([Person("Ada Lovelace", 1) with { SourceId = "zoom:ada" }, Person("Bo", 2), Person("Cy", 3)]);
        await service.SyncTileNamesAsync();
        var updates = Of("graphics.instance.update");
        Assert.Equal(2, updates.Length);
        Assert.Equal("program", updates[0].Body.GetProperty("target").GetString());
        Assert.Equal("cue", updates[1].Body.GetProperty("target").GetString());
        Assert.False(updates[1].Body.TryGetProperty("whileUndrawn", out _));
    }

    [Fact] public async Task LeaverIsRemovedOnlyWhenNotPresented()
    {
        var service = await ShownThree();
        Draw("Cy", false); Change("Cy", i => i with { ProgramRevision = 0, Visibility = "hidden" }); // Cy never aired
        service.Observe(_state);
        service.ObserveTileNames([Person("Ada", 1)]);
        await service.SyncTileNamesAsync();
        var removes = Of("graphics.instance.remove");
        Assert.Equal(PlateId("Cy"), Assert.Single(removes).Body.GetProperty("instanceId").GetString());
        Assert.Contains(_state.Instances, i => i.InstanceId == PlateId("Bo")); // drawn: left to the core
        Assert.Empty(Of("graphics.instance.trigger"));
        // After the group's Hide the leaver is removed.
        Change("Bo", i => i with { Visibility = "hidden" }); Draw("Bo", false); service.Observe(_state);
        await service.SyncTileNamesAsync();
        Assert.Equal(2, Of("graphics.instance.remove").Length);
    }

    // Solo names round 2 (review: S16): past the 16-plate cap a pushed-out plate that is up but not drawn (armed) is taken down and then
    // removed, so repeated speaker changes never pile plates up in the core; a drawn plate is never pulled while it is drawn.
    [Fact] public async Task RepeatedSpeakerChangesPastTheCapNeverPileUpPlatesAndNeverPullADrawnOne()
    {
        var names = Enumerable.Range(1, 18).Select(i => $"P{i:00}").ToArray();
        SetSources(names);
        GraphicsTileNameCandidate[] People(string speaker) =>
            [.. names.Select((n, i) => Person(n, i + 1) with { Priority = n == speaker })];
        var (_, service) = await Build(Row);
        service.ObserveTileNames(People("P17"));
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        int PlatesInCore() => _state.Instances.Count(i => i.Tile is not null);
        Assert.Equal(16, PlatesInCore());
        Draw("P17", true); service.Observe(_state);
        var previous = "P17";
        foreach (var speaker in new[] { "P18", "P17", "P18", "P05", "P18", "P17" })
        {
            // The new speaker is on Program (solo): the previous one is no longer drawn.
            Draw(previous, false);
            if (_state.Instances.Any(i => i.InstanceId == PlateId(speaker))) Draw(speaker, true);
            service.Observe(_state);
            Clear();
            var drawn = _state.Instances.Where(i => i.Tile is { Drawn: true }).Select(i => i.InstanceId).ToHashSet();
            service.ObserveTileNames(People(speaker));
            await service.SyncTileNamesAsync();
            service.Observe(_state);
            await service.SyncTileNamesAsync();  // the plate taken down is removed on the next pass
            Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.remove" or "graphics.instance.trigger" &&
                c.Body.TryGetProperty("action", out var a) is var hasAction && (!hasAction || a.GetString() == "hide") &&
                drawn.Contains(c.Body.GetProperty("instanceId").GetString()!));
            Assert.Contains(_state.Instances, i => i.InstanceId == PlateId(speaker));     // the speaker always has a plate
            Assert.True(PlatesInCore() <= 16, $"{PlatesInCore()} plates in the core after {speaker} took over");
            if (_state.Instances.Any(i => i.InstanceId == PlateId(speaker))) Draw(speaker, true);
            previous = speaker;
        }
        // The people list never says "more than 16 people" for someone whose plate is still in the core.
        var overLimit = service.TilePeople("tile-names").Where(p => p.Reason == "over-limit").Select(p => PlateId(p.Name)).ToHashSet();
        Assert.DoesNotContain(_state.Instances, i => overLimit.Contains(i.InstanceId));
    }

    [Fact] public async Task RejoinRebindsTheSamePlateId()
    {
        var service = await ShownThree();
        _generation = 2; SetSources("Ada", "Bo", "Cy");
        service.Observe(_state);
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        await service.SyncTileNamesAsync();
        Assert.Empty(Of("graphics.instance.create")); Assert.Empty(Of("graphics.instance.remove"));
        var rebinds = Of("graphics.instance.update");
        Assert.Equal(3, rebinds.Length);
        Assert.All(rebinds, r => Assert.Equal(2, r.Body.GetProperty("binding").GetProperty("generation").GetInt32()));
        Assert.Equal(2, Find("Ada").Binding!.Generation);
    }

    [Fact] public async Task HiddenPersonPlateIsHiddenWithItsOwnExit()
    {
        var service = await ShownThree();
        Assert.True(await _library!.SavePlaylistAsync([Row with { HiddenSourceIds = ["zoom:bo"] }]));
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        await service.SyncTileNamesAsync();
        var hide = Assert.Single(Of("graphics.instance.trigger"));
        Assert.Equal(PlateId("Bo"), hide.Body.GetProperty("instanceId").GetString()); Assert.Equal("hide", hide.Body.GetProperty("action").GetString());
        Assert.Empty(Of("graphics.instance.remove")); Assert.Empty(Of("graphics.group.trigger"));
        Assert.Contains(service.TileSkipped, s => s.SourceId == "zoom:bo" && s.Reason == "hidden");
    }

    [Fact] public async Task NobodyNamedRefusesShowWithTheReason()
    {
        var (_, service) = await Build();
        service.ObserveTileNames([]);
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.False(result.Accepted);
        Assert.Equal("Tile names: nobody on the show has a name yet. Fix names in the Tile names list.", result.Reason);
        Assert.Empty(Commands);
    }

    [Fact] public async Task MoreNamedPeopleThanFreeInstancesShowsWhatFitsAndSaysWhoDidNot()
    {
        SetSources("Ada", "Bo", "Cy", "Di");
        _state = _state with { Instances = [.. Enumerable.Range(0, 30).Select(n => new NativeGraphicsInstance { InstanceId = "other-" + n, Revision = 1 })] };
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3), Person("Di", 4)]);
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(2, Of("graphics.instance.create").Length);
        Assert.Single(Of("graphics.group.trigger"));
        var skipped = service.TileSkipped.Where(s => s.Reason == "no-room").Select(s => s.SourceId).ToArray();
        Assert.Equal(["zoom:cy", "zoom:di"], skipped);
        Assert.Equal("not enough room for more tile names", GraphicsPlayoutService.TileSkipText("no-room"));
    }

    [Fact] public async Task CueCuesEveryPlateRidingTheTake()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        var result = await service.CueTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        var cues = Of("graphics.instance.cue");
        Assert.Equal(2, cues.Length);
        Assert.All(cues, c => Assert.True(c.Body.GetProperty("rideTake").GetBoolean()));
        Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task PlayInAndPlayOutOfTheRowEntryRouteToTheGroup()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]);
        var entry = GraphicsPlayoutService.EntryFor(Row);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.True((await service.PlayOutAsync(entry)).Accepted);
        var groups = Of("graphics.group.trigger");
        Assert.Equal(["show", "hide"], groups.Select(g => g.Body.GetProperty("action").GetString()).ToArray());
    }

    [Fact] public async Task PlatesAreOperatorLaneCommandsNeverThumbnails()
    {
        var service = await ShownThree();
        await service.HideTileNamesAsync("tile-names");
        Assert.DoesNotContain(Commands, c => c.Action == GraphicsCommandGateway.ThumbnailAction);
    }

    [Fact] public async Task GuestPlateRenameWaitsForUpdateToo()
    {
        var guest = new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", TemplateId = Full, TemplateVersion = 1, FollowSources = true };
        var entry = new GraphicsPlaylistEntry("guest", "zoom:ada", "Ada", "CTO") { SlotNumber = 1 };
        SetSources("Ada");
        var (_, service) = await Build(guest);
        service.AirEntries = () => [entry];
        Assert.True((await service.EnsureInstanceAsync(entry)).Accepted);
        var id = GraphicsPlayoutService.InstanceIdFor(entry);
        _state = _state with { Instances = [.. _state.Instances.Select(i => i.InstanceId == id ? i with { ProgramRevision = i.Revision, Visibility = "visible", ProgramFields = i.Fields, ProgramTemplateVersion = i.TemplateVersion,
            ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image, ProgramPalette = i.Palette, ProgramMotionStyle = i.MotionStyle } : i)] };
        service.Observe(_state); Clear();
        Assert.False(service.RowDirtyOnAir("guest"));
        var renamed = entry with { Bindings = new Dictionary<string, string> { ["name"] = "Ada Lovelace", ["title"] = "CTO" } };
        service.AirEntries = () => [renamed];
        Assert.True(service.RowDirtyOnAir("guest"));
        Assert.Empty(Commands); // nothing reached Program by itself
        Assert.True((await service.UpdateRowOnAirAsync("guest")).Accepted);
        Assert.Equal("program", Assert.Single(Of("graphics.instance.update")).Body.GetProperty("target").GetString());
    }

    // ---- fix round 1 ------------------------------------------------------------------------
    [Fact] public void NoThreadHopInPlayoutPaths()
    {
        // C0: ConfigureAwait(false) would resume UI-event-raising playout code on a pool thread (0xc000027b class).
        var dir = AppContext.BaseDirectory; while (dir is not null && !Directory.Exists(Path.Combine(dir, "CoreVideoPro.MediaCore", "Services"))) dir = Path.GetDirectoryName(dir);
        Assert.NotNull(dir);
        foreach (var file in Directory.GetFiles(Path.Combine(dir!, "CoreVideoPro.MediaCore", "Services"), "GraphicsPlayoutService*.cs"))
            Assert.DoesNotContain("ConfigureAwait(false)", File.ReadAllText(file));
    }

    [Fact] public async Task SyncRaisesChangedOnTheCallersContext()
    {
        var service = await ShownThree();
        var threads = new List<int>();
        service.Changed += (_, _) => threads.Add(Environment.CurrentManagedThreadId);
        SetSources("Ada", "Bo", "Cy", "Di");
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3), Person("Di", 4)]);
        threads.Clear();
        var caller = Environment.CurrentManagedThreadId;
        await service.SyncTileNamesAsync();
        Assert.NotEmpty(threads);
        // The fake core completes synchronously, so a pass that never hops threads stays on the caller's thread throughout.
        Assert.All(threads, t => Assert.Equal(caller, t));
    }

    [Fact] public async Task JoinerDuringTheGroupsExitIsNeverShown()
    {
        var service = await ShownThree();
        _hideVisibility = "exiting";
        Assert.True((await service.HideTileNamesAsync("tile-names")).Accepted);
        Assert.Empty(service.ToggleUp("tile-names")); // an exiting plate is down for intent: the next press is a Show
        Clear();
        SetSources("Ada", "Bo", "Cy", "Di");
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3), Person("Di", 4)]);
        await service.SyncTileNamesAsync();
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
        // After the exit has ended the group is hidden until the next explicit Show: still no joiner show.
        _state = _state with { Instances = [.. _state.Instances.Select(i => i with { Visibility = "hidden" })] }; service.Observe(_state);
        await service.SyncTileNamesAsync();
        Assert.Empty(Of("graphics.instance.trigger"));
    }

    [Fact] public async Task ArmedPlateThatIsExitingIsNotArmed()
    {
        var service = await ShownThree(drawn: false);
        _state = _state with { Instances = [.. _state.Instances.Select(i => i with { Visibility = "exiting" })] }; service.Observe(_state);
        Assert.Empty(service.Strip.Armed);
        Assert.Empty(service.ToggleUp("tile-names"));
    }

    [Fact] public async Task DeletingTheRowRemovesItsPlateInstances()
    {
        var service = await ShownThree();
        var other = new GraphicsPlaylistRow { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Title", TemplateId = Full, TemplateVersion = 1 };
        Assert.True(await _library!.SavePlaylistAsync([other]));
        service.ObserveTileNames([]);
        await service.SyncTileNamesAsync();
        Assert.Equal(3, Of("graphics.instance.remove").Length);
        Assert.Empty(_state.Instances);
    }

    [Fact] public async Task IdleRowReleasesItsHiddenPlatesSoOtherRowsHaveRoom()
    {
        var service = await ShownThree();
        Assert.True((await service.HideTileNamesAsync("tile-names")).Accepted);
        _state = _state with { Instances = [.. _state.Instances.Select(i => i with { ProgramRevision = 0, Tile = i.Tile! with { Drawn = false } })] }; service.Observe(_state);
        Clear();
        await service.SyncTileNamesAsync();
        Assert.Equal(3, Of("graphics.instance.remove").Length);
        Assert.Empty(_state.Instances);
    }

    [Fact] public async Task UnusedRowNeverTakesTheCoresLastInstances()
    {
        SetSources("Ada", "Bo", "Cy");
        _state = _state with { Instances = [.. Enumerable.Range(0, 30).Select(n => new NativeGraphicsInstance { InstanceId = "other-" + n, Revision = 1 })] };
        var other = new GraphicsPlaylistRow { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Title", TemplateId = Full, TemplateVersion = 1 };
        var (_, service) = await Build(Row, other);
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        await service.SyncTileNamesAsync();
        Assert.Equal(30, _state.Instances.Count);
        var shown = await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(other));
        Assert.True(shown.Accepted, shown.Reason);
    }

    [Fact] public async Task RowTiedToTheCurrentSceneIsArmedInAdvanceButNeverShown()
    {
        SetSources("Ada", "Bo");
        var tied = Row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] } };
        var (_, service) = await Build(tied);
        service.CurrentSceneIds = () => ["interview"];
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        await service.SyncTileNamesAsync();
        Assert.Equal(2, Of("graphics.instance.create").Length);
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
        // Final review I2: off the tied scene a tied row keeps its hidden plates, so a later direct cut into the tied scene finds them.
        service.CurrentSceneIds = () => ["other"];
        Clear();
        await service.SyncTileNamesAsync();
        Assert.Empty(Of("graphics.instance.remove"));
        Assert.Equal(2, _state.Instances.Count);
    }

    // ---- final review I2: a tied row counts as in use, whatever Program and Preview show ----
    private static readonly GraphicsPlaylistRow TiedRow = Row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] } };

    [Fact] public async Task TiedRowPreCreatesHiddenPlatesWhileNeitherProgramNorPreviewIsATiedScene()
    {
        // A direct cut (Magic Scene, OHG, multiview solo, scene.* or a quick Take) into "interview" never passes Preview: the core enters
        // tied plates only at the cut and only if they exist, so they must already be in the core, hidden and carrying the tie.
        SetSources("Ada", "Bo");
        var (_, service) = await Build(TiedRow);
        service.CurrentSceneIds = () => ["opening"];
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        await service.SyncTileNamesAsync();
        var creates = Of("graphics.instance.create");
        Assert.Equal(2, creates.Length);
        foreach (var (_, body) in creates) Assert.Equal("interview", Assert.Single(body.GetProperty("sceneIds").EnumerateArray()).GetString());
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
        Assert.All(_state.Instances, i => { Assert.Equal(0, i.ProgramRevision); Assert.Equal(0, i.CueRevision); });
    }

    [Fact] public async Task ArmPreCreatesTiedPlatesWithoutKnowingTheCurrentScenes()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build(TiedRow);
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]); // CurrentSceneIds never set (Engine off, Preview never observed)
        var armed = await service.ArmTiedRowsAsync();
        Assert.True(armed.Accepted, armed.Reason);
        Assert.Equal(2, Of("graphics.instance.create").Length);
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task UntyingTheRowReleasesItsHiddenPlates()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build(TiedRow);
        service.CurrentSceneIds = () => ["opening"];
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        await service.SyncTileNamesAsync();
        Assert.Equal(2, _state.Instances.Count);
        Assert.True(await _library!.SavePlaylistAsync([Row])); service.Observe(_state);
        Clear();
        await service.SyncTileNamesAsync();
        Assert.Equal(2, Of("graphics.instance.remove").Length);
        Assert.Empty(_state.Instances);
    }

    [Fact] public async Task TiedRowAtTheInstanceCapSaysNoRoomPerPerson()
    {
        SetSources("Ada", "Bo");
        _state = _state with { Instances = [.. Enumerable.Range(0, 31).Select(n => new NativeGraphicsInstance { InstanceId = "other-" + n, Revision = 1 })] };
        var (_, service) = await Build(TiedRow);
        service.CurrentSceneIds = () => ["opening"];
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        await service.SyncTileNamesAsync();
        Assert.Single(Of("graphics.instance.create"));
        Assert.Equal(32, _state.Instances.Count);
        var skip = Assert.Single(service.TileSkipped);
        Assert.Equal(("zoom:bo", GraphicsPlayoutService.NoRoomCode), (skip.SourceId, skip.Reason));
    }

    [Fact] public async Task CueSkipsRefusedPeopleAndReportsThemHonestly()
    {
        SetSources("Ada", "Cy"); // Bo has no live video
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2), Person("Cy", 3)]);
        var result = await service.CueTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(2, Of("graphics.instance.cue").Length);
        Assert.StartsWith("Cued 2 tile names; 1 skipped: Bo (", result.Reason);
        Assert.Contains(service.TileSkipped, s => s.SourceId == "zoom:bo" && s.Reason == GraphicsPlayoutService.VideoOffCode);
        // Only a total failure says failed.
        _state = _state with { Sources = [], Instances = [] };
        service.Observe(_state);
        var failed = await service.CueTileNamesAsync("tile-names");
        Assert.False(failed.Accepted); Assert.DoesNotContain("nobody on the show", failed.Reason);
    }

    [Fact] public async Task ShowWithNoRoomAtAllSaysNotEnoughRoomNotNobodyNamed()
    {
        SetSources("Ada", "Bo");
        _state = _state with { Instances = [.. Enumerable.Range(0, 32).Select(n => new NativeGraphicsInstance { InstanceId = "other-" + n, Revision = 1 })] };
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.False(result.Accepted);
        Assert.Contains("not enough room", result.Reason); Assert.DoesNotContain("nobody on the show", result.Reason);
        Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task ShowWhenEveryPersonHasVideoOffSaysSo()
    {
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]); // no sources at all
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.False(result.Accepted); Assert.Contains("video off", result.Reason); Assert.DoesNotContain("nobody on the show", result.Reason);
    }

    [Fact] public async Task RosterBurstIsCoalescedAndAShowDuringItDoesNotWaitBehindQueuedPasses()
    {
        var service = await ShownThree();
        SetSources("Ada", "Bo", "Cy", "Di");
        var four = new[] { Person("Ada", 1), Person("Bo", 2), Person("Cy", 3), Person("Di", 4) };
        service.ObserveTileNames(four);
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        _blockCreate = gate; // the joiner's create is held in flight
        var passesBefore = service.TileSyncPasses;
        var syncs = new List<Task> { service.SyncTileNamesAsync() };
        for (var n = 0; n < 19; n++) { service.ObserveTileNames(n % 2 == 0 ? four[..3] : four); syncs.Add(service.SyncTileNamesAsync()); }
        var show = service.ShowTileNamesAsync("tile-names");
        Assert.False(show.IsCompleted); // waits only for the step in flight
        gate.SetResult();
        Assert.True((await show).Accepted);
        await Task.WhenAll(syncs);
        Assert.InRange(service.TileSyncPasses - passesBefore, 1, 2);
        Assert.Single(Of("graphics.instance.create"));
        Assert.Single(Of("graphics.group.trigger"));
    }

    // ---- P4 Task 8: layouts, ties, control helpers --------------------------------------
    private static readonly GraphicsPlaylistRow GuestRow = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", TemplateId = Full, TemplateVersion = 1 };
    private static Task<bool> SceneOk(string _, CancellationToken __) => Task.FromResult(true);

    [Fact] public async Task TileNamesOnlyLayoutCuesItsPlates()
    {
        SetSources("Ada", "Bo");
        var (library, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "tn", Name = "Names", RowIds = ["tile-names"] }]), library.Status);
        Assert.Null(service.LayoutBlockedReason(service.Layout("tn")!));
        var result = await service.CueLayoutAsync("tn", SceneOk, null);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(2, Of("graphics.instance.create").Length);
        Assert.Equal(2, Of("graphics.instance.cue").Length);
        Assert.Empty(Of("graphics.group.trigger")); Assert.Empty(Of("graphics.instance.trigger"));
        Assert.DoesNotContain("not available yet", result.Reason);
    }

    [Fact] public async Task TileNamesOnlyLayoutWithNobodyNamedIsRefusedWithThatReason()
    {
        var (library, service) = await Build();
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "tn", Name = "Names", RowIds = ["tile-names"] }]), library.Status);
        Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, service.LayoutBlockedReason(service.Layout("tn")!));
        var result = await service.CueLayoutAsync("tn", SceneOk, null);
        Assert.False(result.Accepted); Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, result.Reason);
        Assert.Empty(Commands);
    }

    [Fact] public async Task MixedLayoutStagesPlatesWithoutTheOldNote()
    {
        SetSources("Ada", "Bo");
        var (library, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "mix", Name = "Mix", SceneId = "intro", RowIds = ["tile-names"] }]), library.Status);
        var result = await service.CueLayoutAsync("mix", SceneOk, null);
        Assert.True(result.Accepted, result.Reason);
        Assert.Contains("scene intro and 2 graphics on Preview", result.Reason);
        Assert.DoesNotContain("not available yet", result.Reason);
        Assert.Equal(2, Of("graphics.instance.cue").Length);
    }

    private async Task<(GraphicsPlayoutService Service, GraphicsPlaylistEntry Subject)> LowerThirdWithTileNamesLayout()
    {
        SetSources("Ada", "Bo");
        var (library, service) = await Build(GuestRow, Row);
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "both", Name = "Both", RowIds = ["guest", "tile-names"] }]), library.Status);
        return (service, new GraphicsPlaylistEntry("guest", "zoom:ada", "Ada", "CTO"));
    }

    [Fact] public async Task LayoutWithLowerThirdAndTileNamesRefusedWithReasonWhileSwitchOn()
    {
        var (service, subject) = await LowerThirdWithTileNamesLayout();
        // The old global rule, on by choice (off by default since solo names S10).
        Assert.True(await _library!.SaveSlotSettingsAsync(new GraphicsSlotSettings { ReplaceTiming = GraphicsSlots.Overlap, LowerThirdSuspendsTileNames = true }), _library.Status);
        _state = _state with { Slots = new() { Configured = true, ReplaceTiming = GraphicsSlots.Overlap, LowerThirdSuspendsTileNames = true } };
        service.Observe(_state); Clear();
        Assert.Equal(GraphicsOperateWords.LayoutLowerThirdWithTileNames, service.LayoutBlockedReason(service.Layout("both")!));
        var result = await service.CueLayoutAsync("both", SceneOk, subject);
        Assert.False(result.Accepted); Assert.Equal(GraphicsOperateWords.LayoutLowerThirdWithTileNames, result.Reason);
        Assert.Empty(Commands); // refused before staging
    }

    [Fact] public async Task LayoutWithLowerThirdAndTileNamesAllowedWhileSwitchOff()
    {
        var (service, subject) = await LowerThirdWithTileNamesLayout();
        Assert.True(await _library!.SaveSlotSettingsAsync(new GraphicsSlotSettings { ReplaceTiming = GraphicsSlots.Overlap, LowerThirdSuspendsTileNames = false }), _library.Status);
        _state = _state with { Slots = new() { Configured = true, ReplaceTiming = GraphicsSlots.Overlap, LowerThirdSuspendsTileNames = false } };
        service.Observe(_state);
        Assert.Null(service.LayoutBlockedReason(service.Layout("both")!));
        var result = await service.CueLayoutAsync("both", SceneOk, subject);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(3, Of("graphics.instance.cue").Length); // the guest plate and two tile plates
    }

    [Fact] public async Task TiedTileNamesRowArmsHiddenPlatesWithTies()
    {
        SetSources("Ada", "Bo");
        var tied = Row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] } };
        var (_, service) = await Build(tied);
        service.CurrentSceneIds = () => ["interview"];
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        var armed = await service.ArmTiedRowsAsync();
        Assert.True(armed.Accepted, armed.Reason);
        var creates = Of("graphics.instance.create");
        Assert.Equal(2, creates.Length);
        foreach (var (_, body) in creates) {
            Assert.Equal("scene", body.GetProperty("scope").GetString());
            Assert.Equal("interview", Assert.Single(body.GetProperty("sceneIds").EnumerateArray()).GetString());
            Assert.True(body.GetProperty("followScene").GetBoolean());
            Assert.Equal("tile-names", body.GetProperty("slotGroup").GetString());
        }
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
        Assert.All(_state.Instances, i => Assert.Equal(0, i.ProgramRevision));
    }

    [Fact] public void FixNameRefusesBlankAndUnknownSources()
    {
        Func<string, bool> known = id => id == "zoom:ada";
        const string length = "Name must be 1–128 characters.";
        Assert.Null(GraphicsPlayoutService.FixNameRefusal("zoom:ada", "Ada Lovelace", known));
        Assert.Equal(length, GraphicsPlayoutService.FixNameRefusal("zoom:ada", "", known));
        Assert.Equal(length, GraphicsPlayoutService.FixNameRefusal("zoom:ada", "   ", known));
        Assert.Equal(length, GraphicsPlayoutService.FixNameRefusal("zoom:ada", new string('x', 129), known));
        Assert.Null(GraphicsPlayoutService.FixNameRefusal("zoom:ada", new string('x', 128), known));
        Assert.Equal("No source zoom:nobody on this show.", GraphicsPlayoutService.FixNameRefusal("zoom:nobody", "Bo", known));
        Assert.Equal("No source  on this show.", GraphicsPlayoutService.FixNameRefusal("", "Bo", known));
    }

    [Fact] public void WithPersonShownEditsHiddenSourceIds()
    {
        GraphicsPlaylistRow[] rows = [Row, GuestRow];
        var (hidden, no1) = GraphicsPlayoutService.WithPersonShown(rows, "tile-names", "zoom:bo", false);
        Assert.Null(no1); Assert.Equal(["zoom:bo"], hidden!.Single(r => r.Id == "tile-names").HiddenSourceIds);
        Assert.Same(GuestRow, hidden![1]);
        var (more, _) = GraphicsPlayoutService.WithPersonShown(hidden!, "tile-names", "zoom:cy", false);
        Assert.Equal(["zoom:cy", "zoom:bo"], more!.Single(r => r.Id == "tile-names").HiddenSourceIds);
        var (back, no2) = GraphicsPlayoutService.WithPersonShown(more!, "tile-names", "zoom:cy", true);
        Assert.Null(no2); Assert.Equal(["zoom:bo"], back!.Single(r => r.Id == "tile-names").HiddenSourceIds);
        var (empty, _) = GraphicsPlayoutService.WithPersonShown(back!, "tile-names", "zoom:bo", true);
        Assert.Null(empty!.Single(r => r.Id == "tile-names").HiddenSourceIds);
        var (rowsOut, refusal) = GraphicsPlayoutService.WithPersonShown(rows, "guest", "zoom:bo", false);
        Assert.Null(rowsOut); Assert.Equal("That playlist row is not a Tile names row.", refusal);
        Assert.Equal("That playlist row is not a Tile names row.", GraphicsPlayoutService.WithPersonShown(rows, "missing", "zoom:bo", false).Refusal);
    }

    [Fact] public async Task RowArmedReadsTheArmedStrip()
    {
        var service = await ShownThree(drawn: false);
        Assert.True(GraphicsPlayoutService.RowArmed(service.Strip, "tile-names"));
        Assert.False(GraphicsPlayoutService.RowArmed(service.Strip, "other"));
        Draw("Ada", true); service.Observe(_state);
        Assert.False(GraphicsPlayoutService.RowArmed(service.Strip, "tile-names")); // one drawn plate: on Program, not armed
    }

    [Fact] public async Task FailedSyncIsLoggedAndRetriedOnTheNextSnapshot()
    {
        SetSources("Ada");
        var tied = Row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] } };
        var (_, service) = await Build(tied);
        var logged = new List<Exception>(); service.TileSyncFailureLog = logged.Add;
        service.CurrentSceneIds = () => ["interview"];
        service.ObserveTileNames([Person("Ada", 1)]);
        _throwOnCreate = new InvalidDataException("boom");
        await service.SyncTileNamesAsync();
        Assert.Equal("boom", Assert.Single(logged).Message);
        Assert.Empty(_state.Instances);
        _throwOnCreate = null;
        service.Observe(_state); // the next snapshot retries; no roster change needed
        for (var i = 0; i < 100 && _state.Instances.Count == 0; i++) await Task.Delay(20);
        Assert.Single(_state.Instances);
        Assert.Single(logged);
    }

    [Fact] public async Task ShowNeverAirsAPersonWhoseTileNameIsHidden()
    {
        var service = await ShownThree(drawn: false);
        // Everything is down again, then Bo is hidden in the row; no sync pass has swept Bo's plate yet.
        _state = _state with { Instances = [.. _state.Instances.Select(i => i with { Visibility = "hidden", ProgramRevision = 0 })] };
        service.Observe(_state);
        Assert.True(await _library!.SavePlaylistAsync([Row with { HiddenSourceIds = ["zoom:bo"] }]));
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        Assert.DoesNotContain(_state.Instances, i => i.InstanceId == PlateId("Bo") && i.Visibility == "visible");
        Assert.Equal("visible", Find("Ada").Visibility); Assert.Equal("visible", Find("Cy").Visibility);
    }

    [Fact] public async Task ShowDuringAHiddenPersonsExitSendsThemInExcludeIds()
    {
        var service = await ShownThree(drawn: true);
        Assert.True(await _library!.SavePlaylistAsync([Row with { HiddenSourceIds = ["zoom:bo"] }]));
        // Bo was hidden and is still exiting (the sweep cannot remove an exiting plate); the operator hides everyone, then Shows within the exit.
        Change("Bo", i => i with { Visibility = "exiting" });
        Change("Ada", i => i with { Visibility = "hidden", ProgramRevision = 0 }); Change("Cy", i => i with { Visibility = "hidden", ProgramRevision = 0 });
        service.Observe(_state); Clear();
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.True(result.Accepted, result.Reason);
        var group = Assert.Single(Of("graphics.group.trigger")).Body;
        Assert.Equal([PlateId("Bo")], group.GetProperty("excludeIds").EnumerateArray().Select(e => e.GetString()).ToArray());
        Assert.Equal("exiting", Find("Bo").Visibility); // never re-presented
        Assert.Equal("visible", Find("Ada").Visibility);
    }

    [Fact] public async Task ShowWithNobodyHiddenSendsNoExcludeIds()
    {
        var service = await ShownThree();
        Change("Ada", i => i with { Visibility = "hidden", ProgramRevision = 0 }); Change("Bo", i => i with { Visibility = "hidden", ProgramRevision = 0 }); Change("Cy", i => i with { Visibility = "hidden", ProgramRevision = 0 });
        service.Observe(_state); Clear();
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.False(Assert.Single(Of("graphics.group.trigger")).Body.TryGetProperty("excludeIds", out _));
    }

    private async Task<GraphicsPlayoutService> LayoutWithPlates(int people, ShotLayout layout)
    {
        var names = Enumerable.Range(0, people).Select(i => "P" + i.ToString("00")).ToArray();
        SetSources(names);
        var (library, service) = await Build();
        service.ObserveTileNames([.. names.Select((n, i) => Person(n, i + 1))]);
        Assert.True(await library.SaveShotLayoutsAsync([layout]), library.Status);
        return service;
    }

    private static ShotLayout GuardedLayout => new() { Id = "g", Name = "Guarded", RowIds = ["tile-names"], RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["tile-names"] = new() { Overrides = new Dictionary<string, JsonElement> { ["accent"] = JsonSerializer.SerializeToElement("x") } } } };

    [Fact] public async Task GuardedLayoutWithSixteenPlatesCarriesEveryPlateAsAGuardedCue()
    {
        var service = await LayoutWithPlates(16, GuardedLayout);
        var result = await service.CueLayoutAsync("g", SceneOk, null);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(16, service.PreparedLayout!.Cues.Count);
        Assert.Equal(16, Of("graphics.instance.cue").Length);
        Assert.All(Of("graphics.instance.cue"), c => Assert.StartsWith("layout-", c.Body.GetProperty("cueOwner").GetString()));
    }

    [Fact] public async Task GuardedLayoutBeyondTheCoreCapTrimsPlatesAtCueTimeNeverAtTake()
    {
        var service = await LayoutWithPlates(16, GuardedLayout);
        // 17 plates of another Tile names row already hold core instances: only 15 more fit under the core cap of 32.
        _state = _state with { Instances = [.. Enumerable.Range(0, 17).Select(i => new NativeGraphicsInstance {
            InstanceId = GraphicsPlayoutService.InstanceIdFor("other-names", "zoom:x" + i), Revision = 1, TemplateId = Full, TemplateVersion = 1, SlotGroup = "other-names",
            Tile = new NativeGraphicsTile(Compact, 1, "not-in-scene", "", false) })] };
        service.Observe(_state); Clear();
        var result = await service.CueLayoutAsync("g", SceneOk, null);
        Assert.True(result.Accepted, result.Reason);
        Assert.Contains("not enough room for more tile names", result.Reason); // the person left out is named, at cue time
        Assert.Equal(15, service.PreparedLayout!.Cues.Count);
        Assert.True(service.PreparedLayout.Cues.Count + 17 <= GraphicsPlayoutService.CoreInstanceCap); // so the guarded Take never exceeds the core cap
    }

    // ---- P4 Task 9: people list and burned-in notice ----------------------------------------------------------------
    [Fact] public async Task TilePeopleListsEveryRoutedPersonWithOriginFlagsTileStateAndTheirReason()
    {
        SetSources("Ada", "Iphone");
        var (library, service) = await Build();
        var ghost = new GraphicsTileNameCandidate("zoom:ghost", 3, true, false, null, "", null);
        var hidden = new GraphicsTileNameCandidate("zoom:bob", 4, true, false, "Bob", "", null);
        var iphone = new GraphicsTileNameCandidate("zoom:iphone", 2, true, false, "Ada's iPhone", "", null);
        Assert.True(await library.SavePlaylistAsync([Row.WithHiddenSource("zoom:bob")]));
        service.ObserveTileNames([Person("Ada", 1), iphone, ghost, hidden]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Change("Ada", i => i with { Tile = i.Tile! with { State = "shown", Drawn = true } }); Change("Iphone", i => i with { Tile = i.Tile! with { State = "too-small", Drawn = false } });
        service.Observe(_state);
        var people = service.TilePeople("tile-names");
        Assert.Equal(["zoom:ada", "zoom:iphone", "zoom:ghost", "zoom:bob"], people.Select(p => p.SourceId));
        Assert.Equal(("Ada", "from Sources", "", ""), (people[0].Name, people[0].OriginText, people[0].TileStateText, people[0].ReasonText));
        Assert.Equal(["Looks like a device name"], people[1].FlagTexts);
        Assert.Equal("tile too small", people[1].TileStateText);
        Assert.Equal(("", "no name"), (people[2].Name, people[2].ReasonText));
        Assert.True(people[3].Hidden); Assert.Equal("Bob", people[3].Name); Assert.Equal("tile name hidden", people[3].ReasonText);
    }

    [Fact] public async Task TilePeopleNamesAZoomOnlyPersonFromZoomAndAVideoOffPersonWithTheCoresReason()
    {
        SetSources("Ada"); // Bo has no source in the core: video off
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), new("zoom:bo", 2, true, false, null, "", "Bo Zed")]);
        await service.ShowTileNamesAsync("tile-names");
        var people = service.TilePeople("tile-names");
        Assert.Equal(("Bo Zed", "from Zoom"), (people[1].Name, people[1].OriginText));
        Assert.Equal(GraphicsPlayoutService.TileSkipText(GraphicsPlayoutService.VideoOffCode), people[1].ReasonText);
    }

    [Fact] public async Task TheBurnedInNoticeShowsOnceWhenProgramRoutesAZoomWindowAndIsARefusalForSixSeconds()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        var asked = 0; service.ProgramShowsZoomWindow = () => { asked++; return true; };
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Equal(GraphicsOperateWords.BurnedInZoomNames, service.Refusal("tile-names"));
        Assert.Equal(GraphicsOperateWords.BurnedInZoomNames, service.NewestRefusal());
        await service.HideTileNamesAsync("tile-names");
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Equal(1, asked); // once per session
    }

    [Fact] public async Task NoBurnedInNoticeWithoutAZoomWindowAndTheCheckKeepsAskingUntilItFinds()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        var window = false; service.ProgramShowsZoomWindow = () => window;
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Null(service.Refusal("tile-names"));
        await service.HideTileNamesAsync("tile-names"); window = true;
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Equal(GraphicsOperateWords.BurnedInZoomNames, service.Refusal("tile-names"));
    }

    [Fact] public async Task TheNobodyNamedStatusClearsOnceSomeoneIsNamed()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([new("zoom:ada", 1, true, false, null, "", null)]);
        Assert.False((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, service.Status);
        service.ObserveTileNames([Person("Ada", 1)]);   // Fix name gave her a Sources name
        Assert.Equal("", service.Status);
    }

    // Round 2, N1: the operator's Show retires the scene's old name line in the SAME action, before the group trigger, so no frame has both.
    [Fact] public async Task ShowRetiresTheLegacyLineBeforeTheGroupTrigger()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        var calls = new List<(string RowId, bool OnProgram, int TriggersSoFar)>();
        service.RetireLegacyNameLine = (rowId, onProgram, _) => { calls.Add((rowId, onProgram, Of("graphics.group.trigger").Length)); return Task.FromResult<string?>(null); };
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.Equal([("tile-names", true, 0)], calls);                 // asked once, for Program, before any trigger
        Assert.Single(Of("graphics.group.trigger"));
    }

    [Fact] public async Task ShowIsRefusedWithNoTriggerWhenTheLegacyLineCannotBeRetired()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]);
        service.RetireLegacyNameLine = (_, _, _) => Task.FromResult<string?>("The scene could not be updated.");
        var result = await service.ShowTileNamesAsync("tile-names");
        Assert.False(result.Accepted); Assert.Equal("The scene could not be updated.", result.Reason);
        Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task CueRetiresThePreviewSceneLineFirst()
    {
        SetSources("Ada");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1)]);
        var calls = new List<(bool OnProgram, int CuesSoFar)>();
        service.RetireLegacyNameLine = (_, onProgram, _) => { calls.Add((onProgram, Of("graphics.instance.cue").Length)); return Task.FromResult<string?>(null); };
        await service.CueTileNamesAsync("tile-names");
        Assert.Equal([(false, 0)], calls);
    }

    // ---- Tile names look editor (owner 2026-11-30: "edit tile names and the look of those") ----
    private const string NewsFull = "news-signal-tile-name", NewsCompact = "news-signal-tile-name-compact";
    private void AddNewsPack() => _state = _state with { Templates = [.. _state.Templates,
        Template(NewsFull, "full", "name", "title") with { Pack = new() { Id = "news-signal", Name = "News: Signal" } },
        Template(NewsCompact, "compact", "name") with { Pack = new() { Id = "news-signal", Name = "News: Signal" } }] };
    private static readonly IReadOnlyDictionary<string, string> Navy = new Dictionary<string, string> { [GraphicsPalette.Primary] = "#102030FF" };
    private static bool OnAirNavy(NativeGraphicsInstance i) =>
        i.ProgramPalette is { ValueKind: JsonValueKind.Object } p && p.TryGetProperty(GraphicsPalette.Primary, out var v) && v.GetString() == "#102030FF";

    // Task 8.1 (owner ruling 2026-12-03): a Tile names row with no look follows the show's guest look; with no show look either, its
    // saved style colours the fallback plates. Never minimal-line's bare text for the owner's show.
    private void AddMinimalPack() => _state = _state with { Templates = [.. _state.Templates,
        Template("minimal-line-tile-name", "full", "name", "title") with { Pack = new() { Id = "minimal-line", Name = "Minimal: Line" } },
        Template("minimal-line-tile-name-compact", "compact", "name") with { Pack = new() { Id = "minimal-line", Name = "Minimal: Line" } }] };

    [Fact] public async Task ARowWithNoLookShowsPlatesInTheShowsGuestLowerThirdPack()
    {
        AddNewsPack(); AddMinimalPack(); SetSources("Ada", "Bo");
        _state = _state with { Templates = [.. _state.Templates, Template("news-signal-lower-third", "", "name", "title") with { Pack = new() { Id = "news-signal", Name = "News: Signal" } }] };
        var guest = new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", TemplateId = "news-signal-lower-third", TemplateVersion = 1 };
        var (_, service) = await Build(guest, Row with { TemplateId = "", TemplateVersion = 0 });
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2, "")]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        var creates = Of("graphics.instance.create");
        Assert.Equal(2, creates.Length);
        Assert.All(creates, c => Assert.Equal(NewsCompact, c.Body.GetProperty("tile").GetProperty("compactTemplateId").GetString()));
        Assert.Equal([NewsFull, NewsCompact], creates.Select(c => c.Body.GetProperty("templateId").GetString()).ToArray()); // Bo has no title
    }

    [Fact] public async Task WithNoShowLookThePlatesCarryTheRowsSavedStyleColours()
    {
        AddMinimalPack(); SetSources("Ada");
        var style = new LowerThirdAppearance { BackgroundColor = "#202A36", BackgroundOpacity = .9, NameColor = "#F4F7FA", AccentColor = "#44C1A1" };
        var (_, service) = await Build(Row with { TemplateId = "", TemplateVersion = 0, Style = style });
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        var body = Assert.Single(Of("graphics.instance.create")).Body;
        Assert.Equal("minimal-line-tile-name", body.GetProperty("templateId").GetString());
        var palette = body.GetProperty("palette");
        Assert.Equal("#202A36E6", palette.GetProperty(GraphicsPalette.Primary).GetString());
        Assert.Equal("#202A36E6", palette.GetProperty(GraphicsPalette.Surface).GetString());
        Assert.Equal("#F4F7FAFF", palette.GetProperty(GraphicsPalette.OnPrimary).GetString());
        Assert.Equal("#44C1A1FF", palette.GetProperty(GraphicsPalette.Accent).GetString());
        Assert.Equal("#202A36E6", service.DesiredPalette(Find("Ada"))![GraphicsPalette.Primary]); // the palette surface agrees, so no false "stale"
    }

    // Fix round 1, I1: a style whose background is transparent (minimal-accent) still gets a 25 % band, on the create and in the palette the
    // stale check compares with.
    [Fact] public async Task ATransparentStyleStillSendsA25PercentBand()
    {
        AddMinimalPack(); SetSources("Ada");
        var (_, service) = await Build(Row with { TemplateId = "", TemplateVersion = 0, Style = LowerThirdAppearance.FromPreset("minimal-accent") });
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        var palette = Assert.Single(Of("graphics.instance.create")).Body.GetProperty("palette");
        Assert.Equal("#0C111840", palette.GetProperty(GraphicsPalette.Primary).GetString());
        Assert.Equal("#0C111840", palette.GetProperty(GraphicsPalette.Surface).GetString());
        Assert.Equal("#0C111840", service.DesiredPalette(Find("Ada"))![GraphicsPalette.Surface]);
    }

    // Fix round 1, I2: with no show look and a default style the plates follow the show palette.
    [Fact] public async Task ADefaultStyleWithNoShowLookSendsTheShowPalette()
    {
        AddMinimalPack(); SetSources("Ada");
        var (library, service) = await Build(Row with { TemplateId = "", TemplateVersion = 0 });
        var palette = GraphicsPalette.Default.With(GraphicsPalette.Primary, "#AA1122E6");
        Assert.True(await library.SavePaletteAsync(palette), library.Status);
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        var body = Assert.Single(Of("graphics.instance.create")).Body;
        Assert.Equal("minimal-line-tile-name", body.GetProperty("templateId").GetString());
        Assert.Equal("#AA1122E6", body.GetProperty("palette").GetProperty(GraphicsPalette.Primary).GetString());
    }

    [Fact] public async Task SavingAnotherPacksLookReplacesHiddenPlatesWithThatPacksFullAndCompactInTheSameColoursAndPlace()
    {
        AddNewsPack(); SetSources("Ada", "Bo");
        var (_, service) = await Build(TiedRow);
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2, "")]);
        await service.SyncTileNamesAsync();
        Assert.Equal(2, _state.Instances.Count);
        var placement = GraphicsTileNamesLook.Placement("upper-right", 1.15);
        Assert.True(await _library!.SavePlaylistAsync([TiedRow with { TemplateId = NewsFull, BrandOverrides = Navy, Placement = placement, MotionSpeed = 1.5 }]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        // Not on air: each plate is replaced at once (a template change needs a new instance in the core).
        Assert.Equal(2, Of("graphics.instance.remove").Length);
        var creates = Of("graphics.instance.create");
        Assert.Equal(2, creates.Length);
        foreach (var (_, body) in creates) {
            Assert.Equal(NewsCompact, body.GetProperty("tile").GetProperty("compactTemplateId").GetString());
            Assert.Equal("#102030FF", body.GetProperty("palette").GetProperty(GraphicsPalette.Primary).GetString());
            Assert.Equal("upper-right", body.GetProperty("placement").GetProperty("anchor").GetString());
            Assert.Equal(1.15, body.GetProperty("placement").GetProperty("scale").GetDouble(), 3);
            Assert.Equal(1.5, body.GetProperty("animations").GetProperty("speed").GetDouble(), 3);
        }
        Assert.Equal(NewsFull, Find("Ada").TemplateId);
        Assert.Equal(NewsCompact, Find("Bo").TemplateId); // no title: the compact look is their full plate too
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task AColourOrPlaceChangeOnTheSameLookUpdatesHiddenPlatesInPlace()
    {
        SetSources("Ada");
        var (_, service) = await Build(TiedRow);
        service.ObserveTileNames([Person("Ada", 1)]);
        await service.SyncTileNamesAsync();
        Assert.True(await _library!.SavePlaylistAsync([TiedRow with { BrandOverrides = Navy, Placement = GraphicsTileNamesLook.Placement("lower-right", .85) }]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        Assert.Empty(Of("graphics.instance.remove")); Assert.Empty(Of("graphics.instance.create"));
        // (The fake core keeps no tie keys, so a tie-metadata update rides along; the content update is the one with fields.)
        var update = Assert.Single(Of("graphics.instance.update"), u => u.Body.TryGetProperty("fields", out _)).Body;
        Assert.Equal("cue", update.GetProperty("target").GetString());
        Assert.Equal("#102030FF", update.GetProperty("palette").GetProperty(GraphicsPalette.Primary).GetString());
        Assert.Equal("lower-right", update.GetProperty("placement").GetProperty("anchor").GetString());
        Assert.Equal("lower-right", Find("Ada").Placement!.Anchor);
        // Synced again unchanged: no content update is sent.
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        Assert.DoesNotContain(Of("graphics.instance.update"), u => u.Body.TryGetProperty("fields", out _));
    }

    [Fact] public async Task ColoursOnAirWaitForUpdateWhichCarriesThemToEveryPlate()
    {
        var service = await ShownThree();
        Assert.True(await _library!.SavePlaylistAsync([Row with { BrandOverrides = Navy }]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        // Program unchanged: the drafts take the colours, the row turns amber.
        var cueUpdates = Of("graphics.instance.update");
        Assert.Equal(3, cueUpdates.Length);
        Assert.All(cueUpdates, u => Assert.Equal("cue", u.Body.GetProperty("target").GetString()));
        Assert.DoesNotContain(_state.Instances, OnAirNavy);
        service.Observe(_state);
        Assert.True(service.RowDirtyOnAir("tile-names"));
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        var program = Of("graphics.instance.update");
        Assert.Equal(3, program.Length);
        Assert.All(program, u => {
            Assert.Equal("program", u.Body.GetProperty("target").GetString());
            Assert.Equal("#102030FF", u.Body.GetProperty("palette").GetProperty(GraphicsPalette.Primary).GetString());
        });
        Assert.All(_state.Instances, i => Assert.True(OnAirNavy(i)));
        service.Observe(_state);
        Assert.False(service.RowDirtyOnAir("tile-names"));
    }

    [Fact] public async Task ANewLookOnAirNeedsShowAgainNeverAnUpdate()
    {
        AddNewsPack();
        var service = await ShownThree();
        Assert.True(await _library!.SavePlaylistAsync([Row with { TemplateId = NewsFull, Placement = GraphicsTileNamesLook.Placement("upper-left", 1) }]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        // Program keeps the old look; no plate is removed or replaced while it is drawn.
        Assert.Empty(Of("graphics.instance.remove")); Assert.Empty(Of("graphics.instance.create"));
        Assert.All(_state.Instances, i => Assert.Equal(Full, i.TemplateId));
        service.Observe(_state);
        Assert.True(service.RowDesignChangedOnAir("tile-names"));
        Assert.False(service.RowDirtyOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.False(updated.Accepted);
        Assert.Contains(GraphicsOperateWords.TileNamesLookShowAgain, updated.Reason);
        Assert.DoesNotContain(Of("graphics.instance.update"), u => u.Body.GetProperty("target").GetString() == "program");
        // Hide, then Show: the plates come back in the new look.
        Assert.True((await service.HideTileNamesAsync("tile-names")).Accepted);
        service.Observe(_state); Clear();
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Assert.All(_state.Instances, i => { Assert.Equal(NewsFull, i.TemplateId); Assert.Equal(NewsCompact, i.Tile!.CompactTemplateId); Assert.Equal("upper-left", i.Placement!.Anchor); });
        service.Observe(_state);
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
    }

    [Fact] public async Task ARenameOfADrawnPlateStillWaitsForUpdateAfterALookChange()
    {
        var service = await ShownThree();
        Assert.True(await _library!.SavePlaylistAsync([Row with { BrandOverrides = Navy }]), _library.Status);
        service.ObserveTileNames([Person("Ada Lovelace", 1) with { SourceId = "zoom:ada" }, Person("Bo", 2), Person("Cy", 3)]);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        Assert.All(Of("graphics.instance.update"), u => Assert.Equal("cue", u.Body.GetProperty("target").GetString()));
        Assert.Equal("Ada", Find("Ada").ProgramFields!.Name);
        service.Observe(_state);
        Assert.True(service.RowDirtyOnAir("tile-names"));
        Assert.True((await service.UpdateRowOnAirAsync("tile-names")).Accepted);
        Assert.Equal("Ada Lovelace", Find("Ada").ProgramFields!.Name);
    }

    // ---- review fix round 1 (Tile names look editor) ----
    // Important 1: a person gaining or losing a title on air is a content change (amber, Update), never "New tile names look".
    private async Task<GraphicsPlayoutService> ShownAdaWithTitleAndBoWithout()
    {
        SetSources("Ada", "Bo");
        var (_, service) = await Build();
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "")]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Draw("Ada", true); Draw("Bo", true);
        service.Observe(_state); Clear();
        Assert.Equal(Compact, Find("Bo").TemplateId);
        return service;
    }

    [Fact] public async Task APersonOnAirWhoGainsATitleAndARenameGoesOutOnUpdateNotShowAgain()
    {
        var service = await ShownAdaWithTitleAndBoWithout();
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo Li", 2, "Host") with { SourceId = "zoom:bo" }]);
        await service.SyncTileNamesAsync();
        service.Observe(_state);
        Assert.Empty(Of("graphics.instance.remove")); Assert.Empty(Of("graphics.instance.create"));
        Assert.Equal(Compact, Find("Bo").TemplateId);                     // a drawn plate keeps its template until the next Show
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
        Assert.True(service.RowDirtyOnAir("tile-names"));                  // amber: the rename waits for Update
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        Assert.DoesNotContain(GraphicsOperateWords.TileNamesLookShowAgain, updated.Reason);
        var program = Assert.Single(Of("graphics.instance.update")).Body;
        Assert.Equal(PlateId("Bo"), program.GetProperty("instanceId").GetString());
        Assert.Equal("program", program.GetProperty("target").GetString());
        Assert.Equal("Bo Li", program.GetProperty("fields").GetProperty("name").GetString());
        Assert.Equal("Bo Li", Find("Bo").ProgramFields!.Name);
    }

    [Fact] public async Task APersonOnAirWhoLosesTheirTitleGoesOutOnUpdateNotShowAgain()
    {
        var service = await ShownAdaWithTitleAndBoWithout();
        service.ObserveTileNames([Person("Ada", 1, ""), Person("Bo", 2, "")]);
        await service.SyncTileNamesAsync();
        service.Observe(_state);
        Assert.Empty(Of("graphics.instance.remove"));
        Assert.Equal(Full, Find("Ada").TemplateId);
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
        Assert.True(service.RowDirtyOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        var program = Assert.Single(Of("graphics.instance.update")).Body;
        Assert.Equal(PlateId("Ada"), program.GetProperty("instanceId").GetString());
        Assert.Equal("", program.GetProperty("fields").GetProperty("title").GetString());   // the title band collapses on air
    }

    // Important 2: whatever the row stored, the core gets the plate placement the editor shows.
    [Fact] public async Task ALegacyFramePlacementReachesTheCoreNormalized()
    {
        SetSources("Ada");
        var (_, service) = await Build(Row with { Placement = new NativeGraphicsPlacement { Anchor = "lower-left", X = 96, Y = -54, Scale = 1 } });
        service.ObserveTileNames([Person("Ada", 1)]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        var placement = Assert.Single(Of("graphics.instance.create")).Body.GetProperty("placement");
        Assert.Equal("lower-left", placement.GetProperty("anchor").GetString());
        Assert.Equal(16, placement.GetProperty("x").GetDouble());
        Assert.Equal(-16, placement.GetProperty("y").GetDouble());
        Assert.Equal(1, placement.GetProperty("scale").GetDouble());
    }

    // ---- review fix round 2: a title gained on a drawn compact plate is never silent ----
    [Fact] public async Task ATitleGainedOnADrawnCompactPlateIsReportedAndStaysPendingUntilTheNextShow()
    {
        var service = await ShownAdaWithTitleAndBoWithout();
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "Host")]);
        await service.SyncTileNamesAsync();
        service.Observe(_state);
        // Pending, visibly: the row says it, and Bo's line in the people list says it.
        Assert.Equal(["Bo"], service.TitlesWaitingForShow("tile-names").Select(p => p.Name));
        var bo = service.TilePeople("tile-names").Single(p => p.SourceId == "zoom:bo");
        Assert.Equal(GraphicsOperateWords.TitleWaitsForShow, bo.PendingText);
        Assert.Contains(GraphicsOperateWords.TitleWaitsForShow, bo.Signature);
        Assert.Empty(service.TilePeople("tile-names").Single(p => p.SourceId == "zoom:ada").PendingText);
        Assert.Equal(GraphicsOperateWords.TitlesWaitingNote(["Bo"]), service.RowPendingNote("tile-names"));
        Clear();
        // Update is honest per person: nothing Update can carry, so it says when the title will appear.
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        Assert.Contains("Bo's new title appears the next time Tile names are shown (their plate is compact).", updated.Reason);
        Assert.DoesNotContain("already shows its edits", updated.Reason);
        service.Observe(_state);
        Assert.Single(service.TitlesWaitingForShow("tile-names"));      // still pending after Update
        // Hide, then Show: Bo's plate comes back full, with the title, and nothing is pending.
        Assert.True((await service.HideTileNamesAsync("tile-names")).Accepted);
        service.Observe(_state);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Draw("Ada", true); Draw("Bo", true); service.Observe(_state);
        Assert.Equal(Full, Find("Bo").TemplateId);
        Assert.Empty(service.TitlesWaitingForShow("tile-names"));
        Assert.Empty(service.TilePeople("tile-names").Single(p => p.SourceId == "zoom:bo").PendingText);
        Assert.Equal("", service.RowPendingNote("tile-names"));
    }

    [Fact] public async Task ARenameWithAGainedTitleSaysTheNameIsOnAirAndTheTitleWaits()
    {
        var service = await ShownAdaWithTitleAndBoWithout();
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo Li", 2, "Host") with { SourceId = "zoom:bo" }]);
        await service.SyncTileNamesAsync();
        service.Observe(_state); Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        Assert.StartsWith("Tile names updated on air.", updated.Reason);
        Assert.Contains("Bo Li's new title appears the next time Tile names are shown (their plate is compact).", updated.Reason);
    }

    // ---- W3 Task 3.5: designed plates on air (the pinned full/compact design pair) ----
    private const string DesignFull = "design-plate-a1b2c3", DesignCompact = "design-plate-compact-d4e5f6";
    private static NativeGraphicsTemplate DesignTemplate(string id, int version, string tileName, params string[] fields) =>
        Template(id, tileName, fields) with { TemplateVersion = version, Pack = null };
    private static GraphicsPlaylistRow Designed(GraphicsPlaylistRow row, int fullVersion, int compactVersion) =>
        row with { TemplateId = DesignFull, TemplateVersion = fullVersion, TileCompact = new GraphicsTemplateRef(DesignCompact, compactVersion) };

    /// <summary>The linked pair in the core (full v3 and v4, compact v2 and v3) and in the show document, before the first playlist save.</summary>
    private async Task SeedDesigns()
    {
        _state = _state with { Templates = [.. _state.Templates,
            DesignTemplate(DesignFull, 3, "full", "name", "title"), DesignTemplate(DesignFull, 4, "full", "name", "title"),
            DesignTemplate(DesignCompact, 2, "compact", "name"), DesignTemplate(DesignCompact, 3, "compact", "name")] };
        GraphicsDesign Design(string designId, string templateId, int version, string variant, string partner) =>
            new(designId, designId, "lower-third", templateId, version, JsonSerializer.SerializeToElement(new { templateId, templateVersion = version }), [], DateTimeOffset.UnixEpoch) {
                TileName = new GraphicsDesignTileName(variant, partner) };
        Directory.CreateDirectory(_directory);
        await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).SaveAsync(new GraphicsShowDocument {
            Designs = [Design("plate-full", DesignFull, 4, "full", "plate-compact"), Design("plate-compact", DesignCompact, 3, "compact", "plate-full")] });
    }

    /// <summary>Ada (titled) and Bo (no title) shown and drawn on the designed pair full v3 + compact v2.</summary>
    private async Task<GraphicsPlayoutService> ShownOnDesignV3()
    {
        await SeedDesigns(); SetSources("Ada", "Bo");
        var (_, service) = await Build(Designed(Row, 3, 2));
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "")]);
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        Draw("Ada", true); Draw("Bo", true);
        service.Observe(_state); Clear();
        Assert.Equal((DesignFull, 3), (Find("Ada").TemplateId, Find("Ada").TemplateVersion));
        Assert.Equal((DesignCompact, 2), (Find("Bo").TemplateId, Find("Bo").TemplateVersion));
        return service;
    }

    [Fact] public async Task HiddenPlatesAreRecreatedOnTheDesignedPairAfterSave()
    {
        await SeedDesigns(); SetSources("Ada", "Bo");
        var (_, service) = await Build(TiedRow);
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "")]);
        await service.SyncTileNamesAsync();
        Assert.Equal(2, _state.Instances.Count);
        Assert.True(await _library!.SavePlaylistAsync([Designed(TiedRow, 4, 3)]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        // Not on air: each plate is replaced at once, on the pinned pair.
        Assert.Equal(2, Of("graphics.instance.remove").Length);
        var creates = Of("graphics.instance.create").ToDictionary(c => c.Body.GetProperty("instanceId").GetString()!, c => c.Body);
        Assert.Equal(2, creates.Count);
        Assert.Equal(DesignFull, creates[PlateId("Ada")].GetProperty("templateId").GetString());
        Assert.Equal(4, creates[PlateId("Ada")].GetProperty("templateVersion").GetInt32());
        Assert.Equal(DesignCompact, creates[PlateId("Bo")].GetProperty("templateId").GetString());   // no title: the compact design is their plate
        Assert.Equal(3, creates[PlateId("Bo")].GetProperty("templateVersion").GetInt32());
        Assert.All(creates.Values, body => {
            Assert.Equal(DesignCompact, body.GetProperty("tile").GetProperty("compactTemplateId").GetString());
            Assert.Equal(3, body.GetProperty("tile").GetProperty("compactTemplateVersion").GetInt32());
        });
        Assert.Empty(Of("graphics.instance.trigger")); Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task ArmCreatesTiedPlatesOnTheDesignedPair()
    {
        await SeedDesigns(); SetSources("Ada");
        var (_, service) = await Build(Designed(TiedRow, 4, 3));
        service.ObserveTileNames([Person("Ada", 1, "CTO")]);
        var armed = await service.ArmTiedRowsAsync();
        Assert.True(armed.Accepted, armed.Reason);
        var create = Assert.Single(Of("graphics.instance.create")).Body;
        Assert.Equal(DesignFull, create.GetProperty("templateId").GetString());
        Assert.Equal(4, create.GetProperty("templateVersion").GetInt32());
        Assert.Equal(DesignCompact, create.GetProperty("tile").GetProperty("compactTemplateId").GetString());
        Assert.Equal(3, create.GetProperty("tile").GetProperty("compactTemplateVersion").GetInt32());
    }

    [Fact] public async Task ANewDesignVersionOnAirIsALookChangeAndUpdateIsRefusedWithShowAgain()
    {
        var service = await ShownOnDesignV3();
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 4, 2)]), _library.Status);   // plate drawn with design v3; row now pins v4
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        service.Observe(_state);
        Assert.Equal(3, Find("Ada").TemplateVersion);                                              // the drawn plate keeps its design
        Assert.True(service.RowDesignChangedOnAir("tile-names"));
        Assert.False(service.RowDirtyOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.False(updated.Accepted);
        Assert.Equal(GraphicsOperateWords.TileNamesLookShowAgain + ".", updated.Reason);
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Contains("\"target\":\"program\"", StringComparison.Ordinal));
    }

    [Fact] public async Task ACompactDesignVersionChangeOnAirIsALookChange()
    {
        var service = await ShownOnDesignV3();
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 3, 3)]), _library.Status);   // only the compact moves: v2 -> v3
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        // The drawn plates keep the compact they were shown with: an Update would otherwise rebuild Program's compact from the draft.
        Assert.DoesNotContain(Of("graphics.instance.update"), u => u.Body.TryGetProperty("tile", out _));
        Assert.All(_state.Instances, i => Assert.Equal(2, i.Tile!.CompactTemplateVersion));
        service.Observe(_state);
        Assert.True(service.RowDesignChangedOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.False(updated.Accepted);
        Assert.Contains(GraphicsOperateWords.TileNamesLookShowAgain, updated.Reason);
        Assert.DoesNotContain(Of("graphics.instance.update"), u => u.Body.GetProperty("target").GetString() == "program");
    }

    [Fact] public async Task ACompactPinOlderThanTheRowsIsALookChangeWhateverTheDraftSays()
    {
        var service = await ShownOnDesignV3();
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 3, 3)]), _library.Status);
        Change("Ada", i => i with { Tile = i.Tile! with { CompactTemplateVersion = 2 } });            // tile.CompactTemplateVersion 2 vs pair 3
        service.Observe(_state);
        Assert.True(service.RowDesignChangedOnAir("tile-names"));
    }

    [Fact] public async Task PaletteChangeOnADesignedPlateStillGoesOutOnUpdate()
    {
        var service = await ShownOnDesignV3();
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 3, 2) with { BrandOverrides = Navy }]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        Assert.All(Of("graphics.instance.update"), u => Assert.Equal("cue", u.Body.GetProperty("target").GetString()));
        service.Observe(_state);
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
        Assert.True(service.RowDirtyOnAir("tile-names"));
        Clear();
        var updated = await service.UpdateRowOnAirAsync("tile-names");
        Assert.True(updated.Accepted, updated.Reason);
        var program = Of("graphics.instance.update");
        Assert.Equal(2, program.Length);
        Assert.All(program, u => {
            Assert.Equal("program", u.Body.GetProperty("target").GetString());
            Assert.Equal("#102030FF", u.Body.GetProperty("palette").GetProperty(GraphicsPalette.Primary).GetString());
        });
        Assert.All(_state.Instances, i => Assert.True(OnAirNavy(i)));
    }

    [Fact] public async Task ShowAfterHideCreatesPlatesInTheNewDesign()
    {
        var service = await ShownOnDesignV3();
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 4, 3)]), _library.Status);
        service.Observe(_state);
        await service.SyncTileNamesAsync();
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Contains("\"target\":\"program\"", StringComparison.Ordinal));
        Assert.True((await service.HideTileNamesAsync("tile-names")).Accepted);
        service.Observe(_state); Clear();
        Assert.True((await service.ShowTileNamesAsync("tile-names")).Accepted);
        var creates = Of("graphics.instance.create");
        Assert.Equal(2, creates.Length);
        Assert.All(creates, c => {
            Assert.Equal(DesignCompact, c.Body.GetProperty("tile").GetProperty("compactTemplateId").GetString());
            Assert.Equal(3, c.Body.GetProperty("tile").GetProperty("compactTemplateVersion").GetInt32());
        });
        Assert.Equal((DesignFull, 4), (Find("Ada").TemplateId, Find("Ada").TemplateVersion));
        Assert.Equal((DesignCompact, 3), (Find("Bo").TemplateId, Find("Bo").TemplateVersion));
        Draw("Ada", true); Draw("Bo", true); service.Observe(_state);
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
    }

    /// <summary>Review ruling (task 3.5): a plate that is only cued (on Preview, not on Program) follows a re-pin at once. It is re-created
    /// on the pinned pair and cued again, so Preview shows the new design and the next Take carries it. Program is untouched.</summary>
    private async Task<GraphicsPlayoutService> CuedOnDesignV3()
    {
        await SeedDesigns(); SetSources("Ada", "Bo");
        var (_, service) = await Build(Designed(Row, 3, 2));
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "")]);
        Assert.True((await service.CueTileNamesAsync("tile-names")).Accepted);
        service.Observe(_state); Clear();
        Assert.All(_state.Instances, i => { Assert.True(i.CueRevision > 0); Assert.Equal(0, i.ProgramRevision); });
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 4, 3)]), _library.Status);
        service.Observe(_state); Clear();
        return service;
    }

    private void AssertCuedOnTheNewDesign()
    {
        Assert.Equal((DesignFull, 4), (Find("Ada").TemplateId, Find("Ada").TemplateVersion));
        Assert.Equal((DesignCompact, 3), (Find("Bo").TemplateId, Find("Bo").TemplateVersion));
        Assert.All(_state.Instances, i => {
            Assert.Equal((DesignCompact, 3), (i.Tile!.CompactTemplateId, i.Tile.CompactTemplateVersion));
            Assert.Equal(i.Revision, i.CueRevision);                                                   // Preview shows this revision: the next Take carries it
            Assert.Equal(0, i.ProgramRevision);
        });
        var cues = Of("graphics.instance.cue");
        Assert.Equal(2, cues.Length);
        Assert.All(cues, c => Assert.True(c.Body.GetProperty("rideTake").GetBoolean()));
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Contains("\"target\":\"program\"", StringComparison.Ordinal));
        Assert.Empty(Of("graphics.group.trigger")); Assert.Empty(Of("graphics.instance.trigger"));
    }

    [Fact] public async Task ACuedPlateFollowsARepinAtOnceOnPreview()
    {
        var service = await CuedOnDesignV3();
        await service.SyncTileNamesAsync();
        Assert.Equal(2, Of("graphics.instance.remove").Length);
        Assert.Equal(2, Of("graphics.instance.create").Length);
        AssertCuedOnTheNewDesign();
        service.Observe(_state);
        Assert.False(service.RowDesignChangedOnAir("tile-names"));
    }

    [Fact] public async Task RefreshingTheCueAfterARepinCuesThePlatesOnTheNewDesign()
    {
        var service = await CuedOnDesignV3();
        var refreshed = await service.RefreshRowCueAsync("tile-names");
        Assert.True(refreshed.Accepted, refreshed.Reason);
        AssertCuedOnTheNewDesign();
    }

    [Fact] public async Task ARepinLeavesOnAirPlatesUntouchedUntilShowAgain()
    {
        // The cued-plate rule never reaches a plate on Program: it is not re-created, not re-cued, and nothing targets Program.
        var service = await ShownOnDesignV3();
        Assert.True(await _library!.SavePlaylistAsync([Designed(Row, 4, 3)]), _library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        Assert.Equal((DesignFull, 3), (Find("Ada").TemplateId, Find("Ada").TemplateVersion));
        Assert.Equal(2, Find("Ada").Tile!.CompactTemplateVersion);
        Assert.Empty(Of("graphics.instance.remove")); Assert.Empty(Of("graphics.instance.cue"));
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Contains("\"target\":\"program\"", StringComparison.Ordinal));
        service.Observe(_state);
        Assert.True(service.RowDesignChangedOnAir("tile-names"));
    }

    /// <summary>Review round 2 (task 3.5): a Shot Layout's guarded cue keeps the design it was cued with (re-creating it would break the
    /// layout Take's revision guard), so after a re-pin the prepared layout is no longer current and the Take is refused (cue it again,
    /// which re-creates the plates on the new design). Never a silent Take of the old design.</summary>
    [Fact] public async Task APreparedLayoutWithATileNamesPlateOnAnOldDesignIsNotCurrentAfterARepin()
    {
        await SeedDesigns(); SetSources("Ada", "Bo");
        var (library, service) = await Build(Designed(Row, 3, 2));
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo", 2, "")]);
        Assert.True(await library.SaveShotLayoutsAsync([GuardedLayout]), library.Status);
        Assert.True((await service.CueLayoutAsync("g", SceneOk, null)).Accepted);
        service.Observe(_state);
        var prepared = service.PreparedLayout!;
        Assert.True(service.IsPreparedLayoutCurrent(prepared, null!));
        // Re-pin the row's designs; keep the layout object the prepared layout names, so only the plate's design is stale.
        Assert.True(await library.SavePlaylistAsync([Designed(Row, 4, 3)], library.Document.ShotLayouts), library.Status);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        service.Observe(_state);
        Assert.Equal((DesignFull, 3), (Find("Ada").TemplateId, Find("Ada").TemplateVersion));         // the guarded cue is left as the layout cued it
        Assert.Empty(Of("graphics.instance.remove"));
        Assert.Same(prepared.Layout, service.Layout("g"));
        Assert.False(service.IsPreparedLayoutCurrent(prepared, null!));
        // Cancel and cue again: the plates are re-created on the new design and the new layout cue is current.
        Assert.True((await service.CancelLayoutAsync()).Accepted);
        service.Observe(_state);
        Assert.True((await service.CueLayoutAsync("g", SceneOk, null)).Accepted);
        service.Observe(_state);
        Assert.Equal((DesignFull, 4), (Find("Ada").TemplateId, Find("Ada").TemplateVersion));
        Assert.Equal(3, Find("Bo").Tile!.CompactTemplateVersion);
        Assert.True(service.IsPreparedLayoutCurrent(service.PreparedLayout!, null!));
    }

    [Fact] public async Task ARenameOfAnArmedCompactDesignPlateSendsNoTitle()
    {
        var service = await ShownOnDesignV3();
        Draw("Bo", false);                                                                              // armed: the group is up, Bo's tile is not drawn
        service.ObserveTileNames([Person("Ada", 1, "CTO"), Person("Bo Li", 2, "") with { SourceId = "zoom:bo" }]);
        service.Observe(_state); Clear();
        await service.SyncTileNamesAsync();
        var guarded = Assert.Single(Of("graphics.instance.update"), u => u.Body.TryGetProperty("whileUndrawn", out _)).Body;
        Assert.Equal(PlateId("Bo"), guarded.GetProperty("instanceId").GetString());
        Assert.Equal("Bo Li", guarded.GetProperty("fields").GetProperty("name").GetString());
        Assert.False(guarded.GetProperty("fields").TryGetProperty("title", out _));                   // the compact design has no title variable
    }

    // ---- Owner defect 2026-12-02 (coordinator ruling 2): a Participant names change for the Program scene takes effect at once ----
    private static GraphicsPlaylistRow ExceptRow(params string[] scenes) =>
        Row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = scenes.Select(s => new GraphicsSceneTie(s, s)).ToArray() } };
    private static GraphicsPlaylistRow TitleRow() => new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Title", TemplateId = Full, TemplateVersion = 1 };

    [Fact] public async Task NamesTurnedOnForTheProgramSceneReachTheCoreAtOnceTiesFirstThenOneFollow()
    {
        SetSources("Ada", "Bo");
        var before = ExceptRow("custom-wall");
        var (library, service) = await Build(before);
        service.CurrentSceneIds = () => ["custom-wall"];
        service.ObserveTileNames([Person("Ada", 1), Person("Bo", 2)]);
        _programScene = "custom-wall";
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Assert.Equal(2, _state.Instances.Count);
        Assert.All(_state.Instances, i => Assert.Equal(0, i.ProgramRevision)); // excepted: the cut into the wall named nobody
        Clear();
        var after = ExceptRow();
        Assert.True(await library.SavePlaylistAsync([after]), library.Status);
        var result = await service.ApplyTileNamesTiesToProgramAsync(before, after, "custom-wall");
        Assert.NotNull(result);
        Assert.True(result!.Accepted, result.Reason);
        Assert.Equal("Participant names are enabled on Program.", result.Reason);
        var commands = Commands;
        var follow = Array.FindIndex(commands, c => c.Action == "graphics.group.trigger");
        Assert.True(follow >= 0, "no group follow was sent");
        Assert.Equal(("tile-names", "follow"), (commands[follow].Body.GetProperty("slotGroup").GetString(), commands[follow].Body.GetProperty("action").GetString()));
        Assert.False(commands[follow].Body.TryGetProperty("excludeIds", out _));
        // The new ties reached every plate before the follow.
        var tieUpdates = commands.Take(follow).Where(c => c.Action == "graphics.instance.update" && c.Body.TryGetProperty("exceptSceneIds", out _)).ToArray();
        Assert.Equal(2, tieUpdates.Length);
        Assert.All(tieUpdates, c => Assert.Equal(0, c.Body.GetProperty("exceptSceneIds").GetArrayLength()));
        Assert.Single(commands, c => c.Action == "graphics.group.trigger");
        Assert.All(_state.Instances, i => Assert.True(i.ProgramRevision > 0));
    }

    [Fact] public async Task NamesTurnedOffForTheProgramSceneLeaveAtOnce()
    {
        SetSources("Ada");
        var before = ExceptRow();
        var (library, service) = await Build(before);
        service.CurrentSceneIds = () => ["intro"];
        service.ObserveTileNames([Person("Ada", 1)]);
        _programScene = "intro";
        Assert.True((await service.ArmTiedRowsAsync()).Accepted);
        Clear();
        var after = ExceptRow("intro");
        Assert.True(await library.SavePlaylistAsync([after]), library.Status);
        var result = await service.ApplyTileNamesTiesToProgramAsync(before, after, "intro");
        Assert.True(result!.Accepted, result.Reason);
        Assert.Equal("Names leave Program now.", result.Reason);
        Assert.Single(Of("graphics.group.trigger"));
    }

    [Fact] public async Task ATieChangeForAnotherSceneKeepsEnterAtCut()
    {
        SetSources("Ada");
        var before = ExceptRow();
        var (library, service) = await Build(before);
        service.ObserveTileNames([Person("Ada", 1)]);
        _programScene = "intro";
        var after = ExceptRow("custom-wall");
        Assert.True(await library.SavePlaylistAsync([after]), library.Status);
        Clear();
        Assert.Null(await service.ApplyTileNamesTiesToProgramAsync(before, after, "intro"));
        Assert.Null(await service.ApplyTileNamesTiesToProgramAsync(before, after, ""));
        Assert.Empty(Of("graphics.group.trigger"));
    }

    [Fact] public async Task ARowCreatedByTheSwitchOnTheProgramSceneGetsItsPlatesAndTheFollow()
    {
        SetSources("Ada");
        var (library, service) = await Build(TitleRow());
        _programScene = "intro";
        var after = ExceptRow();
        Assert.True(await library.SavePlaylistAsync([TitleRow(), after]), library.Status);
        service.ObserveTileNames([Person("Ada", 1)]);
        Clear();
        var result = await service.ApplyTileNamesTiesToProgramAsync(null, after, "intro");
        Assert.True(result!.Accepted, result.Reason);
        var commands = Commands;
        var created = Array.FindIndex(commands, c => c.Action == "graphics.instance.create" && c.Body.GetProperty("slotGroup").GetString() == "tile-names");
        var follow = Array.FindIndex(commands, c => c.Action == "graphics.group.trigger");
        Assert.True(created >= 0 && follow > created, $"create at {created}, follow at {follow}");
        Assert.True(_state.Instances.Single(i => i.SlotGroup == "tile-names").ProgramRevision > 0);
    }

    [Fact] public async Task ARefusedFollowIsLoudAndSaysItAppliesAtTheNextCut()
    {
        SetSources("Ada");
        var before = ExceptRow("intro");
        var (library, service) = await Build(before);
        service.ObserveTileNames([Person("Ada", 1)]);
        _programScene = ""; // the fake core has no Program scene yet
        var after = ExceptRow();
        Assert.True(await library.SavePlaylistAsync([after]), library.Status);
        var result = await service.ApplyTileNamesTiesToProgramAsync(before, after, "intro");
        Assert.False(result!.Accepted);
        Assert.StartsWith("Program did not follow the change at once (", result.Reason);
        Assert.EndsWith("it applies at the next cut.", result.Reason);
    }
}
