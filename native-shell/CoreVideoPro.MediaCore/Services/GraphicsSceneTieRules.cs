using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P3: the shell's side of scene ties. Pure functions over playlist rows and the core's published instance.
/// The shell configures and displays; the core decides what enters and exits on a cut.</summary>
public static class GraphicsSceneTieRules
{
    /// <summary>Why this row cannot take these ties, or null. "Only in" is for single-instance rows; Web page and Caption rows have no
    /// core instance a cut could drive. A Tile names row is one group and takes both modes (P4).</summary>
    public static string? Refusal(GraphicsPlaylistRow row, string mode)
    {
        if (row.IsNonInstance) return "Web page and Caption rows follow no scene yet.";
        if (mode == GraphicsSceneTies.Only && (row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants))
            return $"{row.Name} shows more than one graphic; use All except.";
        return null;
    }

    /// <summary>The operator-only words (rail note) of a tied Q&amp;A row with no question: it is not armed, so the cut enters nothing for it.</summary>
    public const string NoQuestionLoaded = "No question loaded; the question stays off on the next cut.";

    /// <summary>Why this row must not be armed for the next cut even though it is tied, or null. A Q&amp;A question row whose question text
    /// (its <c>name</c> field) is empty would enter as an empty plate, so it is withdrawn from the arm until a question is loaded or approved.
    /// The words are for the operator's rail only; nothing is ever drawn on Program or Preview for them.</summary>
    public static string? ArmRefusal(GraphicsPlaylistRow row) =>
        row.Feed == GraphicsPlaylistRow.QuestionFeed && !HasQuestionText(row) ? NoQuestionLoaded : null;

    private static bool HasQuestionText(GraphicsPlaylistRow row) =>
        row.Fields.TryGetValue(GraphicsPlaylistEntry.NameVariable, out var v) && v.ValueKind == System.Text.Json.JsonValueKind.String && !string.IsNullOrWhiteSpace(v.GetString());

    /// <summary>The tie fields to send on <c>graphics.instance.create</c> / the tie-metadata update for this row. <paramref name="railOrder"/> is
    /// the row's position in the playlist: an "Only in" row sends it as <c>tieOrder</c> so the core enters tied rows in rail order (final
    /// review I1), which is the order <see cref="Conflicts"/> and <see cref="LayoutHint"/> promise. Other rows send 0.</summary>
    public static (string Scope, IReadOnlyList<string> SceneIds, IReadOnlyList<string> ExceptSceneIds, bool FollowScene, int TieOrder) Wire(GraphicsPlaylistRow row, int railOrder = 0) =>
        row.SceneTies is not { } ties || ArmRefusal(row) is not null ? ("global", [], [], false, 0) // an unarmable Q&A row is withdrawn like an untied one
        : ties.Mode == GraphicsSceneTies.Only ? ("scene", Ids(ties), [], true, Math.Clamp(railOrder, 0, MaxTieOrder))
        // Solo names S12: a Tile names row "All except" follows every scene but its exceptions (a cut enters it), so new scenes are named.
        : ("global", [], Ids(ties), row.Kind == GraphicsPlaylistRow.TileNames, 0);

    /// <summary>True when a cut can enter the row (the core's follow-scene rule): an "Only in" row, or a Tile names row "All except" (S12).</summary>
    public static bool Follows(GraphicsPlaylistRow row) =>
        row.SceneTies is { Mode: GraphicsSceneTies.Only } || row.SceneTies is { Mode: GraphicsSceneTies.Except } && row.Kind == GraphicsPlaylistRow.TileNames;

    /// <summary>True when a cut into <paramref name="sceneId"/> enters the row (owner defect 2026-12-02): a follow row (<see cref="Follows"/>)
    /// whose "Only in" list names the scene, or whose "All except" list does not. No row, or an untied row (manual Show only), is false.</summary>
    public static bool EntersOn(GraphicsPlaylistRow? row, string sceneId) =>
        row is { SceneTies: { } ties } && Follows(row) && (ties.Mode == GraphicsSceneTies.Only) == ties.Scenes.Any(s => s.SceneId == sceneId);

    /// <summary>The core's bound on <c>tieOrder</c> (GraphicsSceneTies.h kMaxTieOrder).</summary>
    public const int MaxTieOrder = 65535;

    /// <summary>True when the core instance already carries exactly this row's ties and rail order (ordinal sets, so the core's sorting is irrelevant).</summary>
    public static bool SameWire(GraphicsPlaylistRow row, NativeGraphicsInstance instance, int railOrder = 0)
    {
        var wire = Wire(row, railOrder);
        // A snapshot that predates scope (fixtures) reads as global.
        return (instance.Scope.Length == 0 ? "global" : instance.Scope) == wire.Scope && instance.FollowScene == wire.FollowScene &&
            instance.TieOrder == wire.TieOrder && SameSet(instance.SceneIds, wire.SceneIds) && SameSet(instance.ExceptSceneIds, wire.ExceptSceneIds);
    }

    /// <summary>Why a playlist save with this row is refused because of its scene ties, in words the operator can act on, or null. An
    /// "Only in" row that gained a names list or became a Guest row (Builder, Names list...) cannot keep "Only in" (final review I3).</summary>
    public static string? SaveRefusal(GraphicsPlaylistRow row)
    {
        if (row.SceneTies is not { Mode: GraphicsSceneTies.Only }) return null;
        if (row.HasVariants) return NamesListNeedsExcept;
        if (row.Kind == GraphicsPlaylistRow.Guest) return GuestNeedsExcept;
        return null;
    }
    public const string NamesListNeedsExcept = "Rows with a names list can only use All except. Change the scenes first.";
    public const string GuestNeedsExcept = "Guest rows can only use All except. Change the scenes first.";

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
