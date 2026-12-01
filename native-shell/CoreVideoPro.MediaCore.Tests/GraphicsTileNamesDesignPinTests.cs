using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>W3 Task 3.1: the Tile names row pins a compact design; designs carry their tile-name link.</summary>
public sealed class GraphicsTileNamesDesignPinTests
{
    private static GraphicsPlaylistRow TileRow() => new() {
        Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = "talk-studio-tile-name", TemplateVersion = 1, Slot = GraphicsSlots.TileNames };
    private static GraphicsPlaylistRow TitleRow() => new() {
        Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Title", TemplateId = "centered-title", TemplateVersion = 1 };
    private static GraphicsDesign Design(string templateId, GraphicsDesignTileName? link) =>
        new(templateId, templateId, "lower-third", templateId, 1, JsonSerializer.SerializeToElement(new { }), [], DateTimeOffset.UnixEpoch) { TileName = link };

    [Fact] public void TileCompactRoundTripsAndIsOmittedWhenUnset() {
        var row = TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) };
        var json = JsonSerializer.Serialize(row, GraphicsDocumentStore.JsonOptions);
        Assert.Contains("\"tileCompact\":{\"templateId\":\"design-plate-compact-d4e5f6\",\"templateVersion\":2}", System.Text.RegularExpressions.Regex.Replace(json, @"\s+", ""));
        Assert.Equal(row.TileCompact, JsonSerializer.Deserialize<GraphicsPlaylistRow>(json, GraphicsDocumentStore.JsonOptions)!.TileCompact);
        Assert.DoesNotContain("tileCompact", JsonSerializer.Serialize(TileRow(), GraphicsDocumentStore.JsonOptions));
    }
    [Fact] public void TileCompactIsInvalidOnAnyOtherKindOrOnAPackTemplate() {
        Assert.False((TitleRow() with { TileCompact = new("design-x-a1b2c3", 1) }).IsValid);
        Assert.False((TileRow() with { TemplateId = "news-signal-tile-name", TileCompact = new("design-x-a1b2c3", 1) }).IsValid);
    }
    [Fact] public void TileCompactIsValidOnADesignedTileNamesRow() =>
        Assert.True((TileRow() with { TemplateId = "design-plate-a1b2c3", TileCompact = new("design-plate-compact-d4e5f6", 2) }).IsValid);
    [Fact] public void TemplateRefsListsTemplateImageAndCompactOnce() =>
        Assert.Equal(new[] { ("design-plate-a1b2c3", 3), ("design-plate-compact-d4e5f6", 2) },
            (TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) }).TemplateRefs());
    [Fact] public void TemplatesReturnsThePinnedDesignPairEvenWhenTheCatalogLacksThem() {
        var pair = GraphicsTileNames.Templates(TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) }, []);
        Assert.Equal(("design-plate-a1b2c3", 3, "design-plate-compact-d4e5f6", 2, true), pair);
    }
    [Fact] public void ALinkedFullDesignIsAFullTileNameTemplate() =>
        Assert.True(GraphicsTileNamesEdits.IsFullTileNameTemplate("design-plate-a1b2c3", [], [Design("design-plate-a1b2c3", new GraphicsDesignTileName("full", "design-plate-compact-d4e5f6"))]));
    [Fact] public void SaveRefusesACompactPinThatIsNotACompactDesign() {
        var saved = new[] { TileRow() }; var next = new[] { TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 1, TileCompact = new("design-plate-a1b2c3", 1) } };
        Assert.Equal("Tile names: the compact plate must be a compact tile name design.",
            GraphicsTileNamesEdits.SaveRefusal(saved, next, [], [Design("design-plate-a1b2c3", new("full", "design-plate-compact-d4e5f6"))]));
    }
    [Fact] public void KeepPreservesTheCompactPin() =>
        Assert.Equal(new GraphicsTemplateRef("design-c-a1b2c3", 1), GraphicsTileNamesEdits.Keep(TileRow(), TileRow() with { TileCompact = new("design-c-a1b2c3", 1) }).TileCompact);
    [Fact] public void TileCompactIsNullOnEveryOtherRowKind() {
        var pin = new GraphicsTemplateRef("design-x-a1b2c3", 1);
        var web = new GraphicsPlaylistRow { Id = "w", Kind = GraphicsPlaylistRow.WebPage, Name = "Web", BrowserSourceId = "browser-1" };
        var caption = new GraphicsPlaylistRow { Id = "c", Kind = GraphicsPlaylistRow.Caption, Name = "Caption" };
        Assert.True(web.IsValid); Assert.True(caption.IsValid);
        Assert.False((web with { TileCompact = pin }).IsValid);
        Assert.False((caption with { TileCompact = pin }).IsValid);
        foreach (var kind in new[] { GraphicsPlaylistRow.Guest, GraphicsPlaylistRow.Title, GraphicsPlaylistRow.Logo, GraphicsPlaylistRow.LiveBug, GraphicsPlaylistRow.Sponsor })
            Assert.False((TitleRow() with { Kind = kind, TileCompact = pin }).IsValid, kind);
    }
    [Fact] public void KeepTakesTheCompactPinFromTheEditedRowNotTheSavedOne() {
        var saved = TileRow() with { TileCompact = new("design-old-a1b2c3", 1) };
        Assert.Equal(new GraphicsTemplateRef("design-new-a1b2c3", 2), GraphicsTileNamesEdits.Keep(saved, TileRow() with { TileCompact = new("design-new-a1b2c3", 2) }).TileCompact);
        Assert.Null(GraphicsTileNamesEdits.Keep(saved, TileRow()).TileCompact);
    }
}
