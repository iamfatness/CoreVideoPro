using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Owner requirement for 1.3.0 (2026-11-30): "I need to be able to edit tile names and the look of those." Editing the Tile names
/// row opens a Tile names editor that offers only tile name looks (one per style pack) and only the controls a plate honours: colours by
/// role, position inside the tile, size, and motion. Nothing is refused after the fact.</summary>
public sealed class GraphicsTileNamesLookTests
{
    private static readonly string[] Packs = ["news-signal", "sports-arena", "worship-grace", "corporate-clarity", "esports-neon", "talk-studio", "minimal-line", "studio-hour"];
    private static readonly string[] Genres = ["news", "sports", "worship", "corporate", "esports", "talk", "minimal", "studio"];

    private static NativeGraphicsTemplate Template(string id, string pack, string genre, string tileName = "", params string[] fields) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = "declarative", TileName = tileName,
        Pack = pack.Length == 0 ? null : new() { Id = pack, Name = pack, Genre = genre },
        Fields = (fields.Length == 0 ? ["name", "title"] : fields).Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string" }).ToArray() };

    /// <summary>Every pack ships a two-line lower third, a full tile name look and its compact pair; one classic look too.</summary>
    private static NativeGraphicsState Catalog() => new() {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = [
            .. Packs.SelectMany((p, i) => new[] {
                Template(p + "-lower-third", p, Genres[i]),
                Template(p + "-tile-name", p, Genres[i], "full"),
                Template(p + "-tile-name-compact", p, Genres[i], "compact", "name") }),
            Template("broadcast", "", "") ] };

    private static readonly GraphicsSceneTies Ties = new() { Mode = GraphicsSceneTies.Only, Scenes = [new GraphicsSceneTie("panel", "Panel")] };
    private static GraphicsPlaylistRow TileRow => new() {
        Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "talk-studio-tile-name", TemplateVersion = 1, Hotkey = "F7",
        HiddenSourceIds = ["zoom:me"], Slot = GraphicsSlots.TileNames, SceneTies = Ties };

    private static NativeGraphicsDraft Draft(NativeGraphicsTemplate t, NativeGraphicsPlacement? placement = null, IReadOnlyDictionary<string, string>? overrides = null) =>
        new(t.TemplateId, t.TemplateVersion, JsonSerializer.SerializeToElement(new { name = "Ada Otieno", title = "Host" }), new LowerThirdAppearance(), new(), placement) {
            BrandOverrides = overrides };

    // ---- 1. The picker lists only tile name looks ---------------------------------------------------------------------------------

    [Fact] public void TheTileNamesRowOpensTheTileNamesEditorWhichListsOnlyTileNameLooksOnePerPack()
    {
        var state = Catalog();
        var kind = GraphicsBuilder.KindOf(TileRow, state);
        Assert.Same(GraphicsBuilder.TileNamesKind, kind);
        Assert.Equal(GraphicsPlaylistRow.TileNames, kind.RowKind);
        Assert.DoesNotContain(kind, GraphicsBuilder.Kinds); // never offered as a new graphic: there is one Tile names row
        Assert.Same(kind, GraphicsBuilder.Kind(kind.Id));

        var looks = GraphicsBuilder.TemplatesFor(kind, state);
        Assert.Equal(Packs.Length, looks.Count); // one look per pack (the seven launch packs and Studio Hour)
        Assert.All(looks, t => Assert.Equal("full", t.TileName));
        var packs = GraphicsBuilder.PacksFor(kind, state);
        Assert.Equal(Packs.Length, packs.Count);
        Assert.All(packs, p => Assert.Equal(p.Id + "-tile-name", Assert.Single(p.Templates).TemplateId));
        Assert.Empty(GraphicsBuilder.ClassicTemplatesFor(kind, state));
        Assert.Equal("news-signal-tile-name", GraphicsBuilder.DefaultLookFor(kind, state)!.TemplateId);
        // The editor's own list (every pack's card at once, in launch order; Studio Hour last).
        Assert.Equal(Packs.Select(p => p + "-tile-name"), GraphicsTileNamesLook.Looks(state).Select(t => t.TemplateId));
    }

