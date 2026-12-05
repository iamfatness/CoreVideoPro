using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Review fix round 1, Important 2 (Tile names look editor): a Tile names row saved by an earlier 1.3.0 test build can carry a frame
/// placement (x 96, y -54 from the safe-area snap). The core reads a plate's x / y as insets inside the tile, so those plates sat 96 px in while
/// the editor showed "Bottom left / M". Now the plate placement sent to the core is always the normalized one, and a one-time startup step
/// rewrites the stored row (backed up, logged, never while the row is on air or cued: it then waits for the next launch).</summary>
public sealed class GraphicsTileNamesPlacementMigrationTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-tile-names-placement-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static NativeGraphicsTemplate Template(string id, string tileName, NativeGraphicsPlacement? placement) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = "declarative", TileName = tileName, ManifestHash = new string('a', 64),
        Pack = new() { Id = "talk-studio", Name = "Talk" }, DefaultPlacement = placement, Fields = [new() { Id = "name", Type = "string" }] };
    private static readonly NativeGraphicsPlacement PackDefault = new() { Anchor = "lower-left", X = 16, Y = -16, Scale = 1 };
    private static readonly NativeGraphicsTemplate Full = Template("talk-studio-tile-name", "full", PackDefault);
    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [Full, Template("talk-studio-tile-name-compact", "compact", PackDefault)] };
    private static readonly NativeGraphicsPlacement Legacy = new() { Anchor = "lower-left", X = 96, Y = -54, Scale = 1 };

    private static GraphicsPlaylistRow TileRow(NativeGraphicsPlacement? placement) => new() {
        Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = Full.TemplateId, TemplateVersion = 1, Placement = placement };
    private static readonly GraphicsPlaylistRow Strap = new() { Id = "strap", Kind = GraphicsPlaylistRow.Title, Name = "Strap", TemplateId = Full.TemplateId, TemplateVersion = 1, Placement = Legacy };

    [Fact] public void ALegacyFramePlacementIsRewrittenAsThePlatePlacementTheEditorShows()
    {
        var result = GraphicsTileNamesRepair.NormalizePlacement([Strap, TileRow(Legacy)], State.Templates, _ => false);
        Assert.False(result.Deferred);
        // lower-left, size M, 16 px in = the pack default: stored as no override.
        Assert.Null(result.Rows.Single(r => r.Id == "tile-names").Placement);
        Assert.Same(Strap, result.Rows.Single(r => r.Id == "strap"));    // only the Tile names row is a plate
        var line = Assert.Single(result.Log);
        Assert.Contains("96 px in", line);
        Assert.Contains("Bottom left, size M", line);
        // A non-default legacy place keeps its corner and nearest size.
        var topRight = GraphicsTileNamesRepair.NormalizePlacement([TileRow(new() { Anchor = "upper-right", X = -120, Y = 80, Scale = 1.2 })], State.Templates, _ => false);
        Assert.Equal(GraphicsTileNamesLook.Placement("upper-right", 1.15), Assert.Single(topRight.Rows).Placement);
    }

    [Fact] public void AHealthyRowIsLeftAloneAndARowOnAirWaitsForTheNextLaunch()
    {
        var healthy = new[] { TileRow(null), Strap };
        var clean = GraphicsTileNamesRepair.NormalizePlacement(healthy, State.Templates, _ => true);
        Assert.Same(healthy, clean.Rows); Assert.Empty(clean.Log); Assert.False(clean.Deferred);
        var normalized = GraphicsTileNamesRepair.NormalizePlacement([TileRow(GraphicsTileNamesLook.Placement("upper-left", .85))], State.Templates, _ => false);
        Assert.Empty(normalized.Log);
        var onAir = GraphicsTileNamesRepair.NormalizePlacement([TileRow(Legacy)], State.Templates, id => id == "tile-names");
        Assert.True(onAir.Deferred);
        Assert.Equal(Legacy, Assert.Single(onAir.Rows).Placement);
        Assert.Contains("on air or cued", Assert.Single(onAir.Log));
    }

    [Fact] public async Task TheStartupStepBacksUpOnceSavesTheRowAndItsFlagInOneWriteAndRunsOnce()
    {
        var path = Path.Combine(_directory, "default.json");
        Directory.CreateDirectory(_directory);
        await new GraphicsDocumentStore(path).SaveAsync(new GraphicsShowDocument { Playlist = [TileRow(Legacy)], TileNamesMigrated = true, NameEachTileMigrated = true, TileNamesRepaired = true });
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => State); session.Observe(State);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        await library.LoadAsync();
        var before = await File.ReadAllBytesAsync(path);
        var lines = new List<string>();
        Assert.True(await GraphicsTileNamesRepair.ApplyPlacementAsync(library, State.Templates, _ => false, lines.Add, new DateTime(2026, 11, 30, 21, 0, 0)));
        var backup = Assert.Single(Directory.GetFiles(_directory, "default.json." + GraphicsTileNamesRepair.PlacementBackupTag + "-*.bak"));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Contains("backup written: " + backup, lines);
        Assert.Contains(lines, l => l.Contains("96 px in", StringComparison.Ordinal));
        Assert.True(library.Document.TileNamesPlacementNormalized);
        Assert.Null(library.Document.Playlist.Single().Placement);
        Assert.True(library.Document.TileNamesRepaired && library.Document.TileNamesMigrated);
        // Once: a later launch writes nothing.
        var afterFirst = await File.ReadAllBytesAsync(path);
        Assert.True(await GraphicsTileNamesRepair.ApplyPlacementAsync(library, State.Templates, _ => false, _ => { }, DateTime.Now));
        Assert.Equal(afterFirst, await File.ReadAllBytesAsync(path));

        // On air: nothing is written and the flag stays false, so the next launch tries again.
        await new GraphicsDocumentStore(path).SaveAsync(new GraphicsShowDocument { Playlist = [TileRow(Legacy)], TileNamesMigrated = true, NameEachTileMigrated = true, TileNamesRepaired = true });
        var again = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session);
        await again.LoadAsync();
        Assert.False(await GraphicsTileNamesRepair.ApplyPlacementAsync(again, State.Templates, _ => true, _ => { }, DateTime.Now));
        Assert.False(again.Document.TileNamesPlacementNormalized);
        Assert.Equal(Legacy, again.Document.Playlist.Single().Placement);
    }
}
