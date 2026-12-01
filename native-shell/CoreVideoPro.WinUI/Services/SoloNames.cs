using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the solo names upgrade did: <see cref="Saved"/> (the rows and flag are on disk) and the Manage notice ("" when nothing changed).</summary>
public sealed record SoloNamesResult(bool Saved, string Notice);

/// <summary>Solo names (owner ruling 2026-11-30, "Tile names covers solo shots"; design note rulings S4, S12, S15). Pure decisions plus the
/// one-time upgrade runner: who an Active speaker or Spotlight route can show, who is on Program now, and the step that makes "Name people
/// on screen" on for every scene: the Tile names row "All except" the scenes it is off in, which a cut enters (the core's global follow
/// rule), so new, duplicated and route-built scenes are named with no further step.</summary>
public static class SoloNames
{
    /// <summary>The backup tag: <c>&lt;document&gt;.pre-solo-names-&lt;yyyyMMddHHmmss&gt;.bak</c> (not a prefix of another tag).</summary>
    public const string BackupTag = "pre-solo-names";
    public const string CreatedLine = "This show had no Tile names row: one was added that names the people on screen in every scene.";
    public const string SlotRuleLine = "'Lower third hides tile names' was on and is now off: a lower third now makes only the names it covers or names step aside.";
    /// <summary>Round 2: the exact control that brings the old global rule back.</summary>
    public const string TurnBackOnLine = "To hide every name under any lower third again, check 'Lower third hides tile names' in Graphics > Manage.";

    /// <summary>True while the round-1 upgrade has not run for this show (<see cref="GraphicsShowDocument.SoloNamesMigrated2"/>): a show that ran
    /// only the first build's step (<see cref="GraphicsShowDocument.SoloNamesMigrated"/>) runs it once more.</summary>
    public static bool Needed(GraphicsShowDocument document) => !document.SoloNamesMigrated2;
    private const int MaxSceneNameLength = 128;

    /// <summary>The people an Active speaker or Spotlight route among <paramref name="routes"/> can show (ruling S4): the resolved spotlight
    /// person, and for an Active speaker route every video-on participant in room order (no reorder on a speaker change, so the people list
    /// never churns; the speaker's plate is guaranteed by <see cref="GraphicsTileNameCandidate.Priority"/>, S15). Fixed routes are listed
    /// by the caller already. The self view stays in the list: the resolver marks it and never names it.</summary>
    public static IReadOnlyList<Participant> FollowRoutePeople(IEnumerable<SourceRoute> routes, IReadOnlyList<Participant> participants)
    {
        var people = new List<Participant>(); var seen = new HashSet<string>(StringComparer.Ordinal);
        void Add(Participant? p) { if (p is { Id.Length: > 0 } && seen.Add(p.Id)) people.Add(p); }
        foreach (var route in routes)
        {
            if (!route.Visible) continue;
            if (route.Mode == SourceRouteMode.Spotlight) Add(SceneRoutingService.ResolveRouteParticipant(route, participants));
            else if (route.Mode == SourceRouteMode.ActiveSpeaker)
                foreach (var p in participants.Where(p => p.Health != FeedHealth.VideoOff)) Add(p);
        }
        return people;
    }

    /// <summary>The source ids the Program scene's visible routes show now (S15): Fixed Zoom participants, the resolved Active speaker and
    /// Spotlight people, and Show Input slots (<paramref name="showInputSource"/> maps a slot to its source id). These people always get a
    /// plate past the 16-plate cap.</summary>
    public static IReadOnlySet<string> OnProgramSourceIds(IEnumerable<SourceRoute> routes, IReadOnlyList<Participant> participants, Func<int, string?> showInputSource)
    {
        var ids = new HashSet<string>(StringComparer.Ordinal);
        foreach (var route in routes)
        {
            if (!route.Visible) continue;
            if (route.ShowInputSlotNumber is { } slot) { if (showInputSource(slot) is { Length: > 0 } source) ids.Add(source); continue; }
            if (route.Mode is SourceRouteMode.Fixed or SourceRouteMode.ActiveSpeaker or SourceRouteMode.Spotlight &&
                SceneRoutingService.ResolveRouteParticipant(route, participants) is { Id.Length: > 0 } person)
                ids.Add("zoom:" + person.Id);
        }
        return ids;
    }

