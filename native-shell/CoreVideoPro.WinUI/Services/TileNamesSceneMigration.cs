using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P4 Task 10 (ruling 10): the per-scene "Name each tile" option is retired. A scene that had it on becomes an "Only in" scene tie
/// of the Tile names row; <c>scene.tiles.names.set</c> and the Sources toggle then add or remove the same tie. Pure: the caller backs the
/// document up, saves, logs every line and shows the notice. The migration never touches Program.</summary>
public static class TileNamesSceneMigration
{
    /// <summary>The backup tag: <c>&lt;document&gt;.pre-name-each-tile-&lt;yyyyMMddHHmmss&gt;.bak</c>. Deliberately not a prefix extension of the P2
    /// tag <c>pre-tile-names</c>: <c>BackupOnceAsync</c> matches by glob, and P2 would mistake this copy for its own.</summary>
    public const string BackupTag = "pre-name-each-tile";
    public const string UntiedLine = "Tile names was not tied to any scene (it entered on no cut); it is now Only in:";
    public const string FallbackTemplate = "minimal-line-tile-name";
    private const int MaxSceneNameLength = 128;

    /// <summary><c>&lt;pack&gt;-tile-name</c> of the pack most playlist rows use (the catalog's <c>pack</c>) among the packs whose catalog has that
    /// template, else minimal-line's. A user-installed pack without a tile-name template is never chosen: its row's Show would be refused at
    /// Ensure (final review M6).</summary>
    public static string DefaultTileNameTemplate(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        var packOf = catalog.Where(t => t.Pack is { Id.Length: > 0 }).GroupBy(t => t.TemplateId, StringComparer.Ordinal).ToDictionary(g => g.Key, g => g.First().Pack!.Id, StringComparer.Ordinal);
        bool HasTileName(string pack) => packOf.TryGetValue(pack + "-tile-name", out var owner) && owner == pack;
        var best = rows.Select(r => packOf.TryGetValue(r.TemplateId, out var pack) ? pack : null).Where(p => p is not null && HasTileName(p))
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
        // An untied row ("All scenes") enters on no cut. Converting it to "Only in" the named scenes is the ruling-10 narrowing; it is listed,
        // never silent.
        if (rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is { SceneTies: null } && current.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is { SceneTies: { } narrowed })
            log.Add($"{UntiedLine} {string.Join(", ", narrowed.Scenes.Select(t => t.SceneName))}.");
        return (ReferenceEquals(current, rows) ? rows : current, migrated, log);
    }

