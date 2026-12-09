using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One text variable an operator types on an Operate playlist row.</summary>
public sealed record GraphicsRowTypeableField(string Id, string Label, int? MaxLength);

/// <summary>Spec §4: "where values come from stays on the playlist row … or typed". Which of a row's
/// template variables the Operate inspector offers as a text box, and how a typed value lands on
/// the row. Playout sends <see cref="GraphicsPlaylistRow.Fields"/> and overlays only the Sources
/// keys (name, title) on a Guest row that follows Sources, so a typed extra variable reaches air.</summary>
public static class GraphicsRowFields
{
    internal static IReadOnlyDictionary<string, JsonElement> RowOverrides(
        GraphicsPlaylistRow existing, GraphicsPlaylistRow edited, NativeGraphicsTemplate template)
    {
        // A private draft includes the template defaults for preview. A geometry-only save
        // must let a sparse row continue following those defaults the next time its look changes.
        var overrides = new Dictionary<string, JsonElement>(edited.Fields, StringComparer.Ordinal);
        foreach (var field in template.Fields) {
            if (existing.Fields.ContainsKey(field.Id) || field.Default is not { } sample ||
                !edited.Fields.TryGetValue(field.Id, out var value) || !JsonElement.DeepEquals(value, sample)) continue;
            overrides.Remove(field.Id);
        }
        // The feed can advance while the Designer holds the previous question or headline. A question row protects every question key
        // (asker, location, flag and topic too, final fix wave I2).
        if (existing.Feed is not null) {
            IEnumerable<string> fed = existing.Feed == GraphicsPlaylistRow.QuestionFeed ? GraphicsQuestionFlags.QuestionKeys
                : [GraphicsPlaylistEntry.NameVariable, GraphicsPlaylistEntry.TitleVariable];
            foreach (var id in fed) {
                if (existing.Fields.TryGetValue(id, out var value)) overrides[id] = value;
                else overrides.Remove(id);
            }
        }
        return overrides;
    }

    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    /// <summary>Keys the inspector already handles (row name, Title line / Sources) or the template fills itself (clock, LIVE label).</summary>
    public static readonly IReadOnlyList<string> Handled = ["name", "title", "time", "label"];

    /// <summary>The declarative variables of the row's exact template pin: the installed template when the
    /// core has it, else the saved pin's manifest. A compatibility template or an empty row has none.</summary>
    public static IReadOnlyList<NativeGraphicsTemplateField> TemplateFieldsOf(GraphicsPlaylistRow row, NativeGraphicsState? state, IReadOnlyList<GraphicsSavedTemplate> pins)
    {
        var id = row.Image?.TemplateId ?? row.TemplateId; var version = row.Image?.TemplateVersion ?? row.TemplateVersion;
        if (id.Length == 0) return [];
        if (state?.Templates.FirstOrDefault(t => t.TemplateId == id && t.TemplateVersion == version) is { } installed)
            return installed.Runtime == "declarative" ? installed.Fields : [];
        if (pins.FirstOrDefault(p => p.TemplateId == id && p.TemplateVersion == version) is not { } pin ||
            pin.Definition.ValueKind != JsonValueKind.Object || !pin.Definition.TryGetProperty("layers", out _)) return [];
        try { return pin.Definition.Deserialize<NativeGraphicsTemplate>(Json)?.Fields ?? []; }
        catch (JsonException) { return []; }
    }

    /// <summary>Every free-text variable other than <see cref="Handled"/> and the row's own Title line
    /// (<paramref name="titleKey"/>). Variables with a fixed choice list are not typed.</summary>
    public static IReadOnlyList<GraphicsRowTypeableField> Typeable(GraphicsPlaylistRow row, NativeGraphicsState? state, IReadOnlyList<GraphicsSavedTemplate> pins, string? titleKey = null) =>
        TemplateFieldsOf(row, state, pins)
            .Where(f => f.Type == "string" && f.Choices.Count == 0 && !Handled.Contains(f.Id) && f.Id != titleKey && (row.DataBinding is null || !GraphicsDataTable.IsDataField(f.Id)))
            .Select(f => new GraphicsRowTypeableField(f.Id, LabelOf(f), f.MaxLength)).ToArray();

