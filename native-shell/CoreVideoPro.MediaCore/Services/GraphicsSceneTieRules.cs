using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P3: the shell's side of scene ties. Pure functions over playlist rows and the core's published instance.
/// The shell configures and displays; the core decides what enters and exits on a cut.</summary>
public static class GraphicsSceneTieRules
{
    /// <summary>Why this row cannot take these ties, or null. "Only in" is for single-instance rows; Web page, Caption and Tile names
    /// rows have no core instance a cut could drive yet.</summary>
    public static string? Refusal(GraphicsPlaylistRow row, string mode)
    {
        if (row.IsNonInstance) return "Web page and Caption rows follow no scene yet.";
        if (row.Kind == GraphicsPlaylistRow.TileNames) return "Tile names follow scenes with smart tile names.";
        if (mode == GraphicsSceneTies.Only && (row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants))
            return $"{row.Name} shows more than one graphic; use All except.";
        return null;
    }

    /// <summary>The tie fields to send on <c>graphics.instance.create</c> / the tie-metadata update for this row.</summary>
    public static (string Scope, IReadOnlyList<string> SceneIds, IReadOnlyList<string> ExceptSceneIds, bool FollowScene) Wire(GraphicsPlaylistRow row) =>
        row.SceneTies is not { } ties ? ("global", [], [], false)
        : ties.Mode == GraphicsSceneTies.Only ? ("scene", Ids(ties), [], true)
        : ("global", [], Ids(ties), false);

    /// <summary>True when the core instance already carries exactly this row's ties (ordinal sets, so the core's sorting is irrelevant).</summary>
    public static bool SameWire(GraphicsPlaylistRow row, NativeGraphicsInstance instance)
    {
        var wire = Wire(row);
        // A snapshot that predates scope (fixtures) reads as global.
        return (instance.Scope.Length == 0 ? "global" : instance.Scope) == wire.Scope && instance.FollowScene == wire.FollowScene &&
            SameSet(instance.SceneIds, wire.SceneIds) && SameSet(instance.ExceptSceneIds, wire.ExceptSceneIds);
    }

