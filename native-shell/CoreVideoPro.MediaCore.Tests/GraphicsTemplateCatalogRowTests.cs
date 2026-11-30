using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P4 final review I3 (interim): the core sends each template document once per catalog row. The row IS the package document
/// plus the core's own keys (runtime, thumbnail, packageRoot, pack, builtIn, tileName, manifestHash); the old duplicate <c>definition</c>
/// copy is gone. <see cref="NativeGraphicsTemplate.Definition"/> is the exact document, rebuilt from the row by dropping only the core's keys.</summary>
public sealed class GraphicsTemplateCatalogRowTests
{
    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);

    private const string Document = """{"schemaVersion":1,"templateId":"t","templateVersion":2,"name":"T","family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":10,"height":10},"metadata":{"tileName":"full","label":"x"},"fields":[{"id":"name","type":"string","default":"Ada","metadata":{"k":1}}],"layers":[{"id":"r","type":"rect","x":0,"y":0,"width":10,"height":10}],"animations":{"in":{"type":"fade","durationMs":200}},"brandTokens":["brand.primary"],"defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}}""";

    private static string RowOf(string document, string extra) => document[..^1] + "," + extra + "}";

    [Fact]
    public void DefinitionIsTheDocumentRebuiltFromTheRowWithoutTheCoresKeys()
    {
        var row = RowOf(Document, "\"runtime\":\"declarative\",\"thumbnail\":{\"state\":\"pending\"},\"packageRoot\":\"C:/p\",\"pack\":{\"id\":\"p\",\"name\":\"P\"},\"builtIn\":true,\"tileName\":\"full\",\"manifestHash\":\"ab\"");
        var state = JsonSerializer.Deserialize<NativeGraphicsState>("{\"templates\":[" + row + "]}", Web)!;
        var template = Assert.Single(state.Templates);
        Assert.Equal(("t", 2, "full", "C:/p", "p"), (template.TemplateId, template.TemplateVersion, template.TileName, template.PackageRoot, template.Pack!.Id));
        Assert.Equal("Ada", Assert.Single(template.Fields).Default!.Value.GetString());
        Assert.True(template.Definition is { } definition && JsonElement.DeepEquals(JsonDocument.Parse(Document).RootElement, definition),
            template.Definition?.GetRawText());
    }

    [Fact]
    public void ACompatibilityPresetHasNoDefinition()
    {
        var state = JsonSerializer.Deserialize<NativeGraphicsState>("""{"templates":[{"templateId":"broadcast","templateVersion":1,"name":"broadcast","family":"lower-third","runtime":"compatibility","thumbnail":{"state":"not-requested"}}]}""", Web)!;
        Assert.Null(Assert.Single(state.Templates).Definition);
    }

    [Fact]
    public void AnExplicitDefinitionStillWins()
    {
        // Older cores (and contract fixtures) still send "definition": it is used as given.
        var row = RowOf(Document, "\"runtime\":\"declarative\",\"definition\":{\"templateId\":\"exact\"}");
        var template = Assert.Single(JsonSerializer.Deserialize<NativeGraphicsState>("{\"templates\":[" + row + "]}", Web)!.Templates);
        Assert.Equal("exact", template.Definition!.Value.GetProperty("templateId").GetString());
    }

    [Fact]
    public void AnInitialisedDefinitionIsKeptAndRoundTrips()
    {
        var template = new NativeGraphicsTemplate { TemplateId = "t", Runtime = "declarative", Definition = JsonDocument.Parse(Document).RootElement.Clone() };
        Assert.Equal("t", template.Definition!.Value.GetProperty("templateId").GetString());
        var back = JsonSerializer.Deserialize<NativeGraphicsTemplate>(JsonSerializer.Serialize(template, Web), Web)!;
        Assert.True(JsonElement.DeepEquals(template.Definition.Value, back.Definition!.Value));
    }
}
