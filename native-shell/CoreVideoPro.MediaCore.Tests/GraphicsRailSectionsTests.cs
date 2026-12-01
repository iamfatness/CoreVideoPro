using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>W4 Task 4.2: one section and tally projection for every rail.</summary>
public sealed class GraphicsRailSectionsTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-rail-sections-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private DateTime _now = new(2026, 11, 30, 12, 0, 0, DateTimeKind.Utc);
    private bool _refuseHide;
    private TaskCompletionSource? _cueGate;
    private readonly TaskCompletionSource _cueReached = new(TaskCreationOptions.RunContinuationsAsynchronously);

    private static NativeGraphicsTemplate Template(string id, string family) => new() { TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = "declarative",
        ManifestHash = new string('a', 64), Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1 }),
        Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") }] };
    private NativeGraphicsState _state = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [Template("centered-title", "title")] };

    private static readonly GraphicsPlaylistRow TitleRow = new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", TemplateId = "centered-title", TemplateVersion = 1,
        Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Hello") } };
    private static readonly GraphicsPlaylistRow TilesRow = new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "centered-title", TemplateVersion = 1 };

    private async Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken _)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone();
        var id = input.TryGetProperty("instanceId", out var raw) ? raw.GetString()! : "";
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        long revision = 1;
        switch (action)
        {
            case "graphics.instance.create":
                _state = _state with { Instances = [.. _state.Instances, new() { InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!, TemplateVersion = 1,
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Json)!,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Json)!,
                    Palette = input.TryGetProperty("palette", out var created) && created.ValueKind == JsonValueKind.Object ? created.Clone() : null }] };
                break;
            case "graphics.instance.update":
                var current = _state.Instances.Single(i => i.InstanceId == id);
                var fields = input.TryGetProperty("fields", out var f) ? JsonSerializer.Deserialize<NativeGraphicsFields>(f, Json)! : current.Fields;
                revision = JsonSerializer.Serialize(fields, Json) == JsonSerializer.Serialize(current.Fields, Json) ? current.Revision : current.Revision + 1;
                _state = _state with { Instances = Map(i => i with { Revision = revision, Fields = fields }) };
                break;
            case "graphics.instance.cue":
                _cueReached.TrySetResult();
                if (_cueGate is { } gate) await gate.Task;
                _state = _state with { Instances = Map(i => i with { CueRevision = input.GetProperty("expectedRevision").GetInt64(), Cued = true, CueFields = i.Fields, CuePalette = i.Palette }) };
                break;
            case "graphics.instance.trigger":
                var trigger = input.GetProperty("action").GetString();
                if (trigger == "hide" && _refuseHide) return new() { InstanceId = id, Reason = "hide-refused" };
                _state = trigger switch {
                    "show" => _state with { Instances = Map(i => i with { ProgramRevision = i.CueRevision, Visibility = "visible", CueRevision = 0, Cued = false, CuePalette = null, ProgramFields = i.CueFields, ProgramPalette = i.CuePalette,
                        ProgramTemplateVersion = i.TemplateVersion, ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image }) },
                    "hide" => _state with { Instances = Map(i => i with { ProgramRevision = 0, Visibility = "hidden" }) },
                    _ => _state };
                break;
        }
        return new() { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" };
    }

    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service)> Build(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession(Invoke, () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        Assert.True(await library.SavePlaylistAsync(rows.Length == 0 ? [TitleRow] : rows), library.Status);
        // Short delays advance the clock; the long auto-hide delay parks until cancelled, so it never fires mid-test.
        var service = new GraphicsPlayoutService(library, Invoke, () => _state, (span, ct) => { if (span >= TimeSpan.FromSeconds(1)) return Task.Delay(Timeout.Infinite, ct); _now += span; return Task.CompletedTask; }, () => _now);
        return (library, service);
    }
    private static DateTimeOffset At(DateTime utc) => new(utc, TimeSpan.Zero);

    public static IEnumerable<object[]> Sections() =>
    [
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.TileNames }, GraphicsRailSection.ForThisShot],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Logo }, GraphicsRailSection.Branding],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.LiveBug }, GraphicsRailSection.Branding],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Sponsor }, GraphicsRailSection.Branding],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed }, GraphicsRailSection.Data],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.HeadlineFeed }, GraphicsRailSection.Data],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Title, DataBinding = new GraphicsDataBinding("local:table", null, ["a"], null, 10, 1) }, GraphicsRailSection.Data],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Title, Clock = new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 60 } }, GraphicsRailSection.Data],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Guest }, GraphicsRailSection.Show],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Title }, GraphicsRailSection.Show],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Title, Variants = [new GraphicsPlaylistVariant()] }, GraphicsRailSection.Show],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.WebPage }, GraphicsRailSection.Show],
        [new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Caption }, GraphicsRailSection.Show],
    ];

    [Theory, MemberData(nameof(Sections))]
    public void EveryRowKindLivesInOneSection(GraphicsPlaylistRow row, GraphicsRailSection expected) => Assert.Equal(expected, GraphicsRailSections.SectionOf(row));

    [Fact] public void TheFourHeadersAreFixedAndTheOldOnesStay()
    {
        Assert.Equal(["FOR THIS SHOT", "SHOW", "BRANDING", "DATA"], [GraphicsOperateWords.ForThisShotHeader, GraphicsOperateWords.ShowHeader, GraphicsOperateWords.BrandingHeader, GraphicsOperateWords.DataHeader]);
        Assert.Equal(["ON AIR", "SHOW GRAPHICS", "SHOT LAYOUTS", "EDIT"], [GraphicsOperateWords.OnAirHeader, GraphicsOperateWords.ShowGraphicsHeader, GraphicsOperateWords.ShotLayoutsHeader, GraphicsOperateWords.EditHeader]);
    }

    [Fact] public async Task OnProgramIsOnAirWithItsAirTime()
    {
        var (_, service) = await Build();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        service.Observe(_state);
        var since = Assert.Single(service.Strip.OnProgram).OnAirSinceUtc!.Value;
        var tally = GraphicsRailSections.TallyOf(service, _state, TitleRow, At(since.AddSeconds(42.5)));
        Assert.Equal(GraphicsTileTallyKind.OnAir, tally.Kind);
        Assert.Equal("0:42", tally.AirTime);
        Assert.Equal("", tally.HidesIn); Assert.False(tally.Changed); Assert.False(tally.Pending); Assert.Equal("", tally.Refusal);
    }

    [Fact] public async Task CuedIsCuedAndOffIsNone()
    {
        var (_, service) = await Build();
        service.Observe(_state);
        Assert.Equal(GraphicsTileTallyKind.None, GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now)).Kind);
        Assert.True((await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        service.Observe(_state);
        var tally = GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now));
        Assert.Equal(GraphicsTileTallyKind.Cued, tally.Kind); Assert.Equal("", tally.AirTime);
    }

    [Fact] public async Task EditsNotOnAirAreChanged()
    {
        var (library, service) = await Build();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(TitleRow))).Accepted);
        service.Observe(_state);
        Assert.False(GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now)).Changed);
        var edited = TitleRow with { Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement("Hello again") } };
        Assert.True(await library.SavePlaylistAsync([edited]), library.Status);
        Assert.True((await service.RefreshRowCueAsync("title")).Accepted);
        service.Observe(_state);
        var tally = GraphicsRailSections.TallyOf(service, _state, edited, At(_now));
        Assert.Equal(GraphicsTileTallyKind.OnAir, tally.Kind); Assert.True(tally.Changed);
    }

    [Fact] public async Task ATileNamesGroupUpWithNothingDrawnIsArmed()
    {
        var (_, service) = await Build(TilesRow);
        var plate = GraphicsPlayoutService.InstanceIdFor("tile-names", "zoom:ada");
        _state = _state with { Instances = [new() { InstanceId = plate, TemplateId = "centered-title", TemplateVersion = 1, Revision = 1, ProgramRevision = 1, Visibility = "visible",
            Tile = new NativeGraphicsTile("c", 1, "armed", "full", false) }] };
        service.Observe(_state);
        var tally = GraphicsRailSections.TallyOf(service, _state, TilesRow, At(_now));
        Assert.Equal(GraphicsTileTallyKind.Armed, tally.Kind); Assert.Equal("", tally.AirTime);
        // Once a plate is drawn the row is on air, not armed.
        _state = _state with { Instances = [_state.Instances[0] with { Tile = _state.Instances[0].Tile! with { Drawn = true } }] };
        service.Observe(_state);
        Assert.Equal(GraphicsTileTallyKind.OnAir, GraphicsRailSections.TallyOf(service, _state, TilesRow, At(_now)).Kind);
    }

    [Fact] public async Task AHeldGraphicIsHeldAndSaysSo()
    {
        var (_, service) = await Build();
        _state = _state with { Instances = [new() { InstanceId = "playlist-title", TemplateId = "centered-title", TemplateVersion = 1, Revision = 1, ProgramRevision = 1, Visibility = "suspended", SuspendedBy = ["playlist-sponsor"] }] };
        service.Observe(_state);
        var tally = GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now));
        Assert.Equal(GraphicsTileTallyKind.Held, tally.Kind); Assert.Equal(GraphicsOperateWords.Held, tally.AirTime);
    }

    [Fact] public async Task AnArmedAutoHideSaysWhenItHides()
    {
        var row = TitleRow with { PlayOutAfterMs = 8000 };
        var (_, service) = await Build(row);
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        service.Observe(_state);
        var item = Assert.Single(service.Strip.OnProgram);
        Assert.True(item.AutoOutArmed);
        var tally = GraphicsRailSections.TallyOf(service, _state, row, At(item.AutoOutDeadlineUtc!.Value.AddSeconds(-7.5)));
        Assert.Equal("hides in 8s", tally.HidesIn);
        Assert.True(service.StopAutoHide(item.InstanceId));
        service.Observe(_state);
        Assert.Equal("", GraphicsRailSections.TallyOf(service, _state, row, At(_now)).HidesIn);
    }

    [Fact] public async Task AnOperationInFlightIsPending()
    {
        var (_, service) = await Build();
        _cueGate = new(TaskCreationOptions.RunContinuationsAsynchronously);
        var cue = service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(TitleRow));
        await _cueReached.Task.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now)).Pending);
        _cueGate.SetResult(); await cue;
        Assert.False(GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now)).Pending);
    }

    [Fact] public async Task ARefusalIsTheCoreTextVerbatim()
    {
        var (_, service) = await Build();
        var entry = GraphicsPlayoutService.EntryFor(TitleRow);
        Assert.True((await service.PlayInAsync(entry)).Accepted);
        _refuseHide = true;
        Assert.False((await service.PlayOutAsync(entry)).Accepted);
        Assert.Equal("hide-refused", GraphicsRailSections.TallyOf(service, _state, TitleRow, At(_now)).Refusal);
    }
}