    /// <summary>The rows tied "only in" this scene, in playlist order (the scene menu's "Graphics tied to this scene").</summary>
    public static IReadOnlyList<(string RowId, string Name)> RowsTiedTo(string sceneId, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        rows.Where(row => row.SceneTies is { Mode: GraphicsSceneTies.Only } ties && ties.Scenes.Any(s => s.SceneId == sceneId))
            .Select(row => (row.Id, row.Name)).ToArray();

    /// <summary>"Interview", "Interview +2", "not in Slides", "not in Slides +1". The live scene name wins over the stored one; a scene
    /// that is gone shows its stored name with " (scene removed)".</summary>
    public static string BadgeText(GraphicsSceneTies ties, Func<string, string?> liveName)
    {
        if (ties.Scenes.Count == 0) return "";
        var first = ties.Scenes[0];
        var name = liveName(first.SceneId) is { Length: > 0 } live ? live
            : (first.SceneName.Length > 0 ? first.SceneName : first.SceneId) + " (scene removed)";
        var more = ties.Scenes.Count > 1 ? $" +{ties.Scenes.Count - 1}" : "";
        return (ties.Mode == GraphicsSceneTies.Except ? "not in " : "") + name + more;
    }

    /// <summary>The ties with every still-existing scene's stored name replaced by its live name. Scenes that are gone keep theirs.</summary>
    public static GraphicsSceneTies WithNames(GraphicsSceneTies ties, IReadOnlyDictionary<string, string> liveNames) =>
        ties with { Scenes = ties.Scenes.Select(s => liveNames.TryGetValue(s.SceneId, out var name) && name.Length <= 128 ? s with { SceneName = name } : s).ToArray() };

    /// <summary>One line per pair of "only in" rows that share a scene and interact (P2's slot rule). The first row in playlist order is
    /// the one that enters; the other yields.</summary>
    public static IReadOnlyList<string> Conflicts(IReadOnlyList<GraphicsPlaylistRow> rows, Func<GraphicsPlaylistRow, string> effectiveSlot, bool lowerThirdHidesTileNames)
    {
        var lines = new List<string>();
        for (var a = 0; a < rows.Count; a++)
        {
            if (rows[a].SceneTies is not { Mode: GraphicsSceneTies.Only } tiesA) continue;
            for (var b = a + 1; b < rows.Count; b++)
            {
                if (rows[b].SceneTies is not { Mode: GraphicsSceneTies.Only } tiesB) continue;
                var slotA = effectiveSlot(rows[a]); var slotB = effectiveSlot(rows[b]);
                if (!GraphicsSlots.Interact(slotA, slotB, false, lowerThirdHidesTileNames)) continue;
                foreach (var scene in tiesA.Scenes.Where(s => tiesB.Scenes.Any(o => o.SceneId == s.SceneId)))
                {
                    var name = scene.SceneName.Length > 0 ? scene.SceneName : scene.SceneId;
                    lines.Add(slotA == slotB
                        ? $"{name}: {rows[a].Name} and {rows[b].Name} share the {GraphicsSlots.Label(slotA)} slot; only {rows[a].Name} enters."
                        : $"{name}: {rows[a].Name} ({GraphicsSlots.Label(slotA)}) and {rows[b].Name} ({GraphicsSlots.Label(slotB)}) cannot be on air together; only {rows[a].Name} enters.");
                }
            }
        }
        return lines;
    }

    /// <summary>The line under a shot layout in the editor: what its scene's tied graphics do on that Take. Only graphics that will actually
    /// enter are named, with the core's precedence and the shared slot table (<see cref="GraphicsSlots.Interact"/>): the layout's own rows
    /// (riders) come first and a tied row whose slot interacts with a rider yields; among tied rows the first in playlist (rack) order
    /// wins. With <c>PlayOutOthers</c> no tie enters, and the hint names the tied rows it keeps off. "" when there is nothing to say.</summary>
    public static string LayoutHint(ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows, Func<string, string> sceneName,
        Func<GraphicsPlaylistRow, string> effectiveSlot, bool lowerThirdHidesTileNames)
    {
        if (layout.SceneId.Length == 0) return "";
        var candidates = rows.Where(r => r.SceneTies is { Mode: GraphicsSceneTies.Only } ties && ties.Scenes.Any(s => s.SceneId == layout.SceneId) &&
            !layout.RowIds.Contains(r.Id, StringComparer.Ordinal)).ToArray();
        var entering = new List<GraphicsPlaylistRow>();
        if (layout.PlayOutOthers) entering.AddRange(candidates);
        else
        {
            var taken = layout.RowIds.Select(id => rows.FirstOrDefault(r => r.Id == id)).OfType<GraphicsPlaylistRow>().Select(effectiveSlot).ToList();
            foreach (var row in candidates)
            {
                var slot = effectiveSlot(row);
                if (taken.Any(held => GraphicsSlots.Interact(held, slot, false, lowerThirdHidesTileNames))) continue;
                taken.Add(slot); entering.Add(row);
            }
        }
        var tied = entering.Select(r => r.Name).ToArray();
        if (tied.Length == 0) return "";
        var names = string.Join(", ", tied); var scene = sceneName(layout.SceneId);
        return layout.PlayOutOthers ? $"Taking this layout keeps {names} (tied to {scene}) off for that Take." : $"Also brings {names}, tied to {scene}.";
    }

    private static string[] Ids(GraphicsSceneTies ties) => ties.Scenes.Select(s => s.SceneId).ToArray();
    private static bool SameSet(IReadOnlyList<string> a, IReadOnlyList<string> b) =>
        a.Count == b.Count && new HashSet<string>(a, StringComparer.Ordinal).SetEquals(b);
}
