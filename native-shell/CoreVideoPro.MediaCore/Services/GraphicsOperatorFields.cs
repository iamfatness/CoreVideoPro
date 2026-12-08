using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The field contract shared by the on-show form and its private rehearsal.</summary>
public static class GraphicsOperatorFields
{
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);

    public static bool IsQuestionLook(string id) => id.EndsWith("-qa-question", StringComparison.Ordinal);
    private static JsonElement? Metadata(NativeGraphicsTemplateField field, string key) =>
        field.ExtensionData?.TryGetValue("metadata", out var metadata) == true && metadata.ValueKind == JsonValueKind.Object &&
        metadata.TryGetProperty(key, out var value) ? value : null;

    public static string Label(NativeGraphicsTemplateField field, bool question) =>
        Metadata(field, "label") is { ValueKind: JsonValueKind.String } value && value.GetString() is { Length: > 0 and <= 128 } label ? label :
        (question, field.Id) switch { (true, "name") => "Question", (true, "title") => "Attribution", _ => GraphicsTemplateEditor.HumanizeId(field.Id) };

    public static bool Visible(NativeGraphicsTemplateField field) =>
        Metadata(field, "operatorVisible") is { ValueKind: JsonValueKind.True or JsonValueKind.False } visible ? visible.GetBoolean() :
        field.Type == "string" && field.Id is not ("time" or "label") && !GraphicsDataTable.IsDataField(field.Id);

    internal static JsonObject PrepareNewDesign(JsonObject manifest, bool question = false)
    {
        if (manifest["fields"] is not JsonArray fields) return manifest;
        foreach (var field in fields.OfType<JsonObject>()) {
            if (field["metadata"] is null) field["metadata"] = new JsonObject();
            if (field["metadata"] is not JsonObject metadata) continue;
            var descriptor = field.Deserialize<NativeGraphicsTemplateField>(Json)!;
            metadata["operatorVisible"] ??= Visible(descriptor);
            if (question && descriptor.Id is "name" or "title")
                metadata["label"] ??= Label(descriptor, true);
        }
        return manifest;
    }

    public static bool Configured(IEnumerable<NativeGraphicsTemplateField> fields) =>
        fields.Any(f => Metadata(f, "operatorVisible") is { ValueKind: JsonValueKind.True or JsonValueKind.False });

    public static bool Valid(NativeGraphicsTemplateField field, JsonElement value) => GraphicsCommandRequest.ValidField(value, field);

    public static JsonElement DisplayValue(NativeGraphicsTemplateField field, IReadOnlyDictionary<string, JsonElement> values) =>
        values.TryGetValue(field.Id, out var value) ? value : field.Default ?? default;
}

public static partial class GraphicsTemplateEditor
{
    public static NativeGraphicsScratch SetOperatorField(NativeGraphicsScratch document, string id, string label, bool visible)
    {
        label = label.Trim();
        if (label.Length is < 1 or > 128 || label.Any(char.IsControl))
            throw new InvalidDataException("Enter an operator label of 1–128 printable characters.");
        var root = Read(document);
        var field = FindField(root, id) ?? throw new InvalidDataException("Variable was removed.");
        if (field["metadata"] is null) field["metadata"] = new JsonObject();
        if (field["metadata"] is not JsonObject metadata) throw new InvalidDataException("The field metadata must be an object.");
        metadata["label"] = label;
        metadata["operatorVisible"] = visible;
        return Commit(document, root);
    }
}
