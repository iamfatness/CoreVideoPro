using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsSlotDefaultsTests
{
    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);

    private static NativeGraphicsTemplate Pack(string pack, string file)
    {
        var path = Path.Combine(ControlRepoPaths.Root, "native", "resources", "graphics-packs", pack, "templates", file + ".json");
        var json = JsonDocument.Parse(File.ReadAllText(path)).RootElement.Clone();
        return new()
        {
            TemplateId = json.GetProperty("templateId").GetString()!, TemplateVersion = 1, Runtime = "declarative",
            Family = json.GetProperty("family").GetString()!, Definition = json, Bounds = json.GetProperty("bounds").Clone(),
            DefaultPlacement = json.TryGetProperty("defaultPlacement", out var p) ? p.Deserialize<NativeGraphicsPlacement>(Web) : null,
        };
    }

    private static NativeGraphicsTemplate Curated(string id) => GraphicsShellVectorTests.RealCatalog().Templates.First(t => t.TemplateId == id);

    [Theory]
    [InlineData("news-signal", "ticker", "ticker")]
    [InlineData("news-signal", "lower-third", "lower-third")]
    [InlineData("news-signal", "bug", "corner-tr")]
    [InlineData("news-signal", "clock-bug", "clock")]
    [InlineData("sports-kinetic", "score-bug", "corner-tl")]
    [InlineData("corporate-clarity", "title", "free")]
    [InlineData("worship-grace", "lyrics", "lower-third")]
    public void FamilyDefaultsMatchTheSpecTable(string pack, string file, string expected) =>
        Assert.Equal(expected, GraphicsSlotDefaults.ForTemplate(Pack(pack, file)));

    [Fact]
    public void CuratedAndMissingTemplatesFollowTheirAnchorOrFree()
    {
        Assert.Equal("corner-tr", GraphicsSlotDefaults.ForTemplate(Curated("corner-logo")));
        Assert.Equal("clock", GraphicsSlotDefaults.ForTemplate(Curated("clock-panel")));
        Assert.Equal("lower-third", GraphicsSlotDefaults.ForTemplate(Curated("corporate-lower-third")));
        Assert.Equal("free", GraphicsSlotDefaults.ForTemplate(null));
        Assert.Equal("free", GraphicsSlotDefaults.ForTemplate(new() { Family = "mystery" }));
    }

    [Fact]
    public void ImageTemplatesAreFullScreenWhenLargeElseACorner()
    {
        var big = JsonSerializer.SerializeToElement(new { width = 1920, height = 1080 });
        var small = JsonSerializer.SerializeToElement(new { width = 200, height = 100 });
        Assert.Equal("full-screen", GraphicsSlotDefaults.ForTemplate(new() { Runtime = "image", Bounds = big }));
        Assert.Equal("corner-bl", GraphicsSlotDefaults.ForTemplate(new() { Runtime = "image", Bounds = small }, new() { Anchor = "lower-left" }));
    }

    [Fact]
    public void KindRulesWinOverTheTemplate()
    {
        var bug = Pack("news-signal", "bug");
        Assert.Equal("lower-third", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.Guest }, bug));
        Assert.Equal("full-screen", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.Sponsor }, bug));
        Assert.Equal("free", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.Caption }, bug));
        Assert.Equal("free", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.WebPage }, bug));
        Assert.Equal("lower-third", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed }, bug));
        Assert.Equal("lower-third", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.HeadlineFeed }, bug));
        Assert.Equal("corner-tr", GraphicsSlotDefaults.For(new() { Kind = GraphicsPlaylistRow.LiveBug }, bug));
    }

    [Fact]
    public void StackMakesTheEffectiveSlotFree()
    {
        var row = new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.Guest, Stack = true, Slot = "ticker" };
        Assert.Equal("free", GraphicsSlotDefaults.Effective(row, null));
    }

    [Fact]
    public void ExplicitSlotOverridesTheDefault()
    {
        var bug = Pack("news-signal", "bug");
        Assert.Equal("scoreboard", GraphicsSlotDefaults.Effective(new() { Kind = GraphicsPlaylistRow.LiveBug, Slot = "scoreboard" }, bug));
        Assert.Equal("corner-tr", GraphicsSlotDefaults.Effective(new() { Kind = GraphicsPlaylistRow.LiveBug }, bug));
    }

    [Fact]
    public void RowPlacementAnchorPicksTheCorner()
    {
        var row = new GraphicsPlaylistRow { Kind = GraphicsPlaylistRow.LiveBug, Placement = new() { Anchor = "lower-left" } };
        Assert.Equal("corner-bl", GraphicsSlotDefaults.For(row, Pack("news-signal", "bug")));
        Assert.Equal("corner-br", GraphicsSlotDefaults.For(row with { Placement = new() { Anchor = "lower-right" } }, Pack("news-signal", "bug")));
    }

    [Fact]
    public void LabelsAreTheOperatorWords()
    {
        Assert.Equal("Lower third", GraphicsSlots.Label("lower-third"));
        Assert.Equal("Corner bug · top left", GraphicsSlots.Label("corner-tl"));
        Assert.Equal("Full screen", GraphicsSlots.Label("full-screen"));
        Assert.Equal(11, GraphicsSlots.All.Count);
    }

    [Fact]
    public void CoreSlotFieldsDeserializeAndDefaultsStayOffTheWire()
    {
        var state = JsonSerializer.Deserialize<NativeGraphicsState>(
            "{\"instances\":[{\"instanceId\":\"a\",\"slot\":\"lower-third\",\"stack\":true,\"occupiedSlot\":\"lower-third\",\"suspendedBy\":[\"b\"],\"replacedBy\":\"c\",\"replacedVia\":\"operator\",\"slotWaitFor\":\"d\"},{\"instanceId\":\"e\"}],"
            + "\"slots\":{\"replaceTiming\":\"wait\",\"lowerThirdSuspendsTileNames\":false,\"configured\":true,\"revision\":3,\"occupancy\":{\"lower-third\":[\"a\"]}}}", Web)!;
        var a = state.Instances[0];
        Assert.Equal(("lower-third", true, "lower-third", "b", "c", "operator", "d"), (a.Slot, a.Stack, a.OccupiedSlot, a.SuspendedBy.Single(), a.ReplacedBy, a.ReplacedVia, a.SlotWaitFor));
        Assert.Equal("free", state.Instances[1].Slot);
        Assert.Equal("wait", state.Slots!.ReplaceTiming); Assert.False(state.Slots.LowerThirdSuspendsTileNames); Assert.Equal("a", state.Slots.Occupancy["lower-third"].Single());
        var json = JsonSerializer.Serialize(state.Instances[1], Web);
        Assert.DoesNotContain("slot", json, StringComparison.OrdinalIgnoreCase); Assert.DoesNotContain("suspended", json); Assert.DoesNotContain("stack", json);
        Assert.DoesNotContain("replaced", JsonSerializer.Serialize(new NativeGraphicsOperationResult(), Web));
    }
}
