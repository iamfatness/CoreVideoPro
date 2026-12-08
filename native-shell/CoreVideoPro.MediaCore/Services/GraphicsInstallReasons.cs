namespace CoreVideoPro.MediaCore.Services;

/// <summary>The core's template-install refusal codes as plain sentences for the operator (W3 Task 3.7 fix round 2, honest reporting:
/// a refusal names its reason in words). Covers every code the native install path gives: the registry (busy, capacity, size,
/// reserved ids, immutable versions), template validation (<c>template-*</c>, damaged files as <c>template-json-*</c>), assets and images
/// (<c>graphics-asset-*</c>, <c>graphics-package-*</c>, PNG/JPEG checks) and packs. A code with no sentence of its own keeps the code in
/// brackets for support. Text that is already a sentence (an earlier mapping, a shell message) is passed through unchanged. Pure.
/// <see cref="GraphicsTemplateInstall"/> applies it to every refusal, so designs, playlist pins and the social card all read the same.</summary>
public static class GraphicsInstallReasons
{
    public const string LibraryFull = "The graphics library is full. Remove an unused design or graphic, then try again.";
    public const string Busy = "The graphics engine is busy. Try again in a moment.";
    private const string Fallback = "The graphics engine could not install this design";

    private static readonly Dictionary<string, string> Exact = new(StringComparer.Ordinal)
    {
        ["template-library-capacity"] = LibraryFull,
        ["template-library-busy"] = Busy,
        ["template-import-busy"] = Busy,
        ["graphics-command-overloaded"] = Busy,
        ["template-manifest-size"] = "This design is too large to install (the graphics engine takes up to 256 KB per design). Remove layers or images, then try again.",
        ["graphics-encoded-asset-capacity"] = "The graphics image store is full (128 MB). Remove designs with images you no longer use, then try again.",
        ["graphics-assets-limit"] = "This design has more images than the graphics engine takes. Remove an image, then try again.",
        ["template-version-immutable"] = "A different copy of this design version is already installed. Save the design again to make a new version.",
        ["template-id-reserved"] = "That name is reserved for a built-in look. Duplicate the design and save the copy instead.",
        ["request-id-reused"] = "The graphics engine saw this request twice. Try again.",
    };

    /// <summary>The sentence for <paramref name="reason"/> (a raw core code, or text that is already a sentence).</summary>
    public static string Describe(string? reason)
    {
        var code = (reason ?? "").Trim();
        if (code.Length == 0) return Fallback + ".";
        if (code.Contains(' ', StringComparison.Ordinal)) return code;
        if (Exact.TryGetValue(code, out var sentence)) return sentence;
        if (code.StartsWith("graphics-png-", StringComparison.Ordinal) || code.StartsWith("graphics-jpeg-", StringComparison.Ordinal) || code.StartsWith("graphics-image-", StringComparison.Ordinal))
            return $"An image in this design is not a PNG or JPEG the graphics engine can read (code: {code}). Add it again as PNG or JPEG.";
        if (code.StartsWith("graphics-asset-", StringComparison.Ordinal) || code.StartsWith("graphics-package-", StringComparison.Ordinal))
            return $"An image in this design could not be loaded (code: {code}). Add the image again, then try again.";
        if (code.StartsWith("graphics-pack-", StringComparison.Ordinal)) return $"The style pack could not be installed (code: {code}).";
        if (code.StartsWith("template-json-", StringComparison.Ordinal)) return $"The design file is damaged and could not be read (code: {code}).";
        if (code.StartsWith("template-", StringComparison.Ordinal))
            return $"The design has a setting the graphics engine cannot draw (code: {code}). Undo the last change, then save again.";
        return $"{Fallback} (code: {code}).";
    }
}
