using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsTileNamesDesignTests
{
    private static readonly string[] Packs = ["corporate-clarity", "esports-neon", "minimal-line", "news-signal", "sports-kinetic", "studio-hour", "talk-studio", "worship-grace"];
    private const string MinimalFull = "news-signal/tile-name";
    private const string MinimalCompact = "news-signal/tile-name-compact";

    public static IEnumerable<object[]> ShippedPairs() => Packs.Select(p => new object[] { p + "/tile-name", p + "/tile-name-compact" });

    private static JsonNode Node(string rel) => JsonNode.Parse(File.ReadAllText(Path.Combine(ControlRepoPaths.Root, "native", "resources", "graphics-packs",
        rel.Split('/')[0], "templates", rel.Split('/')[1] + ".json")))!;
    private static JsonElement Load(string rel) => JsonSerializer.SerializeToElement(Node(rel));
    private static JsonElement Of(JsonNode n) => JsonSerializer.SerializeToElement(n);

    private static JsonElement WithBounds(JsonElement m, double w, double h) { var n = JsonNode.Parse(m.GetRawText())!; n["bounds"]!["width"] = w; n["bounds"]!["height"] = h; return Of(n); }
    private static JsonElement WithoutField(JsonElement m, string id) { var n = JsonNode.Parse(m.GetRawText())!; var f = n["fields"]!.AsArray(); foreach (var x in f.Where(x => (string?)x!["id"] == id).ToArray()) f.Remove(x); return Of(n); }
    private static JsonElement WithRequired(JsonElement m, string id, bool dropDefault = false)
    {
        var n = JsonNode.Parse(m.GetRawText())!;
        var f = n["fields"]!.AsArray().First(x => (string?)x!["id"] == id)!; f["required"] = true; if (dropDefault) f.AsObject().Remove("default"); return Of(n);
    }
    private static JsonElement WithFamily(JsonElement m, string family) { var n = JsonNode.Parse(m.GetRawText())!; n["family"] = family; return Of(n); }

    [Theory, MemberData(nameof(ShippedPairs))]
    public void EveryShippedPackPairPassesAtEverySize(string full, string compact)
    {
        foreach (var (_, _, scale) in GraphicsTileNamesLook.SizeChoices.Where(c => c.Scale <= 1.0))
        {
            Assert.Null(GraphicsTileNamesDesign.ContractRefusal(Load(full), "full", scale));
            Assert.Null(GraphicsTileNamesDesign.ContractRefusal(Load(compact), "compact", scale));
        }
    }

    [Fact]
    public void CompactTallerThan58PxIsRefusedWithItsHeight() =>
        Assert.Equal("Tile names: the compact plate is 60 px tall at this size; it must be at most 58 px to fit a 90 px tile. Make it shorter or pick a smaller size, then save again.",
            GraphicsTileNamesDesign.ContractRefusal(WithBounds(Load(MinimalCompact), 400, 60), "compact", 1.0));

    [Fact]
    public void FullTallerThan148PxIsRefusedWithItsHeight() =>
        Assert.Equal("Tile names: the full plate is 150 px tall at this size; it must be at most 148 px to fit a 180 px tile. Make it shorter or pick a smaller size, then save again.",
            GraphicsTileNamesDesign.ContractRefusal(WithBounds(Load(MinimalFull), 560, 150), "full", 1.0));

    [Fact]
    public void HeightScalesWithCanvasAndSize()
    {
        var tall = WithBounds(Load(MinimalCompact), 400, 60);
        Assert.NotNull(GraphicsTileNamesDesign.ContractRefusal(tall, "compact", 1.0));
        Assert.Null(GraphicsTileNamesDesign.ContractRefusal(tall, "compact", 0.9)); // 54 px
        var n = JsonNode.Parse(tall.GetRawText())!; n["canvas"]!["height"] = 2160; // half the reference height: 30 px
        Assert.Null(GraphicsTileNamesDesign.ContractRefusal(Of(n), "compact", 1.0));
    }

    [Fact] public void MissingNameIsRefused() => Assert.StartsWith("Tile names: the plate needs a text variable called name", GraphicsTileNamesDesign.ContractRefusal(WithoutField(Load(MinimalFull), "name"), "full", 1.0));
    [Fact] public void RequiredTitleIsRefused() => Assert.StartsWith("Tile names: title must be optional", GraphicsTileNamesDesign.ContractRefusal(WithRequired(Load(MinimalFull), "title"), "full", 1.0));
    [Fact] public void NotALowerThirdIsRefused() => Assert.StartsWith("Tile names: a name plate must be a lower third design", GraphicsTileNamesDesign.ContractRefusal(WithFamily(Load(MinimalFull), "title"), "full", 1.0));

    [Fact]
    public void OtherRequiredFieldWithoutDefaultIsRefusedByItsId()
    {
        var n = JsonNode.Parse(Load(MinimalFull).GetRawText())!;
        n["fields"]!.AsArray().Add(new JsonObject { ["id"] = "team", ["type"] = "string", ["required"] = true });
        Assert.Equal("Tile names: team is required, but people do not have one. Untick Required on team or give it a default, then save again.",
            GraphicsTileNamesDesign.ContractRefusal(Of(n), "full", 1.0));
    }

    [Fact]
    public void BudgetAcceptsTheHeaviestPackAtMAndRefusesAbove64MiB()
    {
        Assert.Null(GraphicsTileNamesDesign.BudgetRefusal(1_362_108, 614_332, 1.0));
        // 16 x 5,000,000 B = 76.3 MiB (the brief's 75.4 is an arithmetic slip).
        Assert.Equal("Tile names: these plates would need 76.3 MiB of graphics memory for 16 people (full and compact plates); the limit is 64 MiB. Simplify the design or pick a smaller size. Nothing was saved.",
            GraphicsTileNamesDesign.BudgetRefusal(3_000_000, 2_000_000, 1.0));
        Assert.Equal("Tile names: the core has not measured this plate yet. Try Save again in a moment. Nothing was saved.", GraphicsTileNamesDesign.BudgetRefusal(0, 614_332, 1.0));
        Assert.StartsWith("Tile names: the core has not measured", GraphicsTileNamesDesign.BudgetRefusal(1_362_108, 0, 1.0));
    }

    [Fact]
    public void StampSetsMetadataTileNameAndKeepsTheRest()
    {
        var m = Node(MinimalCompact);
        var before = m["metadata"]!.AsObject().Where(p => p.Key != "tileName").ToDictionary(p => p.Key, p => p.Value!.ToJsonString());
        var stamped = GraphicsTileNamesDesign.Stamp(m, "compact");
        Assert.Equal("compact", (string?)stamped["metadata"]!["tileName"]);
        foreach (var (k, v) in before) Assert.Equal(v, stamped["metadata"]![k]!.ToJsonString());
        Assert.Equal(m["templateId"]!.ToJsonString(), stamped["templateId"]!.ToJsonString());
    }
}
