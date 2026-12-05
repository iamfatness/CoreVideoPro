using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsPlayoutControl
{
    private GraphicsOperatorForm? _publishedForm;

    private IReadOnlyList<NativeGraphicsTemplateField> OperatorSchema(GraphicsPlaylistRow row) =>
        _attached is { } studio ? GraphicsRowFields.TemplateFieldsOf(row, studio.GraphicsWorkspace.State, studio.GraphicsLibrary.Document.Templates) : [];

    private static bool UsePublishedForm(GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplateField> schema) =>
        schema.Count > 0 && !row.IsNonInstance && row.Kind != GraphicsPlaylistRow.TileNames && (row.Feed == GraphicsPlaylistRow.QuestionFeed || GraphicsOperatorFields.Configured(schema));

    private static string? FieldSource(GraphicsPlaylistRow row, string id)
    {
        if (row.Feed is not null && id is "name" or "title") return row.Feed == GraphicsPlaylistRow.QuestionFeed ? "From the question queue" : "From the feed";
        if (row.Kind == GraphicsPlaylistRow.Guest && row.FollowSources &&
            (id is "name" or "title" || row.SourceMappings.ContainsKey(id))) return "From Sources";
        if (row.DataBinding is not null && GraphicsDataTable.IsDataField(id)) return "From the data source";
        if (row.Clock is not null && id == "time") return "From the clock";
        if (row.HasVariants && id is "name" or "title") return "From the names list";
        return null;
    }

    private static IReadOnlyDictionary<string, JsonElement> OperatorValues(GraphicsPlaylistRow row, GraphicsPlaylistEntry? entry)
    {
        if (entry is null) return row.Fields;
        var values = row.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        foreach (var binding in entry.Bindings) values[binding.Key] = JsonSerializer.SerializeToElement(binding.Value);
        return values;
    }

    private GraphicsOperatorForm MakePublishedForm(GraphicsPlaylistRow row, GraphicsPlaylistEntry? entry, IReadOnlyList<NativeGraphicsTemplateField> schema)
    {
        bool question = row.Feed == GraphicsPlaylistRow.QuestionFeed || GraphicsOperatorFields.IsQuestionLook(row.TemplateId);
        var form = new GraphicsOperatorForm(schema, question, "StudioOperatorField_", key => FieldSource(row, key), (field, value, final) => {
            if (_loading) return;
            var owner = row.Id + "|" + field.Id;
            if (value.ValueKind == JsonValueKind.Undefined) {
                if (_rowText.Owner == owner) _rowText.Clear();
                return;
            }
            Task Save()
            {
                var current = _attached?.GraphicsPlayout.Row(row.Id);
                if (current is null || current.TemplateId != row.TemplateId || current.TemplateVersion != row.TemplateVersion || FieldSource(current, field.Id) is not null)
                    return Task.CompletedTask;
                var existing = GraphicsOperatorFields.DisplayValue(field, current.Fields);
                if (existing.ValueKind != JsonValueKind.Undefined && JsonElement.DeepEquals(value, existing)) return Task.CompletedTask;
                return SaveRowAsync(row.Id, r => {
                    var fields = r.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
                    fields[field.Id] = value.Clone();
                    return r with { Fields = fields };
                });
            }
            if (final) _ = _rowText.Commit(Save);
            else _rowText.Track(owner, Save);
        });
        form.SetValues(OperatorValues(row, entry));
        return form;
    }
}
