using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Which templates ship with the media core, so a show graphics file references them instead of copying them (P5).
/// The single source of truth for export, the import backup and the import planner.
/// <para>What the real core publishes (<c>GraphicsTemplateRegistry::publishLocked</c>):</para>
/// <list type="bullet">
/// <item>style pack templates carry <c>pack</c> and <c>builtIn: true</c>;</item>
/// <item>the curated looks (<see cref="Curated"/>) carry neither, but have a definition;</item>
/// <item>the compatibility presets (<see cref="Compatibility"/>) carry <c>runtime: "compatibility"</c> and no definition.</item>
/// </list>
/// The curated and compatibility ids mirror the core's <c>GraphicsTemplateRegistry::builtIn</c> (the core refuses to install or remove them,
/// <c>template-id-reserved</c> / <c>template-built-in</c>), so an id on these lists is always the core's own template. A test reads the native
/// sources and fails when the lists drift.</summary>
public static class GraphicsBuiltInTemplates
{
    /// <summary>The compatibility lower-third presets, version 1.</summary>
    public static readonly IReadOnlySet<string> Compatibility = new HashSet<string>(StringComparer.Ordinal) { "compact-solid", "minimal-accent", "broadcast" };

    /// <summary>The curated looks compiled into the core (<c>GraphicsTemplate::curated()</c>), version 1.</summary>
    public static readonly IReadOnlySet<string> Curated = new HashSet<string>(StringComparer.Ordinal)
    {
        "corporate-lower-third", "logo-accent", "transparent-name", "centered-title", "corner-logo", "clock-panel",
    };

    /// <summary>True for a template every media core has without the catalog saying so: a compatibility preset or a curated look.</summary>
    public static bool IsCoreBuiltIn(string templateId, int templateVersion) =>
        templateVersion == 1 && (Compatibility.Contains(templateId) || Curated.Contains(templateId));

    /// <summary>True for a catalog entry that ships with the core: a style pack template, a compatibility preset or a curated look.</summary>
    public static bool Is(NativeGraphicsTemplate template) =>
        template.BuiltIn || template.Pack is not null || template.Runtime == "compatibility" || IsCoreBuiltIn(template.TemplateId, template.TemplateVersion);

    /// <summary>The built-in catalog entry for <paramref name="templateId"/> v<paramref name="templateVersion"/>, or null.</summary>
    public static NativeGraphicsTemplate? Find(IReadOnlyList<NativeGraphicsTemplate> catalog, string templateId, int templateVersion) =>
        catalog.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == templateVersion && Is(t));

    /// <summary>The rows (all, or <paramref name="rowIds"/>) use a template that is not one of the show's own designs. Such a template is a built-in
    /// or a pin, and a pin may be a style pack template: only the live catalog can tell, so export and the import backup need the media core.</summary>
    public static bool NeedsCatalog(GraphicsShowDocument document, IReadOnlyCollection<string>? rowIds = null)
    {
        bool Design(string id, int version) => document.Designs.Any(d => d.TemplateId == id && d.TemplateVersion == version);
        foreach (var row in document.Playlist)
        {
            if (rowIds is not null && !rowIds.Contains(row.Id)) continue;
            if (row.TemplateId.Length > 0 && !Design(row.TemplateId, row.TemplateVersion)) return true;
            if (row.Image is { } image && !Design(image.TemplateId, image.TemplateVersion)) return true;
        }
        return false;
    }
}
