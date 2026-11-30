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
    private GraphicsWorkspaceLibrary? _library;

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
            ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image, ProgramPalette = i.Palette };
        switch (action) {
            case "graphics.instance.create":
                if (_state.Instances.Count >= 32) return Task.FromResult(new NativeGraphicsOperationResult { Reason = "instance-capacity" });
                _state = _state with { Instances = [.. _state.Instances, new() {
                    InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!, TemplateVersion = input.GetProperty("templateVersion").GetInt32(),
                    Scope = "global", Palette = input.TryGetProperty("palette", out var pal) ? pal.Clone() : null, Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Json)!,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Json)!,
                    Binding = input.TryGetProperty("binding", out var b) && b.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<SourceInstanceIdentity>(b, Json) : null,
                    Slot = input.TryGetProperty("slot", out var slot) ? slot.GetString()! : GraphicsSlots.Free,
                    SlotGroup = input.TryGetProperty("slotGroup", out var slotGroup) ? slotGroup.GetString()! : "",
                    Tile = input.TryGetProperty("tile", out var t) && t.ValueKind == JsonValueKind.Object
                        ? new NativeGraphicsTile(t.GetProperty("compactTemplateId").GetString()!, t.GetProperty("compactTemplateVersion").GetInt32(), "not-in-scene", "", false) : null }] };
                return Task.FromResult(Ok(id, 1));
            case "graphics.instance.update": {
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
                        Binding = input.TryGetProperty("binding", out var nb) && nb.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<SourceInstanceIdentity>(nb, Json) : i.Binding };
                    return program ? Shown(next) : next; }) };
                return Task.FromResult(Ok(id, revision));
            }
            case "graphics.group.trigger": {
                var show = input.GetProperty("action").GetString() == "show"; var group = input.GetProperty("slotGroup").GetString();
                _state = _state with { Instances = [.. _state.Instances.Select(i => i.SlotGroup == group ? (show ? Shown(i) : i with { Visibility = _hideVisibility }) : i)] };
                return Task.FromResult(Ok("", 0, "graphics-group-triggered"));
            }
            case "graphics.instance.trigger":
                _state = _state with { Instances = Map(i => input.GetProperty("action").GetString() == "show" ? Shown(i) : i with { Visibility = "hidden" }) };
                return Task.FromResult(Ok(id, 1));
            case "graphics.instance.cue": {
                var expected = input.GetProperty("expectedRevision").GetInt64();
                _state = _state with { Instances = Map(i => i with { CueRevision = expected, CuePending = false }) };
                return Task.FromResult(Ok(id, expected));
            }
            case "graphics.instance.remove":
                _state = _state with { Instances = [.. _state.Instances.Where(i => i.InstanceId != id)] };
                return Task.FromResult(Ok(id, 0));
        }
        return Task.FromResult(Ok(id, 1));
    }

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
            ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image, ProgramPalette = i.Palette } : i)] };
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
        // Off the tied scene the hidden plates are released again.
        service.CurrentSceneIds = () => ["other"];
        Clear();
        await service.SyncTileNamesAsync();
        Assert.Equal(2, Of("graphics.instance.remove").Length);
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
}
