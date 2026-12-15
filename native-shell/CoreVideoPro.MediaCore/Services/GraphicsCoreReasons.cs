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
        // W6 Task 6.2 fix round 3: the group hold table is full (64), never reachable for a group with plates.
        ["graphics-group-holds-full"] = "Tile names could not be held down: too many hidden name groups. Show or remove an old Tile names row, then try again.",
        ["cleared-group-holds-full"] = "Cleared. Some tile names could not be held down; the next cut may bring them back.",
        // #1420 pack motion style.
        ["graphics-motion-style-unknown"] = "This graphic's style pack is not installed in the graphics engine, so its motion cannot play. Reinstall the pack or pick another look.",
        ["invalid-motion-style"] = "The graphics engine refused this graphic's motion style.",
        ["graphics-motion-style-preparing"] = "The graphic's pack motion is still being prepared. It retries by itself.",
        ["motion-style-slow"] = "The graphic's pack motion is taking longer than usual to prepare. Retry when ready.",
        ["graphics-hold-outside-scenes"] = "Tile names are not held down: Program is not in a scene that names people.",
    };

    /// <summary>True when the text looks like a raw code (one lowercase word with hyphens or underscores, no spaces).</summary>
    public static bool IsCode(string? text) =>
        text is { Length: > 0 } t && !t.Contains(' ', StringComparison.Ordinal) && t.Any(c => c is '-' or '_') && t.All(c => char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c is '-' or '_' or '.');

    /// <summary>The sentence for <paramref name="reason"/>: a known code's sentence, a sentence unchanged, otherwise the plain fallback.</summary>
    /// <summary>W6 ruling I5: the core's code for a crawl whose preparation can never fit, as <c>crawl-exceeds-preparation-space:N:MiB</c>.</summary>
    public const string CrawlBeyondBudgetCode = "crawl-exceeds-preparation-space";

    /// <summary>The words for a crawl too long for the canvas (the core's <see cref="CrawlBeyondBudgetCode"/>).</summary>
    public static string CrawlBeyondBudget(long items, long mib) =>
        $"This crawl is too long for a 4K canvas: {items} items need {mib} MiB of the 256 MiB preparation space. Shorten it or use a 1080p canvas.";

    /// <summary>The raster's suffix when it keeps an on-air crawl's picture while refusing the new size (final review I3).</summary>
    public const string RasterRetainingSuffix = " Retaining the accepted raster.";
    /// <summary>The words that suffix becomes.</summary>
    public const string CrawlRetainedSuffix = "The crawl on Program keeps its current picture.";

    public static string Describe(string? reason)
    {
        var text = (reason ?? "").Trim();
        if (text.Length == 0) return Fallback;
        if (text.StartsWith(CrawlBeyondBudgetCode + ":", StringComparison.Ordinal)) {
            var retained = text.EndsWith(RasterRetainingSuffix.Trim(), StringComparison.Ordinal) && text.Length > RasterRetainingSuffix.Length;
            var code = retained ? text[..^RasterRetainingSuffix.Length].TrimEnd() : text;
            var parts = code.Split(':');
            return parts.Length == 3 && long.TryParse(parts[1], out var items) && long.TryParse(parts[2], out var mib)
                ? CrawlBeyondBudget(items, mib) + (retained ? " " + CrawlRetainedSuffix : "") : Fallback;
        }
        if (Exact.TryGetValue(text, out var sentence)) return sentence;
        return IsCode(text) ? Fallback : text;
    }
}
