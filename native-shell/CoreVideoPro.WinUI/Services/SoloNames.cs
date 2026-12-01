using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the solo names upgrade did: <see cref="Saved"/> (the rows and flag are on disk), the scenes it tied, and the Manage notice
/// ("" when nothing changed).</summary>
public sealed record SoloNamesResult(bool Saved, IReadOnlyList<string> AddedSceneIds, string Notice);

/// <summary>Solo names (owner ruling 2026-11-30, "Tile names covers solo shots"; design note rulings S4 and S6). Pure decisions plus the one-time
/// upgrade runner: which scenes are solo, who an Active speaker or Spotlight route can show, and the step that ties each solo scene to an
/// "Only in" Tile names row. The core decides per frame who is the main picture; these only decide which cuts enter the row and which
/// people have plates ready.</summary>
public static class SoloNames
{
    /// <summary>The backup tag: <c>&lt;document&gt;.pre-solo-names-&lt;yyyyMMddHHmmss&gt;.bak</c> (not a prefix of another tag).</summary>
    public const string BackupTag = "pre-solo-names";
    public const string UntiedLine = "Tile names enters on no cut (manual Show only), so solo scenes were left as they are.";
    public const string ExceptLine = "Tile names uses All except, which already covers every scene it does not except, solo scenes included.";
    private const int MaxSceneNameLength = 128;

    /// <summary>A route that can show a person's camera: Active speaker, Spotlight, a Fixed Zoom participant (not a <c>media:</c> clip), or a
    /// Show Input of a person kind.</summary>
    public static bool IsPersonRoute(SourceRouteMode mode, string? participantId, ShowInputKind? showInputKind) => mode switch
    {
        SourceRouteMode.ActiveSpeaker or SourceRouteMode.Spotlight => true,
        SourceRouteMode.Fixed when showInputKind is { } kind => kind is ShowInputKind.ZoomParticipant or ShowInputKind.UvcWebcam or ShowInputKind.Blackmagic
            or ShowInputKind.Aja or ShowInputKind.Ndi or ShowInputKind.SrtIngest or ShowInputKind.RtmpIngest,
        SourceRouteMode.Fixed => participantId is { Length: > 0 } id && !ShowInputRosterService.TryGetMediaAssetId(id, out _),
        _ => false,
    };

    /// <summary>A solo scene: no Tiles wall, and exactly one visible route that can show a person (a share or a clip beside it is allowed;
    /// the core still decides per frame whether the person is the main picture).</summary>
    public static bool IsSoloScene(bool hasTilesWall, IEnumerable<(SourceRouteMode Mode, bool Visible, bool Person)> routes) =>
        !hasTilesWall && routes.Count(r => r.Visible && r.Person) == 1;

    /// <summary>The people an Active speaker or Spotlight route among <paramref name="routes"/> can show (ruling S4): the resolved spotlight
    /// person, and for an Active speaker route every video-on participant, current speaker first, so each has a plate ready and a speaker
    /// change hands over with the presence fade. Fixed routes are listed by the caller already. The self view stays in the list: the
    /// resolver marks it and never names it.</summary>
    public static IReadOnlyList<Participant> FollowRoutePeople(IEnumerable<SourceRoute> routes, IReadOnlyList<Participant> participants)
    {
        var people = new List<Participant>(); var seen = new HashSet<string>(StringComparer.Ordinal);
        void Add(Participant? p) { if (p is { Id.Length: > 0 } && seen.Add(p.Id)) people.Add(p); }
        foreach (var route in routes)
        {
            if (!route.Visible) continue;
            if (route.Mode == SourceRouteMode.Spotlight) Add(SceneRoutingService.ResolveRouteParticipant(route, participants));
            else if (route.Mode == SourceRouteMode.ActiveSpeaker)
                foreach (var p in participants.Where(p => p.Health != FeedHealth.VideoOff).OrderByDescending(p => p.IsActiveSpeaker)) Add(p);
        }
        return people;
    }

