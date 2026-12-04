using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P4 Task 10 review round 1: I1 (the legacy line never leaves Program on its own), I2 (repair), I3 (the switch shows the effective
/// state, never narrows silently), I4 (the runner: backup first, one backup, flag, nothing touches scenes or Program).</summary>
public sealed class TileNamesSceneMigrationEffectiveTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-tile-names-scenes-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static string Style() => "minimal-line-tile-name";
    private static GraphicsPlaylistRow Row(string id, string kind, GraphicsSceneTies? ties = null, string templateId = "") =>
        new() { Id = id, Kind = kind, Name = id, TemplateId = templateId, SceneTies = ties };
    private static GraphicsSceneTies Ties(string mode, params string[] ids) => new() { Mode = mode, Scenes = ids.Select(id => new GraphicsSceneTie(id, id.ToUpperInvariant())).ToArray() };
    private static (string, string, bool)[] Scenes(params (string, string, bool)[] s) => s;
    private static (string, string, bool)[] On(params string[] ids) => ids.Select(id => (id, id, true)).ToArray();

    // ---- round 3: the switch means "a cut into this scene enters the row" ----
    [Fact]
    public void AnUntiedRowReadsOffAndOnMakesItOnlyThisScene()
    {
        var all = new[] { Row("tn", GraphicsPlaylistRow.TileNames) };
        Assert.False(TileNamesSceneMigration.Tied(all, "s1"));
        var on = TileNamesSceneMigration.ToggleTie(all, "s1", "One", true, Style);
        Assert.Equal(GraphicsSceneTies.Only, on.Single().SceneTies!.Mode);
        Assert.Equal([("s1", "One")], on.Single().SceneTies!.Scenes.Select(s => (s.SceneId, s.SceneName)));
        Assert.True(TileNamesSceneMigration.Tied(on, "s1")); Assert.False(TileNamesSceneMigration.Tied(on, "s2"));
        Assert.True(on.Single().IsValid);
    }

    [Fact]
    public void OffOnAnUntiedRowChangesNothingAndOffOnAnAllExceptRowExceptsTheScene()
    {
        var all = new[] { Row("tn", GraphicsPlaylistRow.TileNames) };
        Assert.Same(all, TileNamesSceneMigration.ToggleTie(all, "s1", "One", false, Style));
        // Solo names S12: an "All except" row follows s1 (on), so off adds s1 to its exceptions.
        var except = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "s9")) };
        Assert.True(TileNamesSceneMigration.Tied(except, "s1"));
        var off = TileNamesSceneMigration.ToggleTie(except, "s1", "One", false, Style);
        Assert.False(TileNamesSceneMigration.Tied(off, "s1"));
        Assert.Equal(["s9", "s1"], off.Single().SceneTies!.Scenes.Select(s => s.SceneId));
    }

    [Fact]
    public void OnAnOnlyRowAddsTheSceneAndTheLastOffUntiesTheRow()
    {
        var only = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "s9")) };
        Assert.False(TileNamesSceneMigration.Tied(only, "s1"));
        var on = TileNamesSceneMigration.ToggleTie(only, "s1", "One", true, Style);
        Assert.Equal(["s9", "s1"], on.Single().SceneTies!.Scenes.Select(s => s.SceneId));
        var off = TileNamesSceneMigration.ToggleTie(TileNamesSceneMigration.ToggleTie(on, "s1", "One", false, Style), "s9", "Nine", false, Style);
        Assert.Null(off.Single().SceneTies);
    }

    [Fact]
    public void AnUntiedRowBecomesOnlyInTheNamedScenesAndALogLineSaysSo()
    {
        var untied = new[] { Row("tn", GraphicsPlaylistRow.TileNames) };
        var (rows, migrated, log) = TileNamesSceneMigration.Migrate(untied, On("s1", "s2"), Style);
        var tile = rows.Single();
        Assert.Equal(GraphicsSceneTies.Only, tile.SceneTies!.Mode);
        Assert.Equal(["s1", "s2"], tile.SceneTies.Scenes.Select(x => x.SceneId));
        Assert.Equal(["s1", "s2"], migrated);
        Assert.Contains(log, l => l.StartsWith(TileNamesSceneMigration.UntiedLine, StringComparison.Ordinal) && l.EndsWith("it is now Only in: s1, s2.", StringComparison.Ordinal));
        // A cut into either scene would enter the row (the wire the shell sends the core).
        var wire = GraphicsSceneTieRules.Wire(tile);
        Assert.Equal(("scene", true), (wire.Scope, wire.FollowScene));
        Assert.Equal(["s1", "s2"], wire.SceneIds.Order());
    }

    // ---- I1 / I2 ----
    [Fact]
    public void TheSceneOnProgramKeepsItsLegacyLineUntilProgramLeavesOrTileNamesAreShown()
    {
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "live", "other")) };
        Assert.Equal(["other"], TileNamesSceneMigration.LegacyLinesToClear(rows, On("live", "other"), "live", tilePlatesOnProgram: false));
        Assert.Equal(["live", "other"], TileNamesSceneMigration.LegacyLinesToClear(rows, On("live", "other"), "elsewhere", tilePlatesOnProgram: false));
        Assert.Equal(["live", "other"], TileNamesSceneMigration.LegacyLinesToClear(rows, On("live", "other"), "live", tilePlatesOnProgram: true));
    }

    [Fact]
    public void ARepairClearsTheLeftoverLineAfterACrashBetweenTheTwoSaves()
    {
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("only", "s1")) };
        Assert.Equal(["s1"], TileNamesSceneMigration.LegacyLinesToClear(rows, Scenes(("s1", "S1", true), ("s2", "S2", true), ("s3", "S3", false)), "none", false));
        Assert.Empty(TileNamesSceneMigration.LegacyLinesToClear(rows, Scenes(("s1", "S1", false)), "none", false));
        // An untied row enters on no cut, so it covers nothing: the line stays until the operator acts.
        Assert.Empty(TileNamesSceneMigration.LegacyLinesToClear([Row("tn", GraphicsPlaylistRow.TileNames)], Scenes(("s2", "S2", true)), "none", false));
    }

    [Fact]
    public void AnExceptRowCoversEveryNonExceptedSceneSoItsLegacyLineIsCleared()
    {
        // Solo names S12: an "All except" Tile names row enters every cut but its exceptions, so it covers s1 and not s9.
        var rows = new[] { Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "s9")) };
        Assert.Equal(["s1"], TileNamesSceneMigration.LegacyLinesToClear(rows, On("s1", "s9"), "none", false));
        Assert.Empty(TileNamesSceneMigration.LegacyLinesToClear([], On("s1"), "none", true));
    }

    [Fact]
    public void P4WaitsForTheP2MigrationWhileItIsRunningOrStillHasLayoutsToMove()
    {
        Assert.True(TileNamesSceneMigration.WaitsForTileNamesMigration(p2Running: true, p2Attempted: true, p2Flag: false, playlistCount: 3, layoutCount: 2));
        Assert.True(TileNamesSceneMigration.WaitsForTileNamesMigration(false, false, false, 3, 2));
        Assert.False(TileNamesSceneMigration.WaitsForTileNamesMigration(false, true, false, 3, 2));
        Assert.False(TileNamesSceneMigration.WaitsForTileNamesMigration(false, false, true, 3, 2));
        Assert.False(TileNamesSceneMigration.WaitsForTileNamesMigration(false, false, false, 0, 2));
        Assert.False(TileNamesSceneMigration.WaitsForTileNamesMigration(false, false, false, 3, 0));
    }

    // ---- I4: the runner ----
    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [
        new() { TemplateId = "compact-solid", TemplateVersion = 1, Name = "compact-solid", Family = "lower-third", Runtime = "compatibility", ManifestHash = "a" }] };

    private async Task<(GraphicsWorkspaceLibrary Library, string Path)> SavedShow(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var path = Path.Combine(_directory, "graphics.json");
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => State); session.Observe(State);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        Assert.True(await library.SavePlaylistAsync(rows, nameEachTileMigrated: false), library.Status);
        return (library, path);
    }
    private string[] Backups() => Directory.GetFiles(_directory, "graphics.json." + TileNamesSceneMigration.BackupTag + "-*.bak");
    private static GraphicsPlaylistRow Guest() => new() { Id = "lt", Kind = GraphicsPlaylistRow.Title, Name = "LT", TemplateId = "compact-solid", TemplateVersion = 1 };

    [Fact]
    public async Task RunnerWritesOneBackupBeforeTheRowsChangeAndSetsTheFlag()
    {
        var (library, path) = await SavedShow([Guest()]);
        var before = await File.ReadAllBytesAsync(path);
        var log = new List<string>();
        var result = await TileNamesSceneMigrationRunner.RunAsync(library, On("s1", "s2"), Style, log.Add, new DateTime(2026, 11, 30, 10, 0, 0));
        Assert.True(result.Saved);
        var backup = Assert.Single(Backups());
        Assert.Equal("graphics.json.pre-name-each-tile-20261130100000.bak", Path.GetFileName(backup));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));                        // the document as it was, before any write
        Assert.True(library.Document.NameEachTileMigrated);
        var tile = Assert.Single(library.Document.Playlist, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal(["s1", "s2"], tile.SceneTies!.Scenes.Select(s => s.SceneId));
        Assert.Equal(["s1", "s2"], result.MigratedSceneIds);
        Assert.Contains("backup written: " + backup, log);
        Assert.Contains("Scene 's1': Name each tile became a Tile names tie.", log);
        Assert.Contains("Name each tile moved to Tile names ties for 2 scenes.", result.Notice);
        Assert.Contains("graphics.json.pre-name-each-tile-20261130100000.bak", result.Notice);
    }

    [Fact]
    public async Task RunnerWithNothingToMigrateSetsTheFlagWithoutABackup()
    {
        var (library, _) = await SavedShow([Guest()]);
        var result = await TileNamesSceneMigrationRunner.RunAsync(library, Scenes(("s1", "S1", false)), Style, _ => { }, DateTime.Now);
        Assert.True(result.Saved); Assert.Equal("", result.Notice); Assert.Empty(result.MigratedSceneIds);
        Assert.Empty(Backups());
        Assert.True(library.Document.NameEachTileMigrated);
        Assert.DoesNotContain(library.Document.Playlist, r => r.Kind == GraphicsPlaylistRow.TileNames);
    }

    [Fact]
    public async Task RunnerKeepsTheFirstBackupWhenItRunsAgain()
    {
        var (library, path) = await SavedShow([Guest()]);
        await TileNamesSceneMigrationRunner.RunAsync(library, On("s1"), Style, _ => { }, new DateTime(2026, 11, 30, 10, 0, 0));
        var backup = Assert.Single(Backups()); var first = await File.ReadAllBytesAsync(backup);
        Assert.True(await library.SavePlaylistAsync([Guest()], nameEachTileMigrated: false));
        var log = new List<string>();
        await TileNamesSceneMigrationRunner.RunAsync(library, On("s1"), Style, log.Add, new DateTime(2026, 11, 30, 11, 0, 0));
        Assert.Equal(backup, Assert.Single(Backups())); Assert.Equal(first, await File.ReadAllBytesAsync(backup));
        Assert.Contains("backup kept: " + backup, log);
    }

    [Fact]
    public async Task RunnerStopsWithTheShowUnchangedWhenTheBackupCannotBeWritten()
    {
        var (library, path) = await SavedShow([Guest()]);
        var before = await File.ReadAllBytesAsync(path);
        // A directory squatting on the backup name makes the copy fail.
        var stamp = new DateTime(2026, 11, 30, 10, 0, 0);
        Directory.CreateDirectory(path + "." + TileNamesSceneMigration.BackupTag + "-20261130100000.bak");
        var log = new List<string>();
        var result = await TileNamesSceneMigrationRunner.RunAsync(library, On("s1"), Style, log.Add, stamp);
        Assert.False(result.Saved); Assert.Empty(result.MigratedSceneIds);
        Assert.Equal(before, await File.ReadAllBytesAsync(path));
        Assert.False(library.Document.NameEachTileMigrated);
        Assert.Contains(log, line => line.StartsWith("not run: the pre-migration backup could not be written", StringComparison.Ordinal));
    }

    [Fact]
    public async Task RunnerNarrowsAnUntiedRowAndListsItInTheNotice()
    {
        var (library, _) = await SavedShow([Guest(), Row("tn", GraphicsPlaylistRow.TileNames)]);
        var log = new List<string>();
        var result = await TileNamesSceneMigrationRunner.RunAsync(library, On("s1", "s2"), Style, log.Add, DateTime.Now);
        Assert.True(result.Saved);
        var tile = library.Document.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal(GraphicsSceneTies.Only, tile.SceneTies!.Mode);
        Assert.Equal(["s1", "s2"], tile.SceneTies.Scenes.Select(x => x.SceneId));
        Assert.Contains("Tile names was not tied to any scene (it entered on no cut); it is now Only in: s1, s2.", result.Notice);
        Assert.Contains(log, l => l.StartsWith(TileNamesSceneMigration.UntiedLine, StringComparison.Ordinal));
    }

    [Fact]
    public async Task RunnerNeverShowsAnythingAndLeavesSkippedScenesWithAnHonestNote()
    {
        var except = Row("tn", GraphicsPlaylistRow.TileNames, Ties("except", "s9"));
        var (library, _) = await SavedShow([Guest(), except]);
        var log = new List<string>();
        var result = await TileNamesSceneMigrationRunner.RunAsync(library, On("s1"), Style, log.Add, DateTime.Now);
        Assert.True(result.Saved); Assert.Empty(result.MigratedSceneIds);
        Assert.Contains("could not become a tie because Tile names uses All except", string.Join('\n', log));
        Assert.Contains("keeps the old name line", result.Notice);
        Assert.Equal(GraphicsSceneTies.Except, library.Document.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames).SceneTies!.Mode);
    }
}
