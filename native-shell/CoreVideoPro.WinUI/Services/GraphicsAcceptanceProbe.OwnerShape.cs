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

    /// <summary>The owner's step 2: cut to the custom Tiles wall as the fixture has it (routed members, up to 8 on 9:16 tiles, two rows
    /// of four at about 274 px). Round 2 (owner defect 2026-12-02, shrink to fit): every plate comes with the cut AND is drawn, on the
    /// compact plate scaled to fit (<c>compact-scaled</c>, its scale published), and the core reports each plate's draw submitted to the
    /// GPU compositor (<c>currentlyComposed</c>, <c>firstDrawSubmittedFrame</c>). The Program pixels in each tile's plate box are judged by
    /// the native D3D test <c>GraphicsCompositionPixel.TheOwnersNarrowWallDrawsAShrunkPlateInEveryTile</c>: a running core keeps a 2 or 3
    /// frame Program buffer, which skips the CPU readback the eyedropper's frozen frame needs, so this probe records the pixels as
    /// unverified here, with that reason, after checking it really has no frame. Task 8.1: the plates are Talk: Studio's (the show's guest
    /// look, the owner's row has none) and the band behind the name is judged by <c>GraphicsCompositionPixel.EveryPacksTileNameDrawsABandBehindTheNameOnTheOwnersWall</c>.</summary>
    private async Task<string?> OwnerCutToWallAsync()
    {
        if (_studio.Scenes.FirstOrDefault(s => s.Id == OwnerWall) is not { DynamicGallery: not null }) return $"the owner-shaped show has no Tiles wall {OwnerWall}";
        if (await TakeAsync(OwnerWall) is { } cut) return cut;
        bool OnWall(NativeGraphicsInstance p) => p.Tile?.State != "not-in-scene";
        var drawn = await WaitForState(s => Plates(s).Count >= 1 && Plates(s).All(IsUp) && DrawnPlates(s).Count == Plates(s).Count(OnWall) &&
            DrawnPlates(s).All(p => p.CurrentlyComposed && p.FirstDrawSubmittedFrame > 0), TimeSpan.FromSeconds(15));
        var now = drawn ?? await GraphicsNowAsync();
        string All(NativeGraphicsState? s) => string.Join(" | ", (s is null ? [] : Plates(s)).Select(p => $"{PlateBrief(p)} scale={p.Tile?.Scale} composed={p.CurrentlyComposed}"));
        if (drawn is null) return $"after the Take to the Tiles wall {OwnerWall} not every plate is drawn and composed: {All(now)}";
        await SettleAsync();
        drawn = await GraphicsNowAsync() ?? drawn;
        var onWall = DrawnPlates(drawn);
        if (onWall.Count < 2) return $"only {onWall.Count} plate(s) drawn on the wall; the probe expects the fixture's routed members: {All(drawn)}";
        var notScaled = onWall.Where(p => p.Tile is not { State: "shown", Variant: "compact-scaled" } || !(p.Tile.Scale > 0 && p.Tile.Scale < 1)).ToArray();
        if (notScaled.Length > 0) return $"{notScaled.Length} of {onWall.Count} drawn plates are not shown/compact-scaled with a scale under 1: {string.Join(" | ", notScaled.Select(p => $"{PlateBrief(p)} scale={p.Tile?.Scale}"))}";
        // Task 8.1 (owner, 2026-12-03): the owner's row has no look of its own, so its plates follow the show's guest lower third
        // (talk-studio-lower-third): Talk: Studio's tile name plates, which draw the name on a band, never minimal-line's bare text.
        var row = TileNamesRow();
        var look = row is null ? default : GraphicsTileNames.Templates(row, _studio.GraphicsWorkspace.State?.TemplateSummary ?? [], _studio.GraphicsPlayout.Playlist);
        if (look.Pack != "talk-studio" || look.Look != GraphicsTileNames.LookShow) return $"the Tile names row resolves to {look.Pack} ({look.Look}), expected talk-studio from the show's guest lower third";
        var offLook = onWall.Where(p => p.TemplateId is not ("talk-studio-tile-name" or "talk-studio-tile-name-compact") || p.Tile?.CompactTemplateId != "talk-studio-tile-name-compact").ToArray();
        if (offLook.Length > 0) return $"{offLook.Length} drawn plates are not Talk: Studio plates: {string.Join(" | ", offLook.Select(p => $"{PlateBrief(p)} template={p.TemplateId} compact={p.Tile?.CompactTemplateId}"))}";
        var notComposed = onWall.Where(p => !p.CurrentlyComposed).ToArray();
        if (notComposed.Length > 0) return $"{notComposed.Length} drawn plates are not composed by the GPU compositor: {string.Join(" | ", notComposed.Select(PlateBrief))}";
        var scale = onWall[0].Tile!.Scale;
        // The rail's words for each person on the shot: a name on the tile, never "too small".
        var words = onWall.Select(p => GraphicsShotPeople.StateText(new GraphicsShotPerson(Who(p), "", "", "", p.Tile!.State, true, null, false, []))).Distinct().ToArray();
        if (words.Any(w => w == GraphicsOperateWords.TileTooSmall)) return "the rail would say too small for a drawn scaled plate";
        var (frame, why) = await _studio.ColourSampler.FreezeAsync();
        await _studio.ColourSampler.ReleaseAsync();
        if (frame is not null) Unverified("owner:wall-plate-pixels", $"a Program frame ({frame.Width}x{frame.Height}) was available, but this probe judges plate pixels only in the native D3D test");
        else Unverified("owner:wall-plate-pixels", $"no headless Program frame to judge pixels on (\"{why}\": a running core keeps a 2 or 3 frame Program buffer, which skips the CPU readback); " +
            "the plate box pixels in every tile of this wall geometry are judged on real D3D11 Program pixels by GraphicsCompositionPixel.TheOwnersNarrowWallDrawsAShrunkPlateInEveryTile");
        return Passed($"Take to {OwnerWall} as the fixture has it: {onWall.Count} Talk: Studio plates (following the show's guest look) drawn and composed (GPU draw submitted), all compact-scaled at {scale} " +
            $"({400 * scale:0.#} x {52 * scale:0.#} px plate on its brand.primary band, a 28 px name at {28 * scale:0.##} px); rail words: {string.Join(", ", words)}; {string.Join(" | ", onWall.Select(p => $"{Who(p)} first draw frame {p.FirstDrawSubmittedFrame}"))}");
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
