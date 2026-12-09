using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsPreviewSamplesTests
{
    private static NativeGraphicsScratch Seed =>
        NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(GraphicsDesignSeeds.Manifest("lower-third", "design-test-a1b2c3", 1, "Test")));

    private static NativeGraphicsTemplate TemplateOf(NativeGraphicsScratch scratch) =>
        new() { Runtime = "declarative", TemplateId = "design-test-a1b2c3", TemplateVersion = 1,
            Fields = GraphicsTemplateEditor.TemplateFields(scratch),
            Definition = JsonDocument.Parse(scratch.Manifest).RootElement.Clone() };

    private static NativeGraphicsDraft DraftOf(NativeGraphicsScratch scratch, object fields) =>
        new("design-test-a1b2c3", 1, JsonSerializer.SerializeToElement(fields), new(), new(), null, scratch);

    [Fact]
    public void LongestNameFillsOnlyTheFirstTextVariable()
    {
        var seed = Seed;
        var v = GraphicsPreviewSamples.Apply(DraftOf(seed, new { name = "Ada", title = "Host" }), TemplateOf(seed), "longest-name");
        Assert.Equal(GraphicsPreviewSamples.LongestName, v.GetProperty("name").GetString());
        Assert.Equal("Host", v.GetProperty("title").GetString());
    }

    [Fact]
    public void LongestNameRespectsMaxLength()
    {
        var scratch = GraphicsTemplateEditor.SetFieldOptions(Seed, "name", 10, null, false);
        var v = GraphicsPreviewSamples.Apply(DraftOf(scratch, new { name = "Ada", title = "Host" }), TemplateOf(Seed), "longest-name");
        Assert.Equal("Maximilian", v.GetProperty("name").GetString());
    }

    [Fact]
    public void SamplesCoverVariablesAddedInTheDraft()
    {
        var installed = TemplateOf(Seed);
        var scratch = GraphicsTemplateEditor.AddField(Seed, "location", "text", 40);
        var (withLayer, layerId) = GraphicsTemplateEditor.AddLayer(scratch, "text");
        scratch = GraphicsTemplateEditor.BindLayer(withLayer, layerId, "text", "location", null);
        var v = GraphicsPreviewSamples.Apply(DraftOf(scratch, new { name = "Ada", title = "Host", location = "Oslo" }), installed, "blank");
        Assert.Equal("", v.GetProperty("location").GetString());
        Assert.Equal("", v.GetProperty("title").GetString());
    }

    [Fact]
    public void LongestNameSkipsAFirstVariableNoTextLayerShows()
    {
        var manifest = System.Text.Json.Nodes.JsonNode.Parse(Seed.Manifest)!.AsObject();
        manifest["fields"]!.AsArray().Insert(0, new System.Text.Json.Nodes.JsonObject { ["id"] = "badge", ["type"] = "string", ["default"] = "", ["bindable"] = true, ["maxLength"] = 16 });
        var scratch = NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(manifest));
        var v = GraphicsPreviewSamples.Apply(DraftOf(scratch, new { badge = "LIVE", name = "Ada", title = "Host" }), TemplateOf(scratch), "longest-name");
        Assert.Equal("LIVE", v.GetProperty("badge").GetString());
        Assert.Equal(GraphicsPreviewSamples.LongestName, v.GetProperty("name").GetString());
        Assert.Equal("Host", v.GetProperty("title").GetString());
    }

    [Fact]
    public void LongestNameKeepsTheSecondLineWithinItsOwnLimit()
    {
        var scratch = GraphicsTemplateEditor.SetFieldOptions(Seed, "title", 5, null, false);
        var v = GraphicsPreviewSamples.Apply(DraftOf(scratch, new { name = "Ada", title = "Producer" }), TemplateOf(scratch), "longest-name");
        Assert.Equal("Produ", v.GetProperty("title").GetString());
    }

    [Fact]
    public void TheSampleButtonsAreTypicalLongestNameAndEmptyTitle()
    {
        Assert.Equal(new[] { ("current", "Typical"), ("longest-name", "Longest name"), ("blank", "Empty title") }, GraphicsPreviewSamples.Buttons);
        Assert.Equal(GraphicsPreviewSamples.Buttons, GraphicsPreviewSamples.All.Take(3));
        Assert.Equal(GraphicsPreviewSamples.All.Count, GraphicsPreviewSamples.All.Select(s => s.Id).Distinct().Count());
    }

    /// <summary>Final fix wave M8: the question samples drive every question key the draft has, so an oh2 preview matches what would air.
    /// "Longest waiting" carries the waiting question's asker, location, flag and topic; "No attribution" blanks them with the title. A key
    /// the draft does not have is never added.</summary>
    [Fact]
    public void QuestionSamplesCarryOrBlankTheAskerLocationFlagAndTopic()
    {
        var draft = DraftOf(Seed, new { name = "Old?", title = "from Old", asker = "Old", location = "Lagos NG", flag = "flag-ng", topic = "Old topic" });
        var waiting = GraphicsFeedQuestion.From("Why now?", "Jeff Veley", "Henderson, TX", "General Questions");
        var v = GraphicsPreviewSamples.ApplyQuestion(draft, GraphicsPreviewSamples.WaitingQuestion, waiting);
        Assert.Equal(("Why now?", "from Jeff Veley", "Jeff Veley"), (v.GetProperty("name").GetString(), v.GetProperty("title").GetString(), v.GetProperty("asker").GetString()));
        Assert.Equal(("Henderson, TX", "flag-us", "General Questions"), (v.GetProperty("location").GetString(), v.GetProperty("flag").GetString(), v.GetProperty("topic").GetString()));
        var blank = GraphicsPreviewSamples.ApplyQuestion(draft, GraphicsPreviewSamples.NoAttribution, null);
        Assert.Equal("Old?", blank.GetProperty("name").GetString());
        foreach (var key in new[] { "title", "asker", "location", "flag", "topic" }) Assert.Equal("", blank.GetProperty(key).GetString());
        var plain = GraphicsPreviewSamples.ApplyQuestion(DraftOf(Seed, new { name = "Old?", title = "from Old" }), GraphicsPreviewSamples.WaitingQuestion, waiting);
        Assert.False(plain.TryGetProperty("asker", out _));
        Assert.False(plain.TryGetProperty("flag", out _));
    }
}
