using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Pack motion style (#1420 Task 10, spec 8.1.1 "Which pack applies"): the pack whose motion style the shell names
/// (<c>motionStyle</c>) on a graphic's instance create / update, its row thumbnail and the private preview draft, the same
/// row -> show -> pack pattern as <c>palette</c>. The core never picks one itself: a shell that sends nothing gets no style.
/// The core applies it only under <c>animations.layers: "own"</c>; a pack with no <c>motion</c> block is "no style".</summary>
public static class GraphicsMotionStyleChoice
{
    /// <summary>The core's thumbnail refusal while a styled definition is still resolving on its worker: transient, retried.</summary>
    public const string PreparingReason = "graphics-motion-style-preparing";
    /// <summary>What the operator reads for <see cref="PreparingReason"/> (review ruling T10-honest): exactly what the shell does. A row
    /// thumbnail asks again after 1, 4 and 16 s, then waits for the row to change, a core restart or the template library to become ready
    /// (<see cref="GraphicsRowThumbnails.TransientBackoff"/>).</summary>
    public const string PreparingWords = "The graphic's pack motion is still being prepared. The picture is asked for again after 1, 4 and 16 seconds, " +
        "then not again until the row changes, the graphics engine restarts or its library is ready again.";
    /// <summary>The core's per-instance warning when a style has waited more than 2 s.</summary>
    public const string SlowWarning = "motion-style-slow";

    /// <summary>A pack template: its own pack. A design: its manifest's <c>metadata.pack</c> (a design made from a look keeps its
    /// look's) when that pack is installed, else the show's pack (<see cref="GraphicsTileNames.ShowPack"/>, the Tile names rule).
    /// A curated, imported or compatibility look: null. Never a pack the catalog does not list.</summary>
    public static string? For(NativeGraphicsTemplate template, IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        if (template.Pack is { Id.Length: > 0 } pack) return Installed(pack.Id, catalog) ? pack.Id : null;
        if (!GraphicsDesignIds.IsDesignTemplateId(template.TemplateId)) return null;
        if (MetadataPack(template) is { } look && Installed(look, catalog)) return look;
        return GraphicsTileNames.ShowPack(rows, catalog);
    }

    /// <summary>The pack's name as the catalog lists it ("Studio Hour"), or null for none or a pack that is not installed.</summary>
    public static string? PackName(string? packId, IReadOnlyList<NativeGraphicsTemplate> catalog) =>
        packId is { Length: > 0 } && catalog.FirstOrDefault(t => t.Pack?.Id == packId)?.Pack is { } pack ? (pack.Name.Length > 0 ? pack.Name : pack.Id) : null;

    /// <summary>True when <paramref name="motion"/> plays the template's own layer motion (the only case a style applies).</summary>
    public static bool PlaysOwn(NativeGraphicsAnimations motion) => motion.Layers != "whole";

    /// <summary>Review carry T9-c1: does the motion an instance reports (<paramref name="reported"/>, <paramref name="reportedStyle"/>)
    /// equal what the shell would send? A styled revision reports its in/out as <c>none</c> (the choreography carries the graphic), so it
    /// matches a sent <c>own</c> motion with the same style, layers and speed whatever in/out was sent; anything else must match exactly.
    /// Without this a styled row would read as changed forever (an update on every Cue, a permanent Update badge).</summary>
    public static bool SameMotion(NativeGraphicsAnimations? reported, string? reportedStyle, NativeGraphicsAnimations sent, string? sentStyle)
    {
        if (!string.Equals(reportedStyle, sentStyle, StringComparison.Ordinal) || reported is null) return false;
        if (reported == sent) return true;
        return sentStyle is not null && PlaysOwn(sent) && PlaysOwn(reported) && reported.Speed == sent.Speed &&
            reported.In.Type == "none" && reported.Out.Type == "none";
    }

    private static bool Installed(string packId, IReadOnlyList<NativeGraphicsTemplate> catalog) => catalog.Any(t => t.Pack?.Id == packId);

    private static string? MetadataPack(NativeGraphicsTemplate template) =>
        template.Definition is { ValueKind: JsonValueKind.Object } definition && definition.TryGetProperty("metadata", out var metadata) &&
        metadata.ValueKind == JsonValueKind.Object && metadata.TryGetProperty("pack", out var pack) && pack.ValueKind == JsonValueKind.String &&
        pack.GetString() is { Length: > 0 } id ? id : null;
}
