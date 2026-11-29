using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P1 Task 11: Web page and Caption rows are shown and hidden through the host's browser-overlay and caption paths,
/// not native graphics instances, and still appear in the On Air strip with owner "web" / "caption".</summary>
public sealed class GraphicsNonInstanceRowsTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-graphics-noninstance-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { if (Directory.Exists(_directory)) Directory.Delete(_directory, true); }
    private readonly NativeGraphicsState _state = new() { CoreEpoch = "core-a", SchemaVersion = 1 };

    private sealed class FakeBrowserAir : IBrowserOverlayAir
    {
        public readonly List<(string Id, bool OnAir)> Calls = [];
        public readonly HashSet<string> Known = ["browser:1", "browser:2"], Live = [], Staged = [];
        public void SetPreview(string id, bool inPreview)
        {
            if (!Known.Contains(id)) throw new InvalidOperationException("The browser source is no longer available.");
            if (inPreview) { Staged.Clear(); Staged.Add(id); } else Staged.Remove(id);
        }
        public bool IsPreview(string id) => Staged.Contains(id);
        public void SetOnAir(string id, bool onAir)
        {
            Calls.Add((id, onAir));
            if (!Known.Contains(id)) throw new InvalidOperationException("The browser source is no longer available.");
            if (onAir) { Live.Clear(); Live.Add(id); } else Live.Remove(id);
        }
        public bool IsOnAir(string id) => Live.Contains(id);
    }
    /// <summary>Stands in for the caption path and the core's caption track. Not <see cref="Delayed"/>: the core adopts a push
    /// or clear at once. Delayed: <see cref="Core"/> changes only when the test says the core reported it.</summary>
    private sealed class FakeCaptionAir : ICaptionAir
    {
        public readonly List<string> Calls = [];
        public bool Delayed;
        public string Core = "";
        private string? _pushed;
        public void Push(string text, string? speaker) { Calls.Add($"push:{text}|{speaker}"); _pushed = text; if (!Delayed) Core = text; }
        public void Clear() { Calls.Add("clear"); if (!Delayed && Core == _pushed) Core = ""; _pushed = null; }
        public string ProgramText => Core;
    }

    private static readonly NativeGraphicsOperationResult Declined = new() { Reason = "not used" };
    private async Task<(GraphicsPlayoutService Service, GraphicsWorkspaceLibrary Library, FakeBrowserAir Web, FakeCaptionAir Captions)> Build(params GraphicsPlaylistRow[] rows)
    {
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(Declined), () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        var web = new FakeBrowserAir(); var captions = new FakeCaptionAir();
        var service = new GraphicsPlayoutService(library, (_, _, _) => Task.FromResult(Declined), () => _state) { BrowserAir = web, CaptionAir = captions };
        return (service, library, web, captions);
    }
    private static GraphicsPlaylistRow Web(string id = "page", string source = "browser:1") => new() { Id = id, Kind = GraphicsPlaylistRow.WebPage, Name = "Sponsor page", BrowserSourceId = source };
    private static GraphicsPlaylistRow Caption(string text = "Hello", string? speaker = null) => new() {
        Id = "caption", Kind = GraphicsPlaylistRow.Caption, Name = "Caption",
        Fields = new Dictionary<string, JsonElement> { ["text"] = JsonSerializer.SerializeToElement(text), ["speaker"] = JsonSerializer.SerializeToElement(speaker ?? "") } };

    [Fact]
    public async Task WebPageRowShowSetsTheBrowserSourceOnAirAndAppearsInTheStrip()
    {
        var (service, _, web, _) = await Build(Web());
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        Assert.True(shown.Accepted, shown.Reason);
        Assert.Equal([("browser:1", true)], web.Calls);
        var chip = Assert.Single(service.Strip.OnProgram);
        Assert.Equal(("web", "page", "Sponsor page", "playlist-page"), (chip.Owner, chip.RowId, chip.Label, chip.InstanceId));
        // Hide from the chip's instance id (what the rail sends) takes the key off.
        var hidden = await service.PlayOutAsync(chip.InstanceId);
        Assert.True(hidden.Accepted, hidden.Reason);
        Assert.Equal(("browser:1", false), web.Calls[^1]);
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact]
    public async Task WebPageStripFollowsTheHostsAppliedStateNotLocalIntent()
    {
        var (service, _, web, _) = await Build(Web());
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        web.Live.Clear(); // the source was removed / the key came off elsewhere
        service.RefreshNonInstance();
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact]
    public async Task AWebPageWhoseSourceIsGoneIsRefusedAndNotListed()
    {
        var (service, _, _, _) = await Build(Web(source: "browser:9"));
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        Assert.False(shown.Accepted);
        Assert.Contains("no longer available", shown.Reason);
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact]
    public async Task CaptionRowShowPushesTheCaptionAndHideClearsIt()
    {
        var (service, _, _, captions) = await Build(Caption("Welcome", "Ada"));
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        Assert.True(shown.Accepted, shown.Reason);
        Assert.Equal(["push:Welcome|Ada"], captions.Calls);
        Assert.Equal("caption", Assert.Single(service.Strip.OnProgram).Owner);
        var hidden = await service.PlayOutAsync("playlist-caption");
        Assert.True(hidden.Accepted, hidden.Reason);
        Assert.Equal(["push:Welcome|Ada", "clear"], captions.Calls);
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact]
    public async Task CaptionChipFollowsTheCoresCaptionTrackNotLocalIntent()
    {
        // P1 final review C1: the strip says on air only while the core shows the row's text, and says hidden only once the
        // core reports the caption gone.
        var (service, _, _, captions) = await Build(Caption("Q3 results"));
        captions.Delayed = true;
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        Assert.True(shown.Accepted, shown.Reason);
        Assert.Empty(service.Strip.OnProgram); // pushed, not yet reported by the core
        captions.Core = "Q3 results"; service.RefreshNonInstance();
        Assert.Equal("caption", Assert.Single(service.Strip.OnProgram).Owner);

        var hidden = await service.PlayOutAsync("playlist-caption");
        Assert.True(hidden.Accepted, hidden.Reason);
        Assert.Equal("clear", captions.Calls[^1]);
        Assert.Single(service.Strip.OnProgram); // the band is still on Program until the core drops it
        Assert.Contains("coming off", hidden.Reason);
        Assert.False((await service.PlayOutAsync("playlist-caption")).Accepted); // already hiding: no second clear
        Assert.Single(captions.Calls, c => c == "clear");

        captions.Core = ""; service.RefreshNonInstance();
        Assert.Empty(service.Strip.OnProgram);
        Assert.False((await service.PlayOutAsync("playlist-caption")).Accepted);
    }

    [Fact]
    public async Task HideRightAfterShowClearsTheCaptionBeforeTheCoreReportsIt()
    {
        var (service, _, _, captions) = await Build(Caption("Q3 results"));
        captions.Delayed = true;
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        var hidden = await service.PlayOutAsync("playlist-caption");
        Assert.True(hidden.Accepted, hidden.Reason);
        Assert.Equal(["push:Q3 results|", "clear"], captions.Calls);
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact]
    public async Task ACaptionAnotherWriterReplacedIsNotTheRowsAndIsNotCleared()
    {
        var (service, _, _, captions) = await Build(Caption("Q3 results"));
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        Assert.Single(service.Strip.OnProgram);
        captions.Core = "Automation caption"; service.RefreshNonInstance();
        Assert.Empty(service.Strip.OnProgram);
        Assert.False((await service.PlayOutAsync("playlist-caption")).Accepted);
        Assert.DoesNotContain("clear", captions.Calls);
        Assert.Equal("Automation caption", captions.Core);
    }

    [Fact]
    public async Task CaptionUpdateKeepsTheChipWhileTheCoreAdoptsTheNewText()
    {
        var (service, _, _, captions) = await Build(Caption("First"));
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        captions.Delayed = true;
        Assert.True((await service.SetCaptionAsync("Second", null)).Accepted);
        Assert.Single(service.Strip.OnProgram); // core still shows "First", the row's confirmed text
        captions.Core = "Second"; service.RefreshNonInstance();
        Assert.Single(service.Strip.OnProgram);
    }

    [Fact]
    public async Task HideDoesNotClearACaptionTheRowDidNotPush()
    {
        var (service, _, _, captions) = await Build(Caption());
        var hidden = await service.PlayOutAsync("playlist-caption");
        Assert.False(hidden.Accepted);
        Assert.Empty(captions.Calls); // an OHG question already in the caption track is not the row's to clear
    }

    [Fact]
    public async Task CaptionSetWhileOnAirUpdatesWithoutAHide()
    {
        var (service, _, _, captions) = await Build(Caption("First"));
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        var set = await service.SetCaptionAsync("Second", "Grace");
        Assert.True(set.Accepted, set.Reason);
        Assert.Equal(["push:First|", "push:Second|Grace"], captions.Calls);
        Assert.DoesNotContain("clear", captions.Calls);
        Assert.False(service.CaptionDirtyOnAir("caption"));
        Assert.Single(service.Strip.OnProgram);
    }

    [Fact]
    public async Task CaptionSetWhileOffAirOnlyStoresTheTextAndCreatesTheRow()
    {
        var (service, _, _, captions) = await Build(Web());
        var set = await service.SetCaptionAsync("Stored", null);
        Assert.True(set.Accepted, set.Reason);
        Assert.Empty(captions.Calls);
        var row = Assert.Single(service.Playlist, r => r.Kind == GraphicsPlaylistRow.Caption);
        Assert.Equal("Stored", GraphicsPlayoutService.CaptionOf(row).Text);
    }

    [Fact]
    public async Task ACaptionEditedInTheRowWhileOnAirWaitsForUpdate()
    {
        var (service, library, _, captions) = await Build(Caption("First"));
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        Assert.True(await library.SavePlaylistAsync([Caption("Edited")]));
        Assert.True(service.CaptionDirtyOnAir("caption") && service.RowDirtyOnAir("caption"));
        Assert.Equal(["push:First|"], captions.Calls); // Program did not change
        var updated = await service.UpdateRowOnAirAsync("caption");
        Assert.True(updated.Accepted, updated.Reason);
        Assert.Equal(["push:First|", "push:Edited|"], captions.Calls);
        Assert.False(service.RowDirtyOnAir("caption"));
    }

    [Fact]
    public async Task ClearAllHidesWebAndCaptionRowsToo()
    {
        var (service, _, web, captions) = await Build(Web(), Caption());
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        Assert.Equal(2, service.Strip.OnProgram.Count);
        var cleared = await service.PlayOutAllAsync();
        Assert.True(cleared.Accepted, cleared.Reason);
        Assert.Empty(service.Strip.OnProgram);
        Assert.Equal(("browser:1", false), web.Calls[^1]);
        Assert.Equal("clear", captions.Calls[^1]);
    }

    [Fact]
    public async Task CaptionRowsHaveNoPreviewStage()
    {
        var (service, _, _, _) = await Build(Web(), Caption());
        var cued = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(service.Row("caption")!));
        Assert.False(cued.Accepted);
        Assert.Contains("no Preview stage", cued.Reason);
    }

    [Fact]
    public async Task WebPageRowCueStagesPreviewAndRemoveCueClearsIt()
    {
        var (service, _, web, _) = await Build(Web());
        var cued = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        Assert.True(cued.Accepted, cued.Reason);
        Assert.Contains("browser:1", web.Staged);
        var chip = Assert.Single(service.Strip.OnPreview);
        Assert.Equal(("web", "page", "playlist-page"), (chip.Owner, chip.RowId, chip.InstanceId));
        Assert.Empty(service.Strip.OnProgram);
        // The chip's Remove cue (instance id) clears the stage.
        var removed = await service.RemoveFromPreviewAsync(chip.InstanceId);
        Assert.True(removed.Accepted, removed.Reason);
        Assert.Empty(web.Staged);
        Assert.Empty(service.Strip.OnPreview);
        // Removing a cue that is not there is a refusal, not a silent success.
        Assert.False((await service.RemoveFromPreviewAsync("playlist-page")).Accepted);
        // Show from Preview consumes the cue and puts the page on air.
        await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        Assert.True(shown.Accepted, shown.Reason);
        Assert.Empty(web.Staged); Assert.Contains("browser:1", web.Live);
        Assert.Empty(service.Strip.OnPreview); Assert.Single(service.Strip.OnProgram);
        // Clear preview takes any staged page off too.
        await service.PlayOutAllAsync();
        await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(service.Row("page")!));
        var cleared = await service.ClearPreviewAsync();
        Assert.True(cleared.Accepted, cleared.Reason);
        Assert.Empty(web.Staged);
    }

    [Fact]
    public async Task AddingAPageFromAUrlLeavesNothingStagedWithoutAControl()
    {
        // The overlay-from-URL path adds the row (EnsureWebRowAsync) and stages nothing: the page is in no Preview or
        // Program set, and the row is the control that stages or shows it.
        var (service, _, web, _) = await Build();
        var row = await service.EnsureWebRowAsync("browser:2", "Scoreboard");
        Assert.NotNull(row);
        Assert.Empty(web.Staged); Assert.Empty(web.Live);
        Assert.Empty(service.Strip.OnPreview); Assert.Empty(service.Strip.OnProgram);
        Assert.Equal(row!.Id, Assert.Single(service.Playlist, r => r.Kind == GraphicsPlaylistRow.WebPage).Id);
        // Adding it again returns the same row instead of a second one.
        Assert.Equal(row.Id, (await service.EnsureWebRowAsync("browser:2", "Scoreboard"))!.Id);
        // Anything staged is visible as a cued chip carrying its row, so the rail has a control for it.
        await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.Equal(row.Id, Assert.Single(service.Strip.OnPreview).RowId);
    }

    [Fact]
    public async Task APlaylistWithTwoRowsDrivingOneGraphicIsRefused()
    {
        // P1 final review I1: the API, import and a stale Duplicate can't create a second driver either.
        var (_, library, _, _) = await Build(Web(), Caption());
        Assert.False(await library.SavePlaylistAsync([Web(), Web("page-copy")]));
        Assert.Contains("Only one row can drive this graphic", library.Status);
        Assert.False(await library.SavePlaylistAsync([Caption(), Caption() with { Id = "caption-copy" }]));
        Assert.Contains("Only one row can drive this graphic", library.Status);
        Assert.Equal(["page", "caption"], library.Document.Playlist.Select(r => r.Id)); // previous playlist retained
        Assert.True(await library.SavePlaylistAsync([Web(), Web("page-2", "browser:2"), Caption()]), library.Status);
    }

    [Fact]
    public void AWebPageRowWithoutABrowserSourceIsInvalid()
    {
        Assert.True(Web().IsValid);
        Assert.False((Web() with { BrowserSourceId = null }).IsValid);
        Assert.False((Web() with { BrowserSourceId = "" }).IsValid);
        Assert.False((Web() with { BrowserSourceId = "has space" }).IsValid);
        Assert.False((Web() with { TemplateId = "centered-title", TemplateVersion = 1 }).IsValid);
        // A Caption needs no template and no browser source; no other kind may carry a browser source.
        Assert.True(Caption().IsValid);
        Assert.False((Caption() with { TemplateId = "centered-title", TemplateVersion = 1 }).IsValid);
        Assert.False((Caption() with { BrowserSourceId = "browser:1" }).IsValid);
        Assert.False(new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "T", BrowserSourceId = "browser:1" }.IsValid);
    }

    [Fact]
    public async Task OldDocumentsLoadAndNewRowsRoundTrip()
    {
        var path = Path.Combine(_directory, "show.json");
        await Build(Web(), Caption("Round trip"));
        var title = new GraphicsPlaylistRow { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Title" };
        Assert.DoesNotContain("browserSourceId", JsonSerializer.Serialize(title, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        var reloaded = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(Declined), () => _state));
        await reloaded.LoadAsync();
        Assert.Equal(["page", "caption"], reloaded.Document.Playlist.Select(r => r.Id));
        Assert.Equal("browser:1", reloaded.Document.Playlist[0].BrowserSourceId);
    }
}
