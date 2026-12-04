using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the Name each tile migration did: <see cref="Saved"/> (the rows and flag are on disk), the scenes whose option became a tie
/// (or is covered by the row), and the notice for Manage ("" when nothing changed). It never touches scenes or Program: turning the option
/// off is the caller's separate, guarded step (<see cref="TileNamesSceneMigration.LegacyLinesToClear"/>).</summary>
public sealed record TileNamesSceneMigrationResult(bool Saved, IReadOnlyList<string> MigratedSceneIds, string Notice);

/// <summary>P4 Task 10: the orchestration of the one-time migration, in the shape of the P2 <c>GraphicsTileNamesMigration.ApplyAsync</c>: back the
/// document up once before the first write that changes rows (a backup that cannot be written stops it, the show is unchanged), recompute from
/// the live document after the backup (an operator edit in that window is kept), then save rows and flag in ONE write.</summary>
public static class TileNamesSceneMigrationRunner
{
    public static async Task<TileNamesSceneMigrationResult> RunAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<(string SceneId, string SceneName, bool NameEachTile)> scenes,
        Func<string> defaultTileNameTemplate, Action<string> log, DateTime localNow)
    {
        var none = new TileNamesSceneMigrationResult(false, [], "");
        var first = TileNamesSceneMigration.Migrate(library.Document.Playlist, scenes, defaultTileNameTemplate);
        string? backup = null;
        if (!ReferenceEquals(first.Rows, library.Document.Playlist))
        {
            try { (backup, var created) = await library.BackupOnceAsync(TileNamesSceneMigration.BackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the pre-migration backup could not be written (" + ex.Message + "). The show is unchanged.");
                return none;
            }
        }
        var (rows, migrated, lines) = TileNamesSceneMigration.Migrate(library.Document.Playlist, scenes, defaultTileNameTemplate);
        if (!await library.SavePlaylistAsync(rows, nameEachTileMigrated: true))
        {
            log("not saved: " + library.Status);
            return new(false, [], $"Name each tile could not move to Tile names: {library.Status}");
        }
        foreach (var line in lines) log(line);
        if (lines.Count == 0) return new(true, [], "");
        var skipped = lines.Count(l => l.Contains("could not become a tie", StringComparison.Ordinal));
        var notice = migrated.Count > 0 ? $"Name each tile moved to Tile names ties for {migrated.Count} scene{(migrated.Count == 1 ? "" : "s")}." : "Name each tile could not move to Tile names.";
        if (lines.FirstOrDefault(l => l.StartsWith(TileNamesSceneMigration.UntiedLine, StringComparison.Ordinal)) is { } untied) notice += " " + untied;
        if (skipped > 0) notice += $" {skipped} scene{(skipped == 1 ? "" : "s")} keep{(skipped == 1 ? "s" : "")} the old name line because Tile names uses All except; turn Name people on screen off in Sources (formerly Name each tile) to switch it to Tile names (see launch.log).";
        if (backup is not null) notice += $" The previous show is saved as {Path.GetFileName(backup)}; CoreVideo Pro v1.2.0 and older need it to open this show. Scene options live in the app settings, which are not part of that copy.";
        return new(true, migrated, notice);
    }
}
