using System.Text.Json;

namespace CoreVideoPro.Control;

/// <summary>The single JSON-object argument the remote protocol v0 actions take (<c>args[0]</c>). The HTTP router
/// hands an object argument through as its raw JSON text (a String param), OSC sends a JSON string; both parse
/// here. Typed getters say which field is wrong; they never coerce a wrong type into a value.</summary>
public sealed class ControlRequestObject
{
    private readonly JsonElement _root;

    private ControlRequestObject(JsonElement root) => _root = root;

    /// <summary>An empty object: every field absent.</summary>
    public static ControlRequestObject Empty { get; } = new(JsonDocument.Parse("{}").RootElement.Clone());

    /// <summary>Parses <c>args[0]</c>. Absent, null or blank = <see cref="Empty"/>. Text that is not a JSON object fails.</summary>
    public static bool TryParse(IReadOnlyList<object?> args, out ControlRequestObject request, out string? error)
    {
        request = Empty;
        error = null;
        var raw = args.Count > 0 ? args[0] : null;
        switch (raw)
        {
            case null:
                return true;
            case JsonElement { ValueKind: JsonValueKind.Object } element:
                request = new ControlRequestObject(element.Clone());
                return true;
            case string text when string.IsNullOrWhiteSpace(text):
                return true;
            case string text:
                try
                {
                    using var document = JsonDocument.Parse(text);
                    if (document.RootElement.ValueKind != JsonValueKind.Object)
                    {
                        error = "args[0] must be a JSON object.";
                        return false;
                    }

                    request = new ControlRequestObject(document.RootElement.Clone());
                    return true;
                }
                catch (JsonException)
                {
                    error = "args[0] must be a JSON object.";
                    return false;
                }
            default:
                error = "args[0] must be a JSON object.";
                return false;
        }
    }

    /// <summary>Like <see cref="TryParse"/>, but a bare scalar <c>args[0]</c> (OSC <c>/cvp/input/preview 3</c>) is read as
    /// <c>{<paramref name="scalarField"/>: value}</c>. A number in text form ("3") is a number.</summary>
    public static bool TryParseOrScalar(IReadOnlyList<object?> args, string scalarField, out ControlRequestObject request, out string? error)
    {
        var raw = args.Count > 0 ? args[0] : null;
        object? scalar = raw switch
        {
            string text when text.TrimStart().StartsWith('{') => null,
            string text when double.TryParse(text, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var number) => number,
            string { Length: > 0 } text => text,
            int or long or double or float or bool => raw,
            _ => null
        };
        if (scalar is null) return TryParse(args, out request, out error);
        request = new ControlRequestObject(JsonSerializer.SerializeToElement(new Dictionary<string, object> { [scalarField] = scalar }));
        error = null;
        return true;
    }

    public bool Has(string name) => _root.TryGetProperty(name, out var value) && value.ValueKind != JsonValueKind.Null;

    public bool TryString(string name, out string? value, out string? error)
    {
        value = null;
        error = null;
        if (!_root.TryGetProperty(name, out var element) || element.ValueKind == JsonValueKind.Null) return true;
        if (element.ValueKind != JsonValueKind.String)
        {
            error = $"{name} must be a string.";
            return false;
        }

        value = element.GetString();
        return true;
    }

    public bool TryDouble(string name, out double? value, out string? error)
    {
        value = null;
        error = null;
        if (!_root.TryGetProperty(name, out var element) || element.ValueKind == JsonValueKind.Null) return true;
        if (element.ValueKind != JsonValueKind.Number || !element.TryGetDouble(out var number) || !double.IsFinite(number))
        {
            error = $"{name} must be a number.";
            return false;
        }

        value = number;
        return true;
    }

    /// <summary>A whole number (JSON <c>3</c> or <c>3.0</c>); a fraction is an error.</summary>
    public bool TryInt(string name, out int? value, out string? error)
    {
        value = null;
        if (!TryDouble(name, out var number, out error)) return false;
        if (number is null) return true;
        if (number.Value != Math.Truncate(number.Value) || number.Value is < int.MinValue or > int.MaxValue)
        {
            error = $"{name} must be a whole number.";
            return false;
        }

        value = (int)number.Value;
        return true;
    }

    public bool TryBool(string name, out bool? value, out string? error)
    {
        value = null;
        error = null;
        if (!_root.TryGetProperty(name, out var element) || element.ValueKind == JsonValueKind.Null) return true;
        if (element.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
        {
            error = $"{name} must be true or false.";
            return false;
        }

        value = element.GetBoolean();
        return true;
    }
}