    [Fact] public void OrdinaryLowerThirdsNoLongerOfferTileNamePlates()
    {
        var looks = GraphicsBuilder.TemplatesFor(GraphicsBuilder.Kind("lower-third")!, Catalog());
        Assert.NotEmpty(looks);
        Assert.All(looks, t => Assert.Equal("", t.TileName));
    }

    [Fact] public void ARowOnATileNameLookThatIsNotTheTileNamesRowStillOpensAsALowerThird()
    {
        var deliberate = TileRow with { Id = "guest-plate", Kind = GraphicsPlaylistRow.Title, HiddenSourceIds = null, Slot = null };
        Assert.Equal("lower-third", GraphicsBuilder.KindOf(deliberate, Catalog()).Id);
    }

    // ---- 2. Saving keeps the row and carries the look ----------------------------------------------------------------------------

    [Fact] public void SavingAnotherPacksLookWithColoursPositionSizeAndMotionKeepsTheRow()
    {
        var state = Catalog(); var existing = TileRow;
        var news = state.Templates.Single(t => t.TemplateId == "news-signal-tile-name");
        var overrides = new Dictionary<string, string> { [GraphicsPalette.Primary] = "#102030FF" };
        var placement = GraphicsTileNamesLook.Placement("upper-right", 1.15);
        var motion = GraphicsBuilder.MotionFor("slide-up", 300);
        var row = GraphicsBuilder.RowFrom(GraphicsBuilder.TileNamesKind, news, Draft(news, placement, overrides), "Tile names", "F7", 8000, true, [existing], existing,
            motion, [new GraphicsPlaylistVariant { Id = "x", Name = "X" }], motionSpeed: 1.5);
        Assert.Equal(GraphicsPlaylistRow.TileNames, row.Kind);
        Assert.Equal("tile-names", row.Id);
        Assert.Equal(["zoom:me"], row.HiddenSourceIds);
        Assert.Equal(GraphicsSlots.TileNames, row.Slot);
        Assert.Same(Ties, row.SceneTies);
        Assert.Equal("F7", row.Hotkey);
        Assert.Equal("news-signal-tile-name", row.TemplateId);
        Assert.Equal("#102030FF", row.BrandOverrides![GraphicsPalette.Primary]);
        Assert.Equal(placement, row.Placement);
        Assert.Equal(motion, row.Motion);
        Assert.Equal(1.5, row.MotionSpeed);
        Assert.False(row.FollowSources);
        Assert.Empty(row.Variants);
        Assert.Equal(0, row.PlayOutAfterMs); // plates never auto-hide
        Assert.Empty(row.Fields);            // the preview's sample name never reaches a plate (a typed title would show on a person with none)
        Assert.True(row.IsValid);
        Assert.Null(GraphicsTileNamesEdits.SaveRefusal([existing], [row], state.Templates));
        // The plates resolve the same pack's pair.
        var pair = GraphicsTileNames.Templates(row, state.Templates, []);
        Assert.Equal(("news-signal-tile-name", "news-signal-tile-name-compact", true), (pair.Full, pair.Compact, pair.Chosen));
    }

    [Fact] public void ADraggedPreviewNeverSavesAFramePositionAsAnInsetInsideTheTile()
    {
        var state = Catalog(); var existing = TileRow;
        var talk = state.Templates.Single(t => t.TemplateId == "talk-studio-tile-name");
        // The Builder's safe-area placement (x 96, y -80) or a drag would be read by the core as a 96 px inset inside a small tile.
        var dragged = new NativeGraphicsPlacement { Anchor = "lower-left", X = 340, Y = -210, Scale = 1.42 };
        var row = GraphicsBuilder.RowFrom(GraphicsBuilder.TileNamesKind, talk, Draft(talk, dragged), "Tile names", "", 0, false, [existing], existing);
        Assert.Equal(GraphicsTileNamesLook.Placement("lower-left", 1.15), row.Placement);
        // The default (bottom left, size M) saves as no placement override.
        var plain = GraphicsBuilder.RowFrom(GraphicsBuilder.TileNamesKind, talk, Draft(talk, GraphicsTileNamesLook.Placement("lower-left", 1)), "Tile names", "", 0, false, [existing], existing);
        Assert.Null(plain.Placement);
    }