    /// <summary>The one-time upgrade (ruling S6): every solo scene not yet listed joins an "Only in" Tile names row, up to the 16-scene cap.
    /// An untied row (manual Show only: the operator turned automatic names off), an All except row (already global) and a show without a
    /// Tile names row are left alone. Pure; a tie edit never changes Program before the next cut.</summary>
    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> Added, IReadOnlyList<string> Log) MigrateSoloScenes(
        IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<(string SceneId, string SceneName, bool Solo)> scenes)
    {
        if (rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is not { } row) return (rows, [], []);
        var solo = scenes.Where(s => s.Solo).ToArray();
        if (solo.Length == 0) return (rows, [], []);
        if (row.SceneTies is null) return (rows, [], [UntiedLine]);
        if (row.SceneTies.Mode != GraphicsSceneTies.Only) return (rows, [], [ExceptLine]);
        var ties = row.SceneTies.Scenes.ToList(); var added = new List<string>(); var log = new List<string>();
        foreach (var scene in solo)
        {
            if (ties.Any(t => t.SceneId == scene.SceneId)) continue;
            if (ties.Count >= GraphicsSceneTies.MaxScenes)
            {
                log.Add($"Scene '{scene.SceneName}': a solo shot, but Tile names already has {GraphicsSceneTies.MaxScenes} scenes; add it in Manage.");
                continue;
            }
            ties.Add(new GraphicsSceneTie(scene.SceneId, scene.SceneName.Length <= MaxSceneNameLength ? scene.SceneName : scene.SceneName[..MaxSceneNameLength]));
            added.Add(scene.SceneId);
            log.Add($"Scene '{scene.SceneName}': a solo shot; Tile names now names the person on screen.");
        }
        if (added.Count == 0) return (rows, [], log);
        var updated = row with { SceneTies = row.SceneTies with { Scenes = ties.ToArray() } };
        return ([.. rows.Select(r => ReferenceEquals(r, row) ? updated : r)], added, log);
    }

    /// <summary>Runs <see cref="MigrateSoloScenes"/> once: backs the document up before the first write that changes rows (a backup that cannot be
    /// written stops it with the show unchanged), recomputes from the live document after the backup, then saves rows and
    /// <see cref="GraphicsShowDocument.SoloNamesMigrated"/> in ONE write. Every line goes to <paramref name="log"/>. Never shows anything.</summary>
    public static async Task<SoloNamesResult> RunAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<(string SceneId, string SceneName, bool Solo)> scenes,
        Action<string> log, DateTime localNow)
    {
        string? backup = null;
        if (!ReferenceEquals(MigrateSoloScenes(library.Document.Playlist, scenes).Rows, library.Document.Playlist))
        {
            try { (backup, var created) = await library.BackupOnceAsync(BackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the pre-upgrade backup could not be written (" + ex.Message + "). The show is unchanged.");
                return new(false, [], "");
            }
        }
        var (rows, added, lines) = MigrateSoloScenes(library.Document.Playlist, scenes);
        if (!await library.SavePlaylistAsync(rows, soloNamesMigrated: true))
        {
            log("not saved: " + library.Status);
            return new(false, [], $"Solo scenes could not be added to Tile names: {library.Status}");
        }
        foreach (var line in lines) log(line);
        if (added.Count == 0) return new(true, [], "");
        var names = scenes.Where(s => added.Contains(s.SceneId)).Select(s => s.SceneName);
        var notice = $"Tile names now names the person on screen in {added.Count} solo scene{(added.Count == 1 ? "" : "s")}: {string.Join(", ", names)}. Program is unchanged until the next cut.";
        if (lines.Any(l => l.Contains("already has", StringComparison.Ordinal))) notice += " Some solo scenes did not fit (see launch.log).";
        if (backup is not null) notice += $" The previous show is saved as {Path.GetFileName(backup)}.";
        return new(true, added, notice);
    }
}
