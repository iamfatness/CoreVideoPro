using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Owner defect 2026-12-02 (coordinator rulings 1, 2 and 4). <c>names:live-tie-on-program</c> runs in the normal names run: turning
/// "Name people on screen" off and on for the scene on Program (the rail's switch, <see cref="ViewModels.StudioViewModel.SetSceneNames"/>)
/// takes the plates off and brings them back with no cut. The owner-shaped run (<c>COREVIDEO_GRAPHICS_ACCEPTANCE_OWNER_FIXTURE</c> = the
/// test project's <c>Fixtures/owner-shaped-show</c> folder; the script's <c>-OwnerShape</c>) starts the probe on a sanitized copy of the
/// owner's show (a Tile names row with no scene ties, a custom Tiles wall with Name each tile off, solo and route scenes), copied into the
/// run's isolated graphics document, and checks: the upgrade leaves names on in the wall and says nothing is off; a Take to the wall brings
/// plates; the live switch works there too. The fixture is read only; nothing is written outside the evidence folder.</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    internal const string OwnerFixtureVariable = "COREVIDEO_GRAPHICS_ACCEPTANCE_OWNER_FIXTURE";
    private const string OwnerWall = "custom-3356fc09";
    private string? _ownerFixture;

    /// <summary>Before the view model exists: the fixture's pre-upgrade graphics document becomes the run's isolated graphics document and the
    /// fixture's CustomScenes / SceneNames seed the in-memory preferences. Refuses (throws) when the isolated document path is not inside the
    /// evidence folder, so the owner's graphics folder can never be the target.</summary>
    private InMemoryProductionOutputPreferencesStore OwnerShapedPreferences(string fixture)
    {
        var documentPath = Environment.GetEnvironmentVariable(VerificationIsolation.GraphicsDocumentVariable);
        if (string.IsNullOrEmpty(documentPath)) throw new InvalidOperationException($"Owner-shaped run: {VerificationIsolation.GraphicsDocumentVariable} is not set; refusing to pick a graphics document.");
        var full = Path.GetFullPath(documentPath);
        var root = Path.GetFullPath(_evidence) + Path.DirectorySeparatorChar;
        if (!full.StartsWith(root, StringComparison.OrdinalIgnoreCase)) throw new InvalidOperationException($"Owner-shaped run: the isolated graphics document {full} is outside the evidence folder {root}; refusing.");
        if (File.Exists(full)) throw new InvalidOperationException($"Owner-shaped run: {full} already exists; use a fresh report folder.");
        Directory.CreateDirectory(Path.GetDirectoryName(full)!);
        File.Copy(Path.Combine(fixture, "graphics-default.pre-solo-names.json"), full);
        var preferences = ProductionOutputPreferencesSerializer.Deserialize(File.ReadAllText(Path.Combine(fixture, "production-output-preferences.json")))
            ?? throw new InvalidOperationException("Owner-shaped run: the fixture preferences did not parse.");
        var store = new InMemoryProductionOutputPreferencesStore();
        store.Save(preferences);
        _setup.Add($"owner-shaped show: {Path.Combine(fixture, "graphics-default.pre-solo-names.json")} copied to {full}; scenes {string.Join(", ", preferences.CustomScenes.Select(s => $"{s.Id}{(s.DynamicGallery is { } g ? $" (Tiles wall, Name each tile {(g.NameEachTile ? "on" : "off")})" : "")}"))}");
        return store;
    }

    private async Task RunOwnerShapeAsync()
    {
        _namesRow = TileNamesRow()?.Id ?? "";
        await Case("owner:upgrade-keeps-wall-named", OwnerUpgradeAsync);
        await Case("owner:cut-to-wall-shows-plates", OwnerCutToWallAsync);
        await Case("owner:live-tie-on-wall", () => LiveTieOnProgramAsync(OwnerWall));
    }

    /// <summary>The upgrade ran on the untied row: "All except" nothing (names on in the wall), both flags set, and the Manage notice says no
    /// scene was left with names off.</summary>
    private async Task<string?> OwnerUpgradeAsync()
    {
        if (!await Until(() => _studio.GraphicsLibrary.Document.SoloNamesMigrated2, TimeSpan.FromSeconds(20))) return "the solo names upgrade did not run within 20 s";
        await _studio.GraphicsLibrary.LoadAsync();
        var document = _studio.GraphicsLibrary.Document;
        var ties = TileNamesRow()?.SceneTies;
        if (ties is not { Mode: GraphicsSceneTies.Except, Scenes.Count: 0 }) return $"after the upgrade the Tile names row is {SoloNames.DescribeTies(ties)}, expected except[] (names on in every scene)";
        if (!TileNamesSceneMigration.Tied(_studio.GraphicsPlayout.Playlist, OwnerWall)) return $"names are off in the Tiles wall {OwnerWall}";
        if (!document.SoloNamesUntiedRepaired) return "the upgrade did not set SoloNamesUntiedRepaired (the repair would run on top of it)";
        var notice = _studio.TileNamesMigrationNotice;
        if (notice.Contains("stays off", StringComparison.Ordinal)) return "the Manage notice says names stay off somewhere: " + notice;
        return Passed($"Tile names untied -> {SoloNames.DescribeTies(ties)}; wall {OwnerWall} named; flags migrated2={document.SoloNamesMigrated2} untiedRepaired={document.SoloNamesUntiedRepaired}; Manage notice: {Clip(notice)}");
    }

    /// <summary>The owner's step 2: cut to the custom Tiles wall. First as the fixture has it (routed members, up to 8 on 9:16 tiles): every
    /// plate must come with the cut (on Program, one entrance); whether it is drawn is the core's size rule, and the detail records it. Then
    /// the same wall with three members (scene.tiles.exclusion.set on Preview for the rest, as names:nine-up-full does), whose tiles are wide
    /// enough for a plate: plates must be drawn after the cut.</summary>
    private async Task<string?> OwnerCutToWallAsync()
    {
        if (_studio.Scenes.All(s => s.Id != OwnerWall)) return $"the owner-shaped show has no scene {OwnerWall} (scenes: {string.Join(", ", _studio.Scenes.Select(s => s.Id))})";
        if (await TakeAsync(OwnerWall) is { } cut) return cut;
        var entered = await WaitForState(s => Plates(s).Count >= 1 && Plates(s).All(IsUp), TimeSpan.FromSeconds(15));
        var full = entered ?? await GraphicsNowAsync();
        if (entered is null) return $"after the Take to the Tiles wall {OwnerWall} the plates did not come with the cut: {string.Join(" | ", (full is null ? [] : Plates(full)).Select(PlateBrief))}";
        var fullDetail = $"{Plates(entered).Count} plates entered with the cut, {DrawnPlates(entered).Count} drawn; tile states {string.Join(",", Plates(entered).Select(p => p.Tile?.State ?? "-").Distinct())}";
        // Three members: off Program and back, so the cut is a real entry into the wall.
        if (await TakeAsync("intro") is { } away) return fullDetail + "; " + away;
        var select = await Invoke("scene.select", OwnerWall);
        if (!select.Ok) return $"{fullDetail}; scene.select {OwnerWall}: {select.Error}";
        var keep = new HashSet<string>(StringComparer.Ordinal) { Person(1), Person(2), Person(3) };
        foreach (var source in (await GraphicsNowAsync())?.Sources.Where(x => x.VideoOn && x.Identity is { } id && id.SourceId.StartsWith("zoom:", StringComparison.Ordinal) && !keep.Contains(id.SourceId))
                     .Select(x => x.Identity!.SourceId).Distinct(StringComparer.Ordinal).ToArray() ?? []) {
            var excluded = await Invoke("scene.tiles.exclusion.set", source, true);
            if (!excluded.Ok) return $"{fullDetail}; scene.tiles.exclusion.set {source} refused: {excluded.Error}";
        }
        if (await TakeAsync(OwnerWall, cued: true) is { } cutAgain) return fullDetail + "; " + cutAgain;
        var drawn = await WaitForState(s => DrawnPlates(s).Count >= 1, TimeSpan.FromSeconds(15));
        if (drawn is null) return $"{fullDetail}; after the Take to the wall with three members no plate is drawn: {string.Join(" | ", ((await GraphicsNowAsync()) is { } now ? Plates(now) : []).Select(PlateBrief))}";
        await SettleAsync();
        return Passed($"Take to {OwnerWall} as the fixture has it: {fullDetail}. With three members: {DrawnSummary(await GraphicsNowAsync())}");
    }

    /// <summary>Ruling 2 against the real core: with plates drawn on the Program scene, the names switch for that scene turned off takes every
    /// plate off with no cut, and turned on brings them back with no cut (Program scene and the core's cut sequence unchanged throughout).</summary>
    private async Task<string?> LiveTieOnProgramAsync(string? sceneId = null)
    {
        if (sceneId is null) {
            if (await EnsureNamesUpAsync("live tie") is { } notUp) return notUp;
            if (_studio.ActiveSceneId != "interview" && await TakeAsync("interview") is { } cut) return cut;
            sceneId = "interview";
        }
        var before = await WaitForState(s => DrawnPlates(s).Count >= 1 && SettledPlates(s), StepTimeout);
        if (before is null) return $"no plate is drawn on {sceneId} before the switch: {DrawnSummary(await GraphicsNowAsync())}";
        var drawnBefore = DrawnPlates(before).Count;
        var sequence = before.SceneTies?.LastCut?.Sequence ?? -1;
        var program = _studio.ActiveSceneId;
        string? NoCut(NativeGraphicsState s) => _studio.ActiveSceneId != program ? $"Program changed scene {program} -> {_studio.ActiveSceneId}"
            : (s.SceneTies?.LastCut?.Sequence ?? -1) != sequence ? $"the core made a cut (sequence {sequence} -> {s.SceneTies?.LastCut?.Sequence})" : null;
        // The rail's Name people switch is the view model's SetSceneNames for the Program scene (GraphicsRailShot).
        try { await _studio.SetSceneNames(sceneId, false); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return "Name people on screen off was refused: " + ex.Message; }
        var offStatus = _studio.CommandStatus;
        var off = await WaitForState(s => DrawnPlates(s).Count == 0 && Plates(s).All(p => !IsUp(p) && p.Visibility != "exiting"), StepTimeout);
        var afterOff = off ?? await GraphicsNowAsync();
        if (afterOff is not null && NoCut(afterOff) is { } cutOff) return "turning names off: " + cutOff;
        if (off is null) return $"names off for {sceneId} (on Program) left plates up with no cut: {DrawnSummary(afterOff)}; status \"{offStatus}\"";
        try { await _studio.SetSceneNames(sceneId, true); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return "Name people on screen on was refused: " + ex.Message; }
        var onStatus = _studio.CommandStatus;
        var on = await WaitForState(s => DrawnPlates(s).Count >= drawnBefore, StepTimeout);
        var afterOn = on ?? await GraphicsNowAsync();
        if (afterOn is not null && NoCut(afterOn) is { } cutOn) return "turning names on: " + cutOn;
        if (on is null) return $"names on for {sceneId} (on Program) did not bring the plates back with no cut: {DrawnSummary(afterOn)}; status \"{onStatus}\"";
        await SettleAsync();
        return Passed($"{sceneId} on Program, {drawnBefore} plate(s) drawn; switch off: none drawn, no cut (\"{offStatus}\"); switch on: {DrawnPlates(on).Count} drawn, no cut (\"{onStatus}\"); core cut sequence stayed {sequence}");
    }
}