    // ---- 3. Position and size inside the tile -------------------------------------------------------------------------------------

    [Fact] public void PositionsAreTheSixTileCornersAndEdgesWithTheMinimumInset()
    {
        Assert.Equal(["lower-left", "lower-center", "lower-right", "upper-left", "upper-center", "upper-right"], GraphicsTileNamesLook.PositionChoices.Select(c => c.Id));
        Assert.Equal(new NativeGraphicsPlacement { Anchor = "upper-right", X = -16, Y = 16, Scale = .85 }, GraphicsTileNamesLook.Placement("upper-right", .85));
        Assert.Equal(new NativeGraphicsPlacement { Anchor = "lower-center", X = 0, Y = -16, Scale = 1 }, GraphicsTileNamesLook.Placement("lower-center", 1));
        // A middle anchor (an older row, a Designer edit) is read as the bottom edge; scale snaps to S / M / L.
        var normal = GraphicsTileNamesLook.Normalize(new NativeGraphicsPlacement { Anchor = "center-right", X = 0, Y = 0, Scale = .9 });
        Assert.Equal(GraphicsTileNamesLook.Placement("lower-right", .85), normal);
        Assert.Equal(("lower-right", "s"), (GraphicsTileNamesLook.PositionOf(normal), GraphicsTileNamesLook.SizeOf(normal)));
        Assert.Equal(("lower-left", "m"), (GraphicsTileNamesLook.PositionOf(null), GraphicsTileNamesLook.SizeOf(null)));
    }

    // ---- 5. The GPU budget (16 full + 16 compact <= 64 MiB) ----------------------------------------------------------------------

    [Fact] public void EverySizeOfferedFitsTheGpuBudgetAndALargerScaleIsRefusedBeforeSaving()
    {
        foreach (var (_, _, scale) in GraphicsTileNamesLook.SizeChoices) Assert.Null(GraphicsTileNamesLook.BudgetRefusal(scale));
        // Measured heaviest plates (native GraphicsTileNames.PlateRastersFitTheGpuBudget): 31,623,040 B for 16 + 16 at size M.
        Assert.True(GraphicsTileNamesLook.PlateBytes(1) == 31_623_040);
        Assert.True(GraphicsTileNamesLook.PlateBytes(1.15) <= 64L * 1024 * 1024);
        var refusal = GraphicsTileNamesLook.BudgetRefusal(1.5);
        Assert.NotNull(refusal);
        Assert.Contains("64 MiB", refusal);
    }

    // ---- sync signature: what a plate draws ---------------------------------------------------------------------------------------

