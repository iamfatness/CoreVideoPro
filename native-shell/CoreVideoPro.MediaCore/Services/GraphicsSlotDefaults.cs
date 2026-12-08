using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P2: the slot a playlist row claims when the operator has not chosen one.</summary>
public static class GraphicsSlotDefaults
{
    public static string For(GraphicsPlaylistRow row, NativeGraphicsTemplate? template)
    {
        if (row.Kind == GraphicsPlaylistRow.Guest) return GraphicsSlots.LowerThird;
        if (row.Kind == GraphicsPlaylistRow.TileNames) return GraphicsSlots.TileNames;
        if (row.Kind == GraphicsPlaylistRow.Sponsor) return GraphicsSlots.FullScreen;
        if (row.Kind is GraphicsPlaylistRow.WebPage or GraphicsPlaylistRow.Caption) return GraphicsSlots.Free;
        if (row.Feed is GraphicsPlaylistRow.QuestionFeed or GraphicsPlaylistRow.HeadlineFeed) return GraphicsSlots.LowerThird;
        return ForTemplate(template, row.Placement);
    }

    public static string ForTemplate(NativeGraphicsTemplate? template, NativeGraphicsPlacement? placement = null)
    {
        if (template is null) return GraphicsSlots.Free;
        var anchor = placement?.Anchor ?? template.DefaultPlacement?.Anchor ?? "";
        switch (template.Family)
        {
            case "lower-third": return HasCrawl(template) ? GraphicsSlots.Ticker : GraphicsSlots.LowerThird;
            case "bug": return Corner(anchor);
            case "clock" or "countdown": return GraphicsSlots.Clock;
            case "title":
                return Area(template) >= 0.5 ? GraphicsSlots.FullScreen : anchor.StartsWith("lower", StringComparison.Ordinal) ? GraphicsSlots.LowerThird : GraphicsSlots.Free;
            case "" when template.Runtime == "image":
                return Area(template) >= 0.5 ? GraphicsSlots.FullScreen : Corner(anchor);
            default: return GraphicsSlots.Free;
        }
    }

    public static string Effective(GraphicsPlaylistRow row, NativeGraphicsTemplate? template) =>
        row.Stack ? GraphicsSlots.Free : row.Slot ?? For(row, template);

    private static string Corner(string anchor) => anchor switch
    {
        "upper-left" => GraphicsSlots.CornerTopLeft,
        "lower-left" => GraphicsSlots.CornerBottomLeft,
        "lower-right" => GraphicsSlots.CornerBottomRight,
        _ => GraphicsSlots.CornerTopRight,
    };

    private static double Area(NativeGraphicsTemplate template) =>
        template.Bounds is { ValueKind: JsonValueKind.Object } b && b.TryGetProperty("width", out var w) && b.TryGetProperty("height", out var h) &&
        w.TryGetDouble(out var width) && h.TryGetDouble(out var height) ? width * height / (1920.0 * 1080.0) : 0;

    private static bool HasCrawl(NativeGraphicsTemplate template) =>
        template.Definition is { ValueKind: JsonValueKind.Object } d && d.TryGetProperty("layers", out var layers) && ContainsCrawl(layers) ||
        template.Layers is { } own && ContainsCrawl(own);

    private static bool ContainsCrawl(JsonElement node)
    {
        switch (node.ValueKind)
        {
            case JsonValueKind.Array: return node.EnumerateArray().Any(ContainsCrawl);
            case JsonValueKind.Object:
                if (node.TryGetProperty("type", out var type) && type.ValueKind == JsonValueKind.String && type.GetString() == "crawl") return true;
                return node.EnumerateObject().Any(p => p.Value.ValueKind is JsonValueKind.Array or JsonValueKind.Object && ContainsCrawl(p.Value));
            default: return false;
        }
    }
}
