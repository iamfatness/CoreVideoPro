using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P2 Task 8: multi-guest shot layouts move to the Tile names row once, and every change is logged.</summary>
public sealed class GraphicsTileNamesMigrationTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-tile-names-migration-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [
        new() { TemplateId = "compact-solid", TemplateVersion = 1, Name = "compact-solid", Family = "lower-third", Runtime = "compatibility", ManifestHash = "a" },
        new() { TemplateId = "centered-title", TemplateVersion = 1, Name = "centered-title", Family = "title", Runtime = "declarative", ManifestHash = "b" }] };

    private async Task<(GraphicsWorkspaceLibrary Library, string Path)> SavedShow(IReadOnlyList<ShotLayout> layouts)
    {
        var path = Path.Combine(_directory, "graphics.json");
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => State); session.Observe(State);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        Assert.True(await library.SavePlaylistAsync(Rows(), layouts, tileNamesMigrated: false), library.Status);
        return (library, path);
    }
    private string[] Backups() => Directory.GetFiles(_directory, "graphics.json." + GraphicsTileNamesMigration.BackupTag + "-*.bak");

    // Final review I3: rolling back to v1.2.0 needs the document as it was before a tileNames row was written.
    [Fact] public async Task MigrationWritesOneTimestampedBackupThatIsByteIdenticalToThePreMigrationDocument()
    {
        var (library, path) = await SavedShow(GraphicsWorkspaceLibrary.DefaultShotLayouts());
        var before = await File.ReadAllBytesAsync(path);
        var log = new List<string>();
        var notice = await GraphicsTileNamesMigration.ApplyAsync(library, Routes, log.Add, new DateTime(2026, 11, 29, 13, 45, 7));
        var backup = Assert.Single(Backups());
        Assert.Equal("graphics.json.pre-tile-names-20261129134507.bak", Path.GetFileName(backup));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.NotEqual(before, await File.ReadAllBytesAsync(path));                       // the document itself was migrated
        Assert.Contains(library.Document.Playlist, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Contains("backup written: " + backup, log);
        Assert.StartsWith("Tile names: changed layouts Two-up, Panel. The previous show is saved as graphics.json.pre-tile-names-20261129134507.bak", notice);
        Assert.Contains("v1.2.0", notice);

        // Once: a later run (a second show load before the flag, or a retry) keeps the first copy and writes no other.
        Assert.True(await library.SavePlaylistAsync(Rows(), GraphicsWorkspaceLibrary.DefaultShotLayouts(), tileNamesMigrated: false), library.Status);
        log.Clear();
        await GraphicsTileNamesMigration.ApplyAsync(library, Routes, log.Add, new DateTime(2026, 11, 30, 9, 0, 0));
        Assert.Equal(backup, Assert.Single(Backups()));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Contains("backup kept: " + backup, log);
    }

    [Fact] public async Task AMigrationThatChangesNothingWritesNoBackup()
    {
        var (library, _) = await SavedShow([new ShotLayout { Id = "open", Name = "Open", SceneId = "intro", RowIds = ["title"] }]);
        var notice = await GraphicsTileNamesMigration.ApplyAsync(library, Routes, _ => { }, DateTime.Now);
        Assert.Equal("", notice);
        Assert.Empty(Backups());
        Assert.True(library.Document.TileNamesMigrated);   // the flag is additive: older builds ignore it
    }

    [Fact] public async Task ABackupThatCannotBeWrittenStopsTheMigration()
    {
        var (library, path) = await SavedShow(GraphicsWorkspaceLibrary.DefaultShotLayouts());
        var before = await File.ReadAllBytesAsync(path);
        // A directory squatting on the timestamped name makes File.Copy fail.
        var stamp = new DateTime(2026, 11, 29, 13, 45, 7);
        var blocker = path + "." + GraphicsTileNamesMigration.BackupTag + "-" + stamp.ToString("yyyyMMddHHmmss") + ".bak";
        Directory.CreateDirectory(blocker);
        try
        {
            var log = new List<string>();
            // The squatting directory is not a file, so the store sees no backup and tries to copy onto it.
            var notice = await GraphicsTileNamesMigration.ApplyAsync(library, Routes, log.Add, stamp);
            Assert.Equal("", notice);
            Assert.Equal(before, await File.ReadAllBytesAsync(path));
            Assert.False(library.Document.TileNamesMigrated);
            Assert.Contains(log, l => l.StartsWith("not run: the pre-migration backup could not be written", StringComparison.Ordinal));
        }
        finally { Directory.Delete(blocker); }
    }

    private static readonly Func<string, int> Routes = scene => scene switch { "interview" => 2, "panel" => 4, "intro" => 1, _ => 0 };
    private static GraphicsPlaylistRow Row(string id, string kind, string name, string template = "compact-solid") =>
        new() { Id = id, Kind = kind, Name = name, TemplateId = template, TemplateVersion = 1 };
    private static IReadOnlyList<GraphicsPlaylistRow> Rows() => [
        Row("guest", GraphicsPlaylistRow.Guest, "Guest name"), Row("title", GraphicsPlaylistRow.Title, "Show title", "centered-title"),
        Row("logo", GraphicsPlaylistRow.Logo, "Logo", "corner-logo")];

    [Fact] public void TwoUpAndPanelMoveToTileNamesAndOpenDoesNot()
    {
        var (rows, layouts, log) = GraphicsTileNamesMigration.Migrate(Rows(), GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        Assert.Equal(["tile-names"], layouts.Single(l => l.Id == "two-up").RowIds);
        Assert.Equal(["tile-names", "logo"], layouts.Single(l => l.Id == "panel").RowIds);
        Assert.Equal(["title", "logo"], layouts.Single(l => l.Id == "open").RowIds);
        var tile = Assert.Single(rows, r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal("tile-names", tile.Id); Assert.Equal("Tile names", tile.Name); Assert.True(tile.IsValid);
        Assert.Equal("compact-solid", tile.TemplateId); Assert.Equal(1, tile.TemplateVersion);
        Assert.Contains(rows, r => r.Id == "guest");
        Assert.Equal(2, log.Count(l => l.Contains("replaced by Tile names")));
        Assert.Contains("Layout 'Two-up': Guest name replaced by Tile names.", log);
    }

    [Fact] public void MigrationIsIdempotent()
    {
        var first = GraphicsTileNamesMigration.Migrate(Rows(), GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        var second = GraphicsTileNamesMigration.Migrate(first.Rows, first.Layouts, Routes);
        Assert.Empty(second.Log);
        Assert.Equal(first.Rows.Select(r => r.Id), second.Rows.Select(r => r.Id)); Assert.Equal(first.Layouts.Select(l => string.Join(",", l.RowIds)), second.Layouts.Select(l => string.Join(",", l.RowIds)));
    }

    [Fact] public void IdCollisionGetsASuffix()
    {
        var rows = Rows().Append(Row("tile-names", GraphicsPlaylistRow.Title, "Taken", "centered-title")).ToArray();
        var (migrated, _, _) = GraphicsTileNamesMigration.Migrate(rows, GraphicsWorkspaceLibrary.DefaultShotLayouts(), Routes);
        Assert.Equal("tile-names-2", migrated.Single(r => r.Kind == GraphicsPlaylistRow.TileNames).Id);
    }

    [Fact] public void OneUpLayoutWithAGuestIsKept()
    {
        var layouts = new[] { new ShotLayout { Id = "solo", Name = "Solo", SceneId = "intro", RowIds = ["guest"] } };
        var (rows, migrated, log) = GraphicsTileNamesMigration.Migrate(Rows(), layouts, Routes);
        Assert.Equal(["guest"], migrated[0].RowIds); Assert.Equal(Rows().Count, rows.Count); Assert.Empty(log);
    }

    [Fact] public void PerLayoutSettingsForTheReplacedGuestAreDroppedAndLogged()
    {
        var layouts = new[] { new ShotLayout { Id = "two-up", Name = "Two-up", SceneId = "interview", RowIds = ["guest", "logo"],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["guest"] = new() } } };
        var (_, migrated, log) = GraphicsTileNamesMigration.Migrate(Rows(), layouts, Routes);
        Assert.Empty(migrated[0].RowSettings); Assert.True(migrated[0].IsValid);
        Assert.Contains("Layout 'Two-up': per-layout settings for Guest name dropped.", log);
    }
}
