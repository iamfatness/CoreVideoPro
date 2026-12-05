using System.Text.Json;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P3 Task 5: a row's scene ties persist by scene id and name, load unchanged from older documents, and are refused
/// where the core cannot honour them.</summary>
public sealed class GraphicsSceneTiesModelTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "corevideo-scene-ties-" + Guid.NewGuid().ToString("N"));
    private string DocumentPath => Path.Combine(_directory, "graphics-show.json");
    private static readonly GraphicsSceneTies Interview = new() { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview"), new("panel", "Panel")] };
    private static GraphicsShowDocument Example => new() {
        Cues = [new() { Id = "cue-one", Name = "Interview", Draft = new("compact-solid", 1, JsonSerializer.SerializeToElement(new { name = "Ada", title = "" }), new(), new()) }] };

    [Fact]
    public async Task RoundTripKeepsIdsAndNames()
    {
        var store = new GraphicsDocumentStore(DocumentPath);
        var rows = new[] { new GraphicsPlaylistRow { Id = "row-a", Name = "A", SceneTies = Interview },
            new GraphicsPlaylistRow { Id = "row-b", Kind = GraphicsPlaylistRow.Guest, Name = "B", SceneTies = new() { Mode = GraphicsSceneTies.Except, Scenes = [new("slides", "Slides")] } },
            new GraphicsPlaylistRow { Id = "row-c", Name = "C" } };
        await store.SaveAsync(Example with { Playlist = rows, SceneTieOfferDismissed = true });
        var saved = await File.ReadAllTextAsync(DocumentPath);
        var loaded = (await new GraphicsDocumentStore(DocumentPath).LoadAsync()).Document;
        Assert.Equal(["interview", "panel"], loaded.Playlist[0].SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.Equal(["Interview", "Panel"], loaded.Playlist[0].SceneTies!.Scenes.Select(s => s.SceneName));
        Assert.Equal(GraphicsSceneTies.Except, loaded.Playlist[1].SceneTies!.Mode);
        Assert.Null(loaded.Playlist[2].SceneTies); Assert.True(loaded.SceneTieOfferDismissed);
        Assert.Equal(2, Regex.Matches(saved, "\"sceneTies\"").Count); // a row with no ties writes none
        Assert.Equal(3, loaded.SchemaVersion);
    }

    [Fact]
    public async Task OldDocumentLoadsWithNoTies()
    {
        Directory.CreateDirectory(_directory);
        await File.WriteAllTextAsync(DocumentPath, "{\"schemaVersion\":3,\"showId\":\"default\",\"playlist\":[{\"id\":\"row-a\",\"kind\":\"title\",\"name\":\"A\"}]}");
        var load = await new GraphicsDocumentStore(DocumentPath).LoadAsync();
        Assert.Null(load.Document.Playlist[0].SceneTies); Assert.False(load.Document.SceneTieOfferDismissed); Assert.False(load.ReadOnly);
        await new GraphicsDocumentStore(DocumentPath).SaveAsync(load.Document);
        var text = await File.ReadAllTextAsync(DocumentPath);
        Assert.DoesNotContain("sceneTies", text); Assert.DoesNotContain("sceneTieOfferDismissed", text);
    }

    [Fact]
    public void InvalidTiesAreRefused()
    {
        GraphicsSceneTies Make(string mode, params string[] ids) => new() { Mode = mode, Scenes = ids.Select(id => new GraphicsSceneTie(id, id)).ToArray() };
        Assert.True(Make("only", "a").IsValid);
        Assert.True(Make("except", Enumerable.Range(0, 16).Select(n => "s" + n).ToArray()).IsValid);
        Assert.False(Make("only", Enumerable.Range(0, 17).Select(n => "s" + n).ToArray()).IsValid);
        Assert.False(Make("only", "a", "a").IsValid);
        Assert.False(Make("only").IsValid);
        Assert.False(Make("sometimes", "a").IsValid);
        Assert.False(Make("only", "").IsValid);
        Assert.False(Make("only", new string('x', 65)).IsValid);
        Assert.False((Make("only") with { Scenes = [new("a", new string('n', 129))] }).IsValid);
        Assert.True((Make("only") with { Scenes = [new("a", "")] }).IsValid);
        Assert.False(new GraphicsPlaylistRow { Id = "r", Name = "R", SceneTies = Make("sometimes", "a") }.IsValid);
        Assert.True(new GraphicsPlaylistRow { Id = "r", Name = "R", SceneTies = Make("only", "a") }.IsValid);
    }

    [Fact]
    public async Task InvalidTiesAreRefusedByTheStore()
    {
        var store = new GraphicsDocumentStore(DocumentPath);
        var row = new GraphicsPlaylistRow { Id = "row-a", Name = "A", SceneTies = new() { Mode = "only", Scenes = [] } };
        await Assert.ThrowsAsync<InvalidDataException>(() => store.SaveAsync(Example with { Playlist = [row] }));
    }

    [Fact]
    public void OnlyTiesRefusedOnGuestNamesListWebPageAndCaption()
    {
        var variants = new[] { new GraphicsPlaylistVariant { Id = "v1", Name = "One" } };
        GraphicsPlaylistRow Row(string kind, IReadOnlyList<GraphicsPlaylistVariant>? v = null) => new() { Id = "r", Name = "Row", Kind = kind, Variants = v ?? [], SceneTies = Interview };
        Assert.Equal("Row shows more than one graphic; use All except.", GraphicsSceneTieRules.Refusal(Row(GraphicsPlaylistRow.Guest), GraphicsSceneTies.Only));
        Assert.Equal("Row shows more than one graphic; use All except.", GraphicsSceneTieRules.Refusal(Row(GraphicsPlaylistRow.Title, variants), GraphicsSceneTies.Only));
        Assert.Equal("Web page and Caption rows follow no scene yet.", GraphicsSceneTieRules.Refusal(Row(GraphicsPlaylistRow.WebPage), GraphicsSceneTies.Except));
        Assert.Equal("Web page and Caption rows follow no scene yet.", GraphicsSceneTieRules.Refusal(Row(GraphicsPlaylistRow.Caption), GraphicsSceneTies.Only));
        Assert.Null(GraphicsSceneTieRules.Refusal(Row(GraphicsPlaylistRow.Logo), GraphicsSceneTies.Only));
        Assert.False(Row(GraphicsPlaylistRow.Guest).IsValid);
    }

    [Fact]
    public void TileNamesRowAcceptsOnlyAndExcept()
    {
        var row = new GraphicsPlaylistRow { Id = "r", Name = "Tiles", Kind = GraphicsPlaylistRow.TileNames, SceneTies = Interview };
        Assert.Null(GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Only));
        Assert.Null(GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Except));
        Assert.True(row.IsValid); Assert.True((row with { SceneTies = Interview with { Mode = GraphicsSceneTies.Except } }).IsValid);
    }

    [Fact]
    public void ExceptAllowedOnGuest()
    {
        var row = new GraphicsPlaylistRow { Id = "r", Name = "Row", Kind = GraphicsPlaylistRow.Guest, SceneTies = new() { Mode = GraphicsSceneTies.Except, Scenes = [new("slides", "Slides")] } };
        Assert.Null(GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Except)); Assert.True(row.IsValid);
    }

    [Fact]
    public async Task SavedCueWithSeveralScenesPersistsAndStillNeedsAScene()
    {
        var store = new GraphicsDocumentStore(DocumentPath);
        var cue = Example.Cues[0] with { Scope = "scene", SceneId = "", SceneIds = ["a", "b"] };
        await store.SaveAsync(Example with { Cues = [cue] });
        Assert.Equal(["a", "b"], (await new GraphicsDocumentStore(DocumentPath).LoadAsync()).Document.Cues[0].SceneIds);
        await Assert.ThrowsAsync<InvalidDataException>(() => store.SaveAsync(Example with { Cues = [cue with { SceneIds = null }] }));
        await Assert.ThrowsAsync<InvalidDataException>(() => store.SaveAsync(Example with { Cues = [cue with { SceneId = "a" }] }));
    }

    public void Dispose() { try { Directory.Delete(_directory, true); } catch (IOException) { } }
}
