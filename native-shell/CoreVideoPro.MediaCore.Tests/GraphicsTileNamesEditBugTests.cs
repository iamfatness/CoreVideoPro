using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Owner bug 2026-11-30 on the 1.3.0 test build: "tried to edit the tiles graphics and now its broken". The builder saved the Tile
/// names row as a Title lower third (losing its plates, slot and hidden people); a later save removed the row while shot layout 'Panel' still
/// named it; nothing was logged. The fixtures below are built by hand in the shape of the owner's 19:47 and 19:49 documents.</summary>
public sealed class GraphicsTileNamesEditBugTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-tile-names-edit-bug-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static NativeGraphicsTemplate Template(string id, string family, string tileName = "", string pack = "talk-studio") => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = "declarative", TileName = tileName, ManifestHash = id.PadRight(64, '0')[..64].Replace('-', 'a'),
        Pack = new() { Id = pack, Name = pack }, Fields = [new() { Id = "name", Type = "string" }, new() { Id = "title", Type = "string" }] };

    private static readonly NativeGraphicsTemplate TileName = Template("talk-studio-tile-name", "lower-third", "full");
    private static readonly NativeGraphicsTemplate TileNameCompact = Template("talk-studio-tile-name-compact", "lower-third", "compact");
    private static readonly NativeGraphicsTemplate OtherTileName = Template("news-signal-tile-name", "lower-third", "full", "news-signal");
    private static readonly NativeGraphicsTemplate LowerThird = Template("talk-studio-lower-third", "lower-third");
    private static readonly NativeGraphicsTemplate CenteredTitle = Template("centered-title", "title", pack: "");
    private static readonly NativeGraphicsState State = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [TileName, TileNameCompact, OtherTileName, LowerThird, CenteredTitle] };

    private static readonly GraphicsSceneTies Ties = new() { Mode = GraphicsSceneTies.Only, Scenes = [new GraphicsSceneTie("panel", "Panel")] };
    private static GraphicsPlaylistRow TileRow => new() {
        Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = TileName.TemplateId, TemplateVersion = 1,
        HiddenSourceIds = ["zoom:me"], Slot = GraphicsSlots.TileNames, SceneTies = Ties };
    private static GraphicsPlaylistRow Plain(string id, string kind, string template, string name) => new() { Id = id, Kind = kind, Name = name, TemplateId = template, TemplateVersion = 1 };

    // The owner's rows (19:47): the Tile names row already saved as a Title on the tile name template, plus the other four rows.
    private static GraphicsPlaylistRow Flipped => new() {
        Id = "tile-names", Kind = GraphicsPlaylistRow.Title, Name = "Tile names", TemplateId = TileName.TemplateId, TemplateVersion = 1,
        Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["name"] = JsonSerializer.SerializeToElement("Example guest"), ["title"] = JsonSerializer.SerializeToElement("") },
        Placement = new NativeGraphicsPlacement { Anchor = "lower-left", X = 96, Y = -54, Scale = 1 } };
    private static GraphicsPlaylistRow[] OtherRows => [
        Plain("title", GraphicsPlaylistRow.Title, "centered-title", "Show title") with { Hotkey = "F2" },
        Plain("news-signal-anchor", GraphicsPlaylistRow.Guest, LowerThird.TemplateId, "Talk Studio lower third") with { Hotkey = "F9", FollowSources = true }];
    private static ShotLayout[] OwnerLayouts => [
        new() { Id = "panel", Name = "Panel", SceneId = "panel", RowIds = ["tile-names", "logo"] },
        new() { Id = "clean", Name = "Clean", SceneId = "", RowIds = [], PlayOutOthers = true }];

    private async Task<(GraphicsWorkspaceLibrary Library, List<string> Log, string Path)> Show(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, bool flags = true)
    {
        var path = Path.Combine(_directory, "default.json");
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Reason = "declined" }), () => State); session.Observe(State);
        // The show is written as an older build left it on disk (a store of its own), then loaded by the library under test.
        Directory.CreateDirectory(_directory);
        await new GraphicsDocumentStore(path).SaveAsync(new GraphicsShowDocument { Playlist = rows, ShotLayouts = layouts, TileNamesMigrated = flags, NameEachTileMigrated = flags });
        var log = new List<string>();
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(path), session) { Log = log.Add };
        await library.LoadAsync();
        return (library, log, path);
    }

    private static NativeGraphicsDraft Draft(NativeGraphicsTemplate t) =>
        new(t.TemplateId, t.TemplateVersion, JsonSerializer.SerializeToElement(new { name = "Example guest", title = "" }), new LowerThirdAppearance { AccentColor = "#112233" }, new());

    // ---- 1. Every edit path keeps a Tile names row a Tile names row ------------------------------------------------------------

    [Fact] public void BuilderSaveOfTheTileNamesRowKeepsItsKindHiddenPeopleSlotAndTies()
    {
        var existing = TileRow;
        // The builder opens the row as a lower third with Follow off (it does not follow Sources): this is what turned it into a Title.
        var row = GraphicsBuilder.RowFrom(GraphicsBuilder.KindOf(existing, State), TileName, Draft(TileName), "Tile names", "", 8000, false, [existing], existing);
        Assert.Equal(GraphicsPlaylistRow.TileNames, row.Kind);
        Assert.Equal("tile-names", row.Id);
        Assert.Equal(["zoom:me"], row.HiddenSourceIds);
        Assert.Equal(GraphicsSlots.TileNames, row.Slot);
        Assert.Same(Ties, row.SceneTies);
        Assert.False(row.FollowSources);
        Assert.Empty(row.Variants);
        Assert.True(row.IsValid);

        // Follow on and a names list typed in the builder still cannot make it a Guest row.
        var followed = GraphicsBuilder.RowFrom(GraphicsBuilder.Kind("lower-third")!, TileName, Draft(TileName), "Tile names", "", 0, true, [existing], existing,
            variants: [new GraphicsPlaylistVariant { Id = "ada", Name = "Ada" }]);
        Assert.Equal(GraphicsPlaylistRow.TileNames, followed.Kind);
        Assert.Empty(followed.Variants);
        Assert.True(followed.IsValid);
    }

    [Fact] public void ATileNamesRowOnlyTakesAFullTileNameStyle()
    {
        Assert.Null(GraphicsTileNamesEdits.TemplateRefusal(TileRow, TileName));
        Assert.Null(GraphicsTileNamesEdits.TemplateRefusal(TileRow, OtherTileName));
        Assert.Equal("Tile names: " + GraphicsTileNamesEdits.WrongStyle, GraphicsTileNamesEdits.TemplateRefusal(TileRow, LowerThird));
        Assert.NotNull(GraphicsTileNamesEdits.TemplateRefusal(TileRow, TileNameCompact));   // the compact plate is the pack's, never chosen
        Assert.NotNull(GraphicsTileNamesEdits.TemplateRefusal(TileRow, CenteredTitle));
        // Any other row may take any look.
        Assert.Null(GraphicsTileNamesEdits.TemplateRefusal(Plain("t", GraphicsPlaylistRow.Title, "x", "T"), LowerThird));
        Assert.Null(GraphicsTileNamesEdits.TemplateRefusal(null, LowerThird));
        // An older catalog that does not describe tileName: the pack id pattern decides; a design never counts.
        Assert.True(GraphicsTileNamesEdits.IsFullTileNameTemplate(TileName with { TileName = "" }));
        Assert.False(GraphicsTileNamesEdits.IsFullTileNameTemplate("design-tile-name-abc123", null));
        Assert.True(GraphicsTileNamesEdits.IsTileNameTemplate("minimal-line-tile-name-compact", null));
    }

    [Fact] public async Task ThePlaylistSaveRefusesAKindFlipOfTheTileNamesRowFromAnyPath()
    {
        var (library, log, path) = await Show([TileRow, .. OtherRows], OwnerLayouts);
        var before = await File.ReadAllBytesAsync(path);
        // Exactly the 19:47 row: what the builder used to save.
        var flipped = Flipped;
        Assert.False(await library.SavePlaylistAsync([flipped, .. OtherRows]));
        Assert.Equal("Tile names is the Tile names row; it cannot be saved as a Title graphic. Previous playlist retained.", library.Status);
        Assert.Equal(before, await File.ReadAllBytesAsync(path));
        Assert.Equal(GraphicsPlaylistRow.TileNames, library.Document.Playlist.Single(r => r.Id == "tile-names").Kind);
        Assert.Empty(log);
    }

    [Fact] public async Task ThePlaylistSaveRefusesANonTileNameStyleOnTheTileNamesRowAndAcceptsAnotherTileNameStyle()
    {
        var (library, _, _) = await Show([TileRow, .. OtherRows], OwnerLayouts);
        Assert.False(await library.SavePlaylistAsync([TileRow with { TemplateId = LowerThird.TemplateId }, .. OtherRows]));
        Assert.Equal("Tile names: " + GraphicsTileNamesEdits.WrongStyle + " Previous playlist retained.", library.Status);
        Assert.True(await library.SavePlaylistAsync([TileRow with { TemplateId = OtherTileName.TemplateId }, .. OtherRows]), library.Status);
        // An unchanged template (a P2-migrated row kept its guest row's look) still saves: only a change is judged.
        var (migrated, _, _) = await Show([TileRow with { TemplateId = LowerThird.TemplateId }, .. OtherRows], OwnerLayouts);
        Assert.True(await migrated.SavePlaylistAsync([TileRow with { TemplateId = LowerThird.TemplateId, Name = "Names" }, .. OtherRows]), migrated.Status);
    }

    [Fact] public void TheDesignRePinKeepsATileNamesRowAndRailFieldEditsKeepIt()
    {
        var design = new GraphicsDesign("d1", "Plates", "lower-third", "design-plates-a1b2c3", 1, JsonSerializer.SerializeToElement(new { }), [], DateTimeOffset.UnixEpoch);
        var template = LowerThird with { TemplateId = design.TemplateId };
        var row = GraphicsDesignWorkflow.PlaylistRow(design, template, Draft(template), [TileRow], TileRow);
        Assert.Equal(GraphicsPlaylistRow.TileNames, row.Kind);
        Assert.Equal(["zoom:me"], row.HiddenSourceIds);
        // ...and the workflow refuses the re-pin itself, because a design is not a tile name style.
        Assert.NotNull(GraphicsTileNamesEdits.TemplateRefusal(TileRow, template));

        var edited = GraphicsRowFields.WithText(TileRow, "title", "Panel");
        Assert.Equal((GraphicsPlaylistRow.TileNames, GraphicsSlots.TileNames), (edited.Kind, edited.Slot));
        Assert.Equal(["zoom:me"], edited.HiddenSourceIds);
    }

    [Fact] public void DuplicateIsRefusedForTheTileNamesRowWithTheReason()
    {
        Assert.Equal("Tile names: " + GraphicsTileNamesEdits.OneRow, GraphicsTileNamesEdits.DuplicateRefusal(TileRow));
        Assert.Null(GraphicsTileNamesEdits.DuplicateRefusal(OtherRows[0]));
    }

    // ---- 2. The 19:47 -> 19:49 disappearance ---------------------------------------------------------------------------------

    [Fact] public async Task FromThe1947StateOrdinaryEditsNeverDropTheRow()
    {
        var (library, log, _) = await Show([.. OtherRows, Flipped], OwnerLayouts);
        // A rail field edit, a slot save, a ties save and a reorder: the row stays.
        Assert.True(await library.SavePlaylistAsync(library.Document.Playlist.Select(r => r.Id == "title" ? GraphicsRowFields.WithText(r, "heading", "Hello") : r).ToArray()), library.Status);
        Assert.True(await library.SaveRowSlotAsync("title", null, true), library.Status);
        Assert.True(await library.SaveRowTiesAsync("title", null), library.Status);
        Assert.True(await library.SavePlaylistAsync([.. library.Document.Playlist.Reverse()]), library.Status);
        Assert.Contains(library.Document.Playlist, r => r.Id == "tile-names");
        Assert.Equal(["tile-names", "logo"], library.Document.ShotLayouts[0].RowIds);
        Assert.Empty(log);
    }

    [Fact] public async Task RemovingTheRowIsLoggedAndTakesItOutOfEveryLayoutInTheSameWrite()
    {
        var (library, log, path) = await Show([.. OtherRows, Flipped], OwnerLayouts);
        Assert.True(await library.RemovePlaylistRowAsync("tile-names"), library.Status);
        Assert.Equal("Removed Tile names and took it out of shot layout Panel. Program and Preview are unchanged.", library.Status);
        Assert.DoesNotContain(library.Document.Playlist, r => r.Id == "tile-names");
        Assert.Equal(["logo"], library.Document.ShotLayouts[0].RowIds);   // 'logo' was already missing in the owner's show and stays flagged
        Assert.Contains("graphics: playlist: removed row 'Tile names' (tile-names, Title).", log);
        Assert.Contains("graphics: playlist: shot layout 'Panel' no longer names Tile names (tile-names) (the graphic was removed).", log);
        // On disk too: one write carried both.
        var saved = await new GraphicsDocumentStore(path).LoadAsync();
        Assert.Equal(["logo"], saved.Document.ShotLayouts[0].RowIds);
    }

    [Fact] public async Task AnyPlaylistSaveThatDropsARowLogsItAndNeverLeavesALayoutDangling()
    {
        var (library, log, _) = await Show([.. OtherRows, Flipped], OwnerLayouts);
        // The 19:49 write: the same playlist without the row (whatever path built it).
        Assert.True(await library.SavePlaylistAsync(OtherRows), library.Status);
        Assert.Contains(log, l => l.StartsWith("graphics: playlist: removed row 'Tile names' (tile-names", StringComparison.Ordinal));
        Assert.DoesNotContain("tile-names", library.Document.ShotLayouts[0].RowIds);
        // A caller that passes layouts naming a missing row is logged as leaving it dangling.
        log.Clear();
        Assert.True(await library.SavePlaylistAsync(OtherRows, [OwnerLayouts[0]]), library.Status);
        Assert.Contains("graphics: playlist: shot layout 'Panel' names graphics that are not in the playlist: Tile names (tile-names). Cue and Take refuse it until it is edited.", log);
    }

    // ---- 3. Dangling layout references --------------------------------------------------------------------------------------

    [Fact] public async Task The1949StateSaysWhichGraphicsAreMissingAndEditingTheBrokenLayoutClearsIt()
    {
        var (library, _, _) = await Show(OtherRows, OwnerLayouts);   // 19:49: the row gone, Panel naming tile-names and logo
        // The shared Mac/Windows rule stays: a layout save names the missing rows (Manage says which layout holds them).
        Assert.False(await library.SaveShotLayoutsAsync([OwnerLayouts[0], OwnerLayouts[1] with { Hotkey = "Shift+F11" }]));
        Assert.Equal("Shot layouts name graphics that are no longer in the playlist: 'Panel' names tile-names, logo. Open each named layout in Edit layouts and remove or replace the missing graphics, then save again. Previous layouts retained.", library.Status);
        // The layout editor only lists rows that exist, so saving Panel from it drops the missing ids, and then everything saves.
        Assert.True(await library.SaveShotLayoutsAsync([OwnerLayouts[0] with { RowIds = [] }, OwnerLayouts[1] with { Hotkey = "Shift+F11" }]), library.Status);
    }

    [Fact] public void CueAndManageNameTheMissingGraphicsAndOfferRecreateOnlyForTileNames()
    {
        var rows = OtherRows;
        Assert.Equal("Panel: these graphics are no longer in the playlist: Tile names (tile-names), logo. Edit the layout, or use Recreate Tile names in Graphics → Manage.",
            GraphicsLayoutReferences.CueRefusal(OwnerLayouts[0], rows));
        Assert.Null(GraphicsLayoutReferences.CueRefusal(OwnerLayouts[1], rows));
        Assert.Equal("Panel: this graphic is no longer in the playlist: logo. Edit the layout.",
            GraphicsLayoutReferences.CueRefusal(OwnerLayouts[0] with { RowIds = ["logo"] }, rows));
        Assert.StartsWith("Shot layouts name graphics that are no longer in the playlist: Panel names Tile names (tile-names), logo.", GraphicsLayoutReferences.ManageNotice(rows, OwnerLayouts));
        Assert.Contains("Recreate Tile names", GraphicsLayoutReferences.ManageNotice(rows, OwnerLayouts));
        Assert.Equal("tile-names", GraphicsLayoutReferences.RecreateCandidate(rows, OwnerLayouts));
        Assert.Null(GraphicsLayoutReferences.RecreateCandidate([.. rows, TileRow with { Id = "plates" }], OwnerLayouts));   // one per show
        Assert.Equal("", GraphicsLayoutReferences.ManageNotice([.. rows, TileRow, Plain("logo", GraphicsPlaylistRow.Logo, "corner-logo", "Logo")], OwnerLayouts));
    }

    [Fact] public async Task CueAndTakeOfALayoutNamingAMissingGraphicAreRefusedBeforeAnySideEffect()
    {
        var (library, _, _) = await Show(OtherRows, OwnerLayouts);
        var commands = new List<string>();
        var service = new GraphicsPlayoutService(library, (action, _, _) => { commands.Add(action); return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true }); }, () => State, (_, _) => Task.CompletedTask, slotsEnabled: true);
        var expected = GraphicsLayoutReferences.CueRefusal(OwnerLayouts[0], OtherRows);
        Assert.Equal(expected, service.LayoutBlockedReason(OwnerLayouts[0]));
        var scenes = 0;
        var cued = await service.CueLayoutAsync("panel", (_, _) => { scenes++; return Task.FromResult(true); }, null);
        Assert.False(cued.Accepted);
        Assert.Equal(expected, cued.Reason);
        var taken = await service.CueAndTakeLayoutAsync("panel", (_, _) => { scenes++; return Task.FromResult(true); }, null, null, _ => Task.FromResult<string?>(null));
        Assert.False(taken.Accepted);
        Assert.Equal(0, scenes);
        Assert.Empty(commands);
    }

    [Fact] public async Task RecreateTileNamesIsAnExplicitActionThatAddsAProperRowUnderTheLayoutsId()
    {
        var (library, log, _) = await Show(OtherRows, OwnerLayouts);
        Assert.True(await library.RecreateTileNamesRowAsync(TileName.TemplateId, 1), library.Status);
        var row = library.Document.Playlist.Single(r => r.Id == "tile-names");
        Assert.Equal((GraphicsPlaylistRow.TileNames, "Tile names", TileName.TemplateId), (row.Kind, row.Name, row.TemplateId));
        Assert.Null(row.SceneTies);   // enters on no cut: nothing goes to air by itself
        Assert.Equal("Recreated Tile names for shot layout Panel. Nothing was shown; Program is unchanged.", library.Status);
        Assert.Contains(log, l => l.StartsWith("graphics: playlist: recreated Tile names (tile-names", StringComparison.Ordinal));
        Assert.False(await library.RecreateTileNamesRowAsync(TileName.TemplateId, 1));
        Assert.Equal("There is already a Tile names row.", library.Status);
    }

    // Review I3: the layout editor says what is missing before Save, and Save says what it removed.
    [Fact] public void TheLayoutEditorNamesMissingGraphicsBeforeSaveAndSaySWhatSaveRemoved()
    {
        Assert.Equal("No longer in the playlist: Tile names (tile-names), logo. Save removes them from this layout; tick another graphic to replace them.",
            GraphicsLayoutReferences.EditorNote(OwnerLayouts[0], OtherRows));
        Assert.Equal("No longer in the playlist: logo. Save removes it from this layout; tick another graphic to replace it.",
            GraphicsLayoutReferences.EditorNote(OwnerLayouts[0], [.. OtherRows, TileRow]));
        Assert.Equal("", GraphicsLayoutReferences.EditorNote(OwnerLayouts[1], OtherRows));
        Assert.Equal("", GraphicsLayoutReferences.EditorNote(null, OtherRows));
        Assert.Equal("Saved Panel; removed logo (no longer in the playlist). Program and Preview are unchanged.",
            GraphicsLayoutReferences.SavedNote(OwnerLayouts[0], OwnerLayouts[0] with { RowIds = ["tile-names"] }, [.. OtherRows, TileRow]));
        Assert.Equal("", GraphicsLayoutReferences.SavedNote(OwnerLayouts[1], OwnerLayouts[1], OtherRows));
        Assert.Null(GraphicsLayoutReferences.SaveRefusal(OwnerLayouts, [.. OtherRows, TileRow, Plain("logo", GraphicsPlaylistRow.Logo, "corner-logo", "Logo")]));
    }

    // ---- 4. The startup repair ----------------------------------------------------------------------------------------------

    private static (string, int) Default() => (TileName.TemplateId, 1);

    [Fact] public void RepairRestoresThe1947RowToTileNamesKeepingItsId()
    {
        var result = GraphicsTileNamesRepair.Repair([.. OtherRows, Flipped], OwnerLayouts, State.Templates, Default, _ => false);
        var row = result.Rows.Single(r => r.Id == "tile-names");
        Assert.Equal(GraphicsPlaylistRow.TileNames, row.Kind);
        Assert.Equal((TileName.TemplateId, "Tile names"), (row.TemplateId, row.Name));
        Assert.True(row.IsValid);
        Assert.Equal(3, result.Rows.Count);   // nothing recreated: the restored row is the one Panel names
        Assert.Contains("Row 'Tile names' (tile-names) uses the tile name style talk-studio-tile-name but was saved as a Title; restored to Tile names.", result.Log);
        Assert.False(result.Deferred);
        Assert.Equal(["title", "news-signal-anchor"], result.Rows.Take(2).Select(r => r.Id));
    }

    // Review I2: an operator may put a Title or Guest row on a tile name style on purpose; only a tile-names* row is repaired.
    [Fact] public void RepairNeverTouchesADeliberateRowOnATileNameStyle()
    {
        var deliberate = Flipped with { Id = "host-plate", Name = "Host plate", Hotkey = "F5" };
        var guest = Flipped with { Id = "guest-plate", Name = "Guest plate", Kind = GraphicsPlaylistRow.Guest, FollowSources = true };
        var result = GraphicsTileNamesRepair.Repair([.. OtherRows, deliberate, guest], [OwnerLayouts[1]], State.Templates, Default, _ => false);
        Assert.Empty(result.Log);
        var kept = result.Rows.Single(r => r.Id == "host-plate");
        Assert.Same(deliberate, kept);   // not rebuilt: kind, fields, placement and hotkey exactly as the operator left them
        Assert.Equal("Example guest", kept.Fields["name"].GetString());
        Assert.Equal(GraphicsPlaylistRow.Guest, result.Rows.Single(r => r.Id == "guest-plate").Kind);
    }

    // Review I1: the repair starts strictly after the P2 and P4 migrations have finished, never beside them.
    [Theory]
    [InlineData(false, true, true, true, false, 5, 1, true, false, true)]    // P4 started (flag false) and still running: wait
    [InlineData(false, true, true, true, true, 5, 1, true, false, false)]    // P4 finished: run
    [InlineData(false, true, true, false, true, 5, 1, true, false, false)]   // P4 flag already set at launch (never started): run
    [InlineData(false, true, true, false, false, 5, 1, true, false, true)]   // P4 not attempted yet: wait
    [InlineData(true, true, true, true, true, 5, 1, true, false, true)]      // P2 running: wait
    [InlineData(false, false, false, true, true, 5, 1, true, false, true)]   // P2 about to run on a show with rows and layouts: wait
    [InlineData(false, false, false, true, true, 5, 0, true, false, false)]  // P2 has nothing to judge (no layouts): run
    [InlineData(false, true, true, true, true, 5, 1, false, false, true)]    // catalog unknown: wait
    [InlineData(false, true, true, true, true, 5, 1, true, true, true)]      // a save in progress: wait
    public void TheRepairWaitsForBothMigrationsToFinish(bool p2Running, bool p2Attempted, bool p2Flag, bool p4FlagIsFalseMeansStarted, bool p4Finished,
        int playlist, int layouts, bool catalog, bool busy, bool waits)
    {
        // p4FlagIsFalseMeansStarted: true = the P4 flag is false on disk (its task decides), false = the flag was set before this launch
        // when p4Finished is true, or P4 has not run at all when p4Finished is false.
        var p4Flag = !p4FlagIsFalseMeansStarted && p4Finished;
        var finished = p4FlagIsFalseMeansStarted && p4Finished;
        Assert.Equal(waits, GraphicsTileNamesRepair.Waits(p2Running, p2Attempted, p2Flag, p4Flag, finished, playlist, layouts, catalog, busy));
    }

    [Fact] public async Task TheRepairRereadsTheDocumentAfterThePriorMigrationSaved()
    {
        // The P4 migration (or the operator) saved ties onto the show between the repair's plan and its write: the repair keeps them.
        var (library, _, _) = await Show([.. OtherRows, Flipped], OwnerLayouts);
        var p4Ties = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new GraphicsSceneTie("tiles", "Tiles")] };
        Assert.True(await library.SavePlaylistAsync([.. library.Document.Playlist.Select(r => r.Id == "title" ? r with { SceneTies = p4Ties } : r)]), library.Status);
        await GraphicsTileNamesRepair.ApplyAsync(library, State.Templates, Default, _ => false, _ => { }, DateTime.Now);
        Assert.Same(p4Ties, library.Document.Playlist.Single(r => r.Id == "title").SceneTies);
        Assert.Equal(GraphicsPlaylistRow.TileNames, library.Document.Playlist.Single(r => r.Id == "tile-names").Kind);
    }

    [Fact] public void RepairRecreatesTheTileNamesRowThe1949LayoutStillNames()
    {
        var result = GraphicsTileNamesRepair.Repair(OtherRows, OwnerLayouts, State.Templates, Default, _ => false);
        var row = result.Rows.Single(r => r.Id == "tile-names");
        Assert.Equal((GraphicsPlaylistRow.TileNames, TileName.TemplateId, 1), (row.Kind, row.TemplateId, row.TemplateVersion));
        Assert.Contains(result.Log, l => l.StartsWith("Shot layout Panel named Tile names (tile-names) but the show had no Tile names row; recreated it", StringComparison.Ordinal));
    }

    [Fact] public void RepairLeavesAHealthyShowAloneAndNeverMakesASecondTileNamesRowOrTouchesAnOnAirRow()
    {
        var healthy = GraphicsTileNamesRepair.Repair([.. OtherRows, TileRow], OwnerLayouts, State.Templates, Default, _ => false);
        Assert.Empty(healthy.Log);
        // A Title on a tile name style beside a real Tile names row stays as it is (one per show).
        var both = GraphicsTileNamesRepair.Repair([TileRow, Flipped with { Id = "names-copy" }], [], State.Templates, Default, _ => false);
        Assert.Empty(both.Log);   // the show has its Tile names row, so nothing is judged broken
        var onAir = GraphicsTileNamesRepair.Repair([.. OtherRows, Flipped], OwnerLayouts, State.Templates, Default, id => id == "tile-names");
        Assert.True(onAir.Deferred);
        Assert.Equal(GraphicsPlaylistRow.Title, onAir.Rows.Single(r => r.Id == "tile-names").Kind);
    }

    [Fact] public async Task StartupRepairBacksUpOnceSavesWithItsFlagLogsEveryLineAndRunsOnce()
    {
        var (library, log, path) = await Show([.. OtherRows, Flipped], OwnerLayouts);
        var before = await File.ReadAllBytesAsync(path);
        var lines = new List<string>();
        var notice = await GraphicsTileNamesRepair.ApplyAsync(library, State.Templates, Default, _ => false, lines.Add, new DateTime(2026, 11, 30, 20, 1, 2));
        var backup = Assert.Single(Directory.GetFiles(_directory, "default.json." + GraphicsTileNamesRepair.BackupTag + "-*.bak"));
        Assert.Equal("default.json.tile-names-repair-20261130200102.bak", Path.GetFileName(backup));
        Assert.Equal(before, await File.ReadAllBytesAsync(backup));
        Assert.Contains("backup written: " + backup, lines);
        Assert.Contains(lines, l => l.Contains("restored to Tile names", StringComparison.Ordinal));
        Assert.StartsWith("Tile names repaired: Row 'Tile names' (tile-names)", notice);
        Assert.EndsWith("The show as it was is saved as default.json.tile-names-repair-20261130200102.bak.", notice);
        Assert.True(library.Document.TileNamesRepaired);
        Assert.Equal(GraphicsPlaylistRow.TileNames, library.Document.Playlist.Single(r => r.Id == "tile-names").Kind);
        Assert.Contains("graphics: playlist: row 'Tile names' (tile-names) changed from Title to Tile names.", log);
        // The repair never touches the other flags or layouts.
        Assert.Equal(OwnerLayouts[0].RowIds, library.Document.ShotLayouts[0].RowIds);
        Assert.True(library.Document.TileNamesMigrated && library.Document.NameEachTileMigrated);

        // A second run (a later launch) changes nothing and writes nothing.
        var afterFirst = await File.ReadAllBytesAsync(path);
        lines.Clear();
        Assert.Equal("", await GraphicsTileNamesRepair.ApplyAsync(library, State.Templates, Default, _ => false, lines.Add, DateTime.Now));
        Assert.Equal(afterFirst, await File.ReadAllBytesAsync(path));
    }

    [Fact] public async Task StartupRepairOfThe1949DocumentRecreatesTheRowAndAHealthyShowOnlyGetsItsFlag()
    {
        var (broken, _, _) = await Show(OtherRows, OwnerLayouts);
        var notice = await GraphicsTileNamesRepair.ApplyAsync(broken, State.Templates, Default, _ => false, _ => { }, DateTime.Now);
        Assert.Contains("recreated it on talk-studio-tile-name", notice);
        Assert.Equal(GraphicsPlaylistRow.TileNames, broken.Document.Playlist.Single(r => r.Id == "tile-names").Kind);

        Directory.Delete(_directory, true);
        var (healthy, _, _) = await Show([.. OtherRows, TileRow], OwnerLayouts);
        Assert.Equal("", await GraphicsTileNamesRepair.ApplyAsync(healthy, State.Templates, Default, _ => false, _ => { }, DateTime.Now));
        Assert.Empty(Directory.GetFiles(_directory, "*." + GraphicsTileNamesRepair.BackupTag + "-*.bak"));
        Assert.True(healthy.Document.TileNamesRepaired);
    }

    [Fact] public async Task AnOnAirRowDefersTheRepairAndLeavesTheFlagForTheNextLaunch()
    {
        var (library, _, _) = await Show([.. OtherRows, Flipped], OwnerLayouts);
        var lines = new List<string>();
        Assert.Equal("", await GraphicsTileNamesRepair.ApplyAsync(library, State.Templates, Default, id => id == "tile-names", lines.Add, DateTime.Now));
        Assert.False(library.Document.TileNamesRepaired);
        Assert.Equal(GraphicsPlaylistRow.Title, library.Document.Playlist.Single(r => r.Id == "tile-names").Kind);
        Assert.Contains(lines, l => l.Contains("waits for the next launch", StringComparison.Ordinal));
    }
}
