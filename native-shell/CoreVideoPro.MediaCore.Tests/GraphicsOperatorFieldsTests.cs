using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsOperatorFieldsTests
{
    private static NativeGraphicsScratch Template()
    {
        var manifest = GraphicsDesignSeeds.Manifest("lower-third", "operator-example", 1, "Operator example");
        manifest["fields"] = JsonNode.Parse("""
            [{"id":"name","type":"string","default":"First question","maxLength":64,"metadata":{"source":"test"}},
             {"id":"title","type":"string","default":"From Ali"},{"id":"label","type":"string","default":"Questions"},
             {"id":"size","type":"number","default":36,"minimum":12,"maximum":80}]
            """);
        return NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(manifest));
    }

    [Fact]
    public void OperatorLabelsAndVisibilityRoundTripWithoutAffectingBindingsOrSourceMetadata()
    {
        var original = Template();
        var edited = GraphicsTemplateEditor.SetOperatorField(original, "name", "Audience question", true);
        edited = GraphicsTemplateEditor.SetOperatorField(edited, "title", "Asked by", false);
        var fields = GraphicsTemplateEditor.TemplateFields(edited);
        Assert.Equal("Audience question", GraphicsOperatorFields.Label(fields[0], false));
        Assert.Equal("test", fields[0].ExtensionData!["metadata"].GetProperty("source").GetString());
        Assert.True(GraphicsOperatorFields.Visible(fields[0]));
        Assert.False(GraphicsOperatorFields.Visible(fields[1]));
        Assert.Equal("name", fields[0].Id);
        Assert.Equal("Question", GraphicsOperatorFields.Label(GraphicsTemplateEditor.TemplateFields(original)[0], true));
        Assert.Throws<InvalidDataException>(() => GraphicsTemplateEditor.SetOperatorField(edited, "name", "  ", true));
    }

    [Fact]
    public void NewQuestionCopyKeepsQuestionsAndAttributionAsItsOperatorFieldRoles()
    {
        var manifest = JsonNode.Parse(Template().Manifest)!.AsObject();
        GraphicsOperatorFields.PrepareNewDesign(manifest, question: true);
        var fields = GraphicsTemplateEditor.TemplateFields(NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(manifest)));
        Assert.True(GraphicsOperatorFields.Configured(fields));
        Assert.Equal(new[] { "Question", "Attribution" }, fields.Where(GraphicsOperatorFields.Visible).Select(f => GraphicsOperatorFields.Label(f, false)));
    }

    [Fact]
    public void TestingChangesOnlyThePrivateMonitorAndHonorsThePublishedSchema()
    {
        var document = GraphicsTemplateEditor.SetOperatorField(Template(), "size", "Type size", true);
        var fields = GraphicsTemplateEditor.TemplateFields(document);
        var template = new NativeGraphicsTemplate { TemplateId = "operator-example", TemplateVersion = 1, Runtime = "declarative", Fields = fields,
            Family = "lower-third", ManifestHash = document.Hash, Definition = JsonSerializer.Deserialize<JsonElement>(document.Manifest) };
        var state = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "test", Templates = [template] };
        var session = new GraphicsWorkspaceSession((_, _, _) => throw new InvalidOperationException("No live action during rehearsal"), () => state);
        session.Observe(state);
        session.Browse(template);
        var saved = session.Draft;
        session.SetOperatorTest(true);
        Assert.True(session.TryOperatorValue(fields[0], JsonSerializer.SerializeToElement("Longer copy?")));
        Assert.True(session.TryOperatorValue(fields[3], JsonSerializer.SerializeToElement(54)));
        Assert.False(session.TryOperatorValue(fields[3], JsonSerializer.SerializeToElement(999)));
        Assert.False(session.TryOperatorValue(fields[2], JsonSerializer.SerializeToElement("Hidden")));
        Assert.False(session.TryOperatorValue(fields[0] with { Id = "unknown" }, JsonSerializer.SerializeToElement("Other")));
        Assert.Equal("Longer copy?", session.Preview!.Fields.GetProperty("name").GetString());
        Assert.Equal(54, session.Preview.Fields.GetProperty("size").GetInt32());
        session.PlayPreview("in");
        Assert.Equal("in", session.PreviewPlay!.Mode);
        session.SetOperatorTest(false);
        Assert.Same(saved, session.Draft);
        Assert.False(session.Dirty);
        Assert.False(session.CanUndo);
        Assert.Null(session.PreviewPlay);
        Assert.Equal("First question", session.Preview!.Fields.GetProperty("name").GetString());
    }
}
