using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Programme final review (F.2) fixes: I1 (pin-built rows keep the summary's pack), I3 (capacity), I4 (arm gate).</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    private static JsonElement PackDocument(string id) => JsonSerializer.SerializeToElement(new {
        templateId = id, templateVersion = 1,
        animations = new { layers = "own", @in = new { type = "wipe", direction = "up", easing = "ease-out", durationMs = 420 }, @out = new { type = "fade", direction = "left", easing = "linear", durationMs = 200 } } });

    private async Task<GraphicsPlaylistRow> PinnedPackRowWhileTheCatalogFills()
    {
        const string id = "news-signal-lower-third";
        var row = new GraphicsPlaylistRow { Id = "lt", Kind = GraphicsPlaylistRow.Title, Name = "News lower third", TemplateId = id, TemplateVersion = 1 };
        await new GraphicsDocumentStore(Path.Combine(_directory, "show.json")).SaveAsync(new GraphicsShowDocument {
            Playlist = [row], Templates = [new GraphicsSavedTemplate(id, 1, Hash(id), PackDocument(id))] });
        // The summary is current (it carries the pack, builtIn and tileName keys); the full row is still being fetched.
        var listed = Template(id, "lower-third", "declarative") with {
            SummaryOnly = true, BuiltIn = true, Pack = new NativeGraphicsTemplatePack { Id = "news-signal", Name = "News signal", Genre = "news" } };
        _state = _state with { TemplateSummary = [.. _state.Templates, listed], TemplatesComplete = false };
        return row;
    }

    /// <summary>I1: a pack template Cued while its catalog row is still being fetched plays the pack's own entrance, not the playout default.</summary>
    [Fact] public async Task CueOfAPackTemplateDuringTheCatalogFillPlaysThePacksOwnMotion()
    {
        var row = await PinnedPackRowWhileTheCatalogFills();
        var (_, service) = Build();
        var result = await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.True(result.Accepted, result.Reason);
        var animations = Bodies("graphics.instance.create").Single().GetProperty("animations");
        Assert.Equal("own", animations.GetProperty("layers").GetString());
        Assert.Equal("wipe", animations.GetProperty("in").GetProperty("type").GetString());
        Assert.Equal("up", animations.GetProperty("in").GetProperty("direction").GetString());
    }

    /// <summary>I1: the pin-built row carries Pack, BuiltIn and TileName from the summary.</summary>
    [Fact] public void FromDocumentCarriesTheSummarysPackBuiltInAndTileName()
    {
        var summary = new NativeGraphicsTemplate { TemplateId = "t", TemplateVersion = 1, Runtime = "declarative", SummaryOnly = true, BuiltIn = true, TileName = "compact",
            Pack = new NativeGraphicsTemplatePack { Id = "p", Name = "P", Genre = "g" } };
        var built = NativeGraphicsTemplateCatalogConverter.FromDocument(PackDocument("t"), "h", "root", Json, summary);
        Assert.Equal("p", built.Pack!.Id);
        Assert.True(built.BuiltIn);
        Assert.Equal("compact", built.TileName);
        Assert.True(built.BodyFromPin);
        Assert.False(built.SummaryOnly);
    }

    /// <summary>I1 (same window): the slot a row claims reads the summary when the full row is still being fetched.</summary>
    [Fact] public async Task DefaultSlotDuringTheCatalogFillUsesTheRowsFamily()
    {
        var row = await PinnedPackRowWhileTheCatalogFills();
        var (library, service) = Build();
        await library.LoadAsync();
        Assert.Equal(GraphicsSlots.LowerThird, service.DefaultSlot(row));
    }
}

/// <summary>Programme final review M3: the show-level Tile names flag lives on the document only; a saved cue never carries a copy.</summary>
public sealed class GraphicsSavedCueSchemaTests
{
    [Fact] public void ASavedCueHasNoTileNamesMigratedCopy()
    {
        Assert.Null(typeof(GraphicsSavedCue).GetProperty("TileNamesMigrated"));
        Assert.NotNull(typeof(GraphicsShowDocument).GetProperty("TileNamesMigrated"));
        Assert.DoesNotContain("tileNamesMigrated", System.Text.Json.JsonSerializer.Serialize(new GraphicsSavedCue { Id = "c" }, new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web)));
    }
}
