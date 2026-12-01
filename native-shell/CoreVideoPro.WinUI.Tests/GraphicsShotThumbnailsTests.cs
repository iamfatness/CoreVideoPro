using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W5 Task 5.3: the people on Program feed the thumbnail service, refreshed on data changes. Pure pieces: the shell's
/// StudioViewModel is not constructible headless, so its wiring is covered by what it hands these.</summary>
public sealed class GraphicsShotThumbnailsTests
{
    private static readonly GraphicsPlaylistRow Tiles = new() { Id = "tiles", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" };
    private static GraphicsPlaylistEntry Guest(string person) => new("guest", "zoom:" + person, person, "");
    private static GraphicsTileNamePlate Plate(string person) => new("zoom:" + person, 1, person, "", "zoom", []);
    private static NativeGraphicsInstance Instance(string person, string tileState) => new()
    {
        InstanceId = GraphicsPlayoutService.InstanceIdFor("tiles", "zoom:" + person), TemplateId = "t",
        Tile = new NativeGraphicsTile("c", 1, tileState, "", true)
    };

    private static readonly Dictionary<string, string[]> SceneRoutes = new() { ["a"] = ["ada", "bo"], ["b"] = ["cy"] };
    private static IReadOnlyList<GraphicsPlaylistEntry> RoutedIn(string scene) => SceneRoutes[scene].Select(Guest).ToArray();

    private static IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> People(string programScene, string[] shownTiles) =>
        GraphicsProgramPeople.Compute(RoutedIn(programScene), [Tiles], _ => shownTiles.Select(Plate).ToArray(),
            new NativeGraphicsState { Instances = [.. shownTiles.Select(p => Instance(p, "shown")), Instance("hidden", "hidden")] });

    [Fact]
    public void PeopleOnProgramFollowTheProgramScene()
    {
        Assert.Equal(["zoom:ada", "zoom:bo"], People("a", []).Select(p => p.Entry.SourceId));
        // Preview is not an input: Compute takes only the Program scene's routed guests, so a Preview change cannot move the list.
        Assert.Equal(["zoom:cy"], People("b", []).Select(p => p.Entry.SourceId));   // a cut changes the list
        // Guest entries first, then shown tile plates only; at most 16.
        var mixed = GraphicsProgramPeople.Compute(RoutedIn("a"), [Tiles], _ => [Plate("di"), Plate("hidden")],
            new NativeGraphicsState { Instances = [Instance("di", "shown"), Instance("hidden", "hidden")] });
        Assert.Equal([("guest", "zoom:ada"), ("guest", "zoom:bo"), ("tiles", "zoom:di")], mixed.Select(p => (p.RowId, p.Entry.SourceId)));
        var many = Enumerable.Range(0, 20).Select(i => Guest("p" + i)).ToArray();
        Assert.Equal(16, GraphicsProgramPeople.Compute(many, [], _ => [], null).Count);
    }

    [Fact]
    public void PeopleOnProgramAreRequestedOnceAndPrunedOnCut()
    {
        var sent = new List<IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)>>();
        var feed = new GraphicsPeopleFeed(sent.Add);
        Assert.True(feed.Update(People("a", [])));
        Assert.False(feed.Update(People("a", [])));         // the same people: nothing sent again
        Assert.Single(sent);
        Assert.True(feed.Update(People("b", [])));          // a cut sends the new list; the service prunes ada and bo
        Assert.Equal(["zoom:cy"], sent[^1].Select(p => p.Entry.SourceId));
        Assert.True(feed.Update([]));                       // nobody on Program prunes everyone
        Assert.Empty(sent[^1]);
        feed.Forget();
        Assert.True(feed.Update([]));                       // a new service is told, even when nothing changed
    }

    [Fact]
    public void PersonPictureEventsArriveOnTheUiThread()
    {
        var ui = new Queue<Action>(); var seen = new List<(string, string)>();
        var handler = GraphicsPeopleFeed.OnUiThread(ui.Enqueue, (row, source) => seen.Add((row, source)));
        var worker = Task.Run(() => handler("guest", "zoom:ada")); worker.Wait();
        Assert.Empty(seen);                                  // nothing ran on the raising (background) thread
        Assert.Single(ui);
        ui.Dequeue()();
        Assert.Equal([("guest", "zoom:ada")], seen);
    }

    [Fact]
    public void ImageCacheDecodesAtTheCoreThumbnailWidth() => Assert.Equal(256, GraphicsThumbnailImageCache.DecodeWidth);
}