    public static bool CanOverrideLayoutField(NativeGraphicsTemplateField field) =>
        field.Id is not ("time" or "label") && !GraphicsDataTable.IsDataField(field.Id) &&
        field.Type is "string" or "number" or "boolean" or "color";

    public static bool ValidLayoutOverride(NativeGraphicsTemplateField field, JsonElement value) =>
        value.ValueKind != JsonValueKind.Undefined && CanOverrideLayoutField(field) && GraphicsCommandRequest.ValidField(value, field) &&
        (field.Type != "color" || System.Text.Encoding.UTF8.GetByteCount(value.GetString()!) <= (field.MaxLength ?? 128));

    // Variables Operate offers no box for (the row name is the row's own Name; clock and LIVE label fill themselves)
    // follow the Designer instead (final re-review I4).
    private static readonly IReadOnlyList<string> NotTypedOnTheRow = ["name", "time", "label"];
    internal static IReadOnlyDictionary<string, JsonElement> ApplyPinnedFieldEdits(GraphicsPlaylistRow row, NativeGraphicsTemplate template,
        JsonElement original, JsonElement edited)
    {
        var fields = row.Fields.ToDictionary(StringComparer.Ordinal);
        foreach (var field in template.Fields) {
            if (!edited.TryGetProperty(field.Id, out var value) || !original.TryGetProperty(field.Id, out var before) ||
                JsonElement.DeepEquals(value, before) || !GraphicsOperatorFields.Valid(field, value)) continue;
            var latest = GraphicsOperatorFields.DisplayValue(field, row.Fields);
            if (latest.ValueKind != JsonValueKind.Undefined && JsonElement.DeepEquals(before, latest)) fields[field.Id] = value.Clone();
        }
        return RowOverrides(row, row with { Fields = fields }, template);
    }
    /// <summary>Reconcile the new design with values an operator set on the row.
    /// Older templates without a published form keep their legacy text editing behavior.</summary>
    public static GraphicsPlaylistRow KeepTyped(GraphicsPlaylistRow pinned, GraphicsPlaylistRow? existing,
        IReadOnlyList<NativeGraphicsTemplateField>? schema = null, JsonElement? originalFields = null)
    {
        if (existing is null) return pinned;
        var fields = pinned.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        if (schema is not null && GraphicsOperatorFields.Configured(schema)) {
            foreach (var field in schema.Where(GraphicsOperatorFields.Visible)) {
                if (!existing.Fields.TryGetValue(field.Id, out var saved) ||
                    !GraphicsOperatorFields.Valid(field, saved)) continue;
                // When both editors started with the same value, the author's edit can travel with the
                // design. A newer override typed in Studio wins a conflict, including false, zero or "".
                if (originalFields is { ValueKind: JsonValueKind.Object } original &&
                    original.TryGetProperty(field.Id, out var before) && JsonElement.DeepEquals(saved, before)) continue;
                fields[field.Id] = saved.Clone();
            }
            return pinned with { Fields = fields };
        }
        foreach (var key in fields.Keys.ToArray())
            if (!NotTypedOnTheRow.Contains(key) && fields[key].ValueKind == JsonValueKind.String && existing.Fields.TryGetValue(key, out var typed) &&
                typed.ValueKind == JsonValueKind.String && typed.GetString() is { Length: > 0 }) fields[key] = typed.Clone();
        return pinned with { Fields = fields };
    }

    public static GraphicsPlaylistRow WithText(GraphicsPlaylistRow row, string key, string value)
    {
        var fields = row.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        fields[key] = JsonSerializer.SerializeToElement(value);
        return row with { Fields = fields };
    }
    public static string Text(GraphicsPlaylistRow row, string key) =>
        row.Fields.TryGetValue(key, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";

    private static string LabelOf(NativeGraphicsTemplateField field) =>
        field.ExtensionData?.TryGetValue("metadata", out var metadata) == true && metadata.ValueKind == JsonValueKind.Object &&
        metadata.TryGetProperty("label", out var label) && label.ValueKind == JsonValueKind.String && label.GetString() is { Length: > 0 and <= 128 } friendly
            ? friendly : GraphicsTemplateEditor.HumanizeId(field.Id);
}
