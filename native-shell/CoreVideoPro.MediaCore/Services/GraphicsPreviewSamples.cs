using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Private copy probes. Only fields consumed by native text layers are
/// replaced; fonts, image IDs, clocks and accepted instance values remain intact.</summary>
public static class GraphicsPreviewSamples
{
    public const string LongestName = "Maximiliana Alexandra Montgomery-Wellington Fitzgerald";

    /// <summary>The Designer's sample buttons (and the first entries of the workspace's sample list):
    /// the draft as typed, the longest name, and the secondary line empty.</summary>
    public static IReadOnlyList<(string Id, string Label)> Buttons { get; } = [("current", "Typical"), ("longest-name", "Longest name"), ("blank", "Empty title")];
    public const string WaitingQuestion = "longest-waiting";
    public const string NoAttribution = "no-attribution";
    public static IReadOnlyList<(string Id, string Label)> QuestionButtons { get; } =
        [("current", "Current question"), (WaitingQuestion, "Longest waiting"), (NoAttribution, "No attribution")];
    public const string NoWaitingQuestion = "There is no other question waiting to preview.";

    public static JsonElement ApplyQuestion(NativeGraphicsDraft draft, string sample, GraphicsFeedQuestion? waiting)
    {
        var fields = draft.Fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone());
        // Name and title always; asker, location, flag and topic only where the draft has them, so an oh2 preview matches what would air.
        static bool Always(string id) => id is GraphicsPlaylistEntry.NameVariable or GraphicsPlaylistEntry.TitleVariable;
        if (sample == WaitingQuestion && waiting is not null) {
            foreach (var (id, value) in waiting.Fields())
                if (Always(id) || fields.ContainsKey(id)) fields[id] = JsonSerializer.SerializeToElement(value);
        } else if (sample == NoAttribution) {
            foreach (var id in GraphicsQuestionFlags.QuestionKeys)
                if (id == GraphicsPlaylistEntry.TitleVariable || (id != GraphicsPlaylistEntry.NameVariable && fields.ContainsKey(id)))
                    fields[id] = JsonSerializer.SerializeToElement("");
        }
        return JsonSerializer.SerializeToElement(fields);
    }

    /// <summary>The cue workspace's sample list, <see cref="Buttons"/> first.</summary>
    public static IReadOnlyList<(string Id, string Label)> All { get; } = [.. Buttons, ("short", "Short text"), ("long", "Long text"), ("unicode", "Unicode example")];

    public static JsonElement Apply(NativeGraphicsDraft draft, NativeGraphicsTemplate? template, string sample)
    {
        var values = draft.Fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone());
        var fields = template?.Fields ?? [];
        var textIds = new HashSet<string>(StringComparer.Ordinal);
        void Visit(JsonElement layers)
        {
            if (layers.ValueKind != JsonValueKind.Array) return;
            foreach (var layer in layers.EnumerateArray()) {
                if (layer.TryGetProperty("type", out var type) && type.GetString() == "text" &&
                    layer.TryGetProperty("text", out var text) && text.ValueKind == JsonValueKind.Object &&
                    text.TryGetProperty("field", out var field) && field.ValueKind == JsonValueKind.String)
                    textIds.Add(field.GetString()!);
                if (layer.TryGetProperty("children", out var children)) Visit(children);
            }
        }
        if (!draft.Declarative) {
            fields = [new() { Id = "name", Type = "string", MaxLength = 256 }, new() { Id = "title", Type = "string", MaxLength = 512 }];
            textIds.UnionWith(["name", "title"]);
        } else if (draft.Scratch is { } scratch) {
            // The draft's own variables win over the installed template's: the draft may add, rename or drop some.
            fields = GraphicsTemplateEditor.TemplateFields(scratch);
            using var document = JsonDocument.Parse(scratch.Manifest);
            if (document.RootElement.TryGetProperty("layers", out var layers)) Visit(layers);
        } else if (template?.Layers is { } layers) Visit(layers);
        else if (template?.Definition is { } definition && definition.TryGetProperty("layers", out var nodes)) Visit(nodes);
        var content = fields.Where(f => f.Type == "string" && f.Choices.Count == 0 && textIds.Contains(f.Id) && f.Id is not ("time" or "label")).ToArray();
        for (var index = 0; index < content.Length; index++) {
            var field = content[index];
            var text = sample switch {
                "short" => index == 0 ? "Ada" : "Host",
                "long" => index == 0 ? "Dr. Alexandra Montgomery-Williams — International Research Director" : "A longer secondary line to check wrapping, alignment and clipping",
                "longest-name" => index == 0 ? LongestName : values.GetValueOrDefault(field.Id) is { ValueKind: JsonValueKind.String } kept ? kept.GetString()! : "",
                "unicode" => index == 0 ? "Zoë · José · 日本語" : "العربية · Français · Español",
                "blank" => index == 0 ? values.GetValueOrDefault(field.Id) is { ValueKind: JsonValueKind.String } current ? current.GetString()! : "Ada" : "",
                _ => values.GetValueOrDefault(field.Id) is { ValueKind: JsonValueKind.String } current ? current.GetString()! : ""
            };
            var limited = new StringBuilder(); var bytes = 0;
            foreach (var rune in text.EnumerateRunes()) {
                if (bytes + rune.Utf8SequenceLength > (field.MaxLength ?? 512)) break;
                limited.Append(rune); bytes += rune.Utf8SequenceLength;
            }
            values[field.Id] = JsonSerializer.SerializeToElement(limited.ToString());
        }
        return JsonSerializer.SerializeToElement(values);
    }
}
