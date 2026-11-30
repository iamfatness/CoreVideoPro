using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P4 Task 10 (ruling 10): the per-scene "Name each tile" option is retired. A scene that had it on becomes an "Only in" scene tie
/// of the Tile names row; <c>scene.tiles.names.set</c> and the Sources toggle then add or remove the same tie. Pure: the caller backs the
/// document up, saves, logs every line and shows the notice. The migration never touches Program.</summary>
public static class TileNamesSceneMigration
{
    /// <summary>The backup tag: <c>&lt;document&gt;.pre-tile-names-scenes-&lt;yyyyMMddHHmmss&gt;.bak</c> (its own copy: the P2 Tile names
    /// migration keeps the first <c>pre-tile-names</c> one, and this migration may run on a show that already had that run).</summary>
    public const string BackupTag = "pre-tile-names-scenes";
    public const string FallbackTemplate = "minimal-line-tile-name";
    private const int MaxSceneNameLength = 128;

    /// <summary><c>&lt;pack&gt;-tile-name</c> of the pack most playlist rows use (the catalog's <c>pack</c>), else minimal-line's.</summary>
    public static string DefaultTileNameTemplate(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        var packOf = catalog.Where(t => t.Pack is { Id.Length: > 0 }).GroupBy(t => t.TemplateId, StringComparer.Ordinal).ToDictionary(g => g.Key, g => g.First().Pack!.Id, StringComparer.Ordinal);
        var best = rows.Select(r => packOf.TryGetValue(r.TemplateId, out var pack) ? pack : null).Where(p => p is not null)
            .GroupBy(p => p!, StringComparer.Ordinal).OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal).FirstOrDefault();
        return best is null ? FallbackTemplate : best.Key + "-tile-name";
    }

    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> MigratedSceneIds, IReadOnlyList<string> Log) Migrate(
        IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<(string SceneId, string SceneName, bool NameEachTile)> scenes, Func<string> defaultTileNameTemplate)
    {
        var named = scenes.Where(s => s.NameEachTile).ToArray();
        if (named.Length == 0) return (rows, [], []);
        var log = new List<string>(); var migrated = new List<string>();
        var current = rows;
        foreach (var scene in named)
        {
            var existing = current.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
            if (existing?.SceneTies is { Mode: GraphicsSceneTies.Except })
            {
                log.Add($"Scene '{scene.SceneName}': Name each tile could not become a tie because Tile names uses All except; set it in Manage.");
                continue;
            }
            var next = Add(current, scene.SceneId, scene.SceneName, defaultTileNameTemplate);
            if (next is null)
            {
                log.Add($"Scene '{scene.SceneName}': Name each tile could not become a tie because Tile names already has {GraphicsSceneTies.MaxScenes} scenes; set it in Manage.");
                continue;
            }
            current = next; migrated.Add(scene.SceneId);
            log.Add($"Scene '{scene.SceneName}': Name each tile became a Tile names tie.");
        }
        return (ReferenceEquals(current, rows) ? rows : current, migrated, log);
    }

    /// <summary><c>scene.tiles.names.set</c>: on adds the scene to the Tile names row's Only ties (creating the row when absent; an All
    /// except row has the scene removed from its list instead); off removes it (an All except row adds it to the list). Ties become null
    /// when they empty. Off with no row, or on a row that is all scenes, changes nothing. A full list (16 scenes) is left as it is.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> ToggleTie(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId, string sceneName, bool on, Func<string> defaultTileNameTemplate)
    {
        var row = rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        if (on) return Add(rows, sceneId, sceneName, defaultTileNameTemplate) ?? rows;
        if (row?.SceneTies is not { } ties) return rows;
        GraphicsSceneTies? next;
        if (ties.Mode == GraphicsSceneTies.Except)
        {
            if (ties.Scenes.Any(s => s.SceneId == sceneId) || ties.Scenes.Count >= GraphicsSceneTies.MaxScenes) return rows;
            next = ties with { Scenes = [.. ties.Scenes, new GraphicsSceneTie(sceneId, Clamp(sceneName))] };
        }
        else
        {
            var kept = ties.Scenes.Where(s => s.SceneId != sceneId).ToArray();
            if (kept.Length == ties.Scenes.Count) return rows;
            next = kept.Length == 0 ? null : ties with { Scenes = kept };
        }
        return Replace(rows, row, row with { SceneTies = next });
    }

    /// <summary>True when Tile names would draw in this scene by the tie the toggle edits: the scene is in an Only list, or an All except
    /// list does not hold it. A row that is all scenes (null ties) or no row reads false: the toggle is a scene tie, not "all".</summary>
    public static bool Tied(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId) =>
        rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames)?.SceneTies is { } ties &&
        ties.Scenes.Any(s => s.SceneId == sceneId) == (ties.Mode == GraphicsSceneTies.Only);

    /// <summary>Adds the scene to the Only ties (creating the row), or removes it from an except list. Null when the Only list is full.</summary>
    private static IReadOnlyList<GraphicsPlaylistRow>? Add(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId, string sceneName, Func<string> defaultTileNameTemplate)
    {
        var row = rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        var tie = new GraphicsSceneTie(sceneId, Clamp(sceneName));
        if (row is null)
        {
            var id = "tile-names";
            for (var n = 2; rows.Any(r => r.Id == id); n++) id = "tile-names-" + n;
            return [.. rows, new GraphicsPlaylistRow { Id = id, Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = defaultTileNameTemplate(), TemplateVersion = 1,
                SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [tie] } }];
        }
        if (row.SceneTies is { Mode: GraphicsSceneTies.Except } except)
        {
            var kept = except.Scenes.Where(s => s.SceneId != sceneId).ToArray();
            return kept.Length == except.Scenes.Count ? rows : Replace(rows, row, row with { SceneTies = kept.Length == 0 ? null : except with { Scenes = kept } });
        }
        var scenes = row.SceneTies?.Scenes ?? [];
        if (scenes.Any(s => s.SceneId == sceneId)) return rows;
        if (scenes.Count >= GraphicsSceneTies.MaxScenes) return null;
        return Replace(rows, row, row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [.. scenes, tie] } });
    }

    private static string Clamp(string name) => name.Length <= MaxSceneNameLength ? name : name[..MaxSceneNameLength];
    private static IReadOnlyList<GraphicsPlaylistRow> Replace(IReadOnlyList<GraphicsPlaylistRow> rows, GraphicsPlaylistRow old, GraphicsPlaylistRow updated) =>
        [.. rows.Select(r => ReferenceEquals(r, old) ? updated : r)];
}
