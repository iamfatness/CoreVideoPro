using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed partial class GraphicsWorkspaceSession
{
    private NativeGraphicsDraft? _operatorDraft;
    private IReadOnlyList<NativeGraphicsTemplateField> _operatorSchema = [];
    private readonly Dictionary<string, JsonElement> _operatorValues = new(StringComparer.Ordinal);
    public bool OperatorTestActive => _operatorDraft is not null && ReferenceEquals(_operatorDraft, Draft);

    public void SetOperatorTest(bool active)
    {
        var next = active && Draft is { Declarative: true } ? Draft : null;
        if (ReferenceEquals(_operatorDraft, next)) return;
        _operatorDraft = next;
        _operatorSchema = next is not null && TemplateDocument is { } document ? GraphicsTemplateEditor.TemplateFields(document) : [];
        _operatorValues.Clear();
        if (next is not null) CompareOriginal = false;
        PreviewPlay = null;
        NotifyPreview();
    }

    public bool TryOperatorValue(NativeGraphicsTemplateField field, JsonElement value)
    {
        if (!OperatorTestActive || _operatorSchema.FirstOrDefault(f => f.Id == field.Id) is not { } current ||
            !GraphicsOperatorFields.Visible(current) || !GraphicsOperatorFields.Valid(current, value)) return false;
        if (_operatorValues.TryGetValue(field.Id, out var previous) && JsonElement.DeepEquals(value, previous)) return true;
        _operatorValues[field.Id] = value.Clone();
        NotifyPreview();
        return true;
    }

    private NativeGraphicsDraft? ApplyOperatorTestCopy(NativeGraphicsDraft? preview)
    {
        if (!OperatorTestActive || preview is null || _operatorValues.Count == 0 || CompareOriginal) return preview;
        var values = preview.Fields.EnumerateObject().ToDictionary(f => f.Name, f => f.Value, StringComparer.Ordinal);
        foreach (var pair in _operatorValues) values[pair.Key] = pair.Value;
        return preview with { Fields = JsonSerializer.SerializeToElement(values) };
    }
}
