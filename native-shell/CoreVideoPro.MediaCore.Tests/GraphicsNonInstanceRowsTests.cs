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
        public readonly HashSet<string> Known = ["browser:1", "browser:2"], Live = [];
        public void SetOnAir(string id, bool onAir)
        {
            Calls.Add((id, onAir));
            if (!Known.Contains(id)) throw new InvalidOperationException("The browser source is no longer available.");
            if (onAir) { Live.Clear(); Live.Add(id); } else Live.Remove(id);
        }
        public bool IsOnAir(string id) => Live.Contains(id);
    }
    private sealed class FakeCaptionAir : ICaptionAir
    {
        public readonly List<string> Calls = [];
        public void Push(string text, string? speaker) => Calls.Add($"push:{text}|{speaker}");
        public void Clear() => Calls.Add("clear");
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
    public async Task WebAndCaptionRowsHaveNoPreviewStage()
    {
        var (service, _, _, _) = await Build(Web(), Caption());
        foreach (var id in new[] { "page", "caption" }) {
            var cued = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(service.Row(id)!));
            Assert.False(cued.Accepted);
            Assert.Contains("no Preview stage", cued.Reason);
        }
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
