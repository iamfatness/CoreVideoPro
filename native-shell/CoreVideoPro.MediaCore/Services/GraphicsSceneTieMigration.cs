using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One shot layout the operator can move to scene ties: the rows that would stop riding the layout and tie to its scene instead,
/// plus a note per row (what changes, or why it stays).</summary>
public sealed record LayoutTieOffer(string LayoutId, string LayoutName, string SceneId, IReadOnlyList<string> RowIdsToTie, IReadOnlyList<string> Notes);

/// <summary>A shot layout the migration does not offer, with the reason the dialog lists it under (final review I4).</summary>
public sealed record LayoutTieNotOffered(string LayoutId, string LayoutName, string SceneId, string Note);

/// <summary>Graphics operate P3 Task 8 (ruling 12): the layouts-to-scene-ties migration. Pure. The shell offers it per layout, unchecked, and
/// applies it only on "Convert selected"; it never touches Program. Rows that are not single-instance, rows with layout values, and rows
/// that hide in the scene stay in the layout and say why. A layout with <see cref="ShotLayout.PlayOutOthers"/> is never offered (final
/// review I4): its own Take suppresses every tie entry (ruling 4), so a row moved from it to a tie would stop appearing on that very Take.
/// It is listed as <see cref="PlaysOutOthersNote"/> instead.</summary>
public static class GraphicsSceneTieMigration
{
    public const string PlaysOutOthersNote = "not offered: this layout plays out other graphics";

    /// <summary>The PlayOutOthers layouts that have rows the migration would otherwise convert, in layout order, for the dialog to list.</summary>
    public static IReadOnlyList<LayoutTieNotOffered> NotOffered(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts) =>
        layouts.Where(l => l.PlayOutOthers && Plan(rows, l with { PlayOutOthers = false }, null) is { Convert.Count: > 0 })
            .Select(l => new LayoutTieNotOffered(l.Id, l.Name, l.SceneId, PlaysOutOthersNote)).ToArray();

    /// <summary>Every layout that has at least one convertible row, in layout order. <paramref name="sceneNames"/> only words the notes
    /// (the scene id when absent).</summary>
    public static IReadOnlyList<LayoutTieOffer> Offers(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts,
        IReadOnlyDictionary<string, string>? sceneNames = null)
    {
        var offers = new List<LayoutTieOffer>();
        foreach (var layout in layouts)
        {
            if (Plan(rows, layout, sceneNames) is { Convert.Count: > 0 } plan)
                offers.Add(new(layout.Id, layout.Name, layout.SceneId, plan.Convert.Select(r => r.Id).ToArray(), plan.Notes));
        }
        return offers;
    }

    /// <summary>Convert the accepted layouts. Each accepted layout ties its convertible rows to its scene (creating "Only in" ties, or adding
    /// the scene) and drops those rows from its own list; the layout keeps its scene, hotkey, PlayOutOthers and every other row. Offers are
    /// computed from the inputs, so two accepted layouts on one scene union. Nothing accepted returns the inputs themselves.</summary>
    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<ShotLayout> Layouts, IReadOnlyList<string> Log) Apply(
        IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, IReadOnlyCollection<string> acceptedLayoutIds,
        IReadOnlyDictionary<string, string> sceneNames)
    {
        if (acceptedLayoutIds.Count == 0) return (rows, layouts, []);
        var tied = rows.ToDictionary(r => r.Id, StringComparer.Ordinal);
        var outLayouts = new List<ShotLayout>(layouts.Count);
        var log = new List<string>();
        foreach (var layout in layouts)
        {
            if (!acceptedLayoutIds.Contains(layout.Id, StringComparer.Ordinal) || Plan(rows, layout, sceneNames) is not { Convert.Count: > 0 } plan) { outLayouts.Add(layout); continue; }
            var scene = SceneName(layout.SceneId, sceneNames);
            foreach (var row in plan.Convert)
            {
                var current = tied[row.Id];
                var scenes = current.SceneTies is { Mode: GraphicsSceneTies.Only } only ? only.Scenes : [];
                if (!scenes.Any(s => s.SceneId == layout.SceneId))
                    tied[row.Id] = current with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [.. scenes, new GraphicsSceneTie(layout.SceneId, scene.Length <= 128 ? scene : scene[..128])] } };
                log.Add($"Layout '{layout.Name}': {row.Name} now shows on every cut into {scene}.");
            }
            log.AddRange(plan.Notes.Where(n => n.Contains(" stays in the layout (", StringComparison.Ordinal)).Select(n => $"Layout '{layout.Name}': {n}"));
            var drop = plan.Convert.Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
            outLayouts.Add(layout with { RowIds = layout.RowIds.Where(id => !drop.Contains(id)).ToArray() });
        }
        // Rows keep playlist order; an untouched row stays the same instance.
        return (rows.Select(r => tied[r.Id]).ToArray(), outLayouts, log);
    }

    private sealed record LayoutPlan(IReadOnlyList<GraphicsPlaylistRow> Convert, IReadOnlyList<string> Notes);

    private static LayoutPlan? Plan(IReadOnlyList<GraphicsPlaylistRow> rows, ShotLayout layout, IReadOnlyDictionary<string, string>? sceneNames)
    {
        if (layout.SceneId.Length == 0 || layout.PlayOutOthers) return null;
        var scene = SceneName(layout.SceneId, sceneNames);
        var convert = new List<GraphicsPlaylistRow>(); var untied = new List<string>(); var kept = new List<string>();
        foreach (var id in layout.RowIds)
        {
            if (rows.FirstOrDefault(r => r.Id == id) is not { } row) continue;
            if (row.SceneTies is { Mode: GraphicsSceneTies.Only } already && already.Scenes.Any(s => s.SceneId == layout.SceneId)) continue; // already travels with the scene
            var reason = KeptReason(row, layout, scene);
            // "All except" other scenes: tying it to this one would replace its rule, so it is neither offered nor listed.
            if (reason is null && row.SceneTies is { Mode: GraphicsSceneTies.Except }) continue;
            if (reason is not null) { kept.Add($"{row.Name} stays in the layout ({reason})."); continue; }
            convert.Add(row);
            untied.Add($"{row.Name} will hide when you cut away from {scene}; today it stays up.");
        }
        return new(convert, [.. untied, .. kept]);
    }

    private static string? KeptReason(GraphicsPlaylistRow row, ShotLayout layout, string scene)
    {
        // A layout-carried Tile names row stays in its layout: the P3 offer never ties it (the Tile names tie is the operator's or the Name-each-tile migration's).
        if (row.Kind == GraphicsPlaylistRow.TileNames) return "Tile names";
        if (GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Only) is not null)
            return row.IsNonInstance ? "it is a Web page or Caption row" : row.Kind == GraphicsPlaylistRow.TileNames ? "Tile names" : "it shows more than one graphic";
        if (layout.RowSettings.ContainsKey(row.Id)) return "it has values set by this layout";
        if (row.SceneTies is { Mode: GraphicsSceneTies.Except } except && except.Scenes.Any(s => s.SceneId == layout.SceneId)) return $"it is set to hide in {scene}";
        return null;
    }

    private static string SceneName(string sceneId, IReadOnlyDictionary<string, string>? names) =>
        names is not null && names.TryGetValue(sceneId, out var name) && name.Length > 0 ? name : sceneId;
}
