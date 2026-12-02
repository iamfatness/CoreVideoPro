namespace CoreVideoPro.MediaCore.Services;

/// <summary>Plain sentences for the graphics engine's reason codes on rail notices (W4 fix round 0; like <see cref="GraphicsInstallReasons"/>
/// for installs). The rail never shows a raw core code: a known code maps to its sentence, text that is already a sentence passes through,
/// and any other code becomes a plain fallback (the code itself goes to the log, not the operator).</summary>
public static class GraphicsCoreReasons
{
    public const string Fallback = "The graphics engine did not accept the change.";

    private static readonly Dictionary<string, string> Exact = new(StringComparer.Ordinal)
    {
        ["graphics-native-state-unavailable"] = "The graphics engine is not running yet.",
        ["graphics-command-overloaded"] = GraphicsInstallReasons.Busy,
        ["template-library-busy"] = GraphicsInstallReasons.Busy,
        ["template-import-busy"] = GraphicsInstallReasons.Busy,
        ["invalid-slot-settings"] = "The graphics engine refused these slot settings.",
        ["unsupported-graphics-action"] = "This graphics engine does not support that action. Update CoreVideo Pro.",
        ["thumbnail-queue-full"] = GraphicsInstallReasons.Busy,
        ["template-library-capacity"] = GraphicsInstallReasons.LibraryFull,
    };

    /// <summary>True when the text looks like a raw code (one lowercase word with hyphens or underscores, no spaces).</summary>
    public static bool IsCode(string? text) =>
        text is { Length: > 0 } t && !t.Contains(' ', StringComparison.Ordinal) && t.Any(c => c is '-' or '_') && t.All(c => char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c is '-' or '_' or '.');

    /// <summary>The sentence for <paramref name="reason"/>: a known code's sentence, a sentence unchanged, otherwise the plain fallback.</summary>
    public static string Describe(string? reason)
    {
        var text = (reason ?? "").Trim();
        if (text.Length == 0) return Fallback;
        if (Exact.TryGetValue(text, out var sentence)) return sentence;
        return IsCode(text) ? Fallback : text;
    }
}