    /// <summary>The one-time upgrade (ruling S12): "Name people on screen" on for every scene. No Tile names row: one is added, "All except"
    /// nothing. An "Only in" row becomes "All except" the Tiles walls it did not list (their switch read off); an untied row becomes "All
    /// except" every Tiles wall (no switch read on); scenes that never had a switch (solo and route-built scenes) become on. An "All except"
    /// row already follows every scene and is left alone. At most 16 exceptions are kept (the rest become on, and the log says so). Pure;
    /// the core enters ties only at a cut, so Program is unchanged until the next cut.</summary>
    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> Log) MigrateToEveryScene(
        IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<(string SceneId, string SceneName, bool TilesWall)> scenes, Func<string> defaultTileNameTemplate)
    {
        var row = rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        if (row is null)
        {
            var id = "tile-names";
            for (var n = 2; rows.Any(r => r.Id == id); n++) id = "tile-names-" + n;
            return ([.. rows, new GraphicsPlaylistRow { Id = id, Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = defaultTileNameTemplate(), TemplateVersion = 1,
                SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [] } }], [CreatedLine]);
        }
        if (row.SceneTies is { Mode: GraphicsSceneTies.Except }) return (rows, []);
        var listed = row.SceneTies is { Mode: GraphicsSceneTies.Only } only ? only.Scenes.Select(s => s.SceneId).ToHashSet(StringComparer.Ordinal) : [];
        var off = scenes.Where(s => s.TilesWall && !listed.Contains(s.SceneId)).ToArray();
        var log = new List<string>();
        if (off.Length > GraphicsSceneTies.MaxScenes)
            log.Add($"Only {GraphicsSceneTies.MaxScenes} scenes can have names off; these Tiles walls now have names on: {string.Join(", ", off.Skip(GraphicsSceneTies.MaxScenes).Select(s => s.SceneName))}.");
        var kept = off.Take(GraphicsSceneTies.MaxScenes).Select(s => new GraphicsSceneTie(s.SceneId, s.SceneName.Length <= MaxSceneNameLength ? s.SceneName : s.SceneName[..MaxSceneNameLength])).ToArray();
        log.Insert(0, kept.Length == 0 ? "Tile names now names people in every scene."
            : $"Tile names now names people in every scene except: {string.Join(", ", kept.Select(s => s.SceneName))} (its Name people on screen switch was off).");
        var updated = row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = kept } };
        return ([.. rows.Select(r => ReferenceEquals(r, row) ? updated : r)], log);
    }

    /// <summary>Runs <see cref="MigrateToEveryScene"/> once: backs the document up before the first write that changes rows (a backup that cannot
    /// be written stops it with the show unchanged), recomputes from the live document after the backup, then saves rows and
    /// <see cref="GraphicsShowDocument.SoloNamesMigrated"/> in ONE write. A stored "Lower third hides tile names" that is on is then turned off
    /// (S11, the new default). Every line goes to <paramref name="log"/>. Never shows anything.</summary>
    public static async Task<SoloNamesResult> RunAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<(string SceneId, string SceneName, bool TilesWall)> scenes,
        Func<string> defaultTileNameTemplate, Action<string> log, DateTime localNow)
    {
        string? backup = null;
        var slotRule = library.Document.SlotSettings is { LowerThirdSuspendsTileNames: true };
        if (!ReferenceEquals(MigrateToEveryScene(library.Document.Playlist, scenes, defaultTileNameTemplate).Rows, library.Document.Playlist) || slotRule)
        {
            try { (backup, var created) = await library.BackupOnceAsync(BackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the pre-upgrade backup could not be written (" + ex.Message + "). The show is unchanged.");
                return new(false, "");
            }
        }
        var (rows, lines) = MigrateToEveryScene(library.Document.Playlist, scenes, defaultTileNameTemplate);
        if (!await library.SavePlaylistAsync(rows, soloNamesMigrated: true, soloNamesMigrated2: true))
        {
            log("not saved: " + library.Status);
            return new(false, $"Name people on screen could not be turned on for every scene: {library.Status}");
        }
        foreach (var line in lines) log(line);
        if (library.Document.SlotSettings is { LowerThirdSuspendsTileNames: true } settings)
        {
            if (await library.SaveSlotSettingsAsync(settings with { LowerThirdSuspendsTileNames = false })) { log(SlotRuleLine); lines = [.. lines, SlotRuleLine]; }
            else log("'Lower third hides tile names' could not be turned off: " + library.Status);
        }
        if (lines.Count == 0) return new(true, "");
        var notice = "Name people on screen is now on for every scene: Tile names names each person when Program cuts to them. Turn it off per scene from the scene menu. Program is unchanged until the next cut.";
        // Every show changes here (the old default hid all names under any lower third), so the way back is always named.
        notice += " " + (lines.Contains(SlotRuleLine) ? SlotRuleLine : "A lower third now makes only the names it covers or names step aside.") + " " + TurnBackOnLine;
        if (lines.FirstOrDefault(l => l.StartsWith("Only ", StringComparison.Ordinal)) is { } full) notice += " " + full;
        if (backup is not null) notice += $" The previous show is saved as {Path.GetFileName(backup)}.";
        return new(true, notice);
    }
}
