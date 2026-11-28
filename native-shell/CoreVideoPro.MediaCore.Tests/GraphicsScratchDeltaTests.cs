using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>perf/designer-delta-edits: the shell's delta, applied the way the core applies it
/// (native/src/graphics/GraphicsAuthoringDelta.h), rebuilds exactly the next document.</summary>
public sealed class GraphicsScratchDeltaTests
{
    private static JsonElement Document => JsonDocument.Parse("""
    {"schemaVersion":1,"templateId":"card","templateVersion":1,"name":"Card","family":"title","canvas":{"width":1920,"height":1080},"bounds":{"width":640,"height":200},"brandTokens":["brand.fontBody"],"fields":[{"id":"name","type":"string","default":"Ada","required":true}],"layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":640,"height":200,"fill":"#102030","metadata":{"publisher":"keep"}},{"id":"group","type":"group","x":20,"y":20,"width":600,"height":160,"children":[{"id":"heading","type":"text","text":{"field":"name"},"font":{"token":"brand.fontBody"},"fontSize":42,"color":"#FFFFFF","width":600,"height":100},{"id":"tag","type":"text","text":"LIVE","fontSize":20,"color":"#FFFFFF","width":100,"height":30}]}],"animations":{"in":{"type":"none"},"out":{"type":"none"}},"metadata":{"future":[1,2,3]}}
    """).RootElement.Clone();

    // The core's applier, transcribed: first layer with the id anywhere in the tree; set then unset.
    private static JsonObject Apply(JsonObject document, JsonArray ops)
    {
        var root = (JsonObject)document.DeepClone();
        foreach (var node in ops) {
            var op = (JsonObject)node!;
            JsonObject target = op.ContainsKey("root") ? root : Find((JsonArray)root["layers"]!, op["layer"]!.GetValue<string>())!;
            if (op["set"] is JsonObject set) foreach (var (key, value) in set) target[key] = value?.DeepClone();
            if (op["unset"] is JsonArray unset) foreach (var key in unset) target.Remove(key!.GetValue<string>());
        }
        return root;
    }
    private static JsonObject? Find(JsonArray layers, string id)
    {
        foreach (var node in layers) {
            if (node is not JsonObject layer) continue;
            if (layer["id"]?.GetValue<string>() == id) return layer;
            if (layer["children"] is JsonArray children && Find(children, id) is { } found) return found;
        }
        return null;
    }

    [Fact]
    public void RandomPropertyEditsRoundTripThroughTheDelta()
    {
        var random = new Random(1128);
        var current = NativeGraphicsScratch.From(Document);
        string[] layers = ["plate", "group", "heading", "tag"];
        string[] numbers = ["x", "y", "width", "height", "opacity", "fontSize"];
        for (var step = 0; step < 200; ++step) {
            var next = current;
            for (var edits = 1 + random.Next(3); edits > 0; --edits) {
                var layer = layers[random.Next(layers.Length)];
                var property = numbers[random.Next(numbers.Length)];
                if (property == "fontSize" && layer is "plate" or "group") property = "opacity";
                var value = property == "opacity" ? random.Next(101) / 100.0 : random.Next(1, 600) + random.Next(4) * 0.25;
                next = layer == "tag" && random.Next(4) == 0
                    ? GraphicsTemplateEditor.Set(next, layer, "text", JsonSerializer.SerializeToElement("Tag " + random.Next(1000)))
                    : GraphicsTemplateEditor.Set(next, layer, property, JsonSerializer.SerializeToElement(value));
            }
            var ops = GraphicsScratchDelta.Ops(current, next);
            Assert.NotNull(ops);
            var rebuilt = Apply((JsonObject)JsonNode.Parse(current.Manifest)!, ops);
            Assert.True(JsonNode.DeepEquals(JsonNode.Parse(next.Manifest), rebuilt), $"step {step}: {ops.ToJsonString()}");
            Assert.True(ops.ToJsonString().Length * 2 <= next.Manifest.Length);
            current = next;
        }
    }

    [Fact]
    public void UnchangedDocumentsHaveNoOpsAndStructuralChangesSendTheWholeDocument()
    {
        var original = NativeGraphicsScratch.From(Document);
        Assert.Empty(GraphicsScratchDelta.Ops(original, original)!);
        Assert.Null(GraphicsScratchDelta.Ops(original, GraphicsTemplateEditor.Add(original, "text")));  // a layer added
        var renamed = JsonNode.Parse(original.Manifest)!; renamed["layers"]![0]!["id"] = "slab";
        Assert.Null(GraphicsScratchDelta.Ops(original, NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(renamed))));
        Assert.Null(GraphicsScratchDelta.Ops(original, original with { PackageRoot = "C:/elsewhere" }));
    }

    [Fact]
    public void ADeltaScratchSerializesWithoutTheManifestAndAPlainOneIsUnchanged()
    {
        var options = new JsonSerializerOptions(JsonSerializerDefaults.Web);
        var original = NativeGraphicsScratch.From(Document);
        var plain = JsonSerializer.Serialize(original, options);
        Assert.DoesNotContain("\"base\"", plain);
        Assert.DoesNotContain("\"ops\"", plain);
        var delta = original with { Manifest = null!, Base = original.Hash, Ops = new JsonArray() };
        var wire = JsonNode.Parse(JsonSerializer.Serialize(delta, options))!.AsObject();
        Assert.False(wire.ContainsKey("manifest"));
        Assert.Equal(original.Hash, wire["base"]!.GetValue<string>());
        Assert.NotNull(wire["ops"]);
    }
}
