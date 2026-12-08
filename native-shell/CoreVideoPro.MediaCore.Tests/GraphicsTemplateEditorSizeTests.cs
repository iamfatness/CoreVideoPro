using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsTemplateEditorSizeTests
{
    private static NativeGraphicsScratch Question(string pack)
    {
        var root = Path.Combine(ControlRepoPaths.Root, "native", "resources", "graphics-packs", pack);
        using var doc = JsonDocument.Parse(File.ReadAllText(Path.Combine(root, "templates", "qa-question.json")));
        return NativeGraphicsScratch.From(doc.RootElement) with { PackageRoot = root };
    }

    private static double Number(NativeGraphicsScratch document, string id, string property) =>
        GraphicsTemplateEditor.Layer(document, id).GetProperty(property).GetDouble();

    [Fact]
    public void StudioHourCanFillTheLowerBandKeepingTypeAndInsets()
    {
        var original = Question("studio-hour");
        var wide = GraphicsTemplateEditor.ResizeGraphic(original, 1728, 339);
        Assert.Equal((1728d, 339d), GraphicsTemplateEditor.GraphicSize(wide)!.Value);
        Assert.Equal(1640, Number(wide, "card", "width"));
        Assert.Equal(1570, Number(wide, "name-text", "width"));
        Assert.Equal(79, Number(wide, "name-text", "x"));
        Assert.Equal(1221, Number(wide, "title-text", "x"));
        Assert.Equal(428, Number(wide, "title-text", "width"));
        Assert.Equal(480, Number(wide, "label-text", "width"));
        Assert.Equal(58, Number(wide, "name-text", "fontSize"));
        Assert.Equal(126, Number(wide, "name-text", "height"));

        var tall = GraphicsTemplateEditor.ResizeGraphic(wide, 1728, 420);
        Assert.Equal(3, Number(tall, "name-text", "maxLines"));
        Assert.Equal(207, Number(tall, "name-text", "height"));
        Assert.Equal(64, Number(tall, "header", "height"));
        Assert.Equal(332, Number(tall, "card", "height"));
        Assert.Equal(58, Number(tall, "name-text", "fontSize"));
        Assert.Equal("name", GraphicsTemplateEditor.Layer(tall, "name-text").GetProperty("text").GetProperty("field").GetString());
        Assert.Equal("wrap-then-ellipsis", GraphicsTemplateEditor.Layer(tall, "name-text").GetProperty("overflow").GetString());
        Assert.Equal(original.PackageRoot, tall.PackageRoot);
        Assert.Equal(2, Number(original, "name-text", "maxLines"));
        Assert.Equal((971d, 339d), GraphicsTemplateEditor.GraphicSize(original)!.Value);
        Assert.NotEqual(original.Hash, tall.Hash);
    }

    [Theory]
    [InlineData("news-signal")]
    [InlineData("corporate-clarity")]
    [InlineData("esports-neon")]
    [InlineData("minimal-line")]
    [InlineData("sports-kinetic")]
    [InlineData("talk-studio")]
    [InlineData("worship-grace")]
    public void QuestionAttributionFollowsBottomWhenHeightChanges(string pack)
    {
        var original = Question(pack);
        var resized = GraphicsTemplateEditor.ResizeGraphic(original, 840, 350);
        Assert.Equal(307, Number(resized, "attribution", "y"));
        Assert.Equal(65, Number(resized, "question", "y"));
        Assert.Equal(224, Number(resized, "question", "height"));
        Assert.Equal(800, Number(resized, "question", "width"));
        Assert.Equal(44, Number(resized, "question", "fontSize"));
    }

    [Fact]
    public void GroupedQuestionReshapesWithoutDoubleMovingTheFlowFooter()
    {
        using var doc = JsonDocument.Parse("""
            {"bounds":{"width":900,"height":350},"fields":[],"layers":[
             {"id":"group","type":"group","x":20,"y":20,"width":860,"height":310,"flow":"vertical","padding":10,"children":[
              {"id":"label","type":"text","width":840,"height":26},
              {"id":"question","type":"text","width":840,"height":160,"fontSize":42,"overflow":"wrap-then-ellipsis"},
              {"id":"attribution","type":"text","width":840,"height":32}]}]}
            """);
        var original = NativeGraphicsScratch.From(doc.RootElement);
        var resized = GraphicsTemplateEditor.ResizeGraphic(original, 1200, 430);
        Assert.Equal(1140, Number(resized, "question", "width"));
        Assert.Equal(240, Number(resized, "question", "height"));
        Assert.Equal(26, Number(resized, "label", "height"));
        Assert.Equal(32, Number(resized, "attribution", "height"));
        Assert.False(GraphicsTemplateEditor.Layer(resized, "attribution").TryGetProperty("y", out _));
    }

    [Theory]
    [InlineData(0, 1, 100, 1100)]
    [InlineData(1, 1, -100, 1100)]
    [InlineData(0.5, 1, 100, 1200)]
    [InlineData(0.5, 2, 100, 1100)]
    [InlineData(1, 0.5, 100, 800)]
    public void EdgeDragMovesTheGripAndPreservesTheAnchor(double anchor, double scale, double delta, double expected)
    {
        var (length, guide) = GraphicsSnap.ResizeFrameEdge('x', 1000, anchor, scale, 1500, delta, false);
        Assert.Equal(expected, length);
        Assert.Null(guide);
    }

    [Fact]
    public void OnlyTheDraggedEdgeSnapsToItsGuide()
    {
        var (length, guide) = GraphicsSnap.ResizeFrameEdge('y', 400, 1, 1, 120, -62, true);
        Assert.Equal(466, length);
        Assert.Equal(new GraphicsGuide('y', 54, "safe"), guide);
        var (free, _) = GraphicsSnap.ResizeFrameEdge('y', 400, 1, 1, 120, -62, false);
        Assert.Equal(462, free);
    }

    [Fact]
    public void RefusalsAndNoChangeKeepTheSourceIntact()
    {
        var original = Question("studio-hour");
        Assert.Same(original, GraphicsTemplateEditor.ResizeGraphic(original, 971, 339));
        Assert.Throws<InvalidDataException>(() => GraphicsTemplateEditor.ResizeGraphic(original, double.NaN, 339));
        Assert.Throws<InvalidOperationException>(() => GraphicsTemplateEditor.ResizeGraphic(original, 50, 339));
        var locked = GraphicsTemplateEditor.Lock(original, "card", true);
        Assert.Throws<InvalidOperationException>(() => GraphicsTemplateEditor.ResizeGraphic(locked, 1728, 339));
        Assert.Equal(883, Number(locked, "card", "width"));
    }
}
