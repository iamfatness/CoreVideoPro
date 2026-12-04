using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Solo names (owner ruling 2026-11-30, "Tile names covers solo shots"; fix round 1 rulings S12): who a scene can name, the one-time
/// upgrade that makes "Name people on screen" on for every scene (a Tile names row "All except" the scenes it is off in), the switch on
/// the Scene menu, and on-Program priority past the 16-plate cap.</summary>
public sealed class SoloNamesTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-solo-names-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static string Style() => "minimal-line-tile-name";
    private static GraphicsPlaylistRow Row(string id, string kind, GraphicsSceneTies? ties = null) => new() { Id = id, Kind = kind, Name = id, SceneTies = ties };
    private static GraphicsSceneTies Ties(string mode, params string[] ids) => new() { Mode = mode, Scenes = ids.Select(id => new GraphicsSceneTie(id, id.ToUpperInvariant())).ToArray() };
    private static (string SceneId, string SceneName, bool TilesWall)[] Scenes(params (string Id, bool Wall)[] s) => s.Select(x => (x.Id, x.Id.ToUpperInvariant(), x.Wall)).ToArray();

    // ---- who an Active speaker or Spotlight route can show ----
    private static Participant P(string id, bool speaker = false, FeedHealth health = FeedHealth.Live, bool me = false) =>
        new() { Id = id, Name = "Guest " + id, IsActiveSpeaker = speaker, Health = health, IsMe = me };

    [Fact]
    public void AnActiveSpeakerRouteOffersEveryVideoOnParticipantInRoomOrder()
    {
        var room = new[] { P("1"), P("2", speaker: true), P("3", health: FeedHealth.VideoOff), P("4", me: true) };
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.ActiveSpeaker };
        // Room order (no reorder on a speaker change, so the list never churns); the self view is kept: the resolver marks it.
        Assert.Equal(["1", "2", "4"], SoloNames.FollowRoutePeople([route], room).Select(p => p.Id));
        var spotlight = new SourceRoute { Id = "s", Mode = SourceRouteMode.Spotlight, ParticipantId = "3" };
        Assert.Equal(["3"], SoloNames.FollowRoutePeople([spotlight], room).Select(p => p.Id));
        Assert.Empty(SoloNames.FollowRoutePeople([new SourceRoute { Id = "p", Mode = SourceRouteMode.ActiveSpeaker, Visible = false }], room));
        Assert.Empty(SoloNames.FollowRoutePeople([new SourceRoute { Id = "f", Mode = SourceRouteMode.Fixed, ParticipantId = "1" }], room));
    }

    [Fact]
    public void ThePeopleAProgramRouteShowsAreOnProgram()
    {
        var room = new[] { P("1"), P("2", speaker: true), P("3") };
        var routes = new[]
        {
            new SourceRoute { Id = "a", Mode = SourceRouteMode.ActiveSpeaker },
            new SourceRoute { Id = "b", Mode = SourceRouteMode.Fixed, ParticipantId = "3" },
            new SourceRoute { Id = "c", Mode = SourceRouteMode.Fixed, ParticipantId = "1", Visible = false },
            new SourceRoute { Id = "d", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 4 },
        };
        var on = SoloNames.OnProgramSourceIds(routes, room, slot => slot == 4 ? "uvc:cam" : null);
        Assert.Equal(["uvc:cam", "zoom:2", "zoom:3"], on.Order(StringComparer.Ordinal));
    }

    // ---- the one-time upgrade: names on for every scene ----
    [Fact]
    public void AShowWithoutATileNamesRowGetsOneThatFollowsEveryScene()
    {
        var rows = new[] { Row("lt", GraphicsPlaylistRow.Title) };
        var (after, log) = SoloNames.MigrateToEveryScene(rows, Scenes(("host", false), ("wall", true)), Style);
        var tile = Assert.Single(after, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal(("tile-names", "Tile names", "minimal-line-tile-name"), (tile.Id, tile.Name, tile.TemplateId));
        Assert.Equal(GraphicsSceneTies.Except, tile.SceneTies!.Mode);
        Assert.Empty(tile.SceneTies.Scenes);
        Assert.True(tile.SceneTies.IsValid);
        Assert.Equal([SoloNames.CreatedLine], log);
        Assert.True(TileNamesSceneMigration.Tied(after, "host"));
        Assert.True(TileNamesSceneMigration.Tied(after, "a-scene-made-tomorrow"));
    }

    [Fact]
    public void AnOnlyInRowBecomesAllExceptTheTilesWallsItLeftOff()
    {
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "wall", "host")) };
        var (after, log) = SoloNames.MigrateToEveryScene(rows, Scenes(("wall", true), ("wall2", true), ("host", false), ("panel", false)), Style);
        var ties = after.Single().SceneTies!;
        Assert.Equal(GraphicsSceneTies.Except, ties.Mode);
        Assert.Equal(["wall2"], ties.Scenes.Select(s => s.SceneId));
        Assert.True(TileNamesSceneMigration.Tied(after, "panel"));   // a route-built scene with no switch before: on
        Assert.False(TileNamesSceneMigration.Tied(after, "wall2"));  // a Tiles wall whose switch read off: stays off
        Assert.Equal(["Tile names now names people in every scene except: WALL2 (its Name people on screen switch was off)."], log);
    }

    [Fact]
    public void AnUntiedRowBecomesNamesOnInEverySceneAndAnAllExceptRowIsLeftAlone()
    {
        // Owner defect 2026-12-02: an untied row used to become "All except every Tiles wall", silently turning names off in them.
        var untied = new[] { Row("tn", GraphicsPlaylistRow.TileNames) };
        var (after, _) = SoloNames.MigrateToEveryScene(untied, Scenes(("wall", true), ("host", false)), Style);
        Assert.Empty(after.Single().SceneTies!.Scenes);
        Assert.Equal(GraphicsSceneTies.Except, after.Single().SceneTies!.Mode);
        var except = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "slides")) };
        var (same, log) = SoloNames.MigrateToEveryScene(except, Scenes(("wall", true)), Style);
        Assert.Same(except, same);
        Assert.Empty(log);
    }

    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [] };
    private async Task<(GraphicsWorkspaceLibrary Library, string Path)> SavedShow(IReadOnlyList<GraphicsPlaylistRow> rows, GraphicsSlotSettings? slots = null)
    {
        var path = Path.Combine(_directory, "graphics.json");
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => State); session.Observe(State);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        if (slots is not null) Assert.True(await library.SaveSlotSettingsAsync(slots), library.Status);
        return (library, path);
    }
    private string[] Backups() => Directory.GetFiles(_directory, "graphics.json." + SoloNames.BackupTag + "-*.bak");

    [Fact]
    public async Task RunnerBacksUpOnceSavesTheRowAndTheFlagTurnsTheGlobalLowerThirdRuleOffAndWritesANotice()
    {
        var (library, path) = await SavedShow([Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "wall"))], new GraphicsSlotSettings { LowerThirdSuspendsTileNames = true });
        var before = await File.ReadAllBytesAsync(path);
        var log = new List<string>();
        var result = await SoloNames.RunAsync(library, Scenes(("wall", true), ("host", false)), Style, log.Add, new DateTime(2026, 11, 30, 23, 0, 0));
        Assert.True(result.Saved);
        Assert.True(library.Document.SoloNamesMigrated);
        var backup = Assert.Single(Backups());
        Assert.Equal("graphics.json.pre-solo-names-20261130230000.bak", Path.GetFileName(backup));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Equal(GraphicsSceneTies.Except, library.Document.Playlist.Single().SceneTies!.Mode);
        Assert.False(library.Document.SlotSettings!.LowerThirdSuspendsTileNames);
        Assert.Contains(SoloNames.SlotRuleLine, log);
        Assert.True(library.Document.SoloNamesMigrated2);
        Assert.Contains("Name people on screen is now on for every scene", result.Notice);
        // Round 2: the notice names the exact control that brings the old rule back.
        Assert.Contains("check 'Lower third hides tile names' in Graphics > Manage", result.Notice);
        Assert.Contains("Program is unchanged until the next cut.", result.Notice);
        var reloaded = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult()), () => State));
        await reloaded.LoadAsync();
        Assert.True(reloaded.Document.SoloNamesMigrated);
        Assert.Equal(GraphicsSceneTies.Except, reloaded.Document.Playlist.Single().SceneTies!.Mode);
    }

    [Fact]
    public async Task RunnerOnAShowAlreadyFollowingEverySceneSetsTheFlagWithoutABackup()
    {
        var (library, _) = await SavedShow([Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "slides"))]);
        var result = await SoloNames.RunAsync(library, Scenes(("host", false)), Style, _ => { }, DateTime.Now);
        Assert.True(result.Saved); Assert.Equal("", result.Notice);
        Assert.True(library.Document.SoloNamesMigrated);
        Assert.Empty(Backups());
    }

    [Fact]
    public async Task AShowThatRanTheFirstBuildsUpgradeGetsTheRoundOneUpgradeOnceMore()
    {
        // The first 1.3.0 solo names build set SoloNamesMigrated and tied solo scenes "Only in"; it never converted to All except.
        var (library, _) = await SavedShow([Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "wall", "host"))], new GraphicsSlotSettings { LowerThirdSuspendsTileNames = true });
        Assert.True(await library.SavePlaylistAsync(library.Document.Playlist, soloNamesMigrated: true), library.Status);
        Assert.True(SoloNames.Needed(library.Document));
        var result = await SoloNames.RunAsync(library, Scenes(("wall", true), ("host", false), ("panel", false)), Style, _ => { }, new DateTime(2026, 12, 1, 9, 0, 0));
        Assert.True(result.Saved);
        Assert.Equal(GraphicsSceneTies.Except, library.Document.Playlist.Single().SceneTies!.Mode);
        Assert.False(library.Document.SlotSettings!.LowerThirdSuspendsTileNames);
        Assert.True(library.Document.SoloNamesMigrated2);
        Assert.False(SoloNames.Needed(library.Document));
        Assert.Single(Backups());
        // Idempotent: a second run changes nothing and writes no second backup.
        var again = await SoloNames.RunAsync(library, Scenes(("wall", true)), Style, _ => { }, new DateTime(2026, 12, 1, 10, 0, 0));
        Assert.Equal("", again.Notice);
        Assert.Single(Backups());
    }

    // ---- the per-scene switch on an All except row ----
    [Fact]
    public void TheSwitchOnAnAllExceptRowAddsOrRemovesTheSceneFromItsExceptions()
    {
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("except")) };
        Assert.True(TileNamesSceneMigration.Tied(rows, "host"));
        var off = TileNamesSceneMigration.ToggleTie(rows, "host", "Host", false, Style);
        Assert.Equal(["host"], off.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.False(TileNamesSceneMigration.Tied(off, "host"));
        var on = TileNamesSceneMigration.ToggleTie(off, "host", "Host", true, Style);
        Assert.Empty(on.Single().SceneTies!.Scenes);
        Assert.Equal(GraphicsSceneTies.Except, on.Single().SceneTies!.Mode);
        // No row: on creates the row for every scene.
        var created = TileNamesSceneMigration.ToggleTie([Row("lt", GraphicsPlaylistRow.Title)], "host", "Host", true, Style);
        Assert.Equal(GraphicsSceneTies.Except, created.Single(r => r.Kind == GraphicsPlaylistRow.TileNames).SceneTies!.Mode);
    }

    [Fact]
    public void TheSceneMenuCarriesTheNamesSwitchForEveryScene()
    {
        var off = SceneMenuBuilder.BuildItems(new SceneMenuContext("solo", "Host", false, false, null, NamesOn: false));
        var item = Assert.Single(off, i => i.ActionId == SceneMenuBuilder.Names);
        Assert.Equal("Name people on screen", item.Text);
        Assert.False(item.IsChecked);
        Assert.Equal(new object?[] { "solo", true }, item.Args!);
        var on = SceneMenuBuilder.BuildItems(new SceneMenuContext("solo", "Host", true, false, null, NamesOn: true));
        item = Assert.Single(on, i => i.ActionId == SceneMenuBuilder.Names);
        Assert.True(item.IsChecked);
        Assert.Equal(new object?[] { "solo", false }, item.Args!);
        Assert.Empty(ContextMenuSafety.Violations(on));
        Assert.DoesNotContain(SceneMenuBuilder.BuildItems(new SceneMenuContext("solo", "Host", false, false, null)), i => i.ActionId == SceneMenuBuilder.Names);
    }
}