    [Fact] public void ThePlateSignatureMovesWhenTheLookColoursPositionOrMotionChange()
    {
        var row = TileRow; var before = GraphicsTileNamesLook.Signature(row);
        Assert.Equal(before, GraphicsTileNamesLook.Signature(row with { Name = "Names", Hotkey = "F2" }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { TemplateId = "news-signal-tile-name" }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { TemplateVersion = 2 }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { BrandOverrides = new Dictionary<string, string> { [GraphicsPalette.Accent] = "#FF0000FF" } }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { Placement = GraphicsTileNamesLook.Placement("upper-left", 1) }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { Motion = GraphicsBuilder.MotionFor("cut", 300) }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { MotionSpeed = 2 }));
        // Task 8.1: the saved style colours plates that follow it, and the show's guest look is followed by a row with no look.
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { Style = row.Style with { BackgroundColor = "#112233" } }));
        GraphicsPlaylistRow guest = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", TemplateId = "talk-studio-lower-third", TemplateVersion = 1 };
        var show = GraphicsTileNamesLook.ShowSignature([guest, row]);
        Assert.Equal(show, GraphicsTileNamesLook.ShowSignature([guest with { Name = "Renamed" }, row with { MotionSpeed = 2 }]));
        Assert.NotEqual(show, GraphicsTileNamesLook.ShowSignature([guest with { TemplateId = "news-signal-lower-third" }, row]));
    }

    // ---- W3 Task 3.5: designed plates and "Start from a look" -------------------------------------------------------------------
    private static GraphicsPlaylistRow DesignedRow => TileRow with {
        TemplateId = "design-plate-a1b2c3", TemplateVersion = 4, TileCompact = new GraphicsTemplateRef("design-plate-compact-d4e5f6", 3),
        BrandOverrides = new Dictionary<string, string> { [GraphicsPalette.Primary] = "#102030FF" }, Placement = GraphicsTileNamesLook.Placement("upper-right", 1.15),
        Motion = GraphicsBuilder.MotionFor("cut", 300), MotionSpeed = 1.5 };

    [Fact] public void SignatureChangesWhenOnlyTheCompactPinChanges()
    {
        var row = DesignedRow; var before = GraphicsTileNamesLook.Signature(row);
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { TileCompact = row.TileCompact! with { TemplateVersion = 4 } }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { TileCompact = new GraphicsTemplateRef("design-other-compact-a1a1a1", 3) }));
        Assert.NotEqual(before, GraphicsTileNamesLook.Signature(row with { TileCompact = null }));
        Assert.Equal(before, GraphicsTileNamesLook.Signature(row with { Name = "Names" }));
    }

    [Fact] public void FromLookClearsTheCompactPinAndKeepsTheStyle()
    {
        var row = DesignedRow;
        var look = Catalog().Templates.Single(t => t.TemplateId == "news-signal-tile-name") with { TemplateVersion = 2 };
        var picked = GraphicsTileNamesLook.FromLook(row, look);
        Assert.Null(picked.TileCompact);
        Assert.Equal(("news-signal-tile-name", 2), (picked.TemplateId, picked.TemplateVersion));
        Assert.Equal(row.Placement, picked.Placement);
        Assert.Same(row.BrandOverrides, picked.BrandOverrides);
        Assert.Equal(row.Motion, picked.Motion);
        Assert.Equal(row.MotionSpeed, picked.MotionSpeed);
        // Still the Tile names row, with its people, slot and ties; and a valid row the playlist accepts.
        Assert.Equal(GraphicsPlaylistRow.TileNames, picked.Kind);
        Assert.Equal(row.HiddenSourceIds, picked.HiddenSourceIds);
        Assert.Equal(row.SceneTies, picked.SceneTies);
        Assert.Equal(row.Hotkey, picked.Hotkey);
        Assert.True(picked.IsValid);
        // Plates follow the pack's own pair from now on.
        var pair = GraphicsTileNames.Templates(picked, Catalog().Templates, []);
        Assert.Equal("news-signal-tile-name-compact", pair.Compact);
    }

    [Fact] public void StartFromLookNoteSaysTheDesignsAreKept() =>
        Assert.Equal("Picking a look replaces the designed plates on this row. Your designs stay under Your designs.", GraphicsTileNamesLook.StartFromLookNote);

    // ---- W3 Task 3.7: the look editor on a designed row (coordinator carry-overs a and b) --------------------------------------
    private static NativeGraphicsTemplate DesignFull(long bytes = 1_000_000) => Template("design-plate-a1b2c3", "", "", "full") with { TemplateVersion = 4, PlateAdmissionBytes = bytes };
    private static NativeGraphicsTemplate DesignCompact(long bytes = 500_000) => Template("design-plate-compact-d4e5f6", "", "", "compact", "name") with { TemplateVersion = 3, PlateAdmissionBytes = bytes };
    private static NativeGraphicsState DesignedCatalog(long fullBytes = 1_000_000, long compactBytes = 500_000) => Catalog() with {
        Templates = [.. Catalog().Templates, DesignFull(fullBytes), DesignCompact(compactBytes)] };

    /// <summary>The editor's save, as the Builder makes it: RowFrom on the draft's look, then <see cref="GraphicsTileNamesLook.EditorSave"/>.</summary>
    private static GraphicsPlaylistRow EditorSave(GraphicsPlaylistRow existing, NativeGraphicsTemplate look, NativeGraphicsPlacement? placement = null, IReadOnlyDictionary<string, string>? overrides = null,
        NativeGraphicsAnimations? motion = null, double? speed = null) =>
        GraphicsTileNamesLook.EditorSave(existing, GraphicsBuilder.RowFrom(GraphicsBuilder.TileNamesKind, look, Draft(look, placement, overrides), existing.Name, existing.Hotkey, 0, false,
            [existing], existing, motion ?? existing.Motion, null, null, speed ?? existing.MotionSpeed), look);

    [Fact] public void EditorSaveKeepsTheCompactPinForSizeColourPlaceAndMotionEdits()
    {
        var row = DesignedRow; var full = DesignFull();
        foreach (var saved in new[] {
            EditorSave(row, full, GraphicsTileNamesLook.Placement("upper-right", 0.85)),                                                     // size
            EditorSave(row, full, row.Placement, new Dictionary<string, string> { [GraphicsPalette.Accent] = "#FF0000FF" }),                  // colour
            EditorSave(row, full, GraphicsTileNamesLook.Placement("lower-left", 1.15)),                                                      // place
            EditorSave(row, full, row.Placement, motion: GraphicsBuilder.MotionFor("fade", 300), speed: 2) })                                // motion
        {
            Assert.Equal(row.TileCompact, saved.TileCompact);
            Assert.Equal((row.TemplateId, row.TemplateVersion), (saved.TemplateId, saved.TemplateVersion));
            Assert.Equal(GraphicsPlaylistRow.TileNames, saved.Kind);
            var pair = GraphicsTileNames.Templates(saved, DesignedCatalog().Templates, []);
            Assert.Equal(("design-plate-a1b2c3", "design-plate-compact-d4e5f6"), (pair.Full, pair.Compact));
        }
    }

    [Fact] public void EditorSaveOfAPickedLookIsStartFromALook()
    {
        var row = DesignedRow; var news = Catalog().Templates.Single(t => t.TemplateId == "news-signal-tile-name");
        var saved = EditorSave(row, news, row.Placement, row.BrandOverrides);
        Assert.Null(saved.TileCompact);
        Assert.Equal(("news-signal-tile-name", 1), (saved.TemplateId, saved.TemplateVersion));
        Assert.Equal(GraphicsTileNamesLook.FromLook(saved, news), saved);
        var pair = GraphicsTileNames.Templates(saved, Catalog().Templates, []);
        Assert.Equal(("news-signal-tile-name", "news-signal-tile-name-compact"), (pair.Full, pair.Compact));
    }

    // Task 8.1 fix round 1 (M5): a row that follows the show opens on the look it resolves to; saving that look keeps it following the
    // show, a picked look pins it.
    [Fact] public void ARowThatFollowsTheShowKeepsFollowingItWhenOnlyItsColoursPlaceOrSizeChange()
    {
        var row = TileRow with { TemplateId = "", TemplateVersion = 0 };
        var catalog = Catalog().Templates;
        GraphicsPlaylistRow guest = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", TemplateId = "talk-studio-tile-name", TemplateVersion = 1 };
        var opened = GraphicsTileNamesLook.EditorLook(row, catalog, [guest, row]);
        Assert.Equal(("talk-studio-tile-name", 1), opened);
        Assert.Equal(("news-signal-tile-name", 1), GraphicsTileNamesLook.EditorLook(TileRow with { TemplateId = "news-signal-tile-name", TemplateVersion = 1 }, catalog, [guest]));
        var talk = catalog.Single(t => t.TemplateId == "talk-studio-tile-name"); var news = catalog.Single(t => t.TemplateId == "news-signal-tile-name");
        GraphicsPlaylistRow Save(NativeGraphicsTemplate look, (string, int)? followed) => GraphicsTileNamesLook.EditorSave(row,
            GraphicsBuilder.RowFrom(GraphicsBuilder.TileNamesKind, look, Draft(look, GraphicsTileNamesLook.Placement("upper-right", 1.15), null), row.Name, row.Hotkey, 0, false, [row], row, row.Motion, null, null, row.MotionSpeed),
            look, followed);
        var kept = Save(talk, opened);
        Assert.Equal(("", 0), (kept.TemplateId, kept.TemplateVersion));
        Assert.Equal("upper-right", kept.Placement?.Anchor);
        Assert.True(kept.IsValid);
        Assert.Equal(("news-signal-tile-name", 1), (Save(news, opened).TemplateId, Save(news, opened).TemplateVersion));
        Assert.Equal("talk-studio-tile-name", Save(talk, null).TemplateId); // without the opened look it is an ordinary pick
    }

    [Fact] public void EditorSaveOnAPackRowNeverInventsACompactPin()
    {
        var row = TileRow; var talk = Catalog().Templates.Single(t => t.TemplateId == "talk-studio-tile-name");
        Assert.Null(EditorSave(row, talk, GraphicsTileNamesLook.Placement("upper-left", 1)).TileCompact);
        Assert.False(GraphicsTileNamesLook.HasDesignedPlates(row));
        Assert.True(GraphicsTileNamesLook.HasDesignedPlates(DesignedRow));
    }

    [Fact] public void EditorBudgetUsesTheDesignsMeasuredPlateBytes()
    {
        // 16 x (1,000,000 + 500,000) = 22.9 MiB at M; x 1.15^2 still fits.
        Assert.Null(GraphicsTileNamesLook.EditorBudgetRefusal(DesignedRow, DesignedCatalog(), 1.15));
        // A heavy design: 16 x (2,500,000 + 1,500,000) x 1.15^2 = 80.7 MiB, refused with the design wording (not the pack figure).
        var refusal = GraphicsTileNamesLook.EditorBudgetRefusal(DesignedRow, DesignedCatalog(2_500_000, 1_500_000), 1.15);
        Assert.Equal(GraphicsTileNamesDesign.BudgetRefusal(2_500_000, 1_500_000, 1.15), refusal);
        Assert.StartsWith("Tile names: these plates would need 80.7 MiB", refusal);
        // The same heavy design fits at S: the measured bytes decide, not the heaviest pack.
        Assert.Null(GraphicsTileNamesLook.EditorBudgetRefusal(DesignedRow, DesignedCatalog(2_500_000, 1_500_000), 0.85));
    }

    [Theory]
    [InlineData(0, 500_000)]
    [InlineData(1_000_000, 0)]
    public void EditorBudgetRefusesAnUnmeasuredDesign(long fullBytes, long compactBytes) =>
        Assert.Equal("Tile names: the core has not measured this plate yet. Try Save again in a moment. Nothing was saved.",
            GraphicsTileNamesLook.EditorBudgetRefusal(DesignedRow, DesignedCatalog(fullBytes, compactBytes), 1));

    [Fact] public void EditorBudgetRefusesADesignTheCoreDoesNotListAsUnmeasured() =>
        Assert.Equal(GraphicsTileNamesDesign.BudgetRefusal(0, 0, 1), GraphicsTileNamesLook.EditorBudgetRefusal(DesignedRow, Catalog(), 1));

    [Fact] public void EditorBudgetOnAPackRowKeepsThePackFigure()
    {
        Assert.Equal(GraphicsTileNamesLook.BudgetRefusal(1.15), GraphicsTileNamesLook.EditorBudgetRefusal(TileRow, Catalog(), 1.15));
        Assert.Null(GraphicsTileNamesLook.EditorBudgetRefusal(TileRow, null, 1));
    }

    [Fact] public void StartFromALookHeadingAndDesignEntryPointWords()
    {
        Assert.Equal("Start from a look", GraphicsTileNamesLook.StartFromLookHeading);
        Assert.Equal("Design tile names…", GraphicsTileNamesLook.DesignTileNames);
    }
}