    /// <summary><c>scene.tiles.names.set</c>. The switch means exactly "a cut into this scene enters the Tile names row", which only an
    /// "Only in" row that lists the scene does. On: no row creates one (Only this scene); an Only row gains the scene; an untied or All
    /// except row (neither enters on a cut) becomes Only this scene, and nothing wider. Off: an Only row loses the scene (when that empties
    /// it, the row becomes untied: manual Show only); any other row already reads off and is left as it is. A full list (16 scenes) is left
    /// as it is.</summary>
    /// Solo names S12: on an "All except" row (names on for every scene) on removes the scene from the exceptions and off adds it (a full
    /// list of 16 is left as it is); with no row, on adds one for every scene.
    public static IReadOnlyList<GraphicsPlaylistRow> ToggleTie(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId, string sceneName, bool on, Func<string> defaultTileNameTemplate)
    {
        var current = rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        if (current is null && on)
            return [.. rows, new GraphicsPlaylistRow { Id = rows.Any(r => r.Id == "tile-names") ? "tile-names-" + Guid.NewGuid().ToString("N")[..6] : "tile-names", Kind = GraphicsPlaylistRow.TileNames,
                Name = "Tile names", TemplateId = defaultTileNameTemplate(), TemplateVersion = 1, SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [] } }];
        if (current is { SceneTies: { Mode: GraphicsSceneTies.Except } except })
        {
            var listed = except.Scenes.Any(s => s.SceneId == sceneId);
            if (on == !listed) return rows;
            if (!on && except.Scenes.Count >= GraphicsSceneTies.MaxScenes) return rows;
            var scenes = on ? except.Scenes.Where(s => s.SceneId != sceneId).ToArray() : [.. except.Scenes, new GraphicsSceneTie(sceneId, Clamp(sceneName))];
            return Replace(rows, current, current with { SceneTies = except with { Scenes = scenes } });
        }
        if (on) return Add(rows, sceneId, sceneName, defaultTileNameTemplate) ?? rows;
        if (rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is not { SceneTies: { Mode: GraphicsSceneTies.Only } ties } row) return rows;
        var kept = ties.Scenes.Where(s => s.SceneId != sceneId).ToArray();
        if (kept.Length == ties.Scenes.Count) return rows;
        return Replace(rows, row, row with { SceneTies = kept.Length == 0 ? null : ties with { Scenes = kept } });
    }

    /// <summary>True exactly when a cut into this scene enters the Tile names row: an "Only in" row that lists the scene, or (solo names S12)
    /// an "All except" row that does not except it. An untied row (manual Show only) and no row read false. This is the Sources switch, the
    /// Scene menu's "Name people on screen" and <c>previewTilesNamesOn</c>.</summary>
    public static bool Tied(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId) =>
        rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is { SceneTies: { } ties } &&
        (ties.Mode == GraphicsSceneTies.Only ? ties.Scenes.Any(s => s.SceneId == sceneId) : ties.Scenes.All(s => s.SceneId != sceneId));

    /// <summary>Scenes whose legacy per-tile name line (<c>NameEachTile</c>) can be turned off now, after the migration flag is set. A scene is
    /// covered only when a cut into it would enter the row: the Tile names row lists it in Only (an untied row enters on no cut, and an All
    /// except row never enters on one). Scenes under such a row keep the line until the
    /// operator uses the switch. The scene on Program is only released once Tile names plates are on Program (the operator acted) so
    /// clearing never changes Program by itself; every other scene clears at once, which also repairs a crash between the two saves.</summary>
    public static IReadOnlyList<string> LegacyLinesToClear(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<(string SceneId, string SceneName, bool NameEachTile)> scenes,
        string? programSceneId, bool tilePlatesOnProgram)
    {
        if (rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is not { } row) return [];
        bool Covered(string id) => Tied(rows, id);
        return scenes.Where(s => s.NameEachTile && (s.SceneId == programSceneId ? tilePlatesOnProgram : Covered(s.SceneId))).Select(s => s.SceneId).ToArray();
    }

    /// <summary>The Name each tile migration waits while the P2 Tile names migration is running or about to start (both save the playlist);
    /// it never waits once P2 has been attempted, so a failed P2 cannot block it forever.</summary>
    public static bool WaitsForTileNamesMigration(bool p2Running, bool p2Attempted, bool p2Flag, int playlistCount, int layoutCount) =>
        p2Running || !p2Flag && !p2Attempted && playlistCount > 0 && layoutCount > 0;

    /// <summary>Adds the scene to the Only ties, creating the row; an untied or All except row becomes Only this scene. Null when the Only list is full.</summary>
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
        var scenes = row.SceneTies is { Mode: GraphicsSceneTies.Only } only ? only.Scenes : [];
        if (scenes.Any(s => s.SceneId == sceneId)) return rows;
        if (scenes.Count >= GraphicsSceneTies.MaxScenes) return null;
        return Replace(rows, row, row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [.. scenes, tie] } });
    }

    private static string Clamp(string name) => name.Length <= MaxSceneNameLength ? name : name[..MaxSceneNameLength];
    private static IReadOnlyList<GraphicsPlaylistRow> Replace(IReadOnlyList<GraphicsPlaylistRow> rows, GraphicsPlaylistRow old, GraphicsPlaylistRow updated) =>
        [.. rows.Select(r => ReferenceEquals(r, old) ? updated : r)];
}
