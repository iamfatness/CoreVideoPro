using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>W6 Task 6.2: automatic names against the fake engine. "Name people on screen" is on by default (the Tile names row is "All except"
/// and enters on every cut), so every Take that shows people brings the plates; a case that needs the row hidden first hides it with the
/// operator's Hide and says so. Program truth is the core's per-plate <c>tile</c> (state, variant, drawn, asideFor), its Program template and
/// text, and the monotonic <c>entrances</c> count (a hand-over or an Update must never replay an entrance). Cases:
/// <c>names:solo-full</c>, <c>:two-up-full</c>, <c>:rename-waits-for-update</c>, <c>:no-double-names</c>, <c>:lower-third-suspends</c>,
/// <c>:designed-plates</c>, <c>:designed-on-air-show-again</c>, <c>:nine-up-full</c>, <c>:twelve-up-compact</c>, <c>:speaker-handover</c>,
/// <c>:cut-takes-names</c>, <c>:hide-holds-through-cuts</c>, <c>:hide-holds-stress</c>.</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    /// <summary>The fake roster: zoom:101.. (COREVIDEO_FAKE_ENGINE_PARTICIPANTS). Twelve people make the 12-up.</summary>
    private const int NamesPeople = 12;
    private static string Person(int n) => "zoom:" + (100 + n);
    private string _namesRow = "";
    private string _speakerFile = "";

    private async Task RunNamesAsync()
    {
        void Step(string line) { _setup.Add("names: " + line); LaunchLog.Write("graphics acceptance: setup: names: " + line); }
        if (TileNamesRow() is not { } row) {
            foreach (var id in NameCaseIds) await Case(id, () => Task.FromResult<string?>("setup: the show has no Tile names row"));
            return;
        }
        _namesRow = row.Id;
        // Show Inputs 3..12 get the other fake people (In show), so a Tiles wall's members are people the row names (Sources candidates).
        var assigned = new List<string>();
        for (var slot = 3; slot <= NamesPeople; slot++) {
            var editor = _studio.ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot);
            if (editor is { IsAssigned: true } && editor.SourceId == Person(slot)) continue;
            var result = await Invoke("input.assign", slot, Person(slot));
            await Invoke("input.inShow.set", slot, true);
            assigned.Add($"{slot}={Person(slot)} {Describe(result)}");
        }
        Step(assigned.Count == 0 ? "Show Inputs 3..12 already hold zoom:103..112" : "input.assign " + string.Join(", ", assigned));
        // Every person gets a Sources name (Fix name) and title (the Sources inspector's title box), as named guests have. A plate's full
        // template is the full look only for a person with a title (a Zoom-name fallback has no title and is drawn on the compact look), so
        // without titles a 12-up would read "full" while showing the compact look. Drawn plates take the change at the next Show.
        var named = new List<string>();
        for (var n = 1; n <= NamesPeople; n++) {
            var renamed = await Invoke("graphics.tileNames.fixName", Person(n), $"Guest {n:00}");
            _studio.SetSourceSecondaryLine(Person(n), $"Title {n:00}");
            if (!renamed.Ok) named.Add($"{Person(n)} {Describe(renamed)}");
        }
        Step(named.Count == 0 ? "Sources names \"Guest NN\" and titles \"Title NN\" for zoom:101..112 (graphics.tileNames.fixName + the Sources title)"
            : "Fix name refused for " + string.Join(", ", named));
        await Case("names:solo-full", SoloFullAsync);
        await Case("names:two-up-full", TwoUpFullAsync);
        await Case("names:rename-waits-for-update", RenameWaitsForUpdateAsync);
        await Case("names:no-double-names", NoDoubleNamesAsync);
        await Case("names:lower-third-suspends", LowerThirdSuspendsAsync);
        await Case("names:designed-plates", DesignedPlatesAsync);
        await Case("names:designed-on-air-show-again", DesignedOnAirShowAgainAsync);
        await Case("names:nine-up-full", () => WallAsync(9, "full"));
        await Case("names:twelve-up-compact", () => WallAsync(12, "compact"));
        await Case("names:speaker-handover", SpeakerHandoverAsync);
        await Case("names:cut-takes-names", CutTakesNamesAsync);
        await Case("names:hide-holds-through-cuts", HideHoldsThroughCutsAsync);
        // Fix round 1: the hold under varied timing, scene order and plate re-creation. COREVIDEO_GRAPHICS_ACCEPTANCE_HOLD_STRESS=N (the
        // script's -HoldStressIterations) runs N iterations; the normal run runs 15: every timing with every in-flight change (including a
        // design re-pin and every title while hidden), Intro then a new wall (30 or more also run the reverse order).
        var iterations = int.TryParse(Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ACCEPTANCE_HOLD_STRESS"), out var stress) && stress > 0 ? stress : 15;
        await Case("names:hide-holds-stress", () => HideHoldsStressAsync(iterations));
        Unverified("names:plate-pixels", "where a plate sits (a solo plate in the frame's lower third, a tile plate inside its tile) and the 200 ms cross-fade are " +
            "not in the graphics snapshot; the probe judges the core's tile state, variant, drawn flag, template and entrance count, and the pixels stay the owner's");
    }

    private static readonly string[] NameCaseIds = ["names:solo-full", "names:two-up-full", "names:rename-waits-for-update", "names:no-double-names",
        "names:lower-third-suspends", "names:designed-plates", "names:designed-on-air-show-again", "names:nine-up-full", "names:twelve-up-compact",
        "names:speaker-handover", "names:cut-takes-names", "names:hide-holds-through-cuts", "names:hide-holds-stress"];

    // ---- Program truth for plates ----------------------------------------------------------------------------------------------------

    private IReadOnlyList<NativeGraphicsInstance> Plates(NativeGraphicsState state) => InstancesOf(state, _namesRow);
    private static bool IsDrawn(NativeGraphicsInstance i) => i.Tile is { Drawn: true } && OnProgram(i);
    private IReadOnlyList<NativeGraphicsInstance> DrawnPlates(NativeGraphicsState state) => [.. Plates(state).Where(IsDrawn)];
    private NativeGraphicsInstance? PlateOf(NativeGraphicsState state, string sourceId) =>
        state.Instances.FirstOrDefault(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(_namesRow, sourceId));

    /// <summary>The person a plate names (the fake roster), else its id.</summary>
    private string Who(NativeGraphicsInstance i)
    {
        for (var n = 1; n <= 16; n++) if (i.InstanceId == GraphicsPlayoutService.InstanceIdFor(_namesRow, Person(n))) return Person(n);
        return i.InstanceId;
    }

    private string PlateBrief(NativeGraphicsInstance i) =>
        $"{Who(i)} {i.Tile?.State}/{i.Tile?.Variant}/drawn={i.Tile?.Drawn}{(i.Tile?.AsideFor.Length > 0 ? " aside=" + i.Tile.AsideFor : "")} vis={i.Visibility}" +
        $"{(i.SuspendedBy.Count > 0 ? " suspendedBy=" + string.Join("+", i.SuspendedBy) : "")} tpl={i.TemplateId}@{i.TemplateVersion} entrances={i.Entrances} program={Clip(ProgramText(i))}";

    private string DrawnSummary(NativeGraphicsState? state) => state is null ? "no snapshot"
        : DrawnPlates(state) is { Count: > 0 } drawn ? string.Join(" | ", drawn.Select(PlateBrief)) : "no plate drawn (" + Plates(state).Count + " plates)";

    private Dictionary<string, long> Entrances(NativeGraphicsState state) => Plates(state).ToDictionary(i => i.InstanceId, i => (long)i.Entrances, StringComparer.Ordinal);

    /// <summary>Any plate whose entrance count moved since <paramref name="before"/> (a replayed entrance), or null.</summary>
    /// Every plate is judged, drawn or not, including one at 0 (fix round 4, review I3): an off-screen plate's first entrance in the
    /// window is a plate entering Program with no operator action. The baselines wait until no plate has a pending Show
    /// (<see cref="SettledPlates"/>), so a Show still finishing its preparation cannot land inside the window.
    private string? EntranceMoved(Dictionary<string, long> before, NativeGraphicsState state) =>
        Plates(state).Where(i => before.TryGetValue(i.InstanceId, out var was) && i.Entrances != was).Select(i => $"{Who(i)} entrances {before[i.InstanceId]} -> {i.Entrances}").FirstOrDefault();

    /// <summary>No plate of the row has a Show waiting for its preparation.</summary>
    private bool SettledPlates(NativeGraphicsState state) => Plates(state).All(p => !p.ShowPending);

    // ---- operator actions ------------------------------------------------------------------------------------------------------------

    /// <summary>Preview then Take (the operator's cut), and wait until Program's graphics stop changing for 1 s (the tie and presence fades).</summary>
    private async Task<string?> TakeAsync(string sceneId, bool cued = false)
    {
        if (!cued) {
            var select = await Invoke("scene.select", sceneId);
            if (!select.Ok) return $"scene.select {sceneId}: {select.Error}";
        }
        var take = await Invoke("transport.take");
        if (!take.Ok) return $"transport.take to {sceneId}: {take.Error}";
        if (!await Until(() => _studio.ActiveSceneId == sceneId, StepTimeout)) return $"{sceneId} did not reach Program (Program is {_studio.ActiveSceneId})";
        await SettleAsync();
        return null;
    }

    private async Task SettleAsync(double stableSeconds = 1, double maxSeconds = 10)
    {
        var signature = ""; var stable = Stopwatch.StartNew(); var settle = Stopwatch.StartNew();
        while (stable.Elapsed < TimeSpan.FromSeconds(stableSeconds) && settle.Elapsed < TimeSpan.FromSeconds(maxSeconds)) {
            var now = await GraphicsNowAsync();
            var next = now is null ? "" : string.Join(",", now.Instances.Select(i => $"{i.InstanceId}:{i.ProgramRevision}:{i.Visibility}:{i.Tile?.State}:{i.Tile?.Drawn}:{i.Tile?.Variant}"));
            if (next != signature) { signature = next; stable.Restart(); }
            await Task.Delay(50);
        }
    }

    private async Task<string?> ShowNamesAsync()
    {
        var show = await Invoke("graphics.row.toggle", _namesRow, "", "show");
        return show.Ok ? null : "Show tile names (graphics.row.toggle show) refused: " + show.Error;
    }

    /// <summary>The operator's Hide on the Tile names row, waiting until no plate is on Program, armed or held.</summary>
    private async Task<string?> HideNamesAsync()
    {
        var hide = await Invoke("graphics.row.toggle", _namesRow, "", "hide");
        if (!hide.Ok) return "Hide tile names refused: " + hide.Error;
        var off = await WaitForState(s => Plates(s).All(i => !GraphicsPlayoutService.IsPresented(i) && !GraphicsPlayoutService.IsArmed(i) && i.Visibility != "exiting"), StepTimeout);
        return off is null ? "the Tile names plates were still up 10 s after Hide: " + DrawnSummary(await GraphicsNowAsync()) : null;
    }

    private static bool IsUp(NativeGraphicsInstance i) => GraphicsPlayoutService.IsPresented(i) || GraphicsPlayoutService.IsArmed(i);

    /// <summary>An operator Hide holds a follow row down through later cuts while Program stays in its scenes (the core's
    /// <c>tieHiddenUntilEntry</c>; for "All except" that is every scene), so a case that needs the cut to bring the plates first brings the
    /// row up with the operator's Show when an earlier case left it hidden. Logged in setup.</summary>
    private async Task<string?> EnsureNamesUpAsync(string why)
    {
        if (await GraphicsNowAsync() is not { } current || Plates(current).Any(IsUp)) return null;
        var shown = await ShowNamesAsync();
        _setup.Add($"names: {why}: the Tile names row was hidden (an earlier Hide holds it through cuts); Show tile names first: {shown ?? "ok"}");
        if (shown is not null) return shown;
        var up = await WaitForState(s => Plates(s).Any(IsUp), StepTimeout);
        return up is null ? "the Tile names row did not come up after Show: " + DrawnSummary(await GraphicsNowAsync()) : null;
    }

    // ---- the cases -------------------------------------------------------------------------------------------------------------------

    /// <summary>A Take to the solo Intro (Show Input 1 full frame) brings the plate with the cut (the row follows every scene); then the
    /// operator's Hide and Show: exactly one drawn plate, the routed person, state shown, variant full.</summary>
    private async Task<string?> SoloFullAsync()
    {
        const string scene = "intro";
        if (await EnsureNamesUpAsync("solo") is { } notUp) return notUp;
        if (await TakeAsync(scene) is { } cut) return cut;
        var afterCut = await WaitForState(s => DrawnPlates(s).Count == 1 && DrawnPlates(s)[0].InstanceId == PlateOf(s, Person(1))?.InstanceId, StepTimeout);
        if (afterCut is null) return $"after the Take to {scene} (one person routed) the plate did not come with the cut: {DrawnSummary(await GraphicsNowAsync())}";
        if (await HideNamesAsync() is { } hidden) return hidden;
        if (await ShowNamesAsync() is { } shown) return shown;
        var state = await WaitForState(s => DrawnPlates(s).Count >= 1, StepTimeout);
        await SettleAsync();
        state = await GraphicsNowAsync();
        var drawn = state is null ? [] : DrawnPlates(state);
        if (drawn.Count != 1) return $"Show tile names on the solo {scene}: {drawn.Count} plates drawn, expected 1: {DrawnSummary(state)}";
        var plate = drawn[0];
        if (Who(plate) != Person(1)) return $"the drawn plate names {Who(plate)}, not the routed {Person(1)}: {PlateBrief(plate)}";
        if (plate.Tile is not { State: "shown", Variant: "full", Drawn: true }) return $"the solo plate is not shown/full/drawn: {PlateBrief(plate)}";
        return Passed($"Take to {scene} brought {Who(DrawnPlates(afterCut)[0])}'s plate with the cut; Hide then Show tile names: one plate drawn: {PlateBrief(plate)}");
    }

    /// <summary>A Take to the Interview two-up: two drawn full plates, one per routed person.</summary>
    private async Task<string?> TwoUpFullAsync()
    {
        const string scene = "interview";
        if (await TakeAsync(scene) is { } cut) return cut;
        var state = await WaitForState(s => DrawnPlates(s).Count == 2, StepTimeout);
        await SettleAsync();
        state = await GraphicsNowAsync();
        var drawn = state is null ? [] : DrawnPlates(state);
        if (drawn.Count != 2) return $"the Interview two-up has {drawn.Count} plates drawn, expected 2: {DrawnSummary(state)}";
        var people = drawn.Select(Who).OrderBy(p => p, StringComparer.Ordinal).ToArray();
        if (!people.SequenceEqual([Person(1), Person(2)])) return $"the drawn plates name {string.Join(", ", people)}, not {Person(1)} and {Person(2)}: {DrawnSummary(state)}";
        if (drawn.FirstOrDefault(p => p.Tile is not { State: "shown", Variant: "full" }) is { } wrong) return $"a two-up plate is not shown/full: {PlateBrief(wrong)}";
        return Passed($"Take to {scene}: two plates drawn: {DrawnSummary(state)}");
    }

    /// <summary>A Fix name on a drawn plate turns the row amber while Program keeps the old name (held 2 s); the explicit Update puts the new
    /// name on Program with no replayed entrance and clears the amber.</summary>
    private async Task<string?> RenameWaitsForUpdateAsync()
    {
        var person = Person(2);
        var before = await WaitForState(s => PlateOf(s, person) is { } p && IsDrawn(p) && SettledPlates(s), StepTimeout);
        if (before is null) return $"{person}'s plate is not drawn before the rename: {DrawnSummary(await GraphicsNowAsync())}";
        if (!await Until(() => !_studio.GraphicsPlayout.RowDirtyOnAir(_namesRow), TimeSpan.FromSeconds(3))) return "the Tile names row was already amber before the rename";
        var plate = PlateOf(before, person)!;
        var oldText = ProgramText(plate); var revision = plate.ProgramRevision;
        var entrances = Entrances(before);
        var newName = "Renamed Probe " + DateTime.UtcNow.ToString("HHmmss");
        if (await FixName(person, newName) is { } refused) return refused;
        if (!await Until(() => _studio.GraphicsPlayout.RowDirtyOnAir(_namesRow), TimeSpan.FromSeconds(5)))
            return $"the row is not amber after Fix name {person} \"{newName}\"; Program: {PlateBrief(PlateOf((await GraphicsNowAsync())!, person)!)}";
        var (changed, samples) = await HoldAsync(TimeSpan.FromSeconds(2), s => PlateOf(s, person) is { } p && (ProgramText(p) != oldText || p.ProgramRevision != revision)
            ? $"Program changed without Update: {PlateBrief(p)}" : null);
        if (changed is not null) return changed;
        var update = await Invoke("graphics.row.update", _namesRow);
        if (!update.Ok) return "graphics.row.update refused: " + update.Error;
        var after = await WaitForState(s => PlateOf(s, person) is { } p && ProgramText(p).Contains(newName, StringComparison.Ordinal), TimeSpan.FromSeconds(5));
        if (after is null) return $"Program never took \"{newName}\" after Update: {PlateBrief(PlateOf((await GraphicsNowAsync())!, person)!)}";
        if (EntranceMoved(entrances, after) is { } replay) return "Update replayed an entrance: " + replay;
        if (!await Until(() => !_studio.GraphicsPlayout.RowDirtyOnAir(_namesRow), TimeSpan.FromSeconds(5))) return "Program has the new name but the row is still amber";
        return Passed($"graphics.tileNames.fixName {person}: amber, Program kept {Clip(oldText)} for 2 s ({Cadence(samples)}); graphics.row.update: {PlateBrief(PlateOf(after, person)!)}; entrances unchanged; amber cleared");
    }

    /// <summary>S10 (default, "Lower third hides tile names" off): a Guest lower third for a person makes that person's plate step aside
    /// (tile state <c>lower-third</c>, <c>asideFor</c> the Guest instance) while the other plate stays drawn; Hide brings the plate back.</summary>
    private async Task<string?> NoDoubleNamesAsync()
    {
        if (_studio.GraphicsLibrary.Document.SlotSettings is { LowerThirdSuspendsTileNames: true }) return "'Lower third hides tile names' is on; this case needs the default (off)";
        var guest = Row("guest") is not null ? "guest" : null;
        if (guest is null) return "the show has no Guest row";
        var person = Person(1); var other = Person(2);
        if (await WaitForState(s => PlateOf(s, person) is { } a && IsDrawn(a) && PlateOf(s, other) is { } b && IsDrawn(b), StepTimeout) is null)
            return "both two-up plates are not drawn before the lower third: " + DrawnSummary(await GraphicsNowAsync());
        var show = await Invoke("graphics.row.toggle", guest, person, "show");
        if (!show.Ok) return "Guest show refused: " + show.Error;
        var guestId = GraphicsPlayoutService.InstanceIdFor(guest, person);
        try {
            var aside = await WaitForState(s => s.Instances.Any(i => i.InstanceId == guestId && OnProgram(i)) && PlateOf(s, person) is { Tile: { State: "lower-third", Drawn: false } } p && p.Tile!.AsideFor == guestId, StepTimeout);
            var now = aside ?? await GraphicsNowAsync();
            if (aside is null) return $"with the Guest lower third for {person} on Program, {person}'s plate did not step aside: {(now is null ? "" : PlateBrief(PlateOf(now, person)!))}; guest on Program: {now?.Instances.Any(i => i.InstanceId == guestId && OnProgram(i))}";
            if (PlateOf(now!, other) is not { } kept || !IsDrawn(kept)) return $"{other}'s plate left too (only the named person's should step aside): {DrawnSummary(now)}";
            var detail = $"Guest lower third for {person}: {PlateBrief(PlateOf(now!, person)!)}; {PlateBrief(kept)}";
            var hide = await Invoke("graphics.row.toggle", guest, person, "hide");
            if (!hide.Ok) return "Guest hide refused: " + hide.Error;
            var back = await WaitForState(s => PlateOf(s, person) is { } p && IsDrawn(p), StepTimeout);
            if (back is null) return $"{detail}; after the Guest Hide the plate did not return: {PlateBrief(PlateOf((await GraphicsNowAsync())!, person)!)}";
            return Passed($"{detail}; Guest Hide: {PlateBrief(PlateOf(back, person)!)}");
        } finally {
            await Invoke("graphics.row.toggle", guest, person, "hide");
            await WaitForState(s => !s.Instances.Any(i => i.InstanceId == guestId && OnProgram(i)), StepTimeout);
        }
    }

    /// <summary>"Lower third hides tile names" on (graphics.slots.settings.set): a Guest lower third on Program suspends the whole group (every
    /// plate held, <c>suspendedBy</c> the Guest instance, none drawn); its Hide restores them. The setting is put back afterwards.</summary>
    private async Task<string?> LowerThirdSuspendsAsync()
    {
        var timing = _studio.GraphicsLibrary.Document.SlotSettings?.ReplaceTiming is { Length: > 0 } t ? t : "overlap";
        var person = Person(1);
        var guestId = GraphicsPlayoutService.InstanceIdFor("guest", person);
        var set = await Invoke("graphics.slots.settings.set", timing, true);
        if (!set.Ok) return "graphics.slots.settings.set (Lower third hides tile names on) refused: " + set.Error;
        try {
            var before = await WaitForState(s => DrawnPlates(s).Count == 2, StepTimeout);
            if (before is null) return "two plates are not drawn before the lower third: " + DrawnSummary(await GraphicsNowAsync());
            var up = Plates(before).Where(i => GraphicsPlayoutService.IsPresented(i) || GraphicsPlayoutService.IsArmed(i)).Select(i => i.InstanceId).ToHashSet(StringComparer.Ordinal);
            var show = await Invoke("graphics.row.toggle", "guest", person, "show");
            if (!show.Ok) return "Guest show refused: " + show.Error;
            var held = await WaitForState(s => s.Instances.Any(i => i.InstanceId == guestId && OnProgram(i)) && DrawnPlates(s).Count == 0 &&
                Plates(s).Where(i => up.Contains(i.InstanceId)).All(i => GraphicsPlayoutService.HeldState(i) == "suspended" && i.SuspendedBy.Contains(guestId)), StepTimeout);
            var now = held ?? await GraphicsNowAsync();
            if (held is null) return $"the Guest lower third did not suspend the group: {string.Join(" | ", (now is null ? [] : Plates(now).Where(i => up.Contains(i.InstanceId))).Select(PlateBrief))}";
            var detail = $"{up.Count} plates suspended by {guestId}: {string.Join(" | ", Plates(now!).Where(i => up.Contains(i.InstanceId)).Take(3).Select(PlateBrief))}";
            var hide = await Invoke("graphics.row.toggle", "guest", person, "hide");
            if (!hide.Ok) return "Guest hide refused: " + hide.Error;
            var back = await WaitForState(s => DrawnPlates(s).Count == 2, StepTimeout);
            if (back is null) return $"{detail}; after the Guest Hide the plates did not return: {DrawnSummary(await GraphicsNowAsync())}";
            return Passed($"{detail}; Guest Hide: {DrawnSummary(back)}");
        } finally {
            await Invoke("graphics.row.toggle", "guest", person, "hide");
            var restored = await Invoke("graphics.slots.settings.set", timing, false);
            _setup.Add($"names: Lower third hides tile names put back off: {Describe(restored)}");
            await WaitForState(s => DrawnPlates(s).Count == 2, StepTimeout);
        }
    }

    /// <summary>W3: with the row hidden, Design tile names… (<see cref="GraphicsTileNamesDesigns.OpenAsync"/>) makes the linked pair and Save to
    /// Tile names (<see cref="GraphicsTileNamesDesigns.SaveToRowAsync"/>) pins it; the next Show draws plates on the full design whose compact
    /// copy is the compact design.</summary>
    private async Task<string?> DesignedPlatesAsync()
    {
        if (await HideNamesAsync() is { } hidden) return hidden;
        var (opened, firstRefusal) = await OpenTileNamesPlateAsync();
        if (!opened.Ok) return "Design tile names… (OpenAsync full) refused: " + opened.Message + (firstRefusal.Length > 0 ? " (first press: " + firstRefusal + ")" : "");
        var saved = await SaveTileNamesWithRetryAsync();
        CloseDesigner();
        if (!saved.Ok) return "Save to Tile names refused: " + saved.Message;
        if (saved.Message != GraphicsTileNamesDesigns.SavedNotOnAir) return $"Save to Tile names said \"{saved.Message}\" with the row hidden, not \"{GraphicsTileNamesDesigns.SavedNotOnAir}\"";
        await _studio.GraphicsLibrary.LoadAsync();
        if (Pinned() is not var (full, compact)) return $"the row does not pin a linked pair after the save: {TileNamesRow()?.TemplateId} compact {TileNamesRow()?.TileCompact}";
        if (await ShowNamesAsync() is { } shown) return shown;
        var state = await WaitForState(s => DrawnPlates(s).Count == 2 && DrawnPlates(s).All(p => p.TemplateId == full.TemplateId && p.Tile?.CompactTemplateId == compact.TemplateId), StepTimeout);
        var now = state ?? await GraphicsNowAsync();
        if (state is null) return $"the next Show did not draw the designed plates (full {full.TemplateId}@{full.TemplateVersion}, compact {compact.TemplateId}@{compact.TemplateVersion}): {DrawnSummary(now)}";
        // As for Show in the kinds: a refused first press is a failure of the plain path even when the operator's retry works.
        if (firstRefusal.Length > 0) return $"Design tile names… was refused on the first press ({firstRefusal}); the retry worked and the next Show drew the designed plates: {DrawnSummary(state)}";
        return Passed($"OpenAsync + SaveToRowAsync while hidden: \"{saved.Message}\", row pins {full.TemplateId}@{full.TemplateVersion} + compact {compact.TemplateId}@{compact.TemplateVersion}; Show: " +
            string.Join(" | ", DrawnPlates(state).Select(p => $"{PlateBrief(p)} compact={p.Tile!.CompactTemplateId}@{p.Tile.CompactTemplateVersion}")));
    }

    /// <summary>W3 on air: a new version of the full design saved while the plates are drawn is a new look. Save to Tile names says so
    /// (<see cref="GraphicsOperateWords.TileNamesLookShowAgain"/>), Update is refused with those words (a plain sentence on the row) and
    /// Program keeps its template version, held 2 s; Hide then Show puts the new version on air.</summary>
    private async Task<string?> DesignedOnAirShowAgainAsync()
    {
        await _studio.GraphicsLibrary.LoadAsync();
        if (Pinned() is not var (full, _)) return "blocked: the row pins no designed pair (names:designed-plates failed)";
        // Every plate's Show settled (none pending preparation), so the entrance baseline is the airing's own.
        var before = await WaitForState(s => DrawnPlates(s).Count == 2 && DrawnPlates(s).All(p => p.TemplateId == full.TemplateId) && SettledPlates(s), StepTimeout);
        if (before is null) return "the designed plates are not drawn before the edit: " + DrawnSummary(await GraphicsNowAsync());
        var program = string.Join(",", DrawnPlates(before).OrderBy(p => p.InstanceId, StringComparer.Ordinal).Select(p => $"{Who(p)}@{p.ProgramTemplateVersion}/{p.Tile!.CompactTemplateVersion}"));
        var entrances = Entrances(before);
        var (opened, firstRefusal) = await OpenTileNamesPlateAsync();
        if (!opened.Ok) { CloseDesigner(); return "Design tile names… (OpenAsync full) refused: " + opened.Message; }
        if (firstRefusal.Length > 0) _setup.Add("names: designed-on-air-show-again: Design tile names… first press refused: " + firstRefusal + "; retried");
        var session = _studio.GraphicsWorkspace;
        var layer = FirstRectLayer(session.TemplateDocument?.Manifest);
        if (layer is null) { CloseDesigner(); return "the open full plate has no rect layer to recolour"; }
        var edit = session.EditTemplateSynced(s => GraphicsDesignerModel.SetColour(s, layer, "fill", "#C0392B"));
        if (edit.Length > 0) { CloseDesigner(); return $"recolouring layer {layer} was refused: {edit}"; }
        var saved = await SaveTileNamesWithRetryAsync();
        CloseDesigner();
        if (!saved.Ok) return "Save to Tile names (new version, on air) refused: " + saved.Message;
        if (saved.Message != GraphicsOperateWords.TileNamesLookShowAgain) return $"Save to Tile names on air said \"{saved.Message}\", not \"{GraphicsOperateWords.TileNamesLookShowAgain}\"";
        await _studio.GraphicsLibrary.LoadAsync();
        if (Pinned() is not var (newFull, _) || newFull.TemplateVersion <= full.TemplateVersion) return $"the row does not pin a newer full version ({full.TemplateVersion} -> {TileNamesRow()?.TemplateVersion})";
        var update = await Invoke("graphics.row.update", _namesRow);
        if (update.Ok) return $"graphics.row.update was accepted for a new tile names look on air (expected the refusal \"{GraphicsOperateWords.TileNamesLookShowAgain}\")";
        if (update.Error?.Contains(GraphicsOperateWords.TileNamesLookShowAgain, StringComparison.Ordinal) != true) return $"Update was refused with \"{update.Error}\", not {nameof(GraphicsOperateWords.TileNamesLookShowAgain)}";
        var shown = _studio.GraphicsPlayout.Refusal(_namesRow) ?? "";
        if (!PlainSentence(shown)) return $"the row shows \"{shown}\" after the refused Update, not a plain sentence";
        string Versions(NativeGraphicsState s) => string.Join(",", DrawnPlates(s).OrderBy(p => p.InstanceId, StringComparer.Ordinal).Select(p => $"{Who(p)}@{p.ProgramTemplateVersion}/{p.Tile!.CompactTemplateVersion}"));
        var (moved, samples) = await HoldAsync(TimeSpan.FromSeconds(2), s => Versions(s) != program ? $"Program's template changed without Show: {program} -> {Versions(s)}" : EntranceMoved(entrances, s));
        if (moved is not null) return moved;
        // The way the words point: Hide then Show puts the new version on air.
        if (await HideNamesAsync() is { } hidden) return hidden;
        if (await ShowNamesAsync() is { } again) return again;
        var renewed = await WaitForState(s => DrawnPlates(s).Count == 2 && DrawnPlates(s).All(p => p.TemplateId == newFull.TemplateId && p.ProgramTemplateVersion == newFull.TemplateVersion), StepTimeout);
        if (renewed is null) return $"Update was refused as expected, but Hide + Show did not put {newFull.TemplateId}@{newFull.TemplateVersion} on air: {DrawnSummary(await GraphicsNowAsync())}";
        return Passed($"new full version {full.TemplateVersion} -> {newFull.TemplateVersion} saved on air: \"{saved.Message}\"; Update refused \"{update.Error}\" (row shows \"{shown}\"); Program stayed {program} for 2 s ({Cadence(samples)}), no entrance; Hide + Show: {Versions(renewed)}");
    }

    /// <summary>A Tiles wall of <paramref name="members"/> people (scene.dynamicGallery.create on Preview, scene.tiles.exclusion.set for the
    /// rest, Take): every member drawn, all <paramref name="variant"/> (docs: in a multi-up tile the compact plate below 180 px or when the
    /// full plate does not fit, so a 9-up is full and a 12-up compact).</summary>
    private async Task<string?> WallAsync(int members, string variant)
    {
        if (await EnsureNamesUpAsync($"{members}-up") is { } notUp) return notUp;
        var before = _studio.Scenes.Select(s => s.Id).ToHashSet(StringComparer.Ordinal);
        var created = await Invoke("scene.dynamicGallery.create");
        if (!created.Ok) return "scene.dynamicGallery.create refused: " + created.Error;
        if (!await Until(() => _studio.Scenes.Any(s => !before.Contains(s.Id)), StepTimeout)) return "no Tiles scene appeared: " + _studio.CommandStatus;
        var wall = _studio.Scenes.First(s => !before.Contains(s.Id));
        if (_studio.PreviewSceneId != wall.Id) return $"the new Tiles scene {wall.Id} is not on Preview ({_studio.PreviewSceneId})";
        var excluded = new List<string>();
        for (var n = members + 1; n <= NamesPeople; n++) {
            var exclude = await Invoke("scene.tiles.exclusion.set", Person(n), true);
            if (!exclude.Ok) return $"scene.tiles.exclusion.set {Person(n)} refused: {exclude.Error}";
            excluded.Add(Person(n));
        }
        if (await TakeAsync(wall.Id, cued: true) is { } cut) return cut;
        var expected = Enumerable.Range(1, members).Select(Person).ToHashSet(StringComparer.Ordinal);
        var state = await WaitForState(s => DrawnPlates(s).Count == members && DrawnPlates(s).All(p => expected.Contains(Who(p))), TimeSpan.FromSeconds(15));
        await SettleAsync();
        state = await GraphicsNowAsync();
        var drawn = state is null ? [] : DrawnPlates(state);
        var where = $"Tiles wall {wall.Name} ({members} members{(excluded.Count > 0 ? ", excluded " + string.Join(", ", excluded) : "")})";
        if (drawn.Count != members || drawn.Any(p => !expected.Contains(Who(p))))
            return $"{where}: {drawn.Count} plates drawn, expected {members} ({string.Join(", ", expected)}): {DrawnSummary(state)}; undrawn: {string.Join(" | ", (state is null ? [] : Plates(state).Where(p => !IsDrawn(p))).Select(PlateBrief))}";
        var wrong = drawn.Where(p => p.Tile is not { State: "shown" } || p.Tile.Variant != variant).ToArray();
        if (wrong.Length > 0) return $"{where}: {wrong.Length} of {members} drawn plates are not shown/{variant}: {string.Join(" | ", wrong.Select(PlateBrief))}";
        return Passed($"{where}: {members} plates drawn, all shown/{variant}: {string.Join(", ", drawn.Select(p => Who(p) + " " + p.Tile!.Variant))}");
    }

    /// <summary>The Closing scene's one layer set to Active speaker in the Scene Builder (the layer's route mode, on Preview), Take; then the
    /// meeting's active speaker changes (the fake engine's scripted speaker) with no Take: the old plate stops drawing and the new person's
    /// plate is drawn within 1 s, Program stays on the scene, and no entrance replays (the 200 ms presence fade, not the pack entrance).</summary>
    private async Task<string?> SpeakerHandoverAsync()
    {
        const string scene = "closing";
        if (_speakerFile.Length == 0) return "the fake engine's scripted speaker file is not configured";
        await WriteSpeakerAsync(101);
        var select = await Invoke("scene.select", scene);
        if (!select.Ok) return $"scene.select {scene}: {select.Error}";
        // The Scene Builder's layers are rebuilt on a coalesced refresh after the cue: wait for this scene's own layer, never the last scene's.
        if (!await Until(() => _studio.PreviewCanvasLayers.Any(l => l.Route.Id == scene + "-1"), StepTimeout))
            return $"the Scene Builder never showed {scene}'s layer (layers: {string.Join(", ", _studio.PreviewCanvasLayers.Select(l => l.Route.Id))})";
        var layer = _studio.PreviewCanvasLayers.First(l => l.Route.Id == scene + "-1");
        layer.Mode = "active-speaker";
        if (layer.Route.Mode != SourceRouteMode.ActiveSpeaker) return $"the layer's route did not take Active speaker (route {layer.Route.Mode}, slot {layer.Route.ShowInputSlotNumber})";
        if (await TakeAsync(scene, cued: true) is { } cut) return cut;
        var first = await WaitForState(s => DrawnPlates(s).Count == 1 && Who(DrawnPlates(s)[0]) == Person(1), StepTimeout);
        if (first is null) return $"with Active speaker {Person(1)} on the solo {scene} (layer mode {layer.Mode}) its plate is not the one drawn: {DrawnSummary(await GraphicsNowAsync())}";
        await SettleAsync();
        if (await WaitForState(SettledPlates, StepTimeout) is not { } settled) return "a plate's Show was still pending 10 s after the Take: " + DrawnSummary(await GraphicsNowAsync());
        first = settled;
        var entrances = Entrances(first);
        var programScene = _studio.ActiveSceneId;
        var oldId = PlateOf(first, Person(1))!.InstanceId; var newId = PlateOf(first, Person(2))?.InstanceId;
        var clock = Stopwatch.StartNew();
        await WriteSpeakerAsync(102);
        double oldGone = -1, newDrawn = -1;
        var (stop, samples) = await HoldAsync(TimeSpan.FromSeconds(3), s => {
            var ms = clock.Elapsed.TotalMilliseconds;
            if (oldGone < 0 && PlateOf(s, Person(1)) is { } o && !IsDrawn(o)) oldGone = ms;
            if (newDrawn < 0 && PlateOf(s, Person(2)) is { } n && IsDrawn(n)) newDrawn = ms;
            if (EntranceMoved(entrances, s) is { } replay) return "replay: " + replay;
            return oldGone >= 0 && newDrawn >= 0 && ms > 1200 ? "done" : null;
        });
        var now = await GraphicsNowAsync();
        var speaker = _studio.RoomVideoParticipants.FirstOrDefault(p => p.IsActiveSpeaker)?.Id ?? "none";
        var routes = string.Join(", ", _studio.ProgramSceneRoutes.Select(r => $"{r.Id}:{r.Mode}:slot={r.ShowInputSlotNumber?.ToString() ?? "-"}:pid={r.ParticipantId ?? "-"}"));
        var timing = $"old plate undrawn at {(oldGone < 0 ? "never" : $"{oldGone:0} ms")}, new plate drawn at {(newDrawn < 0 ? "never" : $"{newDrawn:0} ms")} ({Cadence(samples)}); " +
            $"shell active speaker {speaker}; Program routes {routes}";
        if (stop?.StartsWith("replay", StringComparison.Ordinal) == true) return $"the hand-over replayed an entrance: {stop[8..]}; {timing}";
        if (_studio.ActiveSceneId != programScene) return $"Program changed scene during the hand-over: {programScene} -> {_studio.ActiveSceneId}";
        if (newDrawn < 0 || oldGone < 0) return $"the active speaker change {Person(1)} -> {Person(2)} did not hand the plate over: {timing}; now {DrawnSummary(now)}";
        if (newDrawn > 1000 || oldGone > 1000) return $"the hand-over took longer than 1 s: {timing}";
        if (now is null || DrawnPlates(now).Count != 1 || Who(DrawnPlates(now)[0]) != Person(2) || DrawnPlates(now)[0].Tile is not { State: "shown", Variant: "full" })
            return $"after the hand-over Program does not show exactly {Person(2)}'s full solo plate: {DrawnSummary(now)}";
        return Passed($"Active speaker {Person(1)} -> {Person(2)} on {scene}, no Take: {timing}; plate ids {oldId} -> {newId}; entrances unchanged; {DrawnSummary(now)}");
    }

    /// <summary>"Cuts take names with the picture": from a drawn plate, a Take to a scene with nobody routed (Speaker + Slides with its person
    /// route cleared by scene.cueWithRoutes, and no screen share) leaves no plate drawn and the row armed (up, nothing drawn, not on air).</summary>
    private async Task<string?> CutTakesNamesAsync()
    {
        const string scene = "speaker-slides";
        var before = await WaitForState(s => DrawnPlates(s).Count >= 1, StepTimeout);
        if (before is null) return "no plate is drawn before the cut: " + DrawnSummary(await GraphicsNowAsync());
        var was = DrawnSummary(before);
        var cue = await Invoke("scene.cueWithRoutes", scene, JsonSerializer.Serialize(new Dictionary<string, int?> { [scene + "-1"] = null }));
        if (!cue.Ok) return $"scene.cueWithRoutes {scene} (person route cleared) refused: {cue.Error}";
        if (await TakeAsync(scene, cued: true) is { } cut) return cut;
        var state = await WaitForState(s => DrawnPlates(s).Count == 0, StepTimeout);
        if (state is null) return $"after the Take to {scene} (nobody routed) plates are still drawn: {DrawnSummary(await GraphicsNowAsync())}";
        if (!await Until(() => GraphicsPlayoutService.RowArmed(_studio.GraphicsPlayout.Strip, _namesRow), StepTimeout))
            return $"no plate is drawn, but the row is not armed (RowArmed false; strip on Program {_studio.GraphicsPlayout.Strip.OnProgram.Count(i => i.RowId == _namesRow)}, armed {_studio.GraphicsPlayout.Strip.Armed.Count(i => i.RowId == _namesRow)})";
        var armed = _studio.GraphicsPlayout.Strip.Armed.Count(i => i.RowId == _namesRow);
        return Passed($"before the cut: {was}; Take to {scene} with nobody routed: no plate drawn, row armed ({armed} armed plates, none on Program): {string.Join(" | ", Plates(state).Take(3).Select(PlateBrief))}");
    }

    /// <summary>The documented hold ("Hidden until the next cut": an operator Hide on a tied row inside its scenes keeps it hidden on cuts
    /// between its scenes; for the "All except" Tile names row that is every scene): after Hide, a Take to an existing scene with people and
    /// then a Take to a newly created Tiles wall bring no plate up. Show tile names afterwards brings them back (and leaves the row up).</summary>
    private async Task<string?> HideHoldsThroughCutsAsync()
    {
        if (await EnsureNamesUpAsync("hide-holds") is { } notUp) return notUp;
        if (await HideNamesAsync() is { } hidden) return hidden;
        string? Up(NativeGraphicsState s) => Plates(s).Where(IsUp).Select(PlateBrief).FirstOrDefault();
        if (await TakeAsync("interview") is { } cut) return cut;
        var (first, _) = await HoldAsync(TimeSpan.FromSeconds(1.5), s => Up(s) is { } up ? "after Hide, the Take to interview brought a plate up: " + up : null);
        if (first is not null) return first;
        var before = _studio.Scenes.Select(s => s.Id).ToHashSet(StringComparer.Ordinal);
        var created = await Invoke("scene.dynamicGallery.create");
        if (!created.Ok || !await Until(() => _studio.Scenes.Any(s => !before.Contains(s.Id)), StepTimeout)) return "scene.dynamicGallery.create made no scene: " + created.Error;
        var wall = _studio.Scenes.First(s => !before.Contains(s.Id));
        if (await TakeAsync(wall.Id, cued: true) is { } cutWall) return cutWall;
        var (second, _) = await HoldAsync(TimeSpan.FromSeconds(1.5), s => Up(s) is { } up ? $"after Hide and one held cut, the Take to the new Tiles wall {wall.Name} brought a plate up: {up}" : null);
        var tieHold = (await GraphicsNowAsync()) is { } now ? string.Join(",", Plates(now).Select(p => p.TieHold).Distinct()) : "";
        if (await ShowNamesAsync() is { } shown) return (second is null ? "" : second + "; ") + shown;
        if (second is not null) return second;
        var back = await WaitForState(s => DrawnPlates(s).Count >= 2, StepTimeout);
        if (back is null) return "after Show tile names on the wall no plate is drawn: " + DrawnSummary(await GraphicsNowAsync());
        return Passed($"Hide, Take interview, Take new Tiles wall {wall.Name}: no plate came up through either cut (core tieHold {tieHold}); Show tile names: {DrawnPlates(back).Count} plates drawn");
    }

    /// <summary>Fix round 1 stress of "Hidden until the next cut". Each iteration starts with plates drawn on Interview, presses Hide, then:
    /// <list type="bullet">
    /// <item>in flight (i / 3 % 5): nothing; a title change on zoom:102 (its title is cleared or given back, so its plate moves between the
    /// full and compact look and the shell re-creates it); Hide tile name then Show tile name for zoom:101; a re-pin of the Tile names
    /// design while hidden (Design tile names…, a colour edit, Save to Tile names: every plate is replaced); or every title cleared or
    /// given back while hidden (every plate is replaced on its other look);</item>
    /// <item>timing (i % 3): the cut right away, after 100 ms, or after a fresh snapshot shows every plate down;</item>
    /// <item>order (i / 15 % 2): Intro then a new Tiles wall, or a new Tiles wall then Intro.</item>
    /// </list>
    /// The normal run does 15 (every timing with every in-flight change, one order); 30 covers both orders.
    /// After each cut no plate may come up for 1.2 s. Every iteration goes to <c>names-hold-stress.jsonl</c> in the evidence folder.</summary>
    private async Task<string?> HideHoldsStressAsync(int iterations)
    {
        var file = Path.Combine(_evidence, "names-hold-stress.jsonl");
        var failures = new List<string>(); var lines = 0;
        for (var i = 0; i < iterations; i++) {
            var timing = (i % 3) switch { 0 => "immediate", 1 => "after-100ms", _ => "after-snapshot" };
            var inFlight = (i / 3 % 5) switch { 0 => "none", 1 => "title-change", 2 => "person-recreated", 3 => "design-repin", _ => "all-titles" };
            var order = i / 15 % 2 == 0 ? "intro-then-new-wall" : "new-wall-then-intro";
            var record = new Dictionary<string, object?> { ["iteration"] = i, ["timing"] = timing, ["inFlight"] = inFlight, ["order"] = order };
            string? failure;
            try { failure = await HoldIterationAsync(i, timing, inFlight, order, record); }
            catch (Exception ex) when (ex is not OutOfMemoryException) { failure = "threw " + ex.GetType().Name + ": " + ex.Message; }
            record["passed"] = failure is null; record["failure"] = failure;
            await File.AppendAllTextAsync(file, JsonSerializer.Serialize(record) + Environment.NewLine);
            lines++;
            if (failure is not null) failures.Add($"#{i} ({timing}, {inFlight}, {order}): {failure}");
        }
        // Every title back as setup gave it, and the row up on Interview, for anything after this case.
        for (var n = 1; n <= NamesPeople; n++) _studio.SetSourceSecondaryLine(Person(n), $"Title {n:00}");
        _titlesCleared = _title02Cleared = false;
        await EnsureNamesUpAsync("after hold stress");
        await TakeAsync("interview");
        if (failures.Count > 0) return $"{failures.Count} of {iterations} iterations failed (a plate came up after the operator's Hide, or a step failed): {string.Join(" || ", failures.Take(4).Select(f => Clip(f)))} (all in names-hold-stress.jsonl)";
        return Passed($"{iterations} iterations (timing immediate / 100 ms / after a snapshot; in flight none / title change / person re-created / design re-pin / every title; " +
            $"{(iterations > 15 ? "both scene orders" : "Intro then a new wall")}): no plate came up through any cut after Hide; {lines} lines in names-hold-stress.jsonl");
    }

    private bool _title02Cleared, _titlesCleared;

    private async Task<string?> HoldIterationAsync(int i, string timing, string inFlight, string order, Dictionary<string, object?> record)
    {
        if (await EnsureNamesUpAsync($"hold stress #{i}") is { } notUp) return "setup: " + notUp;
        if (_studio.ActiveSceneId != "interview" && await TakeAsync("interview") is { } toInterview) return "setup: " + toInterview;
        if (await WaitForState(s => DrawnPlates(s).Count >= 2, StepTimeout) is null) return "setup: two plates are not drawn on Interview: " + DrawnSummary(await GraphicsNowAsync());
        var hide = await Invoke("graphics.row.toggle", _namesRow, "", "hide");
        if (!hide.Ok) return "Hide refused: " + hide.Error;
        switch (inFlight) {
            case "title-change": {
                // Review M3: always a real change (cleared, then given back), so the plate really moves between its looks.
                _title02Cleared = !_title02Cleared;
                var title = _title02Cleared ? "" : "Title 02";
                _studio.SetSourceSecondaryLine(Person(2), title);
                record["title02"] = title;
                break;
            }
            case "person-recreated":
                var off = await Invoke("graphics.tileNames.person.set", _namesRow, Person(1), false);
                var on = await Invoke("graphics.tileNames.person.set", _namesRow, Person(1), true);
                record["personSet"] = $"{Describe(off)}/{Describe(on)}";
                break;
            case "design-repin": {
                var (opened, firstRefusal) = await OpenTileNamesPlateAsync();
                if (!opened.Ok) { CloseDesigner(); return "design re-pin: Design tile names… refused: " + opened.Message; }
                var layer = FirstRectLayer(_studio.GraphicsWorkspace.TemplateDocument?.Manifest);
                var edit = layer is null ? "no rect layer" : _studio.GraphicsWorkspace.EditTemplateSynced(s => GraphicsDesignerModel.SetColour(s, layer, "fill", i % 2 == 0 ? "#2E86C1" : "#C0392B"));
                if (edit.Length > 0) { CloseDesigner(); return "design re-pin: the colour edit was refused: " + edit; }
                var saved = await SaveTileNamesWithRetryAsync();
                CloseDesigner();
                if (!saved.Ok) return "design re-pin: Save to Tile names refused: " + saved.Message;
                record["repin"] = $"{TileNamesRow()?.TemplateId}@{TileNamesRow()?.TemplateVersion} \"{saved.Message}\"{(firstRefusal.Length > 0 ? " (first open refused: " + firstRefusal + ")" : "")}";
                break;
            }
            case "all-titles":
                _titlesCleared = !_titlesCleared;
                for (var n = 1; n <= NamesPeople; n++) _studio.SetSourceSecondaryLine(Person(n), _titlesCleared ? "" : $"Title {n:00}");
                record["allTitles"] = _titlesCleared ? "cleared" : "given back";
                break;
        }
        if (timing == "after-100ms") await Task.Delay(100);
        else if (timing == "after-snapshot" && await WaitForState(s => Plates(s).All(p => !IsUp(p) && p.Visibility != "exiting"), StepTimeout) is null)
            return "after-snapshot: the plates were still up or exiting 10 s after Hide: " + DrawnSummary(await GraphicsNowAsync()); // review M4
        var wallBefore = _studio.Scenes.Select(s => s.Id).ToHashSet(StringComparer.Ordinal);
        async Task<string?> NewWall()
        {
            var created = await Invoke("scene.dynamicGallery.create");
            if (!created.Ok || !await Until(() => _studio.Scenes.Any(s => !wallBefore.Contains(s.Id)), StepTimeout)) return "scene.dynamicGallery.create made no scene: " + created.Error;
            var wall = _studio.Scenes.First(s => !wallBefore.Contains(s.Id));
            record["wall"] = wall.Id;
            return await TakeAsync(wall.Id, cued: true);
        }
        var cuts = order == "intro-then-new-wall" ? new Func<Task<string?>>[] { () => TakeAsync("intro"), NewWall } : [NewWall, () => TakeAsync("intro")];
        var names = order == "intro-then-new-wall" ? new[] { "intro", "new wall" } : ["new wall", "intro"];
        for (var c = 0; c < cuts.Length; c++) {
            if (await cuts[c]() is { } cut) return $"cut {c + 1} ({names[c]}): {cut}";
            var (up, _) = await HoldAsync(TimeSpan.FromSeconds(1.2), s => Plates(s).Where(p => IsUp(p) && p.Visibility != "exiting").Select(PlateBrief).FirstOrDefault() is { } plate
                ? $"after cut {c + 1} ({names[c]}) a plate is up: {plate}" : null);
            var now = await GraphicsNowAsync();
            record[$"cut{c + 1}"] = new { scene = _studio.ActiveSceneId, tieHold = now is null ? "" : string.Join(",", Plates(now).Select(p => Who(p) + ":" + (p.TieHold.Length > 0 ? p.TieHold : "-"))),
                lastCutEntered = now?.SceneTies?.LastCut is { } last ? string.Join(",", last.Entered.Select(id => now.Instances.FirstOrDefault(x => x.InstanceId == id) is { } x ? Who(x) : id)) : "",
                lastCutHeldDown = now?.SceneTies?.LastCut?.HeldDown is { } held ? string.Join(",", held.Select(id => now!.Instances.FirstOrDefault(x => x.InstanceId == id) is { } x ? Who(x) : id)) : "",
                groupHolds = now?.SceneTies?.GroupHolds is { } holds ? string.Join(",", holds) : "" };
            if (up is not null) return up;
        }
        return null;
    }

    // ---- helpers -------------------------------------------------------------------------------------------------------------------

    /// <summary>The row's pinned linked pair (full design = the row's template; compact = its <c>TileCompact</c>), or null.</summary>
    private (GraphicsDesign Full, GraphicsDesign Compact)? Pinned()
    {
        if (TileNamesRow() is not { TileCompact: { } compactRef } row) return null;
        var designs = _studio.GraphicsLibrary.Document.Designs;
        var full = designs.FirstOrDefault(d => d.TemplateId == row.TemplateId && d.TemplateVersion == row.TemplateVersion && d.TileName?.Variant == GraphicsTileNamesDesigns.FullVariant);
        var compact = designs.FirstOrDefault(d => d.TemplateId == compactRef.TemplateId && d.TemplateVersion == compactRef.TemplateVersion && d.TileName?.Variant == GraphicsTileNamesDesigns.CompactVariant);
        return full is null || compact is null ? null : (full, compact);
    }

    /// <summary>Design tile names… (full plate). The refusal "The graphics engine is busy. Try again in a moment." asks for a retry, which the
    /// operator gives: up to 10 s. Returns the result and the first refusal with the core's template installs in flight at that moment
    /// ("" when the first press opened it).</summary>
    private async Task<(GraphicsDesignResult Result, string FirstRefusal)> OpenTileNamesPlateAsync()
    {
        var clock = Stopwatch.StartNew(); var first = ""; var attempts = 0;
        while (true) {
            attempts++;
            var opened = await _studio.TileNamesDesigns.OpenAsync(_namesRow, GraphicsTileNamesDesigns.FullVariant);
            if (opened.Ok || opened.Message != GraphicsInstallReasons.Busy || clock.Elapsed > TimeSpan.FromSeconds(10))
                return (opened, first.Length == 0 ? "" : $"{first}; opened on attempt {attempts} after {clock.Elapsed.TotalSeconds:0.0} s");
            if (first.Length == 0) {
                var installs = (await GraphicsNowAsync())?.TemplateInstalls ?? [];
                first = $"\"{opened.Message}\"; core template installs: {(installs.Count == 0 ? "none listed" : string.Join(", ", installs.TakeLast(6).Select(i => i.RequestId + ":" + i.State + (i.Reason.Length > 0 ? ":" + i.Reason : ""))))}";
            }
            await Task.Delay(250);
        }
    }

    /// <summary>Save to Tile names; while the core has not measured a just-installed plate the save says "Try Save again in a moment", and the
    /// operator does: up to 10 s.</summary>
    private async Task<GraphicsDesignResult> SaveTileNamesWithRetryAsync()
    {
        var clock = Stopwatch.StartNew();
        while (true) {
            var saved = await _studio.TileNamesDesigns.SaveToRowAsync(_namesRow);
            if (saved.Ok || !saved.Message.Contains("Try Save again", StringComparison.Ordinal) || clock.Elapsed > TimeSpan.FromSeconds(10)) return saved;
            await Task.Delay(250);
        }
    }

    private void CloseDesigner()
    {
        _studio.GraphicsDesignerOpen = false; _studio.GraphicsMode = ViewModels.StudioViewModel.GraphicsModeManage;
    }

    private static string? FirstRectLayer(string? manifest)
    {
        if (manifest is null) return null;
        using var document = JsonDocument.Parse(manifest);
        if (!document.RootElement.TryGetProperty("layers", out var layers) || layers.ValueKind != JsonValueKind.Array) return null;
        foreach (var layer in layers.EnumerateArray())
            if (layer.TryGetProperty("type", out var type) && type.GetString() == "rect" && layer.TryGetProperty("id", out var id)) return id.GetString();
        return null;
    }

    /// <summary>What an operator reads: a sentence (capital first, full stop last), never a raw code, and unchanged by the reason mapper.</summary>
    private static bool PlainSentence(string text) =>
        text.Length > 1 && char.IsUpper(text[0]) && text.TrimEnd().EndsWith('.') && !GraphicsCoreReasons.IsCode(text) && GraphicsCoreReasons.Describe(text) == text.Trim();

    /// <summary>Names the fake engine's active speaker (COREVIDEO_FAKE_ACTIVE_SPEAKER_FILE): written whole, then moved into place.</summary>
    private async Task WriteSpeakerAsync(int participantId)
    {
        var temp = _speakerFile + ".tmp";
        await File.WriteAllTextAsync(temp, participantId.ToString(System.Globalization.CultureInfo.InvariantCulture));
        File.Move(temp, _speakerFile, overwrite: true);
    }
}
