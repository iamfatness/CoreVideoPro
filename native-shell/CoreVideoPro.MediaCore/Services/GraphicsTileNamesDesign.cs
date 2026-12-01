using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The contract a Designer design must meet to be a tile name plate (1.3.0, W3): a lower third with a required text variable
/// <c>name</c>, an optional <c>title</c>, a compact plate that fits the smallest 90 px tile, and 16 full + 16 compact plates inside the
/// 64 MiB plate budget. Pure; every refusal names its reason and nothing is saved on a refusal.</summary>
public static class GraphicsTileNamesDesign
{
    /// <summary>90 px minimum tile minus the 16 px inset on each edge.</summary>
    public const double CompactMaxHeightPx = 58;
    /// <summary>180 px tile (the compact switch) minus the 16 px inset on each edge.</summary>
    public const double FullMaxHeightPx = 148;

    private const string Prefix = "Tile names: ";

    /// <summary>Null when <paramref name="manifest"/> is a valid <paramref name="variant"/> ("full" or "compact") plate at
    /// <paramref name="scale"/>; else the first refusal. Height is bounds.height x 1080 / canvas.height x scale.</summary>
    public static string? ContractRefusal(JsonElement manifest, string variant, double scale)
    {
        if (manifest.ValueKind != JsonValueKind.Object) return Prefix + "a name plate must be a lower third design. Nothing was saved.";
        if (!(manifest.TryGetProperty("family", out var family) && family.ValueKind == JsonValueKind.String && family.GetString() == "lower-third"))
            return Prefix + "a name plate must be a lower third design. Nothing was saved.";

        var fields = manifest.TryGetProperty("fields", out var f) && f.ValueKind == JsonValueKind.Array ? f.EnumerateArray().ToArray() : [];
        static string? Id(JsonElement e) => e.ValueKind == JsonValueKind.Object && e.TryGetProperty("id", out var i) && i.ValueKind == JsonValueKind.String ? i.GetString() : null;
        static bool Required(JsonElement e) => e.TryGetProperty("required", out var r) && r.ValueKind == JsonValueKind.True;

        if (!fields.Any(e => Id(e) == "name" && e.TryGetProperty("type", out var t) && t.ValueKind == JsonValueKind.String && t.GetString() == "string"))
            return Prefix + "the plate needs a text variable called name (each person's name goes there). Add it under Variables, then save again.";
        if (fields.Any(e => Id(e) == "title" && Required(e)))
            return Prefix + "title must be optional, because some people have no title. Untick Required on title, then save again.";
        foreach (var e in fields)
        {
            var id = Id(e);
            if (id is null or "name" or "title" || !Required(e) || e.TryGetProperty("default", out _)) continue;
            return Prefix + $"{id} is required, but people do not have one. Untick Required on {id} or give it a default, then save again.";
        }

        var canvasH = manifest.TryGetProperty("canvas", out var c) && c.ValueKind == JsonValueKind.Object && c.TryGetProperty("height", out var ch) && ch.TryGetDouble(out var cv) && cv > 0 ? cv : 1080;
        var boundsH = manifest.TryGetProperty("bounds", out var b) && b.ValueKind == JsonValueKind.Object && b.TryGetProperty("height", out var bh) && bh.TryGetDouble(out var bv) ? bv : 0;
        var height = boundsH * 1080 / canvasH * scale;
        var compact = variant == "compact";
        var max = compact ? CompactMaxHeightPx : FullMaxHeightPx;
        if (height > max)
            return string.Create(CultureInfo.InvariantCulture, $"{Prefix}the {(compact ? "compact" : "full")} plate is {height:0} px tall at this size; it must be at most {max:0} px to fit a {(compact ? 90 : 180)} px tile. Make it shorter or pick a smaller size, then save again.");
        return null;
    }

    /// <summary>Null when 16 x (full + compact) x scale^2 bytes fit <see cref="GraphicsTileNamesLook.GpuBudgetBytes"/>; zero for either
    /// byte count means the core has not measured the plate.</summary>
    public static string? BudgetRefusal(long fullBytes, long compactBytes, double scale)
    {
        if (fullBytes <= 0 || compactBytes <= 0) return Prefix + "the core has not measured this plate yet. Try Save again in a moment. Nothing was saved.";
        var total = 16.0 * (fullBytes + compactBytes) * scale * scale;
        if (total <= GraphicsTileNamesLook.GpuBudgetBytes) return null;
        return string.Create(CultureInfo.InvariantCulture, $"{Prefix}these plates would need {total / (1024.0 * 1024.0):0.#} MiB of graphics memory for 16 people (full and compact plates); the limit is 64 MiB. Simplify the design or pick a smaller size. Nothing was saved.");
    }

    /// <summary>A copy of <paramref name="manifest"/> with <c>metadata.tileName</c> set to <paramref name="variant"/>; every other key kept.</summary>
    public static JsonNode Stamp(JsonNode manifest, string variant)
    {
        var copy = JsonNode.Parse(manifest.ToJsonString())!;
        var root = copy.AsObject();
        if (root["metadata"] is not JsonObject metadata) { metadata = new JsonObject(); root["metadata"] = metadata; }
        metadata["tileName"] = variant;
        return copy;
    }
}
