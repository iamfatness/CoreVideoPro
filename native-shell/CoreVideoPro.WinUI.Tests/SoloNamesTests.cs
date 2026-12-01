using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Solo names (owner ruling 2026-11-30, "Tile names covers solo shots"): who a solo scene can name, which scenes are solo, the
/// one-time upgrade that ties solo scenes to an "Only in" Tile names row, and the per-scene switch on the Scene menu.</summary>
public sealed class SoloNamesTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-solo-names-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static GraphicsPlaylistRow Row(string id, string kind, GraphicsSceneTies? ties = null) => new() { Id = id, Kind = kind, Name = id, SceneTies = ties };
    private static GraphicsSceneTies Ties(string mode, params string[] ids) => new() { Mode = mode, Scenes = ids.Select(id => new GraphicsSceneTie(id, id.ToUpperInvariant())).ToArray() };
    private static (string SceneId, string SceneName, bool Solo)[] Solo(params string[] ids) => ids.Select(id => (id, id.ToUpperInvariant(), true)).ToArray();

    // ---- which scenes are solo ----
    [Fact]
    public void ASceneWithOnePersonRouteAndNoTilesWallIsSolo()
    {
        Assert.True(SoloNames.IsSoloScene(false, [(SourceRouteMode.Fixed, true, true)]));
        Assert.True(SoloNames.IsSoloScene(false, [(SourceRouteMode.ActiveSpeaker, true, true), (SourceRouteMode.ScreenShare, true, false)]));
        Assert.True(SoloNames.IsSoloScene(false, [(SourceRouteMode.Spotlight, true, true), (SourceRouteMode.Fixed, false, true)]));
        Assert.False(SoloNames.IsSoloScene(false, [(SourceRouteMode.Fixed, true, true), (SourceRouteMode.Fixed, true, true)])); // a two-up
        Assert.False(SoloNames.IsSoloScene(true, [(SourceRouteMode.Fixed, true, true)]));                                       // a Tiles wall
        Assert.False(SoloNames.IsSoloScene(false, [(SourceRouteMode.ScreenShare, true, false)]));                               // nobody
        Assert.False(SoloNames.IsSoloScene(false, []));
    }

    [Fact]
    public void ARouteIsAPersonWhenItCanShowAPersonsCamera()
    {
        Assert.True(SoloNames.IsPersonRoute(SourceRouteMode.ActiveSpeaker, null, null));
        Assert.True(SoloNames.IsPersonRoute(SourceRouteMode.Spotlight, null, null));
        Assert.True(SoloNames.IsPersonRoute(SourceRouteMode.Fixed, "101", null));
        Assert.False(SoloNames.IsPersonRoute(SourceRouteMode.Fixed, "media:promo", null));        // a clip
        Assert.True(SoloNames.IsPersonRoute(SourceRouteMode.Fixed, null, ShowInputKind.UvcWebcam));
        Assert.False(SoloNames.IsPersonRoute(SourceRouteMode.Fixed, null, ShowInputKind.Screen));
        Assert.False(SoloNames.IsPersonRoute(SourceRouteMode.Fixed, null, ShowInputKind.Media));
        Assert.False(SoloNames.IsPersonRoute(SourceRouteMode.ScreenShare, null, null));
        Assert.False(SoloNames.IsPersonRoute(SourceRouteMode.None, "101", null));
    }

    // ---- who an Active speaker or Spotlight route can show ----
    [Fact]
    public void AnActiveSpeakerRouteOffersEveryVideoOnParticipantCurrentSpeakerFirst()
    {
        Participant P(string id, bool speaker = false, FeedHealth health = FeedHealth.Live, bool me = false) =>
            new() { Id = id, Name = "Guest " + id, IsActiveSpeaker = speaker, Health = health, IsMe = me };
        var room = new[] { P("1"), P("2", speaker: true), P("3", health: FeedHealth.VideoOff), P("4", me: true) };
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.ActiveSpeaker };
        Assert.Equal(["2", "1", "4"], SoloNames.FollowRoutePeople([route], room).Select(p => p.Id)); // the self view is kept: the resolver marks it
        var spotlight = new SourceRoute { Id = "s", Mode = SourceRouteMode.Spotlight, ParticipantId = "3" };
        Assert.Equal(["3"], SoloNames.FollowRoutePeople([spotlight], room).Select(p => p.Id));
        var parked = new SourceRoute { Id = "p", Mode = SourceRouteMode.ActiveSpeaker, Visible = false };
        Assert.Empty(SoloNames.FollowRoutePeople([parked], room));
        Assert.Empty(SoloNames.FollowRoutePeople([new SourceRoute { Id = "f", Mode = SourceRouteMode.Fixed, ParticipantId = "1" }], room)); // Fixed is listed elsewhere
    }

    // ---- the one-time upgrade ----
    [Fact]
    public void AnOnlyInRowGainsEverySoloSceneOnceAndSaysSo()
    {
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "wall")) };
        var scenes = new (string, string, bool)[] { ("wall", "WALL", false), ("host", "HOST", true), ("speaker", "SPEAKER", true), ("panel", "PANEL", false) };
        var (after, added, log) = SoloNames.MigrateSoloScenes(rows, scenes);
        Assert.Equal(["wall", "host", "speaker"], after.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.Equal(["host", "speaker"], added);
        Assert.Equal(["Scene 'HOST': a solo shot; Tile names now names the person on screen.", "Scene 'SPEAKER': a solo shot; Tile names now names the person on screen."], log);
        // Already listed: nothing changes.
        var again = SoloNames.MigrateSoloScenes(after, scenes);
        Assert.Same(after, again.Rows); Assert.Empty(again.Added); Assert.Empty(again.Log);
    }

    [Fact]
    public void AnUntiedOrAllExceptRowOrNoRowIsLeftAlone()
    {
        var untied = new[] { Row("tn", GraphicsPlaylistRow.TileNames) };
        var (rows, added, log) = SoloNames.MigrateSoloScenes(untied, Solo("host"));
        Assert.Same(untied, rows); Assert.Empty(added);
        Assert.Equal([SoloNames.UntiedLine], log);
        var except = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "host")) };
        (rows, added, log) = SoloNames.MigrateSoloScenes(except, Solo("host"));
        Assert.Same(except, rows); Assert.Empty(added); Assert.Equal([SoloNames.ExceptLine], log);
        var none = new[] { Row("lt", GraphicsPlaylistRow.Title) };
        (rows, added, log) = SoloNames.MigrateSoloScenes(none, Solo("host"));
        Assert.Same(none, rows); Assert.Empty(added); Assert.Empty(log);
    }

    [Fact]
    public void AFullTieListStopsAndNamesTheScenesLeftOut()
    {
        var full = Enumerable.Range(1, GraphicsSceneTies.MaxScenes).Select(i => "s" + i).ToArray();
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", full)) };
        var (after, added, log) = SoloNames.MigrateSoloScenes(rows, Solo("host"));
        Assert.Same(rows, after); Assert.Empty(added);
        Assert.Equal([$"Scene 'HOST': a solo shot, but Tile names already has {GraphicsSceneTies.MaxScenes} scenes; add it in Manage."], log);
    }

    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [] };
    private async Task<(GraphicsWorkspaceLibrary Library, string Path)> SavedShow(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var path = Path.Combine(_directory, "graphics.json");
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => State); session.Observe(State);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        return (library, path);
    }
    private string[] Backups() => Directory.GetFiles(_directory, "graphics.json." + SoloNames.BackupTag + "-*.bak");

    [Fact]
    public async Task RunnerBacksUpOnceSavesTheTiesAndTheFlagAndWritesANotice()
    {
        var (library, path) = await SavedShow([Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "wall"))]);
        var before = await File.ReadAllBytesAsync(path);
        var log = new List<string>();
        var result = await SoloNames.RunAsync(library, Solo("host"), log.Add, new DateTime(2026, 11, 30, 23, 0, 0));
        Assert.True(result.Saved);
        Assert.True(library.Document.SoloNamesMigrated);
        var backup = Assert.Single(Backups());
        Assert.Equal("graphics.json.pre-solo-names-20261130230000.bak", Path.GetFileName(backup));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Equal(["wall", "host"], library.Document.Playlist.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.Contains("Scene 'HOST': a solo shot; Tile names now names the person on screen.", log);
        Assert.Contains("Tile names now names the person on screen in 1 solo scene: HOST.", result.Notice);
        Assert.Contains("Program is unchanged until the next cut.", result.Notice);
        // Reloaded from disk, the flag is kept.
        var reloaded = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult()), () => State));
        await reloaded.LoadAsync();
        Assert.True(reloaded.Document.SoloNamesMigrated);
    }

    [Fact]
    public async Task RunnerWithNothingToAddSetsTheFlagWithoutABackupAndLogsWhy()
    {
        var (library, _) = await SavedShow([Row("tn", GraphicsPlaylistRow.TileNames)]);
        var log = new List<string>();
        var result = await SoloNames.RunAsync(library, Solo("host"), log.Add, DateTime.Now);
        Assert.True(result.Saved); Assert.Equal("", result.Notice);
        Assert.True(library.Document.SoloNamesMigrated);
        Assert.Empty(Backups());
        Assert.Equal([SoloNames.UntiedLine], log);
        Assert.Null(library.Document.Playlist.Single().SceneTies);
    }

    // ---- the per-scene switch on the Scene menu ----
    [Fact]
    public void TheSceneMenuCarriesTheNamesSwitchForEveryScene()
    {
        var off = SceneMenuBuilder.BuildItems(new SceneMenuContext("solo", "Host", false, false, null, NamesOn: false));
        var item = Assert.Single(off, i => i.ActionId == SceneMenuBuilder.Names);
        Assert.Equal("Name people on screen", item.Text);
        Assert.False(item.IsChecked);
        Assert.Equal(new object?[] { "solo", true }, item.Args!);
        Assert.True(item.Enabled);
        var on = SceneMenuBuilder.BuildItems(new SceneMenuContext("solo", "Host", true, false, null, NamesOn: true));
        item = Assert.Single(on, i => i.ActionId == SceneMenuBuilder.Names);
        Assert.Equal("Name people on screen", item.Text);
        Assert.True(item.IsChecked);
        Assert.Equal(new object?[] { "solo", false }, item.Args!);
        Assert.Empty(ContextMenuSafety.Violations(on));
        // Without a value (an older caller) the menu is as it was.
        Assert.DoesNotContain(SceneMenuBuilder.BuildItems(new SceneMenuContext("solo", "Host", false, false, null)), i => i.ActionId == SceneMenuBuilder.Names);
    }
}
