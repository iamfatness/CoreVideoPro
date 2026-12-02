using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P2 Task 6: playout sends slots, configures the core once per epoch, predicts what a Show
/// replaces or hides, and counts suspended / waiting graphics as held, never on air.</summary>
public sealed class GraphicsPlayoutSlotsTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-slots-" + Guid.NewGuid().ToString("N"));
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private bool _showDoesNotLand;
    private readonly Queue<NativeGraphicsOperationResult> _configureReplies = new();
    private static readonly string GuestId = GraphicsPlayoutService.InstanceIdFor("guest", "zoom:7");

    private static NativeGraphicsTemplate Template(string id, string family, string runtime, params string[] fields) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = runtime, ManifestHash = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(id))).ToLowerInvariant(),
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1 }),
        Fields = fields.Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string", Default = JsonSerializer.SerializeToElement("") }).ToArray() };
    private static SourceInstanceIdentity Identity(string sourceId) => new() { SourceId = sourceId, InstanceId = sourceId + "-gen-1", ProcessEpoch = "zoom-a", Generation = 1 };

    private NativeGraphicsState _state = new() {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = [Template("compact-solid", "lower-third", "compatibility"), Template("centered-title", "title", "declarative", "heading", "subtitle"),
            Template("corner-logo", "bug", "declarative")],
        Sources = [new() { VideoOn = true, DisplayName = "Ada", Identity = Identity("zoom:7") }]
    };

    private static readonly GraphicsPlaylistRow GuestRow = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", TemplateId = "compact-solid", TemplateVersion = 1 };
    private static readonly GraphicsPlaylistRow TitleRow = new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", TemplateId = "centered-title", TemplateVersion = 1, Slot = GraphicsSlots.LowerThird };
    private static readonly GraphicsPlaylistRow SponsorRow = new() { Id = "sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card" };
    private static readonly GraphicsPlaylistRow LogoRow = new() { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", TemplateId = "corner-logo", TemplateVersion = 1, Slot = GraphicsSlots.Free };

    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private NativeGraphicsState? Observe() => _state;
    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken cancellation)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); lock (_commands) _commands.Add((action, input));
        if (action == "graphics.slots.configure" && _configureReplies.Count > 0) return Task.FromResult(_configureReplies.Dequeue());
        var id = input.TryGetProperty("instanceId", out var rawId) ? rawId.GetString()! : "";
        long revision = 1;
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        switch (action) {
            case "graphics.instance.create":
                _state = _state with { Instances = [.. _state.Instances, new() { InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!,
                    TemplateVersion = input.GetProperty("templateVersion").GetInt32(), Scope = "global",
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Json)!,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Json)!,
                    Slot = input.TryGetProperty("slot", out var slot) ? slot.GetString()! : GraphicsSlots.Free, Stack = input.TryGetProperty("stack", out var stack) && stack.GetBoolean(),
                    Palette = input.TryGetProperty("palette", out var createdPalette) && createdPalette.ValueKind == JsonValueKind.Object ? createdPalette.Clone() : null }] };
                break;
            case "graphics.instance.update":
                if (input.TryGetProperty("slot", out var newSlot)) {
                    // Slot metadata never bumps the revision (graphics-slot-metadata-updated).
                    revision = _state.Instances.Single(i => i.InstanceId == id).Revision;
                    _state = _state with { Instances = Map(i => i with { Slot = newSlot.GetString()!, Stack = input.TryGetProperty("stack", out var s) && s.GetBoolean() }) };
                    return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "graphics-slot-metadata-updated" });
                }
                revision = _state.Instances.Single(i => i.InstanceId == id).Revision + 1;
                var toProgram = input.GetProperty("target").GetString() == "program";
                _state = _state with { Instances = Map(i => i with { Revision = revision,
                    ProgramRevision = toProgram ? revision : i.ProgramRevision,
                    ProgramFields = toProgram && input.TryGetProperty("fields", out var pf) ? JsonSerializer.Deserialize<NativeGraphicsFields>(pf, Json)! : i.ProgramFields,
                    ProgramPalette = toProgram && input.TryGetProperty("palette", out var pp) && pp.ValueKind == JsonValueKind.Object ? pp.Clone() : i.ProgramPalette,
                    Fields = input.TryGetProperty("fields", out var f) ? JsonSerializer.Deserialize<NativeGraphicsFields>(f, Json)! : i.Fields,
                    TemplateVersion = input.TryGetProperty("templateVersion", out var version) ? version.GetInt32() : i.TemplateVersion,
                    Animations = input.TryGetProperty("animations", out var animations) ? JsonSerializer.Deserialize<NativeGraphicsAnimations>(animations, Json)! : i.Animations,
                    Palette = input.TryGetProperty("palette", out var palette) ? (palette.ValueKind == JsonValueKind.Object ? palette.Clone() : null) : i.Palette }) };
                break;
            case "graphics.instance.cue":
                var expected = input.GetProperty("expectedRevision").GetInt64();
                _state = _state with { Instances = Map(i => i with { CueRevision = expected, CuePending = false, Cued = true }) };
                break;
            case "graphics.instance.trigger":
                _state = input.GetProperty("action").GetString() switch {
                    "show" => _showDoesNotLand ? _state : _state with { Instances = Map(i => i with { ProgramRevision = i.CueRevision, Visibility = "visible", CueRevision = 0, Cued = false,
                        ProgramFields = i.Fields, ProgramPalette = i.Palette, ProgramTemplateVersion = i.TemplateVersion, ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image }) },
                    "hide" => Release(_state with { Instances = Map(i => i with { ProgramRevision = 0, Visibility = "hidden", SlotWaitFor = "", SuspendedBy = [] }) }, id),
                    _ => _state };
                break;
        }
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" });
    }
    /// <summary>The core's overlap rule: a suspender releases as its exit starts, and a graphic whose suspendedBy empties
    /// replays its entrance on Program (recorded in <see cref="_replayed"/>).</summary>
    private readonly List<string> _replayed = [];
    private NativeGraphicsState Release(NativeGraphicsState state, string hidden) => state with { Instances = state.Instances.Select(i => {
        if (!i.SuspendedBy.Contains(hidden)) return i;
        var rest = i.SuspendedBy.Where(s => s != hidden).ToArray();
        if (rest.Length == 0) { _replayed.Add(i.InstanceId); return i with { SuspendedBy = [], Visibility = "visible" }; }
        return i with { SuspendedBy = rest };
    }).ToArray() };
    private (string Action, JsonElement Body)[] Commands { get { lock (_commands) return [.. _commands]; } }

    private DateTime? _now;
    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service)> Build(bool slotsEnabled = true, params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession(Invoke, Observe); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        var service = new GraphicsPlayoutService(library, Invoke, Observe, (_, _) => Task.CompletedTask, () => _now ?? DateTime.UtcNow, slotsEnabled: slotsEnabled);
        Assert.True(await library.SavePlaylistAsync(rows.Length > 0 ? rows : [GuestRow, TitleRow, SponsorRow, LogoRow]), library.Status);
        lock (_commands) _commands.Clear();
        return (library, service);
    }

    private static NativeGraphicsSlots Occupancy(params (string Slot, string Id)[] occupants) => new() {
        Configured = true,
        Occupancy = occupants.GroupBy(o => o.Slot).ToDictionary(g => g.Key, g => (IReadOnlyList<string>)g.Select(o => o.Id).ToArray()) };
    private static NativeGraphicsInstance OnAir(string id, string templateId, string name = "", string slot = GraphicsSlots.Free) => new() {
        InstanceId = id, TemplateId = templateId, TemplateVersion = 1, Revision = 1, ProgramRevision = 1, Visibility = "visible",
        Fields = new() { Name = name }, Slot = slot, OccupiedSlot = slot == GraphicsSlots.Free ? "" : slot };
    private static GraphicsPlaylistEntry Guest => new("guest", "zoom:7", "Ada", "Host");

    [Fact] public async Task CreateCarriesTheFamilyDefaultSlotWhenEnabled()
    {
        var (_, service) = await Build();
        var result = await service.EnsureInstanceAsync(Guest);
        Assert.True(result.Accepted, result.Reason);
        var create = Commands.Single(c => c.Action == "graphics.instance.create").Body;
        Assert.Equal("lower-third", create.GetProperty("slot").GetString());
        Assert.False(create.GetProperty("stack").GetBoolean());
    }

    [Fact] public async Task CreateCarriesNoSlotFieldsWhenDisabled()
    {
        var (_, service) = await Build(slotsEnabled: false);
        var result = await service.EnsureInstanceAsync(Guest);
        Assert.True(result.Accepted, result.Reason);
        var create = Commands.Single(c => c.Action == "graphics.instance.create").Body;
        Assert.False(create.TryGetProperty("slot", out _));
        Assert.False(create.TryGetProperty("stack", out _));
        Assert.False(create.TryGetProperty("slotGroup", out _));
    }

    [Fact] public async Task ASlotChangeIsSentAloneBeforeTheCueUpdate()
    {
        var id = GraphicsPlayoutService.InstanceIdFor(GraphicsPlayoutService.EntryFor(TitleRow));
        _state = _state with { Instances = [new() { InstanceId = id, TemplateId = "centered-title", TemplateVersion = 1, Revision = 3, Slot = GraphicsSlots.Free,
            Animations = GraphicsPlayoutService.Motion }] };
        var (_, service) = await Build();
        var result = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(TitleRow));
        Assert.True(result.Accepted, result.Reason);
        var commands = Commands.Where(c => c.Action.StartsWith("graphics.instance.", StringComparison.Ordinal)).ToArray();
        Assert.Equal("graphics.instance.update", commands[0].Action);
        var first = commands[0].Body;
        Assert.Equal(["clientId", "coreEpoch", "expectedRevision", "instanceId", "requestId", "schemaVersion", "slot", "stack", "target"],
            first.EnumerateObject().Select(p => p.Name).Order(StringComparer.Ordinal).ToArray());
        Assert.Equal("cue", first.GetProperty("target").GetString());
        Assert.Equal("lower-third", first.GetProperty("slot").GetString());
        Assert.False(first.GetProperty("stack").GetBoolean());
        Assert.Equal(3, first.GetProperty("expectedRevision").GetInt64());
        // Then the ordinary cue path: the field refresh (cue target) and the cue itself.
        Assert.Contains(commands.Skip(1), c => c.Action == "graphics.instance.cue");
        Assert.DoesNotContain(commands.Skip(1), c => c.Body.TryGetProperty("slot", out _));
    }

    [Fact] public async Task AMatchingSlotSendsNoMetadataUpdate()
    {
        var (_, service) = await Build();
        Assert.True((await service.EnsureInstanceAsync(Guest)).Accepted);
        lock (_commands) _commands.Clear();
        Assert.True((await service.EnsureInstanceAsync(Guest)).Accepted);
        Assert.DoesNotContain(Commands, c => c.Body.TryGetProperty("slot", out _));
    }

    [Fact] public async Task OutcomeNamesTheLowerThirdItWillReplace()
    {
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird)], Slots = Occupancy((GraphicsSlots.LowerThird, GuestId)) };
        var (_, service) = await Build();
        service.Observe(_state);
        Assert.Equal("Guest name · Ada", Assert.Single(service.Strip.OnProgram).Label);
        var outcome = service.OutcomeOf(GraphicsPlayoutService.EntryFor(TitleRow));
        Assert.Equal(GuestId, Assert.Single(outcome.Replaces).InstanceId);
        Assert.Empty(outcome.Hides);
        Assert.Equal("will replace Guest name · Ada", service.HintOf(GraphicsPlayoutService.EntryFor(TitleRow)));
    }

    [Fact] public async Task OutcomeForAFullScreenListsWhatItHides()
    {
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird)], Slots = Occupancy((GraphicsSlots.LowerThird, GuestId)) };
        var (_, service) = await Build();
        service.Observe(_state);
        var outcome = service.OutcomeOf(GraphicsPlayoutService.EntryFor(SponsorRow));
        Assert.Empty(outcome.Replaces);
        Assert.Equal(GuestId, Assert.Single(outcome.Hides).InstanceId);
        Assert.Equal("hides Guest name · Ada until it ends", service.HintOf(GraphicsPlayoutService.EntryFor(SponsorRow)));
    }

    [Fact] public async Task OutcomeUnderAFullScreenSaysItStaysHidden()
    {
        _state = _state with { Instances = [OnAir("playlist-sponsor", "image-sponsor", "", GraphicsSlots.FullScreen)], Slots = Occupancy((GraphicsSlots.FullScreen, "playlist-sponsor")) };
        var (_, service) = await Build();
        service.Observe(_state);
        var outcome = service.OutcomeOf(GraphicsPlayoutService.EntryFor(TitleRow));
        Assert.Equal("Sponsor card", outcome.HeldUnder);
        Assert.Equal("stays hidden under Sponsor card", service.HintOf(GraphicsPlayoutService.EntryFor(TitleRow)));
    }

    [Fact] public async Task OutcomeJoinsReplaceAndHideWithADot()
    {
        _state = _state with { Instances = [OnAir("playlist-title", "centered-title", "", GraphicsSlots.LowerThird), OnAir("graphic-sponsor-2", "corner-logo", "Promo", GraphicsSlots.FullScreen)],
            Slots = Occupancy((GraphicsSlots.LowerThird, "playlist-title"), (GraphicsSlots.FullScreen, "graphic-sponsor-2")) };
        var (_, service) = await Build();
        service.Observe(_state);
        Assert.Equal("will replace Promo · hides Show title until it ends", service.HintOf(GraphicsPlayoutService.EntryFor(SponsorRow)));
    }

    [Fact] public async Task FreeOrStackOrAlreadyOnAirHasNoHint()
    {
        var titleId = GraphicsPlayoutService.InstanceIdFor(GraphicsPlayoutService.EntryFor(TitleRow));
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird)], Slots = Occupancy((GraphicsSlots.LowerThird, GuestId), (GraphicsSlots.CornerTopRight, "graphic-bug")) };
        var stacked = TitleRow with { Id = "stacked", Stack = true };
        var (_, service) = await Build(true, GuestRow, TitleRow, SponsorRow, LogoRow, stacked);
        service.Observe(_state);
        Assert.Equal("", service.HintOf(GraphicsPlayoutService.EntryFor(LogoRow)));
        Assert.Equal("", service.HintOf(GraphicsPlayoutService.EntryFor(stacked)));
        // The title is already on Program in the lower third: showing it again replaces nothing.
        _state = _state with { Instances = [OnAir(titleId, "centered-title", "", GraphicsSlots.LowerThird)], Slots = Occupancy((GraphicsSlots.LowerThird, titleId)) };
        service.Observe(_state);
        Assert.Equal("", service.HintOf(GraphicsPlayoutService.EntryFor(TitleRow)));
        // A core without slots predicts nothing.
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird)], Slots = null };
        service.Observe(_state);
        Assert.Equal("", service.HintOf(GraphicsPlayoutService.EntryFor(TitleRow)));
    }

    [Fact] public async Task SuspendedIsHeldNotOnProgram()
    {
        _state = _state with {
            Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird) with { Visibility = "suspended", SuspendedBy = ["playlist-sponsor"] },
                OnAir("playlist-sponsor", "image-sponsor", "", GraphicsSlots.FullScreen)],
            Slots = Occupancy((GraphicsSlots.LowerThird, GuestId), (GraphicsSlots.FullScreen, "playlist-sponsor")) };
        var (_, service) = await Build();
        service.Observe(_state);
        Assert.DoesNotContain(service.Strip.OnProgram, i => i.InstanceId == GuestId);
        var held = Assert.Single(service.Strip.Held);
        Assert.Equal(GuestId, held.InstanceId);
        Assert.Equal("suspended", held.Held);
        Assert.Equal("Sponsor card", held.HeldBy);
        Assert.False(service.LowerThirdOnAir);
        Assert.False(GraphicsPlayoutService.IsOnProgram(_state.Instances[0]));
    }

    [Fact] public async Task ASuspensionExitIsAlreadyHeld()
    {
        // The first ~200 ms of a suspension the core reports visibility "exiting" with suspendedBy set: held, not on air.
        _state = _state with {
            Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird) with { Visibility = "exiting", SuspendedBy = ["playlist-sponsor"] },
                OnAir("playlist-sponsor", "image-sponsor", "", GraphicsSlots.FullScreen)] };
        var (_, service) = await Build();
        service.Observe(_state);
        Assert.Equal("suspended", Assert.Single(service.Strip.Held).Held);
        Assert.Equal("playlist-sponsor", Assert.Single(service.Strip.OnProgram).InstanceId);
    }

    [Fact] public async Task AWaitingInstanceIsHeldUnderTheOccupantItWaitsFor()
    {
        _state = _state with { Instances = [OnAir("playlist-title", "centered-title", "", GraphicsSlots.LowerThird) with { ProgramRevision = 0, Visibility = "building-out" },
            OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird) with { Visibility = "waiting-for-slot", SlotWaitFor = "playlist-title" }] };
        var (_, service) = await Build();
        service.Observe(_state);
        var held = Assert.Single(service.Strip.Held);
        Assert.Equal("waiting", held.Held);
        Assert.Equal("Show title", held.HeldBy);
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact] public async Task HideCancelsAWaitingInstance()
    {
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird) with { ProgramRevision = 0, Visibility = "waiting-for-slot", SlotWaitFor = "graphic-x" }] };
        var (_, service) = await Build();
        var result = await service.PlayOutAsync(GuestId);
        Assert.True(result.Accepted, result.Reason);
        var hide = Commands.Single(c => c.Action == "graphics.instance.trigger").Body;
        Assert.Equal("hide", hide.GetProperty("action").GetString());
        Assert.Equal(GuestId, hide.GetProperty("instanceId").GetString());
    }

    private string[] Hidden => Commands.Where(c => c.Action == "graphics.instance.trigger" && c.Body.GetProperty("action").GetString() == "hide")
        .Select(c => c.Body.GetProperty("instanceId").GetString()!).ToArray();
    // The Full screen comes first in the snapshot: hiding it first would release the Lower third into an entrance replay.
    private NativeGraphicsState SponsorOverGuest() => _state with { Instances = [OnAir("playlist-sponsor", "image-sponsor", "", GraphicsSlots.FullScreen),
        OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird) with { Visibility = "suspended", SuspendedBy = ["playlist-sponsor"] }] };

    [Fact] public async Task ClearAllHidesHeldGraphicsBeforeTheirSuspenders()
    {
        _state = SponsorOverGuest();
        var (_, service) = await Build();
        Assert.True((await service.PlayOutAllAsync()).Accepted);
        Assert.Equal([GuestId, "playlist-sponsor"], Hidden);
        Assert.Empty(_replayed);
        Assert.All(_state.Instances, i => Assert.Equal("hidden", i.Visibility));
    }

    [Fact] public async Task LayoutPlayOutHidesHeldGraphicsBeforeTheirSuspenders()
    {
        _state = SponsorOverGuest();
        var (library, service) = await Build();
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "clean", Name = "Clean", PlayOutOthers = true }]), library.Status);
        var result = await service.CueLayoutAsync("clean", (_, _) => Task.FromResult(true), null);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal([GuestId, "playlist-sponsor"], Hidden);
        Assert.Empty(_replayed);
    }

    [Fact] public async Task LowerThirdOutHidesAHeldGuestBeforeTheGuestSuspendingIt()
    {
        // Two Guest instances, one suspending the other; snapshot order puts the suspender first.
        const string other = "playlist-guest-ffffffffffff";
        _state = _state with { Instances = [OnAir(other, "compact-solid", "Bo", GraphicsSlots.LowerThird),
            OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird) with { Visibility = "suspended", SuspendedBy = [other] }] };
        var (_, service) = await Build();
        Assert.True((await service.ApplyLowerThirdIntentAsync(false, null)).Accepted);
        Assert.Equal([GuestId, other], Hidden);
        Assert.Empty(_replayed);
    }

    [Fact] public void HideOrderPutsEveryGraphicBeforeItsSuspenders()
    {
        static NativeGraphicsInstance I(string id, params string[] by) => new() { InstanceId = id, ProgramRevision = 1, Visibility = by.Length > 0 ? "suspended" : "visible", SuspendedBy = by };
        // Full screen suspends the Lower third, which (held) still suspends Tile names; a free bug is unrelated.
        var order = GraphicsPlayoutService.HideOrder([I("fs"), I("bug"), I("lt", "fs"), I("tn", "lt", "fs")]).Select(i => i.InstanceId).ToArray();
        Assert.Equal(["tn", "lt", "fs", "bug"], order);
    }

    [Fact] public async Task TheRowToggleOrdersItsHidesByTheObservedState()
    {
        _state = SponsorOverGuest();
        var (_, service) = await Build();
        service.Observe(_state);
        Assert.Equal([GuestId, "playlist-sponsor", "gone"], service.HideOrder(["playlist-sponsor", "gone", GuestId]));
    }

    [Fact] public async Task UnconfiguredCoreIsConfiguredOncePerEpoch()
    {
        var (library, service) = await Build();
        Assert.True(await library.SaveSlotSettingsAsync(new GraphicsSlotSettings { ReplaceTiming = GraphicsSlots.Wait, LowerThirdSuspendsTileNames = false }), library.Status);
        lock (_commands) _commands.Clear();
        _state = _state with { Slots = new() { Configured = false } };
        service.Observe(_state);
        service.Observe(_state);
        var configure = Assert.Single(Commands, c => c.Action == "graphics.slots.configure").Body;
        Assert.Equal("wait", configure.GetProperty("replaceTiming").GetString());
        Assert.False(configure.GetProperty("lowerThirdSuspendsTileNames").GetBoolean());
        Assert.Equal("core-a", configure.GetProperty("coreEpoch").GetString());
        _state = _state with { CoreEpoch = "core-b" };
        service.Observe(_state);
        service.Observe(_state);
        Assert.Equal(2, Commands.Count(c => c.Action == "graphics.slots.configure"));
    }

    [Fact] public async Task AConfiguredCoreOrSlotsOffSendsNoConfigure()
    {
        var (_, service) = await Build();
        _state = _state with { Slots = new() { Configured = true } };
        service.Observe(_state);
        var (_, off) = await Build(slotsEnabled: false);
        _state = _state with { CoreEpoch = "core-c", Slots = new() { Configured = false } };
        off.Observe(_state);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.slots.configure");
    }

    [Fact] public async Task ConfigureSlotsSendsBothKeysUnderTheWireName()
    {
        var (_, service) = await Build();
        var result = await service.ConfigureSlotsAsync(new GraphicsSlotSettings());
        Assert.True(result.Accepted, result.Reason);
        var body = Commands.Single(c => c.Action == "graphics.slots.configure").Body;
        Assert.Equal("overlap", body.GetProperty("replaceTiming").GetString());
        Assert.False(body.GetProperty("lowerThirdSuspendsTileNames").GetBoolean()); // the shell default since solo names S10
        Assert.False(body.TryGetProperty("instanceId", out _));
    }

    [Fact] public async Task AnAcceptedShowCountsAsShowingUntilTheCoreReportsIt()
    {
        // P1 carry-over: the window between an accepted Show and the snapshot that reports it on Program.
        _showDoesNotLand = true;
        var (_, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        var id = GraphicsPlayoutService.InstanceIdFor(entry);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.Equal([id], service.ShowsPending("title"));
        _state = _state with { Instances = _state.Instances.Select(i => i with { ProgramRevision = 1, Visibility = "visible" }).ToArray() };
        service.Observe(_state);
        Assert.Empty(service.ShowsPending("title"));
    }

    [Fact] public async Task AShowThatLandsHeldIsSettled()
    {
        _showDoesNotLand = true;
        var (_, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        _state = _state with { Instances = _state.Instances.Select(i => i with { ProgramRevision = 1, Visibility = "suspended", SuspendedBy = ["playlist-sponsor"] }).ToArray() };
        service.Observe(_state);
        Assert.Empty(service.ShowsPending("title"));
    }

    [Fact] public async Task AToggleInTheWindowHidesAfterTheShow()
    {
        _showDoesNotLand = true;
        var (_, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        var id = GraphicsPlayoutService.InstanceIdFor(entry);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        var pending = service.ShowsPending("title");
        Assert.NotEmpty(pending);
        _state = _state with { Instances = _state.Instances.Select(i => i with { ProgramRevision = 1, Visibility = "visible" }).ToArray() };
        var hidden = await service.HideAfterShowAsync("title", pending);
        Assert.True(hidden.Accepted, hidden.Reason);
        Assert.Equal(1, Commands.Count(c => c.Action == "graphics.instance.trigger" && c.Body.GetProperty("action").GetString() == "show"));
        Assert.Contains(Commands, c => c.Action == "graphics.instance.trigger" && c.Body.GetProperty("action").GetString() == "hide" && c.Body.GetProperty("instanceId").GetString() == id);
    }

    [Fact] public async Task APendingShowTheCoreStillReportsShowPendingDoesNotExpire()
    {
        _showDoesNotLand = true; _now = new DateTime(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
        var (_, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        var id = GraphicsPlayoutService.InstanceIdFor(entry);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        _state = _state with { Instances = _state.Instances.Select(i => i with { ShowPending = true }).ToArray() };
        service.Observe(_state);
        _now += GraphicsPlayoutService.HideAfterShowWait + TimeSpan.FromSeconds(1);
        Assert.Equal([id], service.ShowsPending("title"));
        // The core stops reporting it pending and never reports it on Program: time expiry applies.
        _state = _state with { Instances = _state.Instances.Select(i => i with { ShowPending = false }).ToArray() };
        service.Observe(_state);
        Assert.Empty(service.ShowsPending("title"));
    }

    [Fact] public async Task AnUnreportedShowExpiresAndAHideEndsTheWindow()
    {
        _showDoesNotLand = true; _now = new DateTime(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
        var (_, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        _now += GraphicsPlayoutService.HideAfterShowWait;
        Assert.Empty(service.ShowsPending("title"));
        _now += TimeSpan.FromSeconds(10);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        Assert.NotEmpty(service.ShowsPending("title"));
        _state = _state with { Instances = _state.Instances.Select(i => i with { ShowPending = true }).ToArray() };
        Assert.True((await service.PlayOutAsync(entry)).Accepted);
        Assert.Empty(service.ShowsPending("title"));
    }

    [Fact] public async Task AShowWhoseSettingsDifferReconfiguresTheCoreWithinTheEpoch()
    {
        // The core is configured (overlap, suspends) for this epoch; the open show changes to wait / no suspension (another
        // show, a reload or a save): the core is reconfigured once, and the explicit settings call reuses that send.
        _state = _state with { Slots = new() { Configured = true } };
        var (library, service) = await Build();
        service.Observe(_state);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.slots.configure");
        var settings = new GraphicsSlotSettings { ReplaceTiming = GraphicsSlots.Wait, LowerThirdSuspendsTileNames = false };
        Assert.True(await library.SaveSlotSettingsAsync(settings), library.Status);
        var configure = Assert.Single(Commands, c => c.Action == "graphics.slots.configure").Body;
        Assert.Equal("wait", configure.GetProperty("replaceTiming").GetString());
        Assert.False(configure.GetProperty("lowerThirdSuspendsTileNames").GetBoolean());
        Assert.True((await service.ConfigureSlotsAsync(settings)).Accepted);
        service.Observe(_state); // the core has not reported the new settings yet
        Assert.Single(Commands, c => c.Action == "graphics.slots.configure");
        // Once the core reports them, nothing more is sent.
        _state = _state with { Slots = new() { Configured = true, ReplaceTiming = GraphicsSlots.Wait, LowerThirdSuspendsTileNames = false } };
        service.Observe(_state);
        Assert.Single(Commands, c => c.Action == "graphics.slots.configure");
    }

    // ---- fix round 2 (owner rulings) ---------------------------------------------------
    [Fact] public async Task HeldLowerThirdToggleHidesItViaEveryPath()
    {
        _state = SponsorOverGuest();
        var (_, service) = await Build();
        service.Observe(_state);
        // Footer Lower third / graphics.lowerThird.toggle read GuestLowerThirdOnProgram: held counts as up, so the toggle Hides.
        Assert.True(service.GuestLowerThirdOnProgram);
        // graphics.row.toggle, the F-key and the row menu read RowUp: the held guest is up there too (GraphicsRowToggle plans Hide).
        Assert.Equal(GuestId, Assert.Single(service.RowUp("guest")).InstanceId);
        // A Lower third "set on" for a held subject is already shown: nothing is replayed.
        Assert.True((await service.ApplyLowerThirdIntentAsync(true, Guest)).Accepted);
        Assert.DoesNotContain(Commands, c => c.Action.StartsWith("graphics.instance.", StringComparison.Ordinal));
        var hidden = await service.ApplyLowerThirdIntentAsync(!service.GuestLowerThirdOnProgram, Guest);
        Assert.True(hidden.Accepted, hidden.Reason);
        Assert.Equal([GuestId], Hidden);
        Assert.Empty(_replayed);
        service.Observe(_state);
        Assert.False(service.GuestLowerThirdOnProgram);
        Assert.Empty(service.RowUp("guest"));
    }

    [Fact] public async Task UpdateOnAHeldRowUpdatesTheRestoredCopy()
    {
        var (library, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        var id = GraphicsPlayoutService.InstanceIdFor(entry);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        // A Full screen suspends the title; then the operator edits its heading.
        _state = _state with { Instances = [.. _state.Instances.Select(i => i.InstanceId == id ? i with { Visibility = "suspended", SuspendedBy = ["playlist-sponsor"] } : i),
            OnAir("playlist-sponsor", "image-sponsor", "", GraphicsSlots.FullScreen)] };
        var edited = TitleRow with { Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["heading"] = JsonSerializer.SerializeToElement("Late edit") } };
        Assert.True(await library.SavePlaylistAsync([GuestRow, edited, SponsorRow, LogoRow]), library.Status);
        service.Observe(_state);
        Assert.Empty(service.Strip.OnProgram.Where(i => i.InstanceId == id));
        Assert.True(service.RowDirtyOnAir("title")); // amber Update shows for the held row
        lock (_commands) _commands.Clear();
        var result = await service.UpdateRowOnAirAsync("title");
        Assert.True(result.Accepted, result.Reason);
        var update = Assert.Single(Commands, c => c.Action == "graphics.instance.update").Body;
        Assert.Equal("program", update.GetProperty("target").GetString());
        Assert.Equal(id, update.GetProperty("instanceId").GetString());
        Assert.Equal("Late edit", update.GetProperty("fields").GetProperty("heading").GetString());
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.trigger"); // no entrance, no show
        service.Observe(_state);
        Assert.False(service.RowDirtyOnAir("title"));
    }

    [Fact] public async Task HeldRowShowsHeldNotAirTime()
    {
        _now = new DateTime(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird)] };
        var (_, service) = await Build();
        service.Observe(_state);
        var since = Assert.Single(service.Strip.OnProgram).OnAirSinceUtc;
        _now += TimeSpan.FromSeconds(5);
        Assert.Equal("0:05", GraphicsRailText.AirTime(service.Strip.OnProgram[0], _now.Value));
        _state = SponsorOverGuest();
        service.Observe(_state);
        var held = Assert.Single(service.Strip.Held);
        Assert.Equal("held", GraphicsRailText.AirTime(held, _now.Value));
        // Restored: time on air continues from the original Show (the clock was kept while held).
        _state = _state with { Instances = [OnAir(GuestId, "compact-solid", "Ada", GraphicsSlots.LowerThird)] };
        _now += TimeSpan.FromSeconds(5);
        service.Observe(_state);
        Assert.Equal(since, Assert.Single(service.Strip.OnProgram).OnAirSinceUtc);
        Assert.Equal("0:10", GraphicsRailText.AirTime(service.Strip.OnProgram[0], _now.Value));
    }

    [Fact] public async Task AutoConfigureRetriesAfterATransportFailure()
    {
        _now = new DateTime(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
        var (_, service) = await Build();
        _configureReplies.Enqueue(new() { Reason = "graphics-native-state-unavailable" });
        _state = _state with { Slots = new() { Configured = false } };
        service.Observe(_state);
        Assert.Single(Commands, c => c.Action == "graphics.slots.configure");
        Assert.Contains("Retrying", service.Status);
        // W4 fix round 0: the operator reads a sentence, never the core's code.
        Assert.DoesNotContain("graphics-native-state-unavailable", service.Status);
        Assert.Equal("Graphics slot settings were not applied. The graphics engine is not running yet. Retrying.", service.Status);
        service.Observe(_state); // inside the backoff: no resend
        Assert.Single(Commands, c => c.Action == "graphics.slots.configure");
        _now += GraphicsPlayoutService.SlotsRetryFirst;
        service.Observe(_state); // the next snapshot after the backoff sends again, and is accepted
        Assert.Equal(2, Commands.Count(c => c.Action == "graphics.slots.configure"));
        _now += GraphicsPlayoutService.SlotsRetryMax;
        service.Observe(_state); // accepted: the epoch is configured, nothing more
        Assert.Equal(2, Commands.Count(c => c.Action == "graphics.slots.configure"));
    }

    [Fact] public async Task AFailedReconfigureIsRetriedButInvalidSettingsAreNot()
    {
        _now = new DateTime(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
        _state = _state with { Slots = new() { Configured = true } };
        var (library, service) = await Build();
        _configureReplies.Enqueue(new() { Reason = "graphics-native-state-unavailable" });
        Assert.True(await library.SaveSlotSettingsAsync(new GraphicsSlotSettings { ReplaceTiming = GraphicsSlots.Wait }), library.Status);
        Assert.Single(Commands, c => c.Action == "graphics.slots.configure");
        _now += GraphicsPlayoutService.SlotsRetryFirst;
        _configureReplies.Enqueue(new() { Reason = "invalid-slot-settings" });
        service.Observe(_state);
        Assert.Equal(2, Commands.Count(c => c.Action == "graphics.slots.configure"));
        _now += GraphicsPlayoutService.SlotsRetryMax;
        service.Observe(_state); // the core judged the settings: no loop
        Assert.Equal(2, Commands.Count(c => c.Action == "graphics.slots.configure"));
        Assert.DoesNotContain("Retrying", service.Status);
    }

    // ---- Task 8: Tile names stub, one-guest layouts --------------------------------------------
    private static readonly GraphicsPlaylistRow TileNamesRow = new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" };

    [Fact] public async Task TileNamesRowWithNobodyNamedRefusesShowAndCueAndCreatesNothing()
    {
        // P4 Task 7: the P2 stub refusal is gone. With nobody named the row refuses with the plain reason and still sends nothing.
        var (_, service) = await Build(true, GuestRow, TileNamesRow);
        var entry = GraphicsPlayoutService.EntryFor(TileNamesRow);
        foreach (var result in new[] { await service.PlayInAsync(entry), await service.ToPreviewAsync(entry) })
        { Assert.False(result.Accepted); Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, result.Reason); }
        Assert.False((await service.EnsureInstanceAsync(entry)).Accepted);
        Assert.Empty(Commands);
        Assert.Empty(_state.Instances);
    }

    [Fact] public async Task LayoutWithTileNamesCuesItsOtherRowsAndSaysNotYet()
    {
        var (library, service) = await Build(true, GuestRow, LogoRow, TileNamesRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "l", Name = "Both", RowIds = ["tile-names", "logo"] }]), library.Status);
        var result = await service.CueLayoutAsync("l", (_, _) => Task.FromResult(true), null);
        Assert.True(result.Accepted, result.Reason);
        Assert.EndsWith(" Tile names: nobody is named yet.", result.Reason);
        Assert.Single(Commands, c => c.Action == "graphics.instance.cue");
        Assert.Equal("playlist-logo", Commands.Single(c => c.Action == "graphics.instance.cue").Body.GetProperty("instanceId").GetString());
    }

    [Fact] public async Task LayoutGuestRowCuesOnlyTheProgramSubject()
    {
        var (library, service) = await Build(true, GuestRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "l", Name = "Panel", RowIds = ["guest"] }]), library.Status);
        var guests = new[] { new GraphicsPlaylistEntry("guest", "zoom:7", "Ada", "") { SlotNumber = 1 }, new GraphicsPlaylistEntry("guest", "zoom:8", "Bo", "") { SlotNumber = 2 },
            new GraphicsPlaylistEntry("guest", "zoom:9", "Cy", "") { SlotNumber = 3 } };
        var result = await service.CueLayoutAsync("l", (_, _) => Task.FromResult(true), guests[1], guests);
        Assert.True(result.Accepted, result.Reason);
        var cue = Assert.Single(Commands, c => c.Action == "graphics.instance.cue");
        Assert.Equal(GraphicsPlayoutService.InstanceIdFor(guests[1]), cue.Body.GetProperty("instanceId").GetString());
    }

    [Fact] public async Task LayoutGuestRowWithoutASubjectCuesTheFirstRoutedGuest()
    {
        var (library, service) = await Build(true, GuestRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "l", Name = "Panel", RowIds = ["guest"] }]), library.Status);
        var guests = new[] { new GraphicsPlaylistEntry("guest", "zoom:9", "Cy", "") { SlotNumber = 3 }, new GraphicsPlaylistEntry("guest", "zoom:8", "Bo", "") { SlotNumber = 2 } };
        var result = await service.CueLayoutAsync("l", (_, _) => Task.FromResult(true), null, guests);
        Assert.True(result.Accepted, result.Reason);
        Assert.Equal(GraphicsPlayoutService.InstanceIdFor(guests[1]), Assert.Single(Commands, c => c.Action == "graphics.instance.cue").Body.GetProperty("instanceId").GetString());
    }

    [Fact] public async Task LayoutWithTwoLowerThirdRowsIsRefusedBeforeAnySideEffect()
    {
        var (library, service) = await Build(true, GuestRow, TitleRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "l", Name = "Clash", SceneId = "intro", RowIds = ["guest", "title"] }]), library.Status);
        var selected = false;
        var result = await service.CueLayoutAsync("l", (_, _) => { selected = true; return Task.FromResult(true); }, Guest);
        Assert.False(result.Accepted); Assert.False(selected); Assert.Empty(Commands);
        Assert.Equal("Clash: Guest name and Show title share the Lower third slot; only one can be on air. Set one to Stack instead or edit the layout.", result.Reason);
    }

    // Final review I2: the shell's layout check uses the core's interaction table, not only "same slot".
    [Fact] public async Task LayoutWithAFullScreenAndALowerThirdIsRefusedAndDisabledBeforeAnySideEffect()
    {
        var (library, service) = await Build(true, GuestRow, SponsorRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "l", Name = "Clash", SceneId = "intro", RowIds = ["sponsor", "guest"] }]), library.Status);
        const string expected = "Clash: Sponsor card (Full screen) and Guest name (Lower third) cannot both be on air; the Full screen would hide the other. Set one to Stack instead or edit the layout.";
        Assert.Equal(expected, service.LayoutBlockedReason(service.Layout("l")!));   // the rail disables the layout with this reason
        var selected = false;
        var result = await service.CueLayoutAsync("l", (_, _) => { selected = true; return Task.FromResult(true); }, Guest);
        Assert.False(result.Accepted); Assert.False(selected); Assert.Empty(Commands);
        Assert.Equal(expected, result.Reason);   // never "2 graphics ... ride the next Take"
        var taken = false;
        var take = await service.CueAndTakeLayoutAsync("l", (_, _) => { selected = true; return Task.FromResult(true); }, Guest, null, _ => { taken = true; return Task.FromResult<string?>(null); });
        Assert.False(take.Accepted); Assert.False(selected); Assert.False(taken); Assert.Empty(Commands);
    }

    [Fact] public async Task GuardedLayoutWithAFullScreenAndALowerThirdIsRefusedBeforeTheSceneIsStaged()
    {
        var (library, service) = await Build(true, GuestRow, SponsorRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "g", Name = "Guarded", SceneId = "intro", RowIds = ["guest", "sponsor"],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["guest"] = new() { Overrides = new Dictionary<string, JsonElement> { ["title"] = JsonSerializer.SerializeToElement("Host") } } } }]), library.Status);
        var selected = false;
        var result = await service.CueLayoutAsync("g", (_, _) => { selected = true; return Task.FromResult(true); }, Guest);
        Assert.False(result.Accepted); Assert.False(selected); Assert.Empty(Commands);
        Assert.Contains("Guest name (Lower third) and Sponsor card (Full screen) cannot both be on air", result.Reason);
    }

    [Fact] public async Task LayoutWithALowerThirdAndTileNamesFollowsTheCoresSwitch()
    {
        var (library, service) = await Build(true, GuestRow, TileNamesRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "l", Name = "Names", SceneId = "intro", RowIds = ["guest", "tile-names"] }]), library.Status);
        // "Lower third hides tile names" on (the default, and what the core reports): only one could be on air.
        _state = _state with { Slots = Occupancy() with { LowerThirdSuspendsTileNames = true } };
        service.Observe(_state);
        var blocked = service.LayoutBlockedReason(service.Layout("l")!);
        Assert.Equal(GraphicsOperateWords.LayoutLowerThirdWithTileNames, blocked); // P4 ruling 8: the plain reason
        var selected = false;
        var result = await service.CueLayoutAsync("l", (_, _) => { selected = true; return Task.FromResult(true); }, Guest);
        Assert.False(result.Accepted); Assert.False(selected);
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.cue" or "graphics.instance.create");
        // Off in the core: both may be on air, so the layout is not blocked.
        _state = _state with { Slots = Occupancy() with { LowerThirdSuspendsTileNames = false } };
        service.Observe(_state);
        Assert.Null(service.LayoutBlockedReason(service.Layout("l")!));
    }

    // P4 Task 8: the Tile names row puts plates on air now, so the P2 stub exemption is gone: the normal interaction table applies
    // (a Full screen hides the plates, so the pair is refused like any other Full screen pair).
    [Fact] public async Task LayoutWithTileNamesAndAFullScreenIsRefusedByTheNormalTable()
    {
        var (library, service) = await Build(true, SponsorRow, TileNamesRow, GuestRow);
        Assert.True(await library.SaveShotLayoutsAsync([
            new ShotLayout { Id = "l", Name = "Sponsor", SceneId = "intro", RowIds = ["sponsor", "tile-names"] },
            new ShotLayout { Id = "clash", Name = "Clash", SceneId = "intro", RowIds = ["sponsor", "guest", "tile-names"] }]), library.Status);
        _state = _state with { Slots = Occupancy() with { LowerThirdSuspendsTileNames = true } };
        service.Observe(_state);
        Assert.Equal("Sponsor: Sponsor card (Full screen) and Tile names (Tile names) cannot both be on air; the Full screen would hide the other. Set one to Stack instead or edit the layout.",
            service.LayoutBlockedReason(service.Layout("l")!));
        Assert.Equal("Clash: Sponsor card (Full screen) and Guest name (Lower third) cannot both be on air; the Full screen would hide the other. Set one to Stack instead or edit the layout.",
            service.LayoutBlockedReason(service.Layout("clash")!));
    }

    [Theory]
    [InlineData(GraphicsSlots.FullScreen, GraphicsSlots.LowerThird, false, true)]
    [InlineData(GraphicsSlots.FullScreen, GraphicsSlots.TileNames, false, true)]
    [InlineData(GraphicsSlots.LowerThird, GraphicsSlots.TileNames, true, true)]
    [InlineData(GraphicsSlots.LowerThird, GraphicsSlots.TileNames, false, false)]
    [InlineData(GraphicsSlots.LowerThird, GraphicsSlots.LowerThird, false, true)]
    [InlineData(GraphicsSlots.Clock, GraphicsSlots.FullScreen, true, false)]
    [InlineData(GraphicsSlots.Free, GraphicsSlots.Free, true, false)]
    public void InteractionPairsMatchTheCore(string a, string b, bool suspends, bool interact)
    {
        Assert.Equal(interact, GraphicsSlots.Interact(a, b, false, suspends));
        Assert.Equal(interact, GraphicsSlots.Interact(b, a, false, suspends));
    }

    // The shell and the core are judged against one table (contracts/graphics-slot-interactions.fixtures.json).
    [Fact] public void InteractionRuleMatchesTheSharedTable()
    {
        using var table = JsonDocument.Parse(File.ReadAllText(ControlRepoPaths.Contract("graphics-slot-interactions.fixtures.json")));
        var pairs = table.RootElement.GetProperty("interactingPairs").EnumerateArray()
            .Select(p => (A: p.GetProperty("slots")[0].GetString()!, B: p.GetProperty("slots")[1].GetString()!, When: p.GetProperty("when").GetString()!)).ToArray();
        var checkedCount = 0;
        foreach (var a in GraphicsSlots.All) foreach (var b in GraphicsSlots.All) foreach (var same in new[] { false, true }) foreach (var suspends in new[] { false, true })
        {
            bool expected;
            if (a == GraphicsSlots.Free || b == GraphicsSlots.Free) expected = false;
            else if (a == b) expected = !(a == GraphicsSlots.TileNames && same);
            else expected = pairs.Any(p => ((p.A == a && p.B == b) || (p.A == b && p.B == a)) && (p.When == "always" || (p.When == "lowerThirdSuspendsTileNames" && suspends)));
            Assert.True(expected == GraphicsSlots.Interact(a, b, same, suspends), $"{a} / {b} sameGroup={same} suspends={suspends}");
            checkedCount++;
        }
        Assert.Equal(11 * 11 * 4, checkedCount);
    }

    [Fact] public async Task LayoutOfOnlyTileNamesWithNobodyNamedIsRefusedOnCueAndOnCueAndTakeWithNoTake()
    {
        var (library, service) = await Build(true, GuestRow, TileNamesRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "tn", Name = "Names only", RowIds = ["tile-names"] }]), library.Status);
        Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, service.LayoutBlockedReason(service.Layout("tn")!));
        var cue = await service.CueLayoutAsync("tn", (_, _) => Task.FromResult(true), null);
        Assert.False(cue.Accepted); Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, cue.Reason);
        var taken = false;
        var take = await service.CueAndTakeLayoutAsync("tn", (_, _) => Task.FromResult(true), null, null, _ => { taken = true; return Task.FromResult<string?>(null); });
        Assert.False(take.Accepted); Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, take.Reason); Assert.False(taken);
        Assert.Empty(Commands);
    }

    [Fact] public async Task LayoutWithASceneOrOtherRowsAndTileNamesIsNotBlocked()
    {
        var (library, service) = await Build(true, GuestRow, LogoRow, TileNamesRow);
        Assert.True(await library.SaveShotLayoutsAsync([new ShotLayout { Id = "a", Name = "A", SceneId = "intro", RowIds = ["tile-names"] }, new ShotLayout { Id = "b", Name = "B", RowIds = ["tile-names", "logo"] }]), library.Status);
        Assert.Null(service.LayoutBlockedReason(service.Layout("a")!)); Assert.Null(service.LayoutBlockedReason(service.Layout("b")!));
        var result = await service.CueLayoutAsync("a", (_, _) => Task.FromResult(true), null);
        Assert.True(result.Accepted, result.Reason); Assert.EndsWith(" Tile names: nobody is named yet.", result.Reason);
    }

    [Fact] public async Task FKeyAndRowToggleRefuseTheTileNamesRowWhenNobodyIsNamed()
    {
        // The F-key and graphics.row.toggle both plan a Show for a row with nothing on air and call PlayInAsync with the row's entry.
        var row = TileNamesRow with { Hotkey = "F6" };
        var (_, service) = await Build(true, GuestRow, row);
        Assert.Empty(service.RowUp(row.Id));
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.False(shown.Accepted); Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, shown.Reason);
        Assert.Equal(GraphicsPlayoutService.NobodyNamedReason, service.Status);
        Assert.Empty(Commands);
    }
}
