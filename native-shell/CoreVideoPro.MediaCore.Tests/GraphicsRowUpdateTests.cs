using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P1 Task 6: per-row Update on air. An edit to an on-air row shows on Preview at once and
/// reaches Program only on Update, through <c>graphics.instance.update target=program</c>; the
/// entrance never replays (no trigger) and a waiting cue is never touched.</summary>
public sealed class GraphicsRowUpdateTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-row-update-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { if (Directory.Exists(_directory)) Directory.Delete(_directory, true); }
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private string? _refuseProgramUpdate;
    private bool _programUpdatePrepares;
    private DateTime _now = new(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc); // advanced by the playout delay, so polling loops end at once // the core accepted a program update but has not adopted it yet
    private IReadOnlyList<GraphicsPlaylistEntry> _guests = [];

    private static SourceInstanceIdentity Identity(string sourceId) => new() { SourceId = sourceId, InstanceId = sourceId + "-gen-1", ProcessEpoch = "zoom-a", Generation = 1 };
    private NativeGraphicsState _state = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [
        new() { TemplateId = "centered-title", TemplateVersion = 1, Name = "Centered title", Family = "title", Runtime = "declarative", ManifestHash = new string('a', 64),
            Definition = JsonSerializer.SerializeToElement(new { templateId = "centered-title", templateVersion = 1 }),
            Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") },
                new() { Id = "subtitle", Type = "string", Default = JsonSerializer.SerializeToElement("") }] },
        new() { TemplateId = "compact-solid", TemplateVersion = 1, Name = "Compact", Family = "lower-third", Runtime = "compatibility", ManifestHash = new string('b', 64) }],
        Sources = [new() { VideoOn = true, DisplayName = "Ada", Identity = Identity("zoom:7") }, new() { VideoOn = true, DisplayName = "HD60", Identity = Identity("capture:camera") }] };

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken _)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); _commands.Add((action, input));
        var id = input.TryGetProperty("instanceId", out var raw) ? raw.GetString()! : ""; long revision = 1;
        JsonElement? Palette(NativeGraphicsInstance i) => input.TryGetProperty("palette", out var p) ? (p.ValueKind == JsonValueKind.Null ? null : p.Clone()) : i.Palette;
        NativeGraphicsFields Fields(NativeGraphicsInstance i) => input.TryGetProperty("fields", out var f) ? JsonSerializer.Deserialize<NativeGraphicsFields>(f, Json)! : i.Fields;
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        switch (action) {
            case "graphics.instance.create":
                var binding = input.TryGetProperty("binding", out var b) && b.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<SourceInstanceIdentity>(b, Json) : null;
                _state = _state with { Instances = [.. _state.Instances, new() { InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!, TemplateVersion = 1,
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Json)!, Binding = binding, SourceId = binding?.SourceId ?? "",
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Json)!,
                    Palette = input.TryGetProperty("palette", out var created) && created.ValueKind == JsonValueKind.Object ? created.Clone() : null }] };
                break;
            case "graphics.instance.update":
                var program = input.GetProperty("target").GetString() == "program";
                if (program && _refuseProgramUpdate is { } refusal) return Task.FromResult(new NativeGraphicsOperationResult { InstanceId = id, Reason = refusal });
                var current = _state.Instances.Single(i => i.InstanceId == id);
                var same = JsonSerializer.Serialize(Fields(current), Json) == JsonSerializer.Serialize(current.Fields, Json) &&
                    JsonSerializer.Serialize(Palette(current)) == JsonSerializer.Serialize(current.Palette) &&
                    !input.TryGetProperty("templateVersion", out var sentVersion) && !input.TryGetProperty("animations", out var sentMotion);
                // Like the core (GraphicsInstances.cpp:689-694): same values make no new revision; a program target then promotes the draft.
                revision = same ? current.Revision : current.Revision + 1;
                var adopt = program && !_programUpdatePrepares;
                // The core keeps the cue revision as it was; Program is built from the whole draft.
                _state = _state with { Instances = Map(i => {
                    var d = i with { Revision = revision, Palette = Palette(i), Fields = Fields(i),
                        TemplateVersion = input.TryGetProperty("templateVersion", out var v) ? v.GetInt32() : i.TemplateVersion };
                    return adopt ? ToProgram(d, revision, d.Fields, d.Palette) : d; }) };
                break;
            case "graphics.instance.cue":
                _state = _state with { Instances = Map(i => i with { CueRevision = input.GetProperty("expectedRevision").GetInt64(), Cued = true, CueFields = i.Fields, CuePalette = i.Palette,
                    CueOwner = input.TryGetProperty("cueOwner", out var owner) ? owner.GetString()! : "", RideTake = !input.TryGetProperty("rideTake", out var ride) || ride.GetBoolean() }) };
                break;
            case "graphics.instance.trigger":
                _state = input.GetProperty("action").GetString() switch {
                    "show" => _state with { Instances = Map(i => ToProgram(i, i.CueRevision, i.CueFields, i.CuePalette) with { CueRevision = 0, Cued = false, CueFields = null, CuePalette = null }) },
                    "uncue" => _state with { Instances = Map(i => i with { CueRevision = 0, Cued = false, CueFields = null, CueOwner = "" }) },
                    "hide" => _state with { Instances = Map(i => i with { ProgramRevision = 0, Visibility = "hidden" }) },
                    _ => _state };
                break;
        }
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" });
    }

    /// <summary>Program adopts a revision with the draft's design, as the core does.</summary>
    private static NativeGraphicsInstance ToProgram(NativeGraphicsInstance i, long revision, NativeGraphicsFields? fields, JsonElement? palette) => i with {
        ProgramRevision = revision, ProgramFields = fields, ProgramPalette = palette, Visibility = "visible",
        ProgramTemplateVersion = i.TemplateVersion, ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image };
    /// <summary>Takes the waiting cue (a guarded Shot Layout Take), as the core does.</summary>
    private void TakeCue(string id) => _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == id
        ? ToProgram(i, i.CueRevision, i.CueFields, i.CuePalette) with { CueRevision = 0, Cued = false, CueFields = null, CueOwner = "" } : i).ToArray() };

    private static readonly GraphicsPlaylistRow TitleRow = new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", TemplateId = "centered-title", TemplateVersion = 1,
        Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Hello") } };
    private static readonly GraphicsPlaylistRow GuestRow = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", TemplateId = "compact-solid", TemplateVersion = 1, FollowSources = true };

    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service)> Playout(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession(Invoke, () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        Assert.True(await library.SavePlaylistAsync(rows.Length == 0 ? [TitleRow] : rows), library.Status);
        var service = new GraphicsPlayoutService(library, Invoke, () => _state, (span, _) => { _now += span; return Task.CompletedTask; }, () => _now) { AirEntries = () => _guests };
        return (library, service);
    }
    private static Task<bool> Edit(GraphicsWorkspaceLibrary library, string heading) =>
        library.SavePlaylistAsync([library.Document.Playlist.Single() with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement(heading) } }]);
    private NativeGraphicsInstance Instance(string id = "playlist-title") => _state.Instances.Single(i => i.InstanceId == id);
    private static string Heading(NativeGraphicsFields? fields) => fields!.AdditionalFields!["heading"].GetString()!;
    private IEnumerable<JsonElement> Bodies(string action) => _commands.Where(c => c.Action == action).Select(c => c.Body);
    private bool AnyProgramTarget => Bodies("graphics.instance.update").Any(b => b.GetProperty("target").GetString() == "program");

    [Fact] public async Task EditingAnOnAirRowMarksItDirtyAndLeavesProgramFieldsAlone()
    {
        var (library, service) = await Playout();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.False(service.RowDirtyOnAir("title"));
        _commands.Clear();
        Assert.True(await Edit(library, "Hello again"), library.Status);
        Assert.True((await service.RefreshRowCueAsync("title")).Accepted); // nothing cued: nothing to refresh
        Assert.True(service.RowDirtyOnAir("title"));
        Assert.True(service.InstanceDirtyOnAir("playlist-title"));
        Assert.Equal(["heading"], service.DirtyFieldsOnAir("title"));
        Assert.Equal("Hello", Heading(Instance().ProgramFields));
        Assert.False(AnyProgramTarget);
        Assert.DoesNotContain(_commands, c => c.Action == "graphics.instance.trigger");
    }

    [Fact] public async Task EditingACuedOnAirRowRefreshesPreviewAndNotProgram()
    {
        var (library, service) = await Playout();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.True((await service.ToPreviewAsync(entry)).Accepted);
        _commands.Clear();
        Assert.True(await Edit(library, "Hello again"), library.Status);
        var refreshed = await service.RefreshRowCueAsync("title");
        Assert.True(refreshed.Accepted, refreshed.Reason);
        Assert.Equal("cue", Bodies("graphics.instance.update").Single().GetProperty("target").GetString());
        Assert.Single(Bodies("graphics.instance.cue"));
        Assert.Equal("Hello again", Heading(Instance().CueFields)); // Preview shows the edit now
        Assert.Equal("Hello", Heading(Instance().ProgramFields));   // Program waits for Update
        Assert.True(service.RowDirtyOnAir("title"));
        Assert.DoesNotContain(_commands, c => c.Action == "graphics.instance.trigger");
    }

    [Fact] public async Task UpdateSendsProgramTargetWithFieldsAndPaletteAndNoTrigger()
    {
        var (library, service) = await Playout();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.True(await Edit(library, "Hello again"), library.Status);
        var revision = Instance().Revision;
        _commands.Clear();
        var result = await service.UpdateRowOnAirAsync("title");
        Assert.True(result.Accepted, result.Reason);
        var update = Assert.Single(_commands);
        Assert.Equal("graphics.instance.update", update.Action);
        Assert.Equal("program", update.Body.GetProperty("target").GetString());
        Assert.Equal("playlist-title", update.Body.GetProperty("instanceId").GetString());
        Assert.Equal(revision, update.Body.GetProperty("expectedRevision").GetInt64());
        Assert.Equal("Hello again", update.Body.GetProperty("fields").GetProperty("heading").GetString());
        Assert.Equal(JsonValueKind.Object, update.Body.GetProperty("palette").ValueKind);
        Assert.DoesNotContain(_commands, c => c.Action == "graphics.instance.trigger"); // no replayed entrance
        Assert.Equal("Hello again", Heading(Instance().ProgramFields));
        Assert.False(service.RowDirtyOnAir("title"));
    }

    [Fact] public async Task UpdateWithANewerCueWaitingTouchesProgramOnlyAndKeepsTheCue()
    {
        var (library, service) = await Playout();
        Assert.True(await Edit(library, "Hello again"), library.Status);
        var fields = new NativeGraphicsFields { AdditionalFields = new() { ["heading"] = JsonSerializer.SerializeToElement("Hello again") } };
        _state = _state with { Instances = [new() { InstanceId = "playlist-title", TemplateId = "centered-title", TemplateVersion = 1, Visibility = "visible", Cued = true,
            Revision = 7, ProgramRevision = 5, CueRevision = 7, Fields = fields, CueFields = fields,
            ProgramTemplateVersion = 1, ProgramAnimations = new(), ProgramStyle = new(),
            ProgramFields = new NativeGraphicsFields { AdditionalFields = new() { ["heading"] = JsonSerializer.SerializeToElement("Hello") } } }] };
        service.Observe(_state);
        Assert.True(service.RowDirtyOnAir("title"));
        var result = await service.UpdateRowOnAirAsync("title");
        Assert.True(result.Accepted, result.Reason);
        var update = Assert.Single(_commands);
        Assert.Equal("program", update.Body.GetProperty("target").GetString());
        Assert.Equal(7, update.Body.GetProperty("expectedRevision").GetInt64());
        Assert.DoesNotContain(_commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.trigger");
        Assert.Equal(7, Instance().CueRevision);                     // the waiting cue is untouched
        Assert.Equal("Hello again", Heading(Instance().CueFields));
        Assert.True(Instance().Cued);
        Assert.Equal("Hello again", Heading(Instance().ProgramFields));
    }

    [Fact] public async Task UpdateOnAGuestRowUpdatesEveryOnAirGuestInstance()
    {
        var (_, service) = await Playout(GuestRow);
        _guests = [new("guest", "zoom:7", "Ada", "Host") { SlotNumber = 1 }, new("guest", "capture:camera", "Grace", "Engineer") { SlotNumber = 2 }];
        foreach (var guest in _guests) Assert.True((await service.PlayInAsync(guest)).Accepted);
        Assert.False(service.RowDirtyOnAir("guest"));
        // A Sources edit renames both plates while they are on air: they wait for Update.
        _guests = [new("guest", "zoom:7", "Ada", "Host and producer") { SlotNumber = 1 }, new("guest", "capture:camera", "Grace H.", "Engineer") { SlotNumber = 2 }];
        Assert.True(service.RowDirtyOnAir("guest"));
        _commands.Clear();
        var result = await service.UpdateRowOnAirAsync("guest");
        Assert.True(result.Accepted, result.Reason);
        var updates = Bodies("graphics.instance.update").ToArray();
        Assert.Equal(2, updates.Length);
        Assert.All(updates, u => Assert.Equal("program", u.GetProperty("target").GetString()));
        Assert.Equal(new[] { GraphicsPlayoutService.InstanceIdFor(_guests[0]), GraphicsPlayoutService.InstanceIdFor(_guests[1]) }.Order(),
            updates.Select(u => u.GetProperty("instanceId").GetString()!).Order());
        Assert.DoesNotContain(updates, u => u.TryGetProperty("palette", out _)); // a compatibility look carries no palette
        Assert.Equal("Host and producer", Instance(GraphicsPlayoutService.InstanceIdFor(_guests[0])).ProgramFields!.Title);
        Assert.Equal("Grace H.", Instance(GraphicsPlayoutService.InstanceIdFor(_guests[1])).ProgramFields!.Name);
        Assert.DoesNotContain(_commands, c => c.Action == "graphics.instance.trigger");
        Assert.False(service.RowDirtyOnAir("guest"));
        // Only dirty instances are sent: a second Update with nothing changed sends nothing.
        _commands.Clear();
        Assert.True((await service.UpdateRowOnAirAsync("guest")).Accepted);
        Assert.Empty(_commands);
    }

    [Fact] public async Task DirtyClearsOnceProgramFieldsMatch()
    {
        var (library, service) = await Playout();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.True(await Edit(library, "Typo"), library.Status);
        Assert.True(service.RowDirtyOnAir("title"));
        Assert.True(await Edit(library, "Hello"), library.Status); // typed back to what Program shows
        Assert.False(service.RowDirtyOnAir("title"));
        Assert.Empty(service.DirtyFieldsOnAir("title"));
        Assert.True(await Edit(library, "Hello again"), library.Status);
        Assert.True((await service.UpdateRowOnAirAsync("title")).Accepted);
        Assert.False(service.RowDirtyOnAir("title"));
    }

    [Fact] public async Task DirtyResetsOnCoreEpochChange()
    {
        var (library, service) = await Playout();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.True(await Edit(library, "Hello again"), library.Status);
        Assert.True(service.RowDirtyOnAir("title"));
        // The core restarts: its instances are gone, so nothing is dirty and Update sends nothing.
        _state = _state with { CoreEpoch = "core-b", Instances = [] };
        service.Observe(_state);
        Assert.False(service.RowDirtyOnAir("title"));
        _commands.Clear();
        var refused = await service.UpdateRowOnAirAsync("title");
        Assert.False(refused.Accepted);
        Assert.Empty(_commands);
        // Shown again on the new core with the edited text: clean.
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.False(service.RowDirtyOnAir("title"));
        Assert.Equal("Hello again", Heading(Instance().ProgramFields));
    }

    [Fact] public async Task ARefusedUpdateKeepsProgramAndShowsOnTheRow()
    {
        var (library, service) = await Playout();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.True(await Edit(library, ""), library.Status);
        _refuseProgramUpdate = "required-field-empty";
        var result = await service.UpdateRowOnAirAsync("title");
        Assert.False(result.Accepted);
        Assert.Contains("kept its text on air", result.Reason);
        Assert.NotNull(service.Refusal("title"));
        Assert.Equal("Hello", Heading(Instance().ProgramFields));
        Assert.True(service.RowDirtyOnAir("title"));
    }

    // ---- fix round 1 ---------------------------------------------------------------------------
    [Fact] public async Task UpdateIsRefusedWhenTheDesignDiffersFromProgram()
    {
        var (library, service) = await Playout();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        Assert.True(await Edit(library, "Hello again"), library.Status);
        // A cued design change (a newer template version, as Ensure sends it) sits in the draft.
        _state = _state with { Instances = _state.Instances.Select(i => i with { TemplateVersion = 2 }).ToArray() };
        service.Observe(_state);
        Assert.False(service.RowDirtyOnAir("title"));          // no amber Update
        Assert.False(service.InstanceDirtyOnAir("playlist-title"));
        Assert.True(service.RowDesignChangedOnAir("title"));
        _commands.Clear();
        var result = await service.UpdateRowOnAirAsync("title");
        Assert.False(result.Accepted);
        Assert.Contains(GraphicsOperateWords.DesignChangedShowAgain, result.Reason);
        Assert.False(AnyProgramTarget);
        Assert.Empty(_commands);
        Assert.Contains(GraphicsOperateWords.DesignChangedShowAgain, service.Refusal("title"));
        Assert.Equal("Hello", Heading(Instance().ProgramFields));
        // Motion, style and placement differences refuse the same way.
        var aired = Instance() with { TemplateVersion = 1 };
        foreach (var draft in new[] {
            aired with { Animations = aired.Animations with { In = new() { Type = "slide", DurationMs = 400 } } },
            aired with { Style = aired.Style with { AccentColor = "#E63946" } },
            aired with { Placement = new() { Anchor = "upper-right" } },
            // Pack motion style (#1420 Task 10): another style in the draft than on Program is a design change. A styled revision
            // reads its in/out as none on both sides, so the style itself must be compared.
            aired with { MotionStyle = "studio-hour" } }) {
            _state = _state with { Instances = [draft] };
            service.Observe(_state);
            Assert.False(service.RowDirtyOnAir("title"));
            Assert.True(service.RowDesignChangedOnAir("title"));
            Assert.False((await service.UpdateRowOnAirAsync("title")).Accepted);
            Assert.False(AnyProgramTarget);
        }
        // Control: the same instance with no design change is an ordinary dirty row.
        _state = _state with { Instances = [aired] };
        service.Observe(_state);
        Assert.True(service.RowDirtyOnAir("title"));
        Assert.False(service.RowDesignChangedOnAir("title"));
    }

    [Fact] public async Task ALayoutAiringWithOverridesIsNotDirtyUntilTheRowIsEdited()
    {
        var (library, service) = await Playout();
        var layout = new ShotLayout { Id = "open", Name = "Open", RowIds = ["title"],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["title"] = new() { Overrides = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Tonight only") } } } };
        Assert.True(await library.SaveShotLayoutsAsync([layout]), library.Status);
        var cued = await service.CueLayoutAsync("open", (_, _) => Task.FromResult(true), null);
        Assert.True(cued.Accepted, cued.Reason);
        TakeCue("playlist-title"); // the guarded Take airs the layout's override
        service.Observe(_state);
        Assert.Equal("Tonight only", Heading(Instance().ProgramFields));
        Assert.False(service.RowDirtyOnAir("title"));          // nobody edited the row: no amber
        Assert.Empty(service.DirtyFieldsOnAir("title"));
        _commands.Clear();
        Assert.True((await service.UpdateRowOnAirAsync("title")).Accepted);
        Assert.Empty(_commands);                               // Update has nothing to put on air
        // The operator edits the row after the Take: now it is an edit not on air.
        Assert.True(await Edit(library, "Hello again"), library.Status);
        Assert.True(service.RowDirtyOnAir("title"));
        Assert.Equal(["heading"], service.DirtyFieldsOnAir("title"));
        Assert.True(await Edit(library, "Hello"), library.Status); // back to the row text it aired with
        Assert.False(service.RowDirtyOnAir("title"));
    }

    [Fact] public async Task RowSaveNeverReconfiguresAnOnProgramClock()
    {
        var clockRow = TitleRow with { Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 300 } };
        var (library, service) = await Playout(clockRow);
        var entry = GraphicsPlayoutService.EntryFor(clockRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.True((await service.ToPreviewAsync(entry)).Accepted);
        Assert.NotEmpty(Bodies("graphics.clock.control"));    // precondition: Cue / Show do configure the clock
        _commands.Clear();
        Assert.True(await library.SavePlaylistAsync([library.Document.Playlist.Single() with {
            Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 600 },
            Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Hello again") } }]), library.Status);
        var refreshed = await service.RefreshRowCueAsync("title");
        Assert.True(refreshed.Accepted, refreshed.Reason);
        Assert.Single(Bodies("graphics.instance.cue"));        // Preview got the text
        Assert.Empty(Bodies("graphics.clock.control"));        // the shared clock on Program did not change
        Assert.False(AnyProgramTarget);
    }

    [Fact] public async Task RowSaveDoesNotCancelAPreparingUpdate()
    {
        var (library, service) = await Playout();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.True((await service.ToPreviewAsync(entry)).Accepted);
        Assert.True(await Edit(library, "Hello again"), library.Status);
        Assert.True((await service.RefreshRowCueAsync("title")).Accepted);
        _programUpdatePrepares = true;
        var updated = await service.UpdateRowOnAirAsync("title");
        Assert.True(updated.Accepted, updated.Reason);
        Assert.Equal("Hello", Heading(Instance().ProgramFields)); // still preparing
        Assert.False(service.RowDirtyOnAir("title"));          // accepted and preparing: no second amber Update
        _commands.Clear();
        Assert.True(await Edit(library, "Hello once more"), library.Status);
        var refreshed = await service.RefreshRowCueAsync("title");
        Assert.True(refreshed.Accepted, refreshed.Reason);
        Assert.Empty(_commands);                               // no cue-target update that would cancel the pending Update
        // Program adopts the Update: the newer edit is now dirty and the next save refreshes Preview again.
        _state = _state with { Instances = _state.Instances.Select(i => ToProgram(i, i.Revision, i.Fields, i.Palette)).ToArray() };
        service.Observe(_state);
        Assert.Equal("Hello again", Heading(Instance().ProgramFields));
        Assert.True(service.RowDirtyOnAir("title"));
        Assert.True((await service.RefreshRowCueAsync("title")).Accepted);
        Assert.Equal("cue", Bodies("graphics.instance.update").Single().GetProperty("target").GetString());
    }

    // ---- fix round 2 ---------------------------------------------------------------------------
    private static string Field(NativeGraphicsFields? fields, string key) => fields!.AdditionalFields![key].GetString()!;

    [Fact] public async Task UpdateOnATwoFieldLayoutAiringChangesOnlyTheEditedField()
    {
        var row = TitleRow with { Fields = new Dictionary<string, JsonElement> {
            ["heading"] = JsonSerializer.SerializeToElement("Hello"), ["subtitle"] = JsonSerializer.SerializeToElement("Row subtitle") } };
        var (library, service) = await Playout(row);
        var layout = new ShotLayout { Id = "open", Name = "Open", RowIds = ["title"],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["title"] = new() { Overrides = new Dictionary<string, JsonElement> {
                ["heading"] = JsonSerializer.SerializeToElement("Tonight only"), ["subtitle"] = JsonSerializer.SerializeToElement("Layout subtitle") } } } };
        Assert.True(await library.SaveShotLayoutsAsync([layout]), library.Status);
        Assert.True((await service.CueLayoutAsync("open", (_, _) => Task.FromResult(true), null)).Accepted);
        TakeCue("playlist-title");
        service.Observe(_state);
        Assert.False(service.RowDirtyOnAir("title"));
        // The operator edits only the row's heading.
        Assert.True(await library.SavePlaylistAsync([library.Document.Playlist.Single() with { Fields = new Dictionary<string, JsonElement> {
            ["heading"] = JsonSerializer.SerializeToElement("Hello again"), ["subtitle"] = JsonSerializer.SerializeToElement("Row subtitle") } }]), library.Status);
        Assert.Equal(["heading"], service.DirtyFieldsOnAir("title"));
        _commands.Clear();
        var result = await service.UpdateRowOnAirAsync("title");
        Assert.True(result.Accepted, result.Reason);
        var fields = Assert.Single(Bodies("graphics.instance.update")).GetProperty("fields");
        Assert.Equal("Hello again", fields.GetProperty("heading").GetString());
        Assert.Equal("Layout subtitle", fields.GetProperty("subtitle").GetString()); // the unedited override stays on air
        Assert.Equal("Hello again", Field(Instance().ProgramFields, "heading"));
        Assert.Equal("Layout subtitle", Field(Instance().ProgramFields, "subtitle"));
        Assert.False(service.RowDirtyOnAir("title"));          // the subtitle was never edited: not dirty after Update
        Assert.DoesNotContain(_commands, c => c.Action == "graphics.instance.trigger");
    }

    [Fact] public async Task RowSaveDoesNotCancelAPreparingPaletteOrDataUpdate()
    {
        // Palette Update on air, still preparing.
        var (library, service) = await Playout();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.True((await service.ToPreviewAsync(entry)).Accepted);
        Assert.True(await library.SavePaletteAsync(library.EffectivePalette.With(GraphicsPalette.Accent, "#D4A017FF")), library.Status);
        _programUpdatePrepares = true;
        var palette = await service.UpdateOnAirAsync();
        Assert.True(palette.Accepted, palette.Reason);
        Assert.Single(Bodies("graphics.instance.update"), b => b.GetProperty("target").GetString() == "program");
        _commands.Clear();
        Assert.True(await Edit(library, "Hello again"), library.Status);
        Assert.True((await service.RefreshRowCueAsync("title")).Accepted);
        Assert.Empty(_commands);                               // no cue-target update that would cancel the palette update

        // Data publish, still preparing.
        const string design = "design-scores";
        var first = GraphicsLocalData.Parse("id,player,score\na,Ada,10\nb,Bob,9", "csv", "id");
        var binding = new GraphicsDataBinding("scores", "id", ["player", "score"], "score", 2, 1);
        var cells = GraphicsDataTable.Fields(first, binding);
        _state = _state with { Templates = [.. _state.Templates, new() { TemplateId = design, TemplateVersion = 1, Name = design, Family = "title", Runtime = "declarative",
            ManifestHash = new string('c', 64), Definition = JsonSerializer.SerializeToElement(new { templateId = design, templateVersion = 1 }),
            Fields = cells.Keys.Select(k => new NativeGraphicsTemplateField { Id = k, Type = "string", Default = JsonSerializer.SerializeToElement("") }).ToArray() }] };
        Assert.NotNull(await library.SaveLocalDataAsync("scores", "Scores", first));
        var scores = new GraphicsPlaylistRow { Id = "scores", Kind = GraphicsPlaylistRow.Title, Name = "Scores", TemplateId = design, TemplateVersion = 1, DataBinding = binding, Fields = cells };
        Assert.True(await library.SavePlaylistAsync([library.Document.Playlist.Single(), scores]), library.Status);
        _programUpdatePrepares = false;
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(scores))).Accepted);
        Assert.True((await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(scores))).Accepted);
        Assert.NotNull(await library.SaveLocalDataAsync("scores", "Scores", GraphicsLocalData.Parse("id,player,score\na,Ada,10\nb,Bob,19", "csv", "id")));
        _programUpdatePrepares = true;
        var published = await service.PublishDataAsync("scores");
        Assert.True(published.Accepted, published.Reason);
        Assert.Contains("still preparing", published.Reason);
        _commands.Clear();
        var key = cells.Keys.First();
        Assert.True(await library.SavePlaylistAsync(library.Document.Playlist.Select(r => r.Id == "scores"
            ? r with { Fields = new Dictionary<string, JsonElement>(r.Fields) { [key] = JsonSerializer.SerializeToElement("Typed over") } } : r).ToArray()), library.Status);
        Assert.True((await service.RefreshRowCueAsync("scores")).Accepted);
        Assert.Empty(_commands);                               // no cue-target update that would cancel the data publish
    }
}
