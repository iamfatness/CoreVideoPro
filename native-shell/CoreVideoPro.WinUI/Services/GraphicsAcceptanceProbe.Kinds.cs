using System.Diagnostics;
using System.IO.Compression;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The plain path for each of the 14 graphic kinds: <c>{kind}:open</c>, <c>:edit-save</c>, <c>:show</c>, <c>:edit-on-air</c>,
/// <c>:update</c>, <c>:hide</c>. Text is judged by a marker the step types (alpha before Show, bravo on air) searched for in the core's
/// <c>programFields</c>; Web page and Caption are judged on their own outputs (the browser key in the composed Program frame, the core's
/// caption cue).</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    private enum Output { Instance, WebPage, Caption }

    /// <summary>One kind's plan. <see cref="Create"/> adds the row the way an operator does and returns its id (or throws with the reason).
    /// <see cref="SaveEdit"/> is the off-air edit that carries the alpha marker and saves through the kind's editor; <see cref="AirEdit"/>
    /// is the on-air edit with the bravo marker (null with <see cref="NoText"/> when the kind has no text to type).</summary>
    private sealed record KindPlan(string Kind, Output Air, Func<Task<string>> Create, Func<string, string, Task<string?>> SaveEdit,
        Func<string, string, Task<string?>>? AirEdit, string? NoText = null, string Source = "", string ExpectedBuilderKind = "",
        string UpdateAction = "graphics.row.update", double UpdateSeconds = 5, string EditPath = "", string AirPath = "",
        bool Palette = false, double HoldSeconds = 2, string? ReadBack = null, string? ClockField = null);

    private readonly Dictionary<string, string> _browserIds = new(StringComparer.Ordinal);
    private bool _onAir;

    private IEnumerable<KindPlan> Kinds()
    {
        const string Builder = "builder Save changes (GraphicsBuilderControl.SaveAsync's GraphicsBuilder.RowFrom + library save; the compiled form is the workspace probe's edit-round-trip)";
        const string RailEdit = "rail tile inline EDIT (GraphicsPlayoutControl.SaveFieldAsync: row save + RefreshRowCueAsync)";
        const string RowColour = "Manage row colours (BrandOverrides accent, library save + RefreshRowCueAsync)";
        yield return new("guest", Output.Instance, () => Task.FromResult("guest"),
            async (row, marker) => await Rename(1, marker) ?? await BuilderSaveAsync(row, stayOn: true),
            async (_, marker) => await Rename(1, marker), Source: FirstPerson, ExpectedBuilderKind: "lower-third",
            EditPath: "input.name 1 (the Sources name a Guest row follows) + " + Builder, AirPath: "input.name 1 (Sources rename while on air)");
        yield return new("title", Output.Instance, () => Task.FromResult("title"),
            (row, marker) => BuilderSaveAsync(row, "subtitle", marker), (row, marker) => RailEditAsync(row, "subtitle", marker),
            ExpectedBuilderKind: "title", EditPath: Builder + ", field subtitle", AirPath: RailEdit + ", field subtitle");
        // Logo and Sponsor have no text: their on-air edit is the row's colours (Manage colours, a palette override), judged on programPalette.
        yield return new("logo", Output.Instance, () => Task.FromResult("logo"),
            (row, colour) => BuilderSaveAsync(row, rename: true, colour: colour), (row, colour) => RowColourAsync(row, colour), ExpectedBuilderKind: "bug",
            EditPath: Builder + " (rename and an accent colour)", AirPath: RowColour, Palette: true);
        yield return new("live-bug", Output.Instance, () => Task.FromResult("live-bug"),
            (row, marker) => BuilderSaveAsync(row, "label", marker), (row, marker) => RailEditAsync(row, "label", marker),
            ExpectedBuilderKind: "clock", EditPath: Builder + ", field label", AirPath: RailEdit + ", field label", ClockField: "time");
        yield return new("sponsor", Output.Instance, CreateSponsorAsync, async (row, colour) => await BuilderSaveAsync(row, rename: true, stayOn: true) ?? await RowColourAsync(row, colour, refresh: false), (row, colour) => RowColourAsync(row, colour),
            ExpectedBuilderKind: GraphicsBuilder.SponsorKindId, EditPath: "Sponsor card shelf save (GraphicsBuilder.SponsorRow + library save, rename) + Manage colours", AirPath: RowColour, Palette: true);
        yield return new("names-list", Output.Instance, CreateNamesListAsync,
            (row, marker) => BuilderSaveAsync(row, namesList: $"Ada Probe, {marker}\nBo Probe, CFO"),
            (row, marker) => NamesListEditAsync(row, $"Ada Probe, {marker}\nBo Probe, CFO"), Source: GraphicsPlaylistEntry.VariantPrefix + "ada-probe",
            ExpectedBuilderKind: "lower-third", EditPath: Builder + ", names list line 1 title", AirPath: "Manage Names list… (GraphicsBuilder.WithNamesList + library save + RefreshRowCueAsync)");
        yield return new("countdown", Output.Instance, CreateCountdownAsync,
            (row, marker) => BuilderSaveAsync(row, "label", marker), (row, marker) => RailEditAsync(row, "label", marker),
            ExpectedBuilderKind: "clock", EditPath: Builder + ", field label", AirPath: RailEdit + ", field label", ClockField: "time");
        yield return new("web-page", Output.WebPage, CreateWebPageAsync, (row, _) => ManageRenameAsync(row), null,
            EditPath: "graphics.playlist.row.set (Manage rename)", NoText: "a Web page row shows a browser source: there is no text to type or update on air");
        yield return new("caption", Output.Caption, CreateCaptionAsync,
            async (row, marker) => { var set = await Invoke("graphics.caption.set", marker, "Ada Probe"); return set.Ok ? null : "graphics.caption.set refused: " + set.Error; },
            (row, marker) => RailEditAsync(row, GraphicsPlaylistRow.CaptionTextField, marker),
            EditPath: "graphics.caption.set (off air: saves the row's text)", AirPath: RailEdit + ", field text");
        yield return new("qa-question", Output.Instance, () => CreateFeedRowAsync(GraphicsPlaylistRow.QuestionFeed),
            (row, marker) => BuilderSaveAsync(row, "title", marker), (row, marker) => RailEditAsync(row, "title", marker),
            ExpectedBuilderKind: "lower-third", EditPath: Builder + ", field title", AirPath: RailEdit + ", field title");
        yield return new("headline", Output.Instance, () => CreateFeedRowAsync(GraphicsPlaylistRow.HeadlineFeed),
            (row, marker) => BuilderSaveAsync(row, "title", marker), (row, marker) => RailEditAsync(row, "title", marker),
            ExpectedBuilderKind: "lower-third", EditPath: Builder + ", field title", AirPath: RailEdit + ", field title");
        yield return new("tile-names", Output.Instance, () => Task.FromResult(TileNamesRow()?.Id ?? throw new InvalidOperationException("the show has no Tile names row (solo names did not add one)")),
            async (row, marker) => await FixName(FirstPerson, marker) ?? await BuilderSaveAsync(row),
            (_, marker) => FixName(FirstPerson, marker), ExpectedBuilderKind: GraphicsBuilder.TileNamesKind.Id,
            EditPath: "graphics.tileNames.fixName zoom:101 (the Sources name a plate shows) + Tile names look editor Save (GraphicsTileNamesLook.EditorSave)",
            AirPath: "graphics.tileNames.fixName zoom:101 while the plates are up");
        yield return new("data-table", Output.Instance, () => CreateDataRowAsync(crawl: false),
            (row, _) => BuilderSaveAsync(row, rename: true), (row, marker) => StageDataAsync(row, marker, crawl: false),
            ExpectedBuilderKind: "designer",
            EditPath: Builder + " (rename; a data row's text is its dataset, loaded with the alpha marker)", AirPath: "rail DATA Load (GraphicsPlayoutService.StageDataAsync with the bravo marker)");
        yield return new("data-crawl", Output.Instance, () => CreateDataRowAsync(crawl: true),
            (row, _) => BuilderSaveAsync(row, rename: true), (row, marker) => StageDataAsync(row, marker, crawl: true),
            UpdateSeconds: 60, HoldSeconds: 25, ExpectedBuilderKind: "designer",
            EditPath: Builder + " (rename; a crawl's text is its dataset, loaded with the alpha marker)", AirPath: "rail DATA Load (GraphicsPlayoutService.StageDataAsync with the bravo marker)");
    }

    private static string Marker(KindPlan plan, string phase) => plan.Palette ? (phase == "alpha" ? "#2A7F3CFF" : "#C0392BFF") : $"{plan.Kind}-{phase}";
    private static readonly string[] Steps = ["open", "edit-save", "show", "edit-on-air", "update", "hide"];

    private async Task RunKindAsync(KindPlan plan)
    {
        string rowId;
        try { rowId = await plan.Create(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) {
            foreach (var step in Steps) await Case($"{plan.Kind}:{step}", () => Task.FromResult<string?>("setup: could not add the row: " + ex.Message));
            return;
        }
        var alpha = Marker(plan, "alpha"); var bravo = Marker(plan, "bravo");
        await StartOffAirAsync(plan, rowId);
        await Case($"{plan.Kind}:open", () => OpenAsync(plan, rowId));
        await Case($"{plan.Kind}:edit-save", () => EditSaveAsync(plan, rowId, alpha));
        _onAir = false;
        await Case($"{plan.Kind}:show", () => ShowAsync(plan, rowId, alpha));
        var shown = _onAir;
        await Case($"{plan.Kind}:edit-on-air", () => shown ? EditOnAirAsync(plan, rowId, alpha, bravo) : Task.FromResult<string?>("blocked: the row is not on Program (its show case failed)"));
        await Case($"{plan.Kind}:update", () => shown ? UpdateAsync(plan, rowId, alpha, bravo) : Task.FromResult<string?>("blocked: the row is not on Program (its show case failed)"));
        await Case($"{plan.Kind}:hide", () => shown ? HideAsync(plan, rowId) : Task.FromResult<string?>("blocked: the row was never on Program (its show case failed)"));
    }

    /// <summary>A row a scene tie already put on Program (Tile names follows every cut by default) is hidden first with the operator's Hide, so
    /// its text edit is an off-air edit and Show is a real Show. Logged in the report's setup list.</summary>
    private async Task StartOffAirAsync(KindPlan plan, string rowId)
    {
        if (plan.Air != Output.Instance || await GraphicsNowAsync() is not { } state || !InstancesOf(state, rowId).Any(OnProgram)) return;
        var hide = await Invoke("graphics.row.toggle", rowId, plan.Source, "hide");
        var off = await WaitForState(s => InstancesOf(s, rowId).All(i => i.ProgramRevision == 0 || i.Visibility == "hidden"), StepTimeout);
        _setup.Add($"{plan.Kind}: row {rowId} was already on Program (scene tie: {Ties(Row(rowId)!)}); hidden first with graphics.row.toggle hide: {Describe(hide)}, off air {off is not null}");
    }

    // ---- the six steps -----------------------------------------------------------------------------------------------------------

    /// <summary>Edit design… (the rail and Manage row menus call <c>StudioViewModel.OpenGraphicInDesign</c>; the control surface has no such action).
    /// A design's row must open in the Designer on that design; any other row in the builder, on the row, on the right shelf. Program is unchanged.</summary>
    private async Task<string?> OpenAsync(KindPlan plan, string rowId)
    {
        var id = $"{plan.Kind}:open";
        if (plan.Air != Output.Instance)
            return Unverified(id, "a Web page or Caption row has no design (Edit design… is disabled for it); its editor is Manage's row inspector, a XAML surface this headless probe does not render");
        var row = Row(rowId)!;
        var before = await GraphicsNowAsync();
        var programBefore = before is null ? "" : string.Join(",", before.Instances.Where(OnProgram).Select(i => i.InstanceId + ":" + i.ProgramRevision));
        _studio.OpenGraphicInDesign(rowId);
        try {
            var design = _studio.GraphicsDesignForRow(row);
            if (design is not null && row.Kind != GraphicsPlaylistRow.TileNames) {
                if (!await Until(() => _studio.IsGraphicsDesignerVisible && _studio.GraphicsWorkspace.Draft?.TemplateId == row.TemplateId, StepTimeout))
                    return $"Edit design… on a design's row did not open the Designer on {row.TemplateId}: designer {_studio.IsGraphicsDesignerVisible}, builder {_studio.IsGraphicsBuilderVisible}, draft {_studio.GraphicsWorkspace.Draft?.TemplateId ?? "none"}, notice \"{_studio.GraphicsDesignNotice}\"";
                if (plan.ExpectedBuilderKind != "designer") return $"opened the Designer, but this kind should open the builder ({plan.ExpectedBuilderKind})";
            } else {
                if (!await Until(() => _studio.IsGraphicsBuilderVisible && _studio.GraphicsDesignRowId == rowId, StepTimeout))
                    return $"Edit design… did not open the builder on the row: builder {_studio.IsGraphicsBuilderVisible}, designer {_studio.IsGraphicsDesignerVisible}, row \"{_studio.GraphicsDesignRowId}\"";
                var shelf = GraphicsBuilder.KindOf(row, _studio.GraphicsWorkspace.State).Id;
                if (shelf != plan.ExpectedBuilderKind) return $"the builder would open the row on the {shelf} shelf, expected {plan.ExpectedBuilderKind}";
            }
            var after = await GraphicsNowAsync();
            var programAfter = after is null ? "" : string.Join(",", after.Instances.Where(OnProgram).Select(i => i.InstanceId + ":" + i.ProgramRevision));
            if (programAfter != programBefore) return $"opening the editor changed Program: {programBefore} -> {programAfter}";
            return Passed(design is not null && row.Kind != GraphicsPlaylistRow.TileNames
                ? $"Edit design… (StudioViewModel.OpenGraphicInDesign) opened the Designer on {row.TemplateId}; Program unchanged"
                : $"Edit design… (StudioViewModel.OpenGraphicInDesign) opened the builder on row {rowId}, {plan.ExpectedBuilderKind} shelf; Program unchanged (the builder control's LoadRow is XAML, rendered by the workspace probe)");
        } finally {
            // Back to Manage, as the operator leaves the editor; nothing is saved.
            _studio.GraphicsDesignRowId = ""; _studio.GraphicsDesignerOpen = false; _studio.GraphicsMode = ViewModels.StudioViewModel.GraphicsModeManage;
        }
    }

    private async Task<string?> EditSaveAsync(KindPlan plan, string rowId, string alpha)
    {
        var before = Row(rowId)!;
        var failure = await plan.SaveEdit(rowId, alpha);
        if (failure is not null) return "the save refused: " + failure;
        await _studio.GraphicsLibrary.LoadAsync();
        if (Row(rowId) is not { } after) return $"row {rowId} is gone after the save";
        var changed = new List<string>();
        void Same<T>(string what, T a, T b) { if (!EqualityComparer<T>.Default.Equals(a, b)) changed.Add($"{what} {a} -> {b}"); }
        Same("kind", before.Kind, after.Kind); Same("hotkey", before.Hotkey, after.Hotkey); Same("slot", before.Slot ?? "auto", after.Slot ?? "auto");
        Same("stack", before.Stack, after.Stack);
        Same("ties", Ties(before), Ties(after)); Same("feed", before.Feed ?? "", after.Feed ?? ""); Same("follow Sources", before.FollowSources, after.FollowSources);
        Same("data source", before.DataBinding?.SourceId ?? "", after.DataBinding?.SourceId ?? ""); Same("crawl", before.DataBinding?.Crawl is null, after.DataBinding?.Crawl is null);
        Same("names list", before.Variants.Count, after.Variants.Count); Same("clock", before.Clock?.Mode ?? "", after.Clock?.Mode ?? "");
        Same("image", before.Image?.AssetId ?? "", after.Image?.AssetId ?? ""); Same("browser source", before.BrowserSourceId ?? "", after.BrowserSourceId ?? "");
        Same("hidden people", string.Join(",", before.HiddenSourceIds ?? []), string.Join(",", after.HiddenSourceIds ?? []));
        if (changed.Count > 0) return "the save changed what the row is: " + string.Join("; ", changed);
        // I3: read the edit back for every kind, from the saved document or the view model.
        var readBack = SavedEdit(plan, before, after, alpha);
        if (readBack.Failure is { } notSaved) return "the edit was not saved: " + notSaved;
        return Passed($"{plan.EditPath}: saved and read back ({readBack.Proof}); id {rowId}, kind {after.Kind}, hotkey {(after.Hotkey.Length == 0 ? "none" : after.Hotkey)}, slot {after.Slot ?? "auto"}, ties {Ties(after)} unchanged");
    }

    private static string Ties(GraphicsPlaylistRow row) => row.SceneTies is { } ties ? ties.Mode + ":" + string.Join(",", ties.Scenes.Select(s => s.SceneId)) : "all scenes";

    private async Task<string?> ShowAsync(KindPlan plan, string rowId, string alpha)
    {
        // Review minor: the browser key must be absent before the press, or the press proves nothing.
        if (plan.Air == Output.WebPage && await UntilRoute(_browserIds[rowId], present: false) is null)
            return $"the browser source {_browserIds[rowId]} was already in the composed Program frame before Show";
        var show = await Invoke("graphics.row.toggle", rowId, plan.Source, "show");
        var retried = "";
        if (!show.Ok && show.Error?.Contains("still preparing", StringComparison.OrdinalIgnoreCase) == true) {
            // The refusal asks the operator to retry when ready: wait for the row's graphic to finish preparing, then press Show once more.
            var ready = await WaitForState(s => InstancesOf(s, rowId).Count > 0 && InstancesOf(s, rowId).All(i => i.Preparation == "ready" && !i.CuePending), TimeSpan.FromSeconds(20));
            retried = $"the first press was refused: \"{show.Error}\"; pressed again after preparation {(ready is null ? "did not finish in 20 s" : "finished")}";
            if (ready is null && await GraphicsNowAsync() is { } waiting) retried += ": " + string.Join(" | ", InstancesOf(waiting, rowId).Select(Brief));
            show = await Invoke("graphics.row.toggle", rowId, plan.Source, "show");
        }
        if (!show.Ok) return "graphics.row.toggle (show) refused: " + show.Error + (retried.Length > 0 ? " (again after: " + retried + ")" : "");
        switch (plan.Air) {
            case Output.WebPage: {
                var browser = _browserIds[rowId];
                var route = await UntilRoute(browser, present: true);
                _onAir = route is not null;
                return route is not null
                    ? Passed($"graphics.row.toggle show: the composed Program frame carries the browser source {browser} ({route}); IsBrowserOverlayOnAir {_studio.IsBrowserOverlayOnAir(browser)}")
                    : $"the browser source {browser} never reached the composed Program frame (IsBrowserOverlayOnAir {_studio.IsBrowserOverlayOnAir(browser)}; snapshot saved as {await SaveSnapshotAsync("web-page-show")})";
            }
            case Output.Caption:
                var cue = await UntilCaption(text => text == alpha);
                _onAir = cue is not null;
                return cue is not null
                    ? Passed($"graphics.row.toggle show: the core's caption cue is \"{cue}\"")
                    : $"the core's caption cue never became \"{alpha}\" (it is \"{CaptionNow()}\")";
        }
        var state = await WaitForState(s => InstancesOf(s, rowId).Any(OnProgram) && (plan.NoText is not null || InstancesOf(s, rowId).Any(i => OnProgram(i) && Content(plan, i).Contains(alpha, StringComparison.OrdinalIgnoreCase))), StepTimeout);
        var now = state ?? await GraphicsNowAsync();
        var instances = now is null ? [] : InstancesOf(now, rowId);
        if (state is null) return instances.Any(OnProgram)
            ? $"on Program, but without the edited text \"{alpha}\": {string.Join(" | ", instances.Select(Brief))}"
            : $"not on Program within {StepTimeout.TotalSeconds:0} s: {(instances.Count == 0 ? "no instance" : string.Join(" | ", instances.Select(Brief)))}";
        _onAir = true;
        // Review minor: "with image" means the core's Program copy carries the card's verified image.
        if (Row(rowId)?.Image is { } image && !instances.Where(OnProgram).Any(i => i.ProgramImage?.AssetId == image.AssetId))
            return $"on Program without the card's image {image.AssetId}: {string.Join(" | ", instances.Select(Brief))}";
        // A refused first press is a failure of the plain path even when the second press works (the later steps still run on it).
        if (retried.Length > 0) return $"{retried}; the second press put it on Program: {string.Join(" | ", instances.Where(OnProgram).Select(Brief))}";
        return Passed($"graphics.row.toggle show: {string.Join(" | ", instances.Where(OnProgram).Select(Brief))}");
    }

    /// <summary>What Program shows for one instance: its text fields, or for a palette kind (Logo, Sponsor) its resolved palette.</summary>
    private static string Content(KindPlan plan, NativeGraphicsInstance instance) =>
        plan.Palette ? (instance.ProgramPalette is { } palette ? palette.GetRawText() : "") : ProgramText(instance);

    /// <summary>Program's identity for the row: each on-air instance's id, Program revision and content. Equal fingerprints mean Program has
    /// not changed.</summary>
    /// The native clock writes a clock row's time field on Program every second by itself; that field is left out (the operator's text is not).
    private static string Fingerprint(KindPlan plan, IEnumerable<NativeGraphicsInstance> instances) =>
        string.Join(" | ", instances.Where(OnProgram).OrderBy(i => i.InstanceId, StringComparer.Ordinal).Select(i => $"{i.InstanceId}@{i.ProgramRevision}:{WithoutClock(plan, Content(plan, i))}"));

    private static string WithoutClock(KindPlan plan, string content) => plan.ClockField is not { } field ? content
        : System.Text.RegularExpressions.Regex.Replace(content, "\"" + field + "\":\"[^\"]*\"", "\"" + field + "\":\"(clock)\"");

    /// <summary>The Program fingerprint recorded before the on-air edit, for the update step (I1).</summary>
    private readonly Dictionary<string, string> _baseline = new(StringComparer.Ordinal);

    /// <summary>Polls fresh native state as fast as the core answers (no delay) for <paramref name="window"/>; each sample goes to
    /// <paramref name="sample"/>, which returns a failure to stop. Returns the failure (or null) and the sampling intervals in ms.</summary>
    private async Task<(string? Failure, List<double> Intervals)> HoldAsync(TimeSpan window, Func<NativeGraphicsState, string?> sample)
    {
        var intervals = new List<double>(); var clock = Stopwatch.StartNew(); var last = 0.0;
        while (clock.Elapsed < window) {
            var state = await GraphicsNowAsync();
            var now = clock.Elapsed.TotalMilliseconds; intervals.Add(now - last); last = now;
            if (state is not null && sample(state) is { } failure) return (failure, intervals);
        }
        return (null, intervals);
    }

    private static string Cadence(List<double> intervals) => intervals.Count < 2 ? "1 sample"
        : $"{intervals.Count} samples, mean {intervals.Skip(1).Average():0.0} ms, max {intervals.Skip(1).Max():0.0} ms apart";

    /// <summary>I1: not amber before the edit; the edit turns the row amber; Program's text and revision stay as they were, sampled throughout a
    /// hold of at least <see cref="KindPlan.HoldSeconds"/> after the amber appears.</summary>
    private async Task<string?> EditOnAirAsync(KindPlan plan, string rowId, string alpha, string bravo)
    {
        var id = $"{plan.Kind}:edit-on-air";
        if (plan.AirEdit is null) return Unverified(id, plan.NoText ?? "no on-air edit");
        if (!await Until(() => !_studio.GraphicsPlayout.RowDirtyOnAir(rowId), TimeSpan.FromSeconds(3)))
            return "the row was already amber before the edit (RowDirtyOnAir true), so the edit cannot be shown to turn it amber";
        var hold = TimeSpan.FromSeconds(plan.HoldSeconds);
        if (plan.Air == Output.Caption) {
            if (CaptionNow() != alpha) return $"the caption on air is \"{CaptionNow()}\" before the edit, not \"{alpha}\"";
            if (await plan.AirEdit(rowId, bravo) is { } refusedCaption) return "the on-air edit was refused: " + refusedCaption;
            if (!await Until(() => _studio.GraphicsPlayout.RowDirtyOnAir(rowId), TimeSpan.FromSeconds(5))) return $"the row is not amber after the edit (RowDirtyOnAir false); the caption on air is \"{CaptionNow()}\"";
            var (captionFailure, captionSamples) = await HoldAsync(hold, _ => CaptionNow() != alpha ? $"the caption on air changed without Update: \"{CaptionNow()}\"" : null);
            _baseline[rowId] = alpha;
            return captionFailure ?? Passed($"{plan.AirPath}: amber off before, on after; the core's caption cue stayed \"{alpha}\" for {hold.TotalSeconds:0} s after the amber ({Cadence(captionSamples)})");
        }
        var before = await GraphicsNowAsync();
        var onAir = before is null ? [] : InstancesOf(before, rowId).Where(OnProgram).ToArray();
        if (onAir.Length == 0) return "the row is not on Program before the edit";
        var baseline = Fingerprint(plan, onAir);
        if (plan.NoText is null && !onAir.Any(i => Content(plan, i).Contains(alpha, StringComparison.OrdinalIgnoreCase))) return $"Program does not show \"{alpha}\" before the edit: {baseline}";
        if (await plan.AirEdit(rowId, bravo) is { } refused) return "the on-air edit was refused: " + refused;
        if (!await Until(() => _studio.GraphicsPlayout.RowDirtyOnAir(rowId), TimeSpan.FromSeconds(5)))
            return $"the row is not amber after the edit (RowDirtyOnAir false); Program: {Fingerprint(plan, (await GraphicsNowAsync())?.Instances.Where(i => _studio.GraphicsPlayout.RowOf(i.InstanceId)?.Id == rowId) ?? [])}";
        var (failure, samples) = await HoldAsync(hold, state => {
            var now = Fingerprint(plan, InstancesOf(state, rowId));
            return now == baseline ? null : $"Program changed without Update: before \"{Clip(baseline)}\", now \"{Clip(now)}\"";
        });
        if (failure is not null) return failure;
        _baseline[rowId] = baseline;
        return Passed($"{plan.AirPath}: amber off before, on after; Program text and revision unchanged for {hold.TotalSeconds:0} s after the amber ({Cadence(samples)}): {Clip(baseline)}");
    }

    /// <summary>I1 + I2: Program is still the recorded baseline right before Update; after the explicit Update it carries the edit and the amber
    /// clears. No entrance replays: the core's monotonic per-instance <c>entrances</c> count must not move (it would, however short the replay),
    /// and the brief's <c>building-in</c> must never appear.</summary>
    private async Task<string?> UpdateAsync(KindPlan plan, string rowId, string alpha, string bravo)
    {
        var id = $"{plan.Kind}:update";
        if (plan.AirEdit is null) return Unverified(id, plan.NoText ?? "no on-air edit to update");
        if (!_baseline.TryGetValue(rowId, out var baseline)) return "blocked: edit-on-air recorded no baseline";
        if (plan.Air == Output.Caption) {
            if (CaptionNow() != alpha) return $"the caption on air changed before Update: \"{CaptionNow()}\"";
            var captionUpdate = await Invoke(plan.UpdateAction, rowId);
            if (!captionUpdate.Ok) return $"{plan.UpdateAction} refused: {captionUpdate.Error}";
            if (await UntilCaption(text => text == bravo) is not { } cue) return $"the caption on air never became \"{bravo}\" (it is \"{CaptionNow()}\")";
            return await Until(() => !_studio.GraphicsPlayout.RowDirtyOnAir(rowId), TimeSpan.FromSeconds(5))
                ? Passed($"{plan.UpdateAction}: the core's caption cue went from \"{alpha}\" to \"{cue}\" only after Update; amber cleared")
                : $"the caption is \"{cue}\" but the row is still amber after Update";
        }
        var before = await GraphicsNowAsync();
        var instances = before is null ? [] : InstancesOf(before, rowId);
        var immediately = Fingerprint(plan, instances);
        if (immediately != baseline) return $"Program changed before Update: before the edit \"{Clip(baseline)}\", now \"{Clip(immediately)}\"";
        var entrances = instances.ToDictionary(i => i.InstanceId, i => i.Entrances, StringComparer.Ordinal);
        var update = await Invoke(plan.UpdateAction, rowId);
        if (!update.Ok) return $"{plan.UpdateAction} refused: {update.Error}";
        var seen = new SortedSet<string>(StringComparer.Ordinal); var updated = false; var replay = "";
        var window = TimeSpan.FromSeconds(plan.UpdateSeconds); var minimum = TimeSpan.FromSeconds(1); var clock = Stopwatch.StartNew();
        IReadOnlyList<NativeGraphicsInstance> last = [];
        var (stop, samples) = await HoldAsync(window, state => {
            last = InstancesOf(state, rowId);
            foreach (var instance in last) {
                seen.Add(instance.Visibility);
                if (entrances.TryGetValue(instance.InstanceId, out var was) && instance.Entrances != was && replay.Length == 0)
                    replay = $"{instance.InstanceId} entrances {was} -> {instance.Entrances}";
            }
            updated |= last.Any(i => OnProgram(i) && Content(plan, i).Contains(bravo, StringComparison.OrdinalIgnoreCase));
            return replay.Length > 0 ? "replay" : updated && clock.Elapsed >= minimum ? "done" : null;
        });
        var sampled = $"{Cadence(samples)}; visibility {string.Join(", ", seen)}; entrances {string.Join(", ", entrances.Values)}";
        if (replay.Length > 0) return $"Update replayed the entrance: {replay} ({sampled})";
        if (seen.Contains("building-in")) return $"Update replayed the entrance: visibility went through building-in ({sampled})";
        if (!updated) return $"Program never took \"{bravo}\" within {plan.UpdateSeconds:0} s: {string.Join(" | ", last.Select(Brief))}";
        if (!await Until(() => !_studio.GraphicsPlayout.RowDirtyOnAir(rowId), TimeSpan.FromSeconds(5))) return $"Program has \"{bravo}\" but the row is still amber after Update ({sampled})";
        return Passed($"{plan.UpdateAction}: Program had \"{alpha}\" up to the command and \"{bravo}\" after it; amber cleared; no entrance ({sampled}); reply \"{update.Data ?? "ok"}\"");
    }

    /// <summary>I2 proof: the entrance detector catches a deliberate replay. The Title row is shown, settles, then Hide and Show replay its
    /// entrance (the shortest built-in, 250 ms); the core's monotonic <c>entrances</c> count must move, whatever the sampling cadence.</summary>
    private async Task<string?> EntranceDetectorAsync()
    {
        const string rowId = "title";
        if (Row(rowId) is null) return "the show has no Title row";
        if ((await Invoke("graphics.row.toggle", rowId, "", "show")) is { Ok: false } shown) return "show refused: " + shown.Error;
        var settled = await WaitForState(s => InstancesOf(s, rowId).Any(i => OnProgram(i) && i.Visibility == "on-air"), StepTimeout);
        if (settled is null) return "the Title never settled on air";
        var before = InstancesOf(settled, rowId).Single(OnProgram);
        if (before.Entrances < 1) return $"the core does not report entrances ({Brief(before)}): the detector cannot work";
        await Invoke("graphics.row.toggle", rowId, "", "hide");
        await WaitForState(s => InstancesOf(s, rowId).All(i => i.ProgramRevision == 0 || i.Visibility == "hidden"), StepTimeout);
        var replayed = await Invoke("graphics.row.toggle", rowId, "", "show");
        if (!replayed.Ok) return "the replay Show was refused: " + replayed.Error;
        // Sampled only after the entrance is certainly over: a sampler that missed every frame of it must still see the count move.
        await Task.Delay(1000);
        var after = (await GraphicsNowAsync()) is { } state ? InstancesOf(state, rowId).FirstOrDefault(OnProgram) : null;
        await Invoke("graphics.row.toggle", rowId, "", "hide");
        if (after is null) return "the Title is not on Program after the replay";
        return after.Entrances > before.Entrances
            ? Passed($"a deliberate Hide + Show replay of the Title (fade in, 250 ms) moved entrances {before.Entrances} -> {after.Entrances}, read 1 s after the entrance ended, so no sampling gap can hide a replay")
            : $"the replay did not move entrances ({before.Entrances} -> {after.Entrances}): the detector would miss it";
    }

    /// <summary>I3: the edit each kind's save path made, read back from the saved document or the view model.</summary>
    private (string? Failure, string Proof) SavedEdit(KindPlan plan, GraphicsPlaylistRow before, GraphicsPlaylistRow after, string alpha)
    {
        string Fields() => JsonSerializer.Serialize(after.Fields) + JsonSerializer.Serialize(after.Variants);
        switch (plan.Kind) {
            case "guest": {
                var name = _studio.ShowInputEditors[0].DisplayName;
                return name == alpha ? (null, $"Show Input 1's Sources name is \"{name}\"") : ($"Show Input 1's Sources name is \"{name}\", not \"{alpha}\"", "");
            }
            case "tile-names": {
                var name = _studio.TileNameCandidates().FirstOrDefault(c => c.SourceId == FirstPerson)?.SourcesName;
                return name == alpha ? (null, $"{FirstPerson}'s Sources name is \"{name}\"") : ($"{FirstPerson}'s Sources name is \"{name ?? "none"}\", not \"{alpha}\"", "");
            }
        }
        var problems = new List<string>(); var proofs = new List<string>();
        var renamed = plan.Kind is "logo" or "sponsor" or "web-page" or "data-table" or "data-crawl";
        if (renamed) {
            if (after.Name == before.Name + " (edited)") proofs.Add($"name \"{after.Name}\""); else problems.Add($"name is \"{after.Name}\", not \"{before.Name} (edited)\"");
        }
        if (plan.Palette) {
            var accent = after.BrandOverrides?.GetValueOrDefault(GraphicsPalette.Accent);
            if (string.Equals(accent, alpha, StringComparison.OrdinalIgnoreCase)) proofs.Add($"accent {accent}"); else problems.Add($"accent is {accent ?? "none"}, not {alpha}");
        } else if (plan.Kind is not ("web-page" or "data-table" or "data-crawl")) {
            if (Fields().Contains(alpha, StringComparison.Ordinal)) proofs.Add($"fields hold \"{alpha}\""); else problems.Add($"the row's fields do not hold \"{alpha}\" ({Clip(Fields())})");
        }
        if (plan.Kind is "data-table" or "data-crawl") {
            var loaded = after.DataBinding is { } binding ? _studio.GraphicsLibrary.Document.DataSources.FirstOrDefault(d => d.Id == binding.SourceId) : null;
            if (loaded is not null && JsonSerializer.Serialize(loaded.Data).Contains(alpha, StringComparison.Ordinal)) proofs.Add($"dataset {loaded.Id} r{loaded.Revision} holds \"{alpha}\"");
            else problems.Add($"the row's dataset does not hold \"{alpha}\"");
        }
        return problems.Count > 0 ? (string.Join("; ", problems), "") : (null, string.Join(", ", proofs));
    }

    private async Task<string?> HideAsync(KindPlan plan, string rowId)
    {
        var hide = await Invoke("graphics.row.toggle", rowId, plan.Source, "hide");
        if (!hide.Ok) return "graphics.row.toggle (hide) refused: " + hide.Error;
        switch (plan.Air) {
            case Output.WebPage: {
                var browser = _browserIds[rowId];
                return await UntilRoute(browser, present: false) is not null
                    ? Passed($"graphics.row.toggle hide: the browser source {browser} left the composed Program frame")
                    : $"the browser source {browser} is still in the composed Program frame";
            }
            case Output.Caption:
                return await UntilCaption(text => text.Length == 0) is not null ? Passed("graphics.row.toggle hide: the core's caption cue is clear") : $"the caption is still on air: \"{CaptionNow()}\"";
        }
        var state = await WaitForState(s => InstancesOf(s, rowId).Count > 0 && InstancesOf(s, rowId).All(i => i.ProgramRevision == 0 || i.Visibility == "hidden"), StepTimeout);
        if (state is null) {
            var now = await GraphicsNowAsync();
            return "still on Program: " + (now is null ? "no snapshot" : string.Join(" | ", InstancesOf(now, rowId).Select(Brief)));
        }
        return Passed($"graphics.row.toggle hide: every instance of {rowId} is hidden ({InstancesOf(state, rowId).Count} instances)");
    }

    // ---- outputs that are not graphics instances ------------------------------------------------------------------------------------

    /// <summary>The browser key in the core's composed Program frame (<c>programFrame.videoSources</c>: the layers the last Program frame drew).
    /// Present: the key's layer, in words; absent: "absent"; null at the timeout.</summary>
    private async Task<string?> UntilRoute(string browserId, bool present)
    {
        string? found = null;
        var ok = await UntilSnapshot(snapshot => {
            var sources = snapshot.ProgramFrame?.VideoSources;
            found = sources?.Where(v => Mentions(v.SourceId, browserId) || Mentions(v.ParticipantId, browserId)).Select(v => $"programFrame layer {v.LayerId} {v.Kind} {v.SourceId}").FirstOrDefault();
            return present ? found is not null : sources is not null && found is null;
        });
        return ok ? found ?? "absent" : null;
    }

    /// <summary>Polls fresh core snapshots every 50 ms until <paramref name="ready"/> holds (or <see cref="StepTimeout"/>).</summary>
    private async Task<bool> UntilSnapshot(Func<NativeMediaCoreStateSnapshot, bool> ready)
    {
        var clock = Stopwatch.StartNew();
        while (true) {
            try { await _bridge.SyncAsync([]); } catch (Exception ex) when (ex is not OutOfMemoryException) { }
            if (_bridge.LastSnapshot is { } snapshot && ready(snapshot)) return true;
            if (clock.Elapsed > StepTimeout) return false;
            await Task.Delay(50);
        }
    }

    /// <summary>The core's last raw snapshot, saved into the evidence folder for a failed non-instance check; returns the file name.</summary>
    private async Task<string> SaveSnapshotAsync(string name)
    {
        var file = name + "-snapshot.json";
        await File.WriteAllTextAsync(Path.Combine(_evidence, file), _bridge.LastSnapshot?.RawJson ?? "{}");
        return file;
    }

    private static bool Mentions(string? value, string browserId) => value is not null && (value == browserId || value.EndsWith(":" + browserId, StringComparison.Ordinal));

    private string CaptionNow() => _bridge.LastSnapshot?.CaptionTrack?.CurrentCue?.Text ?? "";

    private async Task<string?> UntilCaption(Func<string, bool> ready) =>
        await UntilSnapshot(_ => ready(CaptionNow())) ? CaptionNow() : null;

    // ---- the edit paths ----------------------------------------------------------------------------------------------------------

    private async Task<string?> Rename(int slot, string name)
    {
        var renamed = await Invoke("input.name", slot, name);
        return renamed.Ok ? null : "input.name refused: " + renamed.Error;
    }

    private async Task<string?> FixName(string sourceId, string name)
    {
        var fixedName = await Invoke("graphics.tileNames.fixName", sourceId, name);
        return fixedName.Ok ? null : "graphics.tileNames.fixName refused: " + fixedName.Error;
    }

    /// <summary>The builder's Save changes for an existing row, as GraphicsBuilderControl.LoadRow then SaveAsync run it: the row's values
    /// in the form and draft, one optional field edit (or names list, rename, Hides after = stays on), then <see cref="GraphicsBuilder.RowFrom"/>
    /// (the Sponsor shelf's <see cref="GraphicsBuilder.SponsorRow"/>; Tile names through <see cref="GraphicsTileNamesLook.EditorSave"/>)
    /// and the library save. <paramref name="stayOn"/> chooses Hides after = stays on, so an auto Play Out never races the later steps.</summary>
    private async Task<string?> BuilderSaveAsync(string rowId, string? field = null, string? value = null, string? namesList = null, bool rename = false, bool stayOn = false, string? colour = null)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        var rows = _studio.GraphicsPlayout.Playlist;
        if (rows.FirstOrDefault(r => r.Id == rowId) is not { } existing) return $"row {rowId} is not in the playlist";
        var state = _studio.GraphicsWorkspace.State;
        var kind = GraphicsBuilder.KindOf(existing, state);
        var name = rename ? existing.Name + " (edited)" : existing.Name;
        var playOut = stayOn ? 0 : existing.PlayOutAfterMs;
        GraphicsPlaylistRow row;
        if (kind.Id == GraphicsBuilder.SponsorKindId) row = GraphicsBuilder.SponsorRow(rows, existing, name, existing.Hotkey, playOut, existing.Motion);
        else {
            // A Tile names row with no look of its own opens on the look it follows (Task 8.1 fix round 1, M5), as LoadRow does.
            var (lookId, lookVersion) = GraphicsTileNamesLook.EditorLook(existing, state?.TemplateSummary ?? [], rows);
            if (state?.Templates.FirstOrDefault(t => t.TemplateId == lookId && t.TemplateVersion == lookVersion) is not { } template)
                return $"the row's look {lookId} v{lookVersion} is not installed";
            var fields = existing.Fields.ToDictionary(p => p.Key, p => p.Value.Clone(), StringComparer.Ordinal);
            if (field is not null) fields[field] = JsonSerializer.SerializeToElement(value ?? "");
            var tile = kind.Id == GraphicsBuilder.TileNamesKind.Id;
            var placement = tile ? GraphicsTileNamesLook.Normalize(existing.Placement ?? template.DefaultPlacement) : existing.Placement ?? template.DefaultPlacement;
            var draft = new NativeGraphicsDraft(template.TemplateId, template.TemplateVersion, JsonSerializer.SerializeToElement(fields), existing.Style,
                GraphicsPlayoutService.Motion, placement, Image: existing.Image) {
                BrandOverrides = colour is null ? existing.BrandOverrides : new Dictionary<string, string>(existing.BrandOverrides ?? new Dictionary<string, string>(), StringComparer.Ordinal) { [GraphicsPalette.Accent] = colour } };
            if (GraphicsTileNamesEdits.TemplateRefusal(existing, template) is { } refusal) return refusal;
            var variants = kind.Family == "lower-third"
                ? GraphicsBuilder.ParseNamesList(namesList ?? GraphicsBuilder.NamesListText(existing.Variants), existing.Variants) : [];
            var (preset, ms) = GraphicsBuilder.MotionPresetOf(existing.Motion);
            row = GraphicsBuilder.RowFrom(kind, template, draft, name, existing.Hotkey, playOut, existing.FollowSources, rows, existing,
                GraphicsBuilder.MotionFor(preset, ms), variants, kind.Family == "clock" ? existing.Clock : null, existing.MotionSpeed);
            if (tile) {
                row = GraphicsTileNamesLook.EditorSave(existing, row, template, existing.TemplateId.Length == 0 ? (lookId, lookVersion) : null);
                if (GraphicsTileNamesLook.EditorBudgetRefusal(row, state, placement.Scale) is { } budget) return budget;
            }
        }
        return await SavePlaylistAsync(GraphicsBuilder.Upsert(rows, row));
    }

    /// <summary>The rail tile's inline EDIT (and Manage's EDIT box): the row's text saved, then its cued copy refreshed; Program waits for Update.</summary>
    private async Task<string?> RailEditAsync(string rowId, string field, string text)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        var rows = _studio.GraphicsPlayout.Playlist.Select(r => r.Id == rowId ? GraphicsRowFields.WithText(r, field, text) : r).ToArray();
        if (await SavePlaylistAsync(rows) is { } failure) return failure;
        var refreshed = await _studio.GraphicsPlayout.RefreshRowCueAsync(rowId);
        return refreshed.Accepted ? null : refreshed.Reason;
    }

    /// <summary>Manage's row colours: the row's accent override saved, then its cued copy refreshed; Program waits for Update.</summary>
    private async Task<string?> RowColourAsync(string rowId, string colour, bool refresh = true)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        var rows = _studio.GraphicsPlayout.Playlist.Select(r => r.Id != rowId ? r : r with {
            BrandOverrides = new Dictionary<string, string>(r.BrandOverrides ?? new Dictionary<string, string>(), StringComparer.Ordinal) { [GraphicsPalette.Accent] = colour } }).ToArray();
        if (await SavePlaylistAsync(rows) is { } failure) return failure;
        if (!refresh) return null;
        var refreshed = await _studio.GraphicsPlayout.RefreshRowCueAsync(rowId);
        return refreshed.Accepted ? null : refreshed.Reason;
    }

    private async Task<string?> NamesListEditAsync(string rowId, string text)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        var row = Row(rowId)!;
        var listed = GraphicsBuilder.WithNamesList(row, GraphicsBuilder.ParseNamesList(text, row.Variants));
        if (await SavePlaylistAsync(GraphicsBuilder.Upsert(_studio.GraphicsPlayout.Playlist, listed)) is { } failure) return failure;
        var refreshed = await _studio.GraphicsPlayout.RefreshRowCueAsync(rowId);
        return refreshed.Accepted ? null : refreshed.Reason;
    }

    private async Task<string?> ManageRenameAsync(string rowId)
    {
        var row = Row(rowId)! with { Name = Row(rowId)!.Name + " (edited)" };
        var set = await Invoke("graphics.playlist.row.set", JsonSerializer.Serialize(row, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        return set.Ok ? null : "graphics.playlist.row.set refused: " + set.Error;
    }

    private async Task<string?> StageDataAsync(string rowId, string marker, bool crawl)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        if (Row(rowId)?.DataBinding is not { } binding) return "the row has no data binding";
        var staged = await _studio.GraphicsPlayout.StageDataAsync(rowId, binding, Dataset(marker, crawl).WithKey(binding.KeyColumn));
        return staged.Accepted ? null : staged.Reason;
    }

    // ---- creating the rows an operator adds ----------------------------------------------------------------------------------------

    private NativeGraphicsTemplate Installed(string templateId) =>
        _studio.GraphicsWorkspace.State?.Templates.Where(t => t.TemplateId == templateId).OrderByDescending(t => t.TemplateVersion).FirstOrDefault()
        ?? throw new InvalidOperationException($"the look {templateId} is not installed in the probe core");

    /// <summary>The builder's New graphic save: <see cref="GraphicsBuilder.RowFrom"/> for a new row on the next free F-key, then the library save.</summary>
    private async Task<string> BuilderNewAsync(string kindId, NativeGraphicsTemplate template, string name, Action<Dictionary<string, JsonElement>> fields,
        bool follow = false, string namesList = "", NativeGraphicsClockConfiguration? clock = null)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        var rows = _studio.GraphicsPlayout.Playlist;
        var kind = GraphicsBuilder.Kind(kindId)!;
        var values = template.Fields.ToDictionary(f => f.Id, f => f.Default?.Clone() ?? JsonSerializer.SerializeToElement(""), StringComparer.Ordinal);
        fields(values);
        var draft = new NativeGraphicsDraft(template.TemplateId, template.TemplateVersion, JsonSerializer.SerializeToElement(values),
            LowerThirdAppearance.FromPreset(template.TemplateId), GraphicsPlayoutService.Motion, template.DefaultPlacement);
        var row = GraphicsBuilder.RowFrom(kind, template, draft, name, GraphicsBuilder.NextFreeHotkey(rows), 0, follow, rows, null, null,
            namesList.Length == 0 ? [] : GraphicsBuilder.ParseNamesList(namesList, null), clock);
        if (await SavePlaylistAsync(GraphicsBuilder.Upsert(rows, row)) is { } failure) throw new InvalidOperationException(failure);
        return row.Id;
    }

    private static JsonElement Text(string value) => JsonSerializer.SerializeToElement(value);

    private Task<string> CreateNamesListAsync() =>
        BuilderNewAsync("lower-third", Installed(_studio.GraphicsPlayout.Row("guest")?.TemplateId ?? "minimal-accent"), "Panelists", f => { }, namesList: "Ada Probe, CTO\nBo Probe, CFO");

    private Task<string> CreateCountdownAsync() =>
        BuilderNewAsync("clock", Installed("clock-panel"), "Countdown", f => f["label"] = Text("Starts in"),
            clock: new NativeGraphicsClockConfiguration { Mode = "countdown", DurationSeconds = 300 });

    /// <summary>The Sponsor card shelf: a new card, then Choose image (<see cref="GraphicsWorkspaceLibrary.AssignPlaylistImageAsync"/>, which verifies
    /// and packages the PNG). The starter show already has the placeholder card; it gets a PNG the probe writes into its evidence folder.</summary>
    private async Task<string> CreateSponsorAsync()
    {
        var row = _studio.GraphicsPlayout.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.Sponsor) ?? throw new InvalidOperationException("the starter show has no Sponsor card");
        var png = Path.Combine(_evidence, "probe-sponsor.png");
        await File.WriteAllBytesAsync(png, SolidPng(320, 180, 0x20, 0x60, 0xC0));
        if (!await _studio.GraphicsLibrary.AssignPlaylistImageAsync(row.Id, png)) throw new InvalidOperationException("Choose image refused: " + _studio.GraphicsLibrary.Status);
        if (Row(row.Id)?.Image is null) throw new InvalidOperationException("the card has no verified image after Choose image");
        return row.Id;
    }

    /// <summary>A browser source (<c>browser.add</c>, a local data: page so nothing touches the network), then its Web page row through the one
    /// entry the Sources DSK button and the playlist share (<see cref="GraphicsPlayoutService.EnsureWebRowAsync"/>).</summary>
    private async Task<string> CreateWebPageAsync()
    {
        var before = _studio.BrowserCaptureDevices.Select(d => d.Id).ToHashSet(StringComparer.Ordinal);
        var added = await Invoke("browser.add", "data:text/html,%3Chtml%3E%3Cbody%20style%3D%22background%3Atransparent%3Bcolor%3Awhite%3Bfont%3A48px%20sans-serif%22%3EGraphics%20acceptance%3C%2Fbody%3E%3C%2Fhtml%3E");
        if (!added.Ok) throw new InvalidOperationException("browser.add refused: " + added.Error);
        if (!await Until(() => _studio.BrowserCaptureDevices.Any(d => !before.Contains(d.Id)), TimeSpan.FromSeconds(30)))
            throw new InvalidOperationException("the browser source never appeared: " + _studio.CommandStatus);
        var browser = _studio.BrowserCaptureDevices.First(d => !before.Contains(d.Id));
        var row = await _studio.GraphicsPlayout.EnsureWebRowAsync(browser.Id, browser.Name) ?? throw new InvalidOperationException("no Web page row: " + _studio.GraphicsLibrary.Status);
        _browserIds[row.Id] = browser.Id;
        return row.Id;
    }

    /// <summary>A Caption row as Manage's Add adds one (one per show): saved through the playlist API.</summary>
    private async Task<string> CreateCaptionAsync()
    {
        var row = new GraphicsPlaylistRow { Id = "caption", Kind = GraphicsPlaylistRow.Caption, Name = "Caption",
            Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { [GraphicsPlaylistRow.CaptionTextField] = Text("Welcome"), [GraphicsPlaylistRow.CaptionSpeakerField] = Text("Ada Probe") } };
        var set = await Invoke("graphics.playlist.row.set", JsonSerializer.Serialize(row, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        return set.Ok ? row.Id : throw new InvalidOperationException("graphics.playlist.row.set refused: " + set.Error);
    }

    /// <summary>The Q&amp;A question and Headline rows the starter adds when the OHG show engine is configured (this probe has no engine), on the
    /// starter's lower third, with the feed's text typed in (the engine would supply it).</summary>
    private async Task<string> CreateFeedRowAsync(string feed)
    {
        await _studio.GraphicsLibrary.LoadAsync();
        var rows = _studio.GraphicsPlayout.Playlist;
        var guest = Row("guest") ?? throw new InvalidOperationException("the starter show has no Guest row");
        var added = GraphicsWorkspaceLibrary.OhgFeedRows(Installed(guest.TemplateId), guest.Style, rows).Single(r => r.Feed == feed);
        added = GraphicsRowFields.WithText(GraphicsRowFields.WithText(added, "name", feed == GraphicsPlaylistRow.QuestionFeed ? "What is next?" : "Big news"), "title", "from Ada");
        if (await SavePlaylistAsync([.. rows, added]) is { } failure) throw new InvalidOperationException(failure);
        return added.Id;
    }

    private static GraphicsLocalData Dataset(string marker, bool crawl) => GraphicsLocalData.Parse(crawl
        ? $"id,line\nl1,{marker} first headline\nl2,Second headline\nl3,Third headline\n"
        : $"id,team,points\na,{marker},10\nb,Bo Probe,8\n", "csv", null);

    /// <summary>The builder's Create data table / Create data crawl (a local CSV), then the Designer's Save to playlist, which puts the new
    /// design on a playlist row with its data binding.</summary>
    private async Task<string> CreateDataRowAsync(bool crawl)
    {
        var name = crawl ? "Probe crawl" : "Probe table";
        var sourceId = crawl ? "data-probe-crawl" : "data-probe-table";
        var key = crawl ? null : "id";
        var data = Dataset((crawl ? "data-crawl" : "data-table") + "-alpha", crawl).WithKey(key);
        var binding = crawl
            ? new GraphicsDataBinding(sourceId, null, ["line"], null, GraphicsCrawlData.MaxItems, 1) { Crawl = new GraphicsCrawlOptions() }
            : new GraphicsDataBinding(sourceId, key, ["id", "team"], null, 12, 1);
        var created = await _studio.CreateGraphicsDataTableAsync(name, new GraphicsDataSource(sourceId, name, 1, DateTimeOffset.UtcNow, data), binding);
        if (!created.Ok || created.Template is not { } template) throw new InvalidOperationException("Create data " + (crawl ? "crawl" : "table") + " refused: " + created.Message);
        var saved = await _studio.SaveGraphicsDesignToPlaylistAsync();
        if (!saved.Ok) throw new InvalidOperationException("Save to playlist refused: " + saved.Message);
        _studio.GraphicsDesignerOpen = false; _studio.GraphicsMode = ViewModels.StudioViewModel.GraphicsModeManage;
        await _studio.GraphicsLibrary.LoadAsync();
        return _studio.GraphicsPlayout.Playlist.FirstOrDefault(r => r.TemplateId == template.TemplateId && r.DataBinding is not null)?.Id
            ?? throw new InvalidOperationException("Save to playlist added no data row for " + template.TemplateId);
    }

    /// <summary>A solid opaque PNG (8-bit RGB), written by hand so the probe depends on no imaging stack.</summary>
    private static byte[] SolidPng(int width, int height, byte r, byte g, byte b)
    {
        using var raw = new MemoryStream();
        for (var y = 0; y < height; y++) { raw.WriteByte(0); for (var x = 0; x < width; x++) { raw.WriteByte(r); raw.WriteByte(g); raw.WriteByte(b); } }
        using var packed = new MemoryStream();
        using (var z = new ZLibStream(packed, CompressionLevel.Optimal, leaveOpen: true)) raw.WriteTo(z);
        using var png = new MemoryStream();
        png.Write([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]);
        void Chunk(string type, byte[] body)
        {
            var typed = System.Text.Encoding.ASCII.GetBytes(type).Concat(body).ToArray();
            png.Write(BigEndian((uint)body.Length)); png.Write(typed); png.Write(BigEndian(Crc32(typed)));
        }
        Chunk("IHDR", [.. BigEndian((uint)width), .. BigEndian((uint)height), 8, 2, 0, 0, 0]);
        Chunk("IDAT", packed.ToArray());
        Chunk("IEND", []);
        return png.ToArray();
    }

    private static byte[] BigEndian(uint value) => [(byte)(value >> 24), (byte)(value >> 16), (byte)(value >> 8), (byte)value];

    private static uint Crc32(byte[] data)
    {
        var crc = 0xFFFFFFFFu;
        foreach (var value in data) { crc ^= value; for (var k = 0; k < 8; k++) crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1; }
        return ~crc;
    }
}
