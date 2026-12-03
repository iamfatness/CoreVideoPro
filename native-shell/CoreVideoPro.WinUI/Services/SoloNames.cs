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

    /// <summary>Owner defect 2026-12-02: the line an untied row's upgrade logs. An untied row is names on in every scene: Name each tile is a
    /// Tiles wall setting the owner never used as an opt-out, so no wall is read as off.</summary>
    public const string UntiedLine = "Tile names had no scene ties: it now names people in every scene, Tiles walls included.";
    /// <summary>The rule the repair applies when the pre-upgrade backup cannot be read, said in its notice.</summary>
    public const string ConservativeRuleLine = "The pre-upgrade backup could not be read, so the repair used this rule: names go back on only when every scene that had them off is a Tiles wall with Name each tile off, which is exactly what the upgrade did.";
    /// <summary>The repair's backup tag: <c>&lt;document&gt;.pre-names-on-repair-&lt;yyyyMMddHHmmss&gt;.bak</c> (not a prefix of another tag, and
    /// no other tag is a prefix of it, so neither glob in BackupOnceAsync matches the other's copy).</summary>
    public const string RepairBackupTag = "pre-names-on-repair";

    /// <summary>Ties as one short word for launch.log: <c>untied</c>, <c>only[a,b]</c> or <c>except[]</c>.</summary>
    public static string DescribeTies(GraphicsSceneTies? ties) =>
        ties is null ? "untied" : $"{ties.Mode}[{string.Join(',', ties.Scenes.Select(s => s.SceneId))}]";

    /// <summary>The one-time upgrade (ruling S12; owner defect 2026-12-02): "Name people on screen" on for every scene. No Tile names row: one is
    /// added, "All except" nothing. An untied row becomes "All except" nothing too (names on in every scene; no Tiles wall is read as off). An
    /// "Only in" row becomes "All except" the Tiles walls it did not list (their switch read off: the row's own meaning), and scenes that never
    /// had a switch (solo and route-built scenes) become on. An "All except" row already follows every scene and is left alone. At most 16
    /// exceptions are kept (the rest become on, and the log says so). Pure; the core enters ties only at a cut, so Program is unchanged until
    /// the next cut (the upgrade is not an operator tie change).</summary>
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
        if (row.SceneTies is null)
        {
            var everyScene = row with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [] } };
            return ([.. rows.Select(r => ReferenceEquals(r, row) ? everyScene : r)], [UntiedLine]);
        }
        var listed = row.SceneTies.Scenes.Select(s => s.SceneId).ToHashSet(StringComparer.Ordinal);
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

    /// <summary>The on-screen words for exceptions the upgrade kept (an "Only in" row's unlisted Tiles walls): shown in the Manage notice, never
    /// only in launch.log (owner defect 2026-12-02).</summary>
    public static string StaysOffLine(IEnumerable<string> sceneNames) =>
        $"Name people on screen stays off in: {string.Join(", ", sceneNames)} (the Tile names row was 'Only in' other scenes). Turn it on for a scene from the scene menu or the rail's Name people switch.";

    /// <summary>Runs <see cref="MigrateToEveryScene"/> once: backs the document up before the first write that changes rows (a backup that cannot
    /// be written stops it with the show unchanged), recomputes from the live document after the backup, then saves rows and the flags
    /// (<see cref="GraphicsShowDocument.SoloNamesMigrated2"/>, and <see cref="GraphicsShowDocument.SoloNamesUntiedRepaired"/>: this upgrade never
    /// needs the repair) in ONE write. A stored "Lower third hides tile names" that is on is then turned off (S11, the new default). Every line
    /// goes to <paramref name="log"/>, the decision first; any exception it keeps is in the returned notice (shown in Manage). Never shows anything.</summary>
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
        var beforeRow = library.Document.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        var (rows, lines) = MigrateToEveryScene(library.Document.Playlist, scenes, defaultTileNameTemplate);
        if (!await library.SavePlaylistAsync(rows, soloNamesMigrated: true, soloNamesMigrated2: true, soloNamesUntiedRepaired: true))
        {
            log("not saved: " + library.Status);
            return new(false, $"Name people on screen could not be turned on for every scene: {library.Status}");
        }
        var afterTies = rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames)?.SceneTies;
        log($"decision: Tile names {(beforeRow is null ? "absent" : DescribeTies(beforeRow.SceneTies))} -> {DescribeTies(afterTies)}" +
            (afterTies is { Scenes.Count: > 0 } ? $" (names off in {afterTies.Scenes.Count} scene(s); shown in Manage)." : " (names on in every scene)."));
        foreach (var line in lines) log(line);
        if (library.Document.SlotSettings is { LowerThirdSuspendsTileNames: true } settings)
        {
            if (await library.SaveSlotSettingsAsync(settings with { LowerThirdSuspendsTileNames = false })) { log(SlotRuleLine); lines = [.. lines, SlotRuleLine]; }
            else log("'Lower third hides tile names' could not be turned off: " + library.Status);
        }
        if (lines.Count == 0) return new(true, "");
        var notice = "Name people on screen is now on for every scene: Tile names names each person when Program cuts to them. Turn it off per scene from the scene menu. Program is unchanged until the next cut.";
        // Owner defect 2026-12-02: any scene the upgrade leaves with names off is named on screen, never only in launch.log.
        if (afterTies is { Scenes.Count: > 0 } kept) notice += " " + StaysOffLine(kept.Scenes.Select(s => s.SceneName));
        // Every show changes here (the old default hid all names under any lower third), so the way back is always named.
        notice += " " + (lines.Contains(SlotRuleLine) ? SlotRuleLine : "A lower third now makes only the names it covers or names step aside.") + " " + TurnBackOnLine;
        if (lines.FirstOrDefault(l => l.StartsWith("Only ", StringComparison.Ordinal)) is { } full) notice += " " + full;
        if (backup is not null) notice += $" The previous show is saved as {Path.GetFileName(backup)}.";
        return new(true, notice);
    }

    // ---- Owner defect 2026-12-02: the one-time repair of a show the round-1 upgrade already ran -----------------------------------------

    /// <summary>What the pre-solo-names backup (<see cref="BackupTag"/>) says the Tile names row was before the upgrade.</summary>
    public enum UpgradeBackup { Missing, Unreadable, Untied, Tied, NoRow }

    /// <summary>The repair runs once for a show the round-1 upgrade ran on (<see cref="GraphicsShowDocument.SoloNamesMigrated2"/>) and the repair
    /// has not (<see cref="GraphicsShowDocument.SoloNamesUntiedRepaired"/>).</summary>
    public static bool RepairNeeded(GraphicsShowDocument document) => document.SoloNamesMigrated2 && !document.SoloNamesUntiedRepaired;

    /// <summary>Reads the earliest pre-solo-names backup beside <paramref name="documentPath"/> (the copy BackupOnceAsync keeps) and reports
    /// whether its Tile names row was untied. Read only; never writes.</summary>
    public static UpgradeBackup ReadUpgradeBackup(string documentPath)
    {
        try
        {
            var directory = Path.GetDirectoryName(Path.GetFullPath(documentPath))!; var name = Path.GetFileName(documentPath);
            if (!Directory.Exists(directory)) return UpgradeBackup.Missing;
            var file = Directory.EnumerateFiles(directory, name + "." + BackupTag + "-*.bak").Order(StringComparer.Ordinal).FirstOrDefault();
            if (file is null) return UpgradeBackup.Missing;
            if (new FileInfo(file).Length > GraphicsDocumentStore.ByteLimit) return UpgradeBackup.Unreadable;
            var document = System.Text.Json.JsonSerializer.Deserialize<GraphicsShowDocument>(File.ReadAllBytes(file), GraphicsDocumentStore.JsonOptions);
            if (document?.Playlist is null) return UpgradeBackup.Unreadable;
            var row = document.Playlist.FirstOrDefault(r => r?.Kind == GraphicsPlaylistRow.TileNames);
            return row is null ? UpgradeBackup.NoRow : row.SceneTies is null ? UpgradeBackup.Untied : UpgradeBackup.Tied;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Text.Json.JsonException or NotSupportedException or ArgumentException or InvalidOperationException)
        {
            return UpgradeBackup.Unreadable;
        }
    }

    /// <summary>The repair's decision. Only an "All except" Tile names row with exceptions is considered.
    /// <list type="bullet">
    /// <item>The backup says the row was untied: the upgrade's exceptions were every Tiles wall, so every listed scene that is a Tiles wall
    /// goes back on; any other listed scene (a solo or route scene) was turned off by hand later and is kept.</item>
    /// <item>The backup says the row was tied or absent: the upgrade made no wrong exception; nothing changes.</item>
    /// <item>The backup is missing or unreadable (the conservative rule, <see cref="ConservativeRuleLine"/>): names go back on only when every
    /// listed scene is a Tiles wall whose Name each tile is off; a mixed list is left as it is.</item>
    /// </list>
    /// A wall the operator turned off by hand after the upgrade cannot be told apart from one the upgrade turned off; the notice names every
    /// scene turned back on so the operator can turn one off again. Pure.</summary>
    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<GraphicsSceneTie> TurnedOn, string Rule) RepairExceptions(IReadOnlyList<GraphicsPlaylistRow> rows,
        IReadOnlyList<(string SceneId, string SceneName, bool TilesWall, bool NameEachTile)> scenes, UpgradeBackup backup)
    {
        if (rows.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is not { SceneTies: { Mode: GraphicsSceneTies.Except, Scenes.Count: > 0 } ties } row) return (rows, [], "");
        var byId = scenes.GroupBy(s => s.SceneId, StringComparer.Ordinal).ToDictionary(g => g.Key, g => g.First(), StringComparer.Ordinal);
        bool Wall(GraphicsSceneTie tie) => byId.TryGetValue(tie.SceneId, out var scene) && scene.TilesWall;
        GraphicsSceneTie[] turned; string rule;
        switch (backup)
        {
            case UpgradeBackup.Untied:
                turned = [.. ties.Scenes.Where(Wall)];
                rule = "because the Tile names row had no scene ties before the upgrade (its backup says so)";
                break;
            case UpgradeBackup.Missing or UpgradeBackup.Unreadable when ties.Scenes.All(t => Wall(t) && !byId[t.SceneId].NameEachTile):
                turned = [.. ties.Scenes];
                rule = ConservativeRuleLine;
                break;
            default:
                return (rows, [], "");
        }
        if (turned.Length == 0) return (rows, [], "");
        var keep = ties.Scenes.Where(t => !turned.Contains(t)).ToArray();
        var repaired = row with { SceneTies = ties with { Scenes = keep } };
        return ([.. rows.Select(r => ReferenceEquals(r, row) ? repaired : r)], turned, rule);
    }

    /// <summary>Runs <see cref="RepairExceptions"/> once (<see cref="RepairNeeded"/>): reads the pre-upgrade backup, backs the live document up
    /// (<see cref="RepairBackupTag"/>) before a write that changes rows (a backup that cannot be written stops it with the show unchanged),
    /// recomputes from the live document, then saves rows and <see cref="GraphicsShowDocument.SoloNamesUntiedRepaired"/> in ONE write. The
    /// decision always goes to <paramref name="log"/>; scenes turned back on are named in the returned notice (shown in Manage). Never shows
    /// anything; Program is unchanged until the next cut.</summary>
    public static async Task<SoloNamesResult> RepairAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<(string SceneId, string SceneName, bool TilesWall, bool NameEachTile)> scenes,
        Action<string> log, DateTime localNow)
    {
        if (!RepairNeeded(library.Document)) return new(true, "");
        var evidence = ReadUpgradeBackup(library.DocumentPath);
        string? backup = null;
        if (!ReferenceEquals(RepairExceptions(library.Document.Playlist, scenes, evidence).Rows, library.Document.Playlist))
        {
            try { (backup, var created) = await library.BackupOnceAsync(RepairBackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("repair not run: its backup could not be written (" + ex.Message + "). The show is unchanged.");
                return new(false, "");
            }
        }
        var before = library.Document.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames)?.SceneTies;
        var (rows, turned, rule) = RepairExceptions(library.Document.Playlist, scenes, evidence);
        if (!await library.SavePlaylistAsync(rows, soloNamesUntiedRepaired: true))
        {
            log("repair not saved: " + library.Status);
            return new(false, $"Name people on screen could not be turned back on: {library.Status}");
        }
        if (turned.Count == 0)
        {
            log($"decision: repair: not needed (Tile names {DescribeTies(before)}; pre-upgrade backup: {evidence}).");
            return new(true, "");
        }
        var after = rows.First(r => r.Kind == GraphicsPlaylistRow.TileNames).SceneTies;
        log($"decision: repair: Tile names {DescribeTies(before)} -> {DescribeTies(after)} (pre-upgrade backup: {evidence}; turned back on: {string.Join(", ", turned.Select(t => t.SceneName))}).");
        var notice = $"Name people on screen is back on in: {string.Join(", ", turned.Select(t => t.SceneName))}. The solo names upgrade had turned it off there " +
            (rule == ConservativeRuleLine ? "when it should not have. " + rule : rule + "; it should not have.") +
            " To turn it off again for a scene, use the scene menu or the rail's Name people switch. Program is unchanged until the next cut.";
        if (backup is not null) notice += $" The previous show is saved as {Path.GetFileName(backup)}.";
        return new(true, notice);
    }
}
