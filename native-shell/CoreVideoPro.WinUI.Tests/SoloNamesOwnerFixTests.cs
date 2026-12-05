using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Owner defect 2026-12-02 (1.3.0): the one-time solo names upgrade turned names off in the owner's custom Tiles wall because the
/// Tile names row had no scene ties, and said so only in launch.log. Coordinator rulings: an untied row becomes names on in every scene; an
/// "Only in" row keeps its meaning; any exception the upgrade makes is on screen (the Manage notice); a show that already ran the upgrade is
/// repaired once (backup first, its own flag). The fixture is a sanitized copy of the owner's real show shape (Fixtures/owner-shaped-show:
/// the pre-solo-names graphics document and the CustomScenes / SceneNames of production-output-preferences.json, no participant names).</summary>
public sealed class SoloNamesOwnerFixTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-solo-names-owner-" + Guid.NewGuid().ToString("N"));
    public SoloNamesOwnerFixTests() => Directory.CreateDirectory(_directory);
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private const string Wall = "custom-3356fc09", WallName = "CoreVideo Tiles 2";
    private static string Fixture(string name) => Path.Combine(AppContext.BaseDirectory, "Fixtures", "owner-shaped-show", name);
    private static string Style() => "minimal-line-tile-name";
    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [] };
    private string DocumentPath => Path.Combine(_directory, "default.json");

    /// <summary>The owner's scenes: the five catalog scenes (no Tiles wall among them) and the fixture's custom scenes, each with whether it
    /// is a Tiles wall (it has a DynamicGallery) and its Name each tile setting, as the view model passes them.</summary>
    private static (string SceneId, string SceneName, bool TilesWall, bool NameEachTile)[] OwnerScenes()
    {
        var preferences = ProductionOutputPreferencesSerializer.Deserialize(File.ReadAllText(Fixture("production-output-preferences.json")))!;
        var catalog = new[] { "intro", "interview", "speaker-slides", "panel", "closing" }.Select(id => (id, id, false, false));
        return [.. catalog, .. preferences.CustomScenes.Select(s => (s.Id, s.Name, s.DynamicGallery is not null, s.DynamicGallery?.NameEachTile ?? false))];
    }
    private static (string, string, bool)[] Upgrade((string SceneId, string SceneName, bool TilesWall, bool NameEachTile)[] scenes) =>
        [.. scenes.Select(s => (s.SceneId, s.SceneName, s.TilesWall))];

    private GraphicsWorkspaceLibrary Library() =>
        new(new GraphicsDocumentStore(DocumentPath), new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult()), () => State));

    /// <summary>The owner's show as it was before the upgrade: the fixture copied in as the live document.</summary>
    private async Task<GraphicsWorkspaceLibrary> OwnerShow()
    {
        File.Copy(Fixture("graphics-default.pre-solo-names.json"), DocumentPath);
        var library = Library();
        await library.LoadAsync();
        Assert.False(library.ReadOnly, library.Status);
        Assert.Null(library.Document.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames).SceneTies); // the fixture is untied, like the owner's
        return library;
    }

    private static GraphicsSceneTies? TileTies(GraphicsWorkspaceLibrary library) => library.Document.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames).SceneTies;
    private string[] Backups(string tag) => Directory.GetFiles(_directory, "default.json." + tag + "-*.bak");

    // ---- ruling 1: the upgrade never silently turns names off --------------------------------------------------------------------

    [Fact]
    public void TheFixtureIsOwnerShaped()
    {
        var scenes = OwnerScenes();
        var walls = scenes.Where(s => s.TilesWall).ToArray();
        var wall = Assert.Single(walls);
        Assert.Equal((Wall, WallName, false), (wall.SceneId, wall.SceneName, wall.NameEachTile));
        Assert.Contains(scenes, s => s.SceneId == "custom-ccea6d56" && !s.TilesWall); // a solo (Show Input) scene
        Assert.Contains(scenes, s => s.SceneId == "custom-54a7eda9" && !s.TilesWall); // a solo (fixed participant) scene
        Assert.Contains(scenes, s => s.SceneId == "custom-18f11a5b" && !s.TilesWall); // a route (screen share) scene
    }

    [Fact]
    public void AnUntiedRowBecomesNamesOnInEverySceneTilesWallsIncluded()
    {
        var rows = new[] { new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" } };
        var (after, log) = SoloNames.MigrateToEveryScene(rows, Upgrade(OwnerScenes()), Style);
        var ties = after.Single().SceneTies!;
        Assert.Equal(GraphicsSceneTies.Except, ties.Mode);
        Assert.Empty(ties.Scenes);
        Assert.True(TileNamesSceneMigration.Tied(after, Wall));
        Assert.Equal([SoloNames.UntiedLine], log);
    }

    [Fact]
    public async Task TheUpgradeOnTheOwnerShapedShowLeavesNamesOnInTheTilesWall()
    {
        var library = await OwnerShow();
        var log = new List<string>();
        var result = await SoloNames.RunAsync(library, Upgrade(OwnerScenes()), Style, log.Add, new DateTime(2026, 12, 2, 21, 3, 8));
        Assert.True(result.Saved);
        Assert.Equal(GraphicsSceneTies.Except, TileTies(library)!.Mode);
        Assert.Empty(TileTies(library)!.Scenes);
        Assert.True(TileNamesSceneMigration.Tied(library.Document.Playlist, Wall));
        Assert.True(library.Document.SoloNamesMigrated2);
        Assert.True(library.Document.SoloNamesUntiedRepaired); // a show upgraded by this build never needs the repair
        Assert.False(SoloNames.RepairNeeded(library.Document));
        Assert.Contains(log, l => l == "decision: Tile names untied -> except[] (names on in every scene).");
        Assert.DoesNotContain("stays off", result.Notice);
        Assert.Single(Backups(SoloNames.BackupTag));
    }

    [Fact]
    public async Task AnOnlyInRowKeepsItsMeaningAndTheExceptionIsShownOnScreen()
    {
        File.Copy(Fixture("graphics-default.pre-solo-names.json"), DocumentPath);
        var library = Library(); await library.LoadAsync();
        var rows = library.Document.Playlist.Select(r => r.Kind == GraphicsPlaylistRow.TileNames
            ? r with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("custom-54a7eda9", "Solo guest")] } } : r).ToArray();
        Assert.True(await library.SavePlaylistAsync(rows), library.Status);
        var log = new List<string>();
        var result = await SoloNames.RunAsync(library, Upgrade(OwnerScenes()), Style, log.Add, new DateTime(2026, 12, 2, 21, 3, 8));
        Assert.True(result.Saved);
        Assert.Equal([Wall], TileTies(library)!.Scenes.Select(s => s.SceneId));
        // On screen (the Manage notice), not only in launch.log.
        Assert.Contains($"Name people on screen stays off in: {WallName}", result.Notice);
        Assert.Contains(log, l => l.StartsWith("decision: Tile names only[custom-54a7eda9] -> except[custom-3356fc09]", StringComparison.Ordinal));
    }

    // ---- ruling 1: the one-time repair of shows that already ran the upgrade ---------------------------------------------------------

    /// <summary>The owner's show after the 1.3.0 upgrade: the fixture kept as the pre-solo-names backup (as the upgrade wrote it), and the live
    /// row "All except" the wall, flags set as that build set them.</summary>
    private async Task<GraphicsWorkspaceLibrary> UpgradedOwnerShow(params GraphicsSceneTie[] exceptions)
    {
        var library = await OwnerShow();
        File.Copy(DocumentPath, Path.Combine(_directory, "default.json." + SoloNames.BackupTag + "-20261202210308.bak"));
        var rows = library.Document.Playlist.Select(r => r.Kind == GraphicsPlaylistRow.TileNames
            ? r with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = exceptions.Length == 0 ? [new(Wall, WallName)] : exceptions } } : r).ToArray();
        Assert.True(await library.SavePlaylistAsync(rows, soloNamesMigrated: true, soloNamesMigrated2: true), library.Status);
        Assert.True(SoloNames.RepairNeeded(library.Document));
        return library;
    }

    [Fact]
    public async Task TheRepairTurnsNamesBackOnInTheWallTheUpgradeTurnedOffOnceWithABackup()
    {
        var library = await UpgradedOwnerShow();
        var before = await File.ReadAllBytesAsync(DocumentPath);
        var log = new List<string>();
        var result = await SoloNames.RepairAsync(library, OwnerScenes(), log.Add, new DateTime(2026, 12, 3, 9, 0, 0));
        Assert.True(result.Saved);
        Assert.Equal(GraphicsSceneTies.Except, TileTies(library)!.Mode);
        Assert.Empty(TileTies(library)!.Scenes);
        Assert.True(library.Document.SoloNamesUntiedRepaired);
        var backup = Assert.Single(Backups(SoloNames.RepairBackupTag));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Contains($"Name people on screen is back on in: {WallName}", result.Notice);
        Assert.Contains(Path.GetFileName(backup), result.Notice);
        Assert.Contains(log, l => l.StartsWith("decision: repair: Tile names except[custom-3356fc09] -> except[]", StringComparison.Ordinal));
        // The repair tag is not mistaken for the upgrade's backup (BackupOnceAsync matches by glob).
        Assert.Single(Backups(SoloNames.BackupTag));
        // Once: a second run is a no-op.
        var again = await SoloNames.RepairAsync(library, OwnerScenes(), _ => { }, new DateTime(2026, 12, 3, 10, 0, 0));
        Assert.Equal("", again.Notice);
        Assert.Single(Backups(SoloNames.RepairBackupTag));
    }

    [Fact]
    public async Task TheRepairNeverTouchesAnExceptionThatIsNotATilesWall()
    {
        // The row was untied before the upgrade, so its wall exception came from the upgrade; the screen share scene was turned off by hand later.
        var library = await UpgradedOwnerShow(new(Wall, WallName), new("custom-18f11a5b", "Screen share"));
        var result = await SoloNames.RepairAsync(library, OwnerScenes(), _ => { }, new DateTime(2026, 12, 3, 9, 0, 0));
        Assert.True(result.Saved);
        Assert.Equal(["custom-18f11a5b"], TileTies(library)!.Scenes.Select(s => s.SceneId));
    }

    [Fact]
    public async Task TheRepairLeavesAShowWhoseRowWasTiedBeforeTheUpgradeAlone()
    {
        var library = await UpgradedOwnerShow();
        // Rewrite the backup as a show whose row was "Only in" a solo scene: the wall exception then follows the Only in rule and is kept.
        var backup = Directory.GetFiles(_directory, "default.json." + SoloNames.BackupTag + "-*.bak").Single();
        var text = (await File.ReadAllTextAsync(backup)).Replace("\"id\": \"tile-names\", \"kind\": \"tileNames\",",
            "\"id\": \"tile-names\", \"kind\": \"tileNames\", \"sceneTies\": { \"mode\": \"only\", \"scenes\": [ { \"sceneId\": \"custom-54a7eda9\", \"sceneName\": \"Solo guest\" } ] },");
        Assert.Contains("\"sceneTies\"", text);
        await File.WriteAllTextAsync(backup, text);
        var log = new List<string>();
        var result = await SoloNames.RepairAsync(library, OwnerScenes(), log.Add, new DateTime(2026, 12, 3, 9, 0, 0));
        Assert.True(result.Saved);
        Assert.Equal("", result.Notice);
        Assert.Equal([Wall], TileTies(library)!.Scenes.Select(s => s.SceneId));
        Assert.True(library.Document.SoloNamesUntiedRepaired);
        Assert.Empty(Backups(SoloNames.RepairBackupTag));
        Assert.Contains(log, l => l.StartsWith("decision: repair: not needed", StringComparison.Ordinal));
    }

    [Theory]
    [InlineData("missing")]
    [InlineData("unreadable")]
    public async Task WithoutAReadableBackupTheRepairUsesTheConservativeRuleAndSaysSo(string backupState)
    {
        var library = await UpgradedOwnerShow();
        var backup = Directory.GetFiles(_directory, "default.json." + SoloNames.BackupTag + "-*.bak").Single();
        if (backupState == "missing") File.Delete(backup); else await File.WriteAllTextAsync(backup, "{ not json");
        var result = await SoloNames.RepairAsync(library, OwnerScenes(), _ => { }, new DateTime(2026, 12, 3, 9, 0, 0));
        Assert.True(result.Saved);
        Assert.Empty(TileTies(library)!.Scenes);
        Assert.Contains(SoloNames.ConservativeRuleLine, result.Notice);
    }

    [Fact]
    public async Task TheConservativeRuleLeavesAMixedListAlone()
    {
        var library = await UpgradedOwnerShow(new(Wall, WallName), new("custom-ccea6d56", "Solo camera"));
        File.Delete(Directory.GetFiles(_directory, "default.json." + SoloNames.BackupTag + "-*.bak").Single());
        var result = await SoloNames.RepairAsync(library, OwnerScenes(), _ => { }, new DateTime(2026, 12, 3, 9, 0, 0));
        Assert.True(result.Saved);
        Assert.Equal("", result.Notice);
        Assert.Equal([Wall, "custom-ccea6d56"], TileTies(library)!.Scenes.Select(s => s.SceneId));
    }

    [Fact]
    public void TheConservativeRuleNeedsEveryListedWallToHaveNameEachTileOff()
    {
        var rows = new[] { new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names",
            SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [new("w1", "W1"), new("w2", "W2")] } } };
        var scenes = new[] { ("w1", "W1", true, false), ("w2", "W2", true, true) };
        var (same, turned, _) = SoloNames.RepairExceptions(rows, scenes, SoloNames.UpgradeBackup.Missing);
        Assert.Same(rows, same);
        Assert.Empty(turned);
    }
}
