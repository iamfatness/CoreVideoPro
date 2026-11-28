using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Designer delta edits (perf/designer-delta-edits): the property edits that turn the edited template
/// document the core already holds (<paramref name="baseScratch"/>) into the next one, in the form the core applies
/// (<c>native/src/graphics/GraphicsAuthoringDelta.h</c>): <c>{layer, set, unset}</c> per changed layer and one
/// <c>{root: true, set, unset}</c> for top-level keys other than <c>layers</c>. Null when the change is structural
/// (layers added, removed, reordered or regrouped, a layer's id changed) or the edits would not be smaller than the
/// document: the coordinator then sends the whole document, as it always did. Every value is the next document's
/// own JSON, so the core rebuilds exactly the document a full send would carry.</summary>
public static class GraphicsScratchDelta
{
    public const int MaxOps = 256, MaxKeys = 64;

    public static JsonArray? Ops(NativeGraphicsScratch baseScratch, NativeGraphicsScratch next)
    {
        if (baseScratch.Manifest is null || next.Manifest is null || baseScratch.PackageRoot != next.PackageRoot) return null;
        JsonObject before, after;
        try {
            if (JsonNode.Parse(baseScratch.Manifest) is not JsonObject b || JsonNode.Parse(next.Manifest) is not JsonObject a) return null;
            before = b; after = a;
        } catch (Exception ex) when (ex is JsonException or ArgumentException or InvalidOperationException) { return null; }
        var ops = new JsonArray();
        if (!Diff(before, after, root: true, op => ops.Add(op))) return null;
        if (!Layers(before["layers"], after["layers"], ops)) return null;
        if (ops.Count > MaxOps) return null;
        // Worth it only when clearly smaller than the document it replaces.
        if (ops.ToJsonString().Length * 2 > next.Manifest.Length) return null;
        return ops;
    }

    private static bool Layers(JsonNode? before, JsonNode? after, JsonArray ops)
    {
        if (before is not JsonArray b || after is not JsonArray a || b.Count != a.Count) return false;
        for (var i = 0; i < b.Count; ++i) {
            if (b[i] is not JsonObject left || a[i] is not JsonObject right) return false;
            var id = left["id"] is JsonValue lv && lv.TryGetValue<string>(out var l) ? l : null;
            var other = right["id"] is JsonValue rv && rv.TryGetValue<string>(out var r) ? r : null;
            if (id is null || id != other) return false;
            if ((left["children"] is null) != (right["children"] is null)) return false;
            if (!Diff(left, right, root: false, op => { op["layer"] = id; ops.Add(op); })) return false;
            if (left["children"] is not null && !Layers(left["children"], right["children"], ops)) return false;
        }
        return true;
    }

    // One op for this object's changed keys (layers: all but id/children; root: all but layers).
    private static bool Diff(JsonObject before, JsonObject after, bool root, Action<JsonObject> add)
    {
        var set = new JsonObject();
        var unset = new JsonArray();
        foreach (var (key, value) in after) {
            if (Skipped(key, root)) continue;
            if (!before.TryGetPropertyValue(key, out var old) || !JsonNode.DeepEquals(old, value)) set[key] = value?.DeepClone();
        }
        foreach (var (key, _) in before)
            if (!Skipped(key, root) && !after.ContainsKey(key)) unset.Add(key);
        if (set.Count + unset.Count == 0) return true;
        if (set.Count > MaxKeys || unset.Count > MaxKeys) return false;
        var op = new JsonObject();
        if (root) op["root"] = true;
        if (set.Count > 0) op["set"] = set;
        if (unset.Count > 0) op["unset"] = unset;
        add(op);
        return true;
    }

    private static bool Skipped(string key, bool root) => root ? key == "layers" : key is "id" or "children";
}
