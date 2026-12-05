using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public static partial class GraphicsTemplateEditor
{
    public static (double Width, double Height)? GraphicSize(NativeGraphicsScratch scratch)
    {
        using var document = JsonDocument.Parse(scratch.Manifest);
        if (!document.RootElement.TryGetProperty("bounds", out var bounds) || bounds.ValueKind != JsonValueKind.Object ||
            !bounds.TryGetProperty("width", out var w) || w.ValueKind != JsonValueKind.Number || !w.TryGetDouble(out var width) ||
            !bounds.TryGetProperty("height", out var h) || h.ValueKind != JsonValueKind.Number || !h.TryGetDouble(out var height))
            return null;
        return (width, height);
    }

    public static NativeGraphicsScratch ResizeToCanvas(NativeGraphicsScratch scratch, double widthFraction, double heightFraction)
    {
        using var doc = JsonDocument.Parse(scratch.Manifest);
        var canvas = doc.RootElement.GetProperty("canvas");
        var height = heightFraction == 0 ? doc.RootElement.GetProperty("bounds").GetProperty("height").GetDouble()
            : Math.Round(canvas.GetProperty("height").GetDouble() * heightFraction);
        return ResizeGraphic(scratch, Math.Round(canvas.GetProperty("width").GetDouble() * widthFraction), height);
    }

    /// <summary>Reshape the authored graphic, in reference pixels. A wrapping paragraph provides the
    /// stretch region, so its header stays at the top and its attribution follows the bottom edge.
    /// Keep type, strokes, padding, images and small decorations at their designed size.</summary>
    public static NativeGraphicsScratch ResizeGraphic(NativeGraphicsScratch scratch, double width, double height)
    {
        if (!double.IsFinite(width) || !double.IsFinite(height) || width is < 1 or > 8192 || height is < 1 or > 8192)
            throw new InvalidDataException("Enter a graphic width and height between 1 and 8192 pixels.");
        var root = Read(scratch);
        var bounds = root["bounds"] as JsonObject ?? throw new InvalidDataException("This template has no graphic dimensions.");
        var oldWidth = Literal(bounds, "width");
        var oldHeight = Literal(bounds, "height");
        if (oldWidth == width && oldHeight == height) return scratch;

        ResizeContents(root["layers"]!.AsArray(), oldWidth, oldHeight, width, height);
        bounds["width"] = Number(width);
        bounds["height"] = Number(height);
        return Commit(scratch, root) with { PackageRoot = scratch.PackageRoot };
    }

    private static bool Wraps(JsonObject node) =>
        TypeOf(node) == "text" && node["overflow"]?.ToString() == "wrap-then-ellipsis";

    private static void ResizeContents(JsonArray layers, double oldWidth, double oldHeight, double width, double height, string flow = "none")
    {
        var nodes = layers.OfType<JsonObject>().ToArray();
        var body = nodes.Where(n => Wraps(n) && (n["y"] is null || IsNumber(n, "y")) && IsNumber(n, "height"))
            .OrderByDescending(n => Literal(n, "height")).FirstOrDefault();
        var seamY = body is null ? oldHeight / 2 : Literal(body, "y") + Literal(body, "height") / 2;
        foreach (var node in nodes) {
            var oldW = Literal(node, "width");
            var oldH = Literal(node, "height");
            bool movedX = ResizeAxis(node, "x", "width", oldWidth, width, oldWidth / 2, flow == "horizontal" ? node == body : null);
            bool movedY = ResizeAxis(node, "y", "height", oldHeight, height, seamY, flow == "vertical" ? node == body : null);
            if (!movedX && !movedY) continue;
            if (node["metadata"] is JsonObject metadata && metadata["editorLocked"] is JsonValue flag && flag.TryGetValue<bool>(out var locked) && locked)
                throw new InvalidOperationException($"Unlock {IdOf(node)} before reshaping the graphic.");

            var w = Literal(node, "width");
            var h = Literal(node, "height");
            if (Wraps(node) && h != oldH && IsNumber(node, "fontSize") && node["maxLines"] is not JsonObject) {
                var lineHeight = Literal(node, "fontSize") * (IsNumber(node, "lineHeight") ? Literal(node, "lineHeight") : 1.2);
                node["maxLines"] = Number(Math.Clamp(Math.Floor(h / lineHeight + 0.001), 1, 3));
            }
            // Keep the group's padding. Along its flow axis the renderer positions the following siblings
            // automatically, so only the paragraph absorbs that change; cross-axis widths remain editable.
            if (node["children"] is JsonArray children && (w != oldW || h != oldH) &&
                (node["padding"] is null || IsNumber(node, "padding"))) {
                var padding = 2 * Literal(node, "padding");
                ResizeContents(children, oldW - padding, oldH - padding, w - padding, h - padding, FlowOf(node));
            }
        }
    }

    private static bool ResizeAxis(JsonObject node, string position, string size, double oldLength, double length, double seam, bool? flowStretch)
    {
        var delta = length - oldLength;
        // The core resolves field-driven coordinates, automatic widths and native flow. Preserve those bindings.
        if (delta == 0 || flowStretch == false || !IsNumber(node, size) || (node[position] is not null && !IsNumber(node, position))) return false;
        var start = Literal(node, position);
        var extent = Literal(node, size);
        var middle = start + extent / 2;
        var kind = TypeOf(node);
        bool spansSeam = start < seam && start + extent > seam;
        bool stretches = kind is "rect" or "ellipse" or "line" or "group" or "text" or "crawl";
        if (flowStretch == true || (spansSeam && stretches && (extent >= oldLength / 2 || Wraps(node)))) {
            var newExtent = extent + delta;
            if (newExtent < 1 || newExtent > 8192)
                throw new InvalidOperationException($"That graphic size leaves no usable space for {IdOf(node)}.");
            node[size] = Number(newExtent);
            return true;
        }
        // End-aligned elements travel with their edge, centred decorations with the centre.
        var shift = Math.Abs(middle - seam) < 0.5 ? delta / 2 : middle > seam ? delta : 0;
        if (shift == 0) return false;
        var next = start + shift;
        if (next < 0 || next > 8192)
            throw new InvalidOperationException($"That graphic size puts {IdOf(node)} outside the design area.");
        node[position] = Number(next);
        return true;
    }
}
