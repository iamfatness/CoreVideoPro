using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Per-row Update on air (P1 Studio graphics rail, owner ruling): an edit to a row that is
/// on air shows on Preview at once (<see cref="RefreshRowCueAsync"/>) and reaches Program only when
/// the operator presses Update (<see cref="UpdateRowOnAirAsync"/>). Update is the palette
/// Update-on-air contract with fields added: <c>graphics.instance.update target=program</c>, which
/// swaps the content without a trigger, so the entrance never replays and a waiting cue is left
/// exactly as it was.
/// <para>Dirty means "the operator changed the row's text since this airing", not "row text differs
/// from Program": each draft revision this service sends records the row-resolved fields at that
/// moment (<see cref="RecordAired"/>), so a Shot Layout airing with typed overrides is clean until the
/// row itself is edited. Without a record for the Program revision (an airing this shell did not
/// send) the native <c>programFields</c> are the baseline. Records are dropped on a core epoch change.</para>
/// <para>The core builds the Program copy from the whole draft, so Update is refused (and no amber
/// Update is offered) while the draft's design (template version, motion, style, placement, image)
/// differs from Program's: that change needs a Show, with its entrance.</para></summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>The resolved Guest entries (Sources text per roster slot) the shell projects; the
    /// service needs them to know what text a Guest plate should carry now. Null = no Guest text
    /// known, so Guest plates never read as dirty.</summary>
    public Func<IReadOnlyList<GraphicsPlaylistEntry>>? AirEntries { get; set; }

    private readonly Dictionary<string, Dictionary<long, Dictionary<string, JsonElement>>> _aired = new(StringComparer.Ordinal);
    private readonly Dictionary<string, long> _programUpdates = new(StringComparer.Ordinal);
    private string _airedEpoch = "";
    private const int AiredRevisionsKept = 6;

    /// <summary>True when this playlist instance is on Program, its row has edits not on air and an
    /// Update can carry them (no design change waiting, no Update still preparing).</summary>
    public bool InstanceDirtyOnAir(string instanceId) => RowOf(instanceId) is { IsNonInstance: true } plain ? CaptionDirtyOnAir(plain.Id) : Observed() is { } state &&
        state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } instance && RowOf(instanceId) is { } row && (Dirty(instance, state) || DataPendingOnAir(row.Id, state));

    /// <summary>True when any on-Program instance of the row has edits (text since its airing, or a
    /// stale palette) that Update can put on air.</summary>
    public bool RowDirtyOnAir(string rowId) => RowDirtyOnAir(rowId, Observed());

    /// <summary>The same answer against a given observed state (a state with no core epoch means the core is unavailable: nothing is dirty).</summary>
    public bool RowDirtyOnAir(string rowId, NativeGraphicsState? observed) => Row(rowId) is { IsNonInstance: true } ? CaptionDirtyOnAir(rowId) : observed is { CoreEpoch.Length: > 0 } state &&
        (OnAirOf(state, rowId).Any(i => Dirty(i, state)) || DataPendingOnAir(rowId, state));

    /// <summary>W6 ruling (one rule for every kind, amber = changed): a data table or crawl on air whose loaded dataset revision differs from the
    /// revision the row published. Its Update is Publish data (<see cref="UpdateRowOnAirAsync"/>), which clears it; Program waits for that.</summary>
    public bool DataPendingOnAir(string rowId, NativeGraphicsState? observed) =>
        observed is { CoreEpoch.Length: > 0 } state && Row(rowId) is { DataBinding: { } binding } && OnAirOf(state, rowId).Any() &&
        _library.Document.DataSources.FirstOrDefault(source => source.Id == binding.SourceId) is { } loaded && loaded.Revision != binding.Revision;

    /// <summary>True when an on-Program instance of the row has edits that Update cannot carry because
    /// the draft's design differs from Program's: Show it again instead.</summary>
    public bool RowDesignChangedOnAir(string rowId) => Observed() is { } state &&
        OnAirOf(state, rowId).Any(i => (DesignDiffers(i) && ContentDirty(i, state)) || PinMovedOnAir(i, Row(rowId), state) || TileLookChangedOnAir(i, state));

    /// <summary>A Tile names plate on Program whose look the OPERATOR moved on (Tile names look editor): another pack's look or compact pair, or a
    /// new place, size or motion in its draft. The core keeps a drawn plate's template, and Update never carries a design without its entrance,
    /// so it waits for Hide and Show (<see cref="GraphicsOperateWords.TileNamesLookShowAgain"/>). Colours and names are not a look change: Update.
    /// A person gaining or losing a title is a name change too (review fix round 1): their drawn plate is still one of the row's pair (full or
    /// compact), keeps it until the next Show, and their name goes out on Update; a lost title is sent as "" and its band collapses.
    /// W3 (designed plates): a new version of either pinned design is a look change too, whether the plate is drawn with the full or the
    /// compact design, and so is a compact copy of another version (the plate's <c>tile</c>): the core rebuilds Program's compact copy from
    /// the draft on Update, so a new design reaches Program only with its entrance, on the next Show.</summary>
    private bool TileLookChangedOnAir(NativeGraphicsInstance instance, NativeGraphicsState state)
    {
        if (instance.Tile is null || RowOf(instance.InstanceId) is not { } row || !IsTileNamesRow(row)) return false;
        if (PlateOffPinnedPair(instance, row, state)) return true;
        if (!GraphicsBuilder.PlacementEquals(instance.Placement, instance.ProgramPlacement)) return true;
        return instance.ProgramAnimations is { } onAir && (instance.Animations != onAir || instance.MotionStyle != instance.ProgramMotionStyle);
    }

    /// <summary>A Tile names plate whose template, template version or compact copy (<c>tile</c>) is not the row's pinned pair now: another
    /// pack's look, or a design the row has re-pinned since the plate was made. Pure on the instance's draft; used for Program
    /// (<see cref="TileLookChangedOnAir"/>) and for a Shot Layout's guarded cue (<see cref="IsPreparedLayoutCurrent"/>).</summary>
    private bool PlateOffPinnedPair(NativeGraphicsInstance instance, GraphicsPlaylistRow row, NativeGraphicsState state)
    {
        if (instance.Tile is not { } tile) return false;
        var pair = GraphicsTileNames.Templates(row, state.TemplateSummary, Playlist);
        if (instance.TemplateId != pair.Full && instance.TemplateId != pair.Compact || tile.CompactTemplateId != pair.Compact) return true;
        // The line above returned for any other template, so a plate that is not on the full template is on the compact one here.
        var pinned = instance.TemplateId == pair.Full ? pair.FullVersion : pair.CompactVersion;
        return instance.TemplateVersion != pinned || tile.CompactTemplateVersion != pair.CompactVersion;
    }

    /// <summary>The row is now pinned to another version of the template Program shows (a design replaced or re-pinned,
    /// e.g. by a show graphics import) although the text and palette are unchanged. Native truth: Program's own template
    /// version. Program keeps the old look until the operator shows the row again.</summary>
    private bool PinMovedOnAir(NativeGraphicsInstance instance, GraphicsPlaylistRow? row, NativeGraphicsState state)
    {
        if (row is null || IsTileNamesRow(row) || instance.ProgramTemplateVersion <= 0) return false;
        var id = row.Image?.TemplateId ?? row.TemplateId;
        if (id.Length == 0) return false;
        if (id != instance.TemplateId || (row.Image?.TemplateVersion ?? row.TemplateVersion) != instance.ProgramTemplateVersion) return true;
        return !GraphicsBuilder.PlacementEquals(instance.ProgramPlacement, row.Placement ?? Installed(row, state)?.DefaultPlacement);
    }

    /// <summary>Review fix round 2 (ruling): people on air whose plate is drawn compact although they now have a title. The core keeps a drawn
    /// plate's template, and swapping compact for full on Update would replay the entrance in a still scene (a Show of the new instance; the
    /// 200 ms presence fade is only for a tile appearing), so the title appears at the next Show and is reported until then: on the person's
    /// line (<see cref="GraphicsTilePerson.PendingText"/>), as the row note (<see cref="RowPendingNote"/>) and in Update's answer.</summary>
    public IReadOnlyList<GraphicsTileNamePlate> TitlesWaitingForShow(string rowId) => Observed() is { } state ? TitlesWaitingForShow(rowId, state) : [];

    private IReadOnlyList<GraphicsTileNamePlate> TitlesWaitingForShow(string rowId, NativeGraphicsState state)
    {
        if (TileRow(rowId) is not { } row) return [];
        var pair = GraphicsTileNames.Templates(row, state.TemplateSummary, Playlist);
        if (pair.Compact == pair.Full) return [];
        return [.. PlatesOf(rowId).Where(p => p.HasTitle && state.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(rowId, p.SourceId)) is { } i &&
            IsPresented(i) && i.TemplateId == pair.Compact)];
    }

    /// <summary>The row's pending note ("" when nothing waits): shown with the row's edit marks so it never reads as up to date.</summary>
    public string RowPendingNote(string rowId) => TitlesWaitingForShow(rowId) is { Count: > 0 } waiting ? GraphicsOperateWords.TitlesWaitingNote([.. waiting.Select(p => p.Name)]) : "";

    /// <summary>The row's field ids edited since the airing on Program (the amber field outline).</summary>
    public IReadOnlyList<string> DirtyFieldsOnAir(string rowId) => Row(rowId) is { IsNonInstance: true } ? CaptionDirtyFields(rowId) : Observed() is { } state
        ? OnAirOf(state, rowId).SelectMany(i => DirtyFields(i, state)).Distinct(StringComparer.Ordinal).ToArray() : [];

    /// <summary>After a row edit: every ordinary cue of the row (not a Shot Layout's guarded cue) is
    /// updated and re-cued, so Preview shows the edit now. Program is never touched: an instance with a
    /// Show or an operator Update still pending is skipped (a cue-target update would cancel it in the
    /// core), and the shared clock of an instance on Program is not reconfigured.</summary>
    public Task<NativeGraphicsOperationResult> RefreshRowCueAsync(string rowId, CancellationToken cancellation = default)
    {
        var ids = _observe()?.Instances.Where(i => IsOnPreview(i) && i.CueOwner.Length == 0 && RowOf(i.InstanceId)?.Id == rowId).Select(i => i.InstanceId).ToArray() ?? [];
        if (ids.Length == 0) return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = "Nothing cued needed the edit." });
        return Run(async () => {
            await _library.LoadAsync();
            if (Row(rowId) is not { } row) return Refuse("That playlist row no longer exists.");
            var refreshed = 0; var held = 0;
            foreach (var id in ids) {
                var state = Available();
                if (state.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } instance || !IsOnPreview(instance) || instance.CueOwner.Length > 0 ||
                    EntryOf(row, id) is not { } entry) continue;
                if (instance.ShowPending || UpdatePreparing(instance)) { held++; continue; }
                var ensured = await Ensure(entry, cancellation, configureClock: !IsOnProgram(instance));
                if (!ensured.Accepted) return ensured with { Reason = $"{row.Name}: Preview kept its text: {ensured.Reason}" };
                // Read the core again: Ensure may have re-created a cued Tile names plate on a re-pinned design (a new instance whose revision
                // can equal the old cue revision but is not cued yet).
                if (Available().Instances.FirstOrDefault(i => i.InstanceId == id)?.CueRevision == ensured.CurrentRevision) continue;
                var cued = await Send("graphics.instance.cue", new() { ["instanceId"] = id, ["expectedRevision"] = ensured.CurrentRevision, ["rideTake"] = instance.RideTake }, cancellation);
                if (!cued.Accepted) return cued with { Reason = $"{row.Name}: Preview kept its text: {cued.Reason}" };
                refreshed++;
            }
            var reason = refreshed == 0 ? "Nothing cued needed the edit." : $"{row.Name}: the edit is on Preview.";
            if (held > 0) reason += " A Show or Update is still finishing; the edit reaches Preview on the next Cue.";
            return new NativeGraphicsOperationResult { Accepted = true, Reason = reason };
        }, ids);
    }

    /// <summary>Update on air for one row: every dirty on-Program instance of the row (a Guest row has
    /// one per source) gets <c>graphics.instance.update {instanceId, expectedRevision, target:"program",
    /// fields, palette}</c> with the row's resolved fields and palette. No trigger is sent, so the
    /// entrance does not replay; a waiting cue is not shown, uncued or re-cued. Instances already
    /// showing the edits are not sent. An instance whose draft design differs from Program's is refused
    /// ("Design changed: Show again to put it on air"); so is any core refusal. Refusals leave Program as
    /// it was and show on the row.</summary>
    private Task<NativeGraphicsOperationResult> UpdateRowOnAirCoreAsync(string rowId, CancellationToken cancellation)
    {
        if (Row(rowId) is { IsNonInstance: true } plain) return Run(() => Task.FromResult(UpdateCaption(plain)), InstanceIdFor(rowId, ""));
        // A data row's loaded revision waiting on air: its Update is Publish data (the W6 ruling).
        if (DataPendingOnAir(rowId, Observed())) return PublishDataAsync(rowId, cancellation);
        var onAirIds = _observe()?.Instances.Where(i => IsPresented(i) && RowOf(i.InstanceId)?.Id == rowId).Select(i => i.InstanceId).ToArray() ?? [];
        return Run(async () => {
            await _library.LoadAsync();
            if (Row(rowId) is not { } row) return Refuse("That playlist row no longer exists.");
            var state = Available(); _epoch = state.CoreEpoch;
            var onAir = OnAirOf(state, rowId).ToArray();
            if (onAir.Length == 0) return Refuse($"{row.Name} is not on air. Show it instead.");
            var updated = 0; var designChanged = new List<string>(); var tileLookChanged = false;
            foreach (var instance in onAir) {
                if (UpdatePreparing(instance)) continue;
                // A Tile names plate first: a re-pinned design on it is a new tile names look (Hide, then Show), not a plain design change.
                if (TileLookChangedOnAir(instance, state)) { tileLookChanged = true; continue; }
                if (PinMovedOnAir(instance, row, state)) { designChanged.Add(Label(row, instance)); continue; }
                if (!ContentDirty(instance, state)) continue;
                if (DesignDiffers(instance)) { designChanged.Add(Label(row, instance)); continue; }
                // Program's own text with only the operator's edited keys swapped in: a Shot Layout override the
                // operator did not edit stays on air, and the draft's other values (merged by the core) never ride along.
                if (WantedFields(row, instance, state) is not { } values || ProgramUpdateFields(row, instance, state, values) is not { } fields)
                    return Refuse((updated > 0 ? $"Updated {updated} on air; " : "") + $"{Label(row, instance)} kept its text on air: its Program text or template is unknown. Show it again from Preview.");
                var body = new Dictionary<string, object?> { ["instanceId"] = instance.InstanceId, ["expectedRevision"] = instance.Revision, ["target"] = "program",
                    ["fields"] = JsonSerializer.SerializeToElement(fields, Json) };
                if (DesiredPalette(instance) is { } palette) body["palette"] = palette;
                // #1420 Task 10: Update on air keeps the style Program plays (DesignDiffers refused any other above).
                body["motionStyle"] = instance.ProgramMotionStyle;
                var result = await Send("graphics.instance.update", body, cancellation);
                if (!result.Accepted)
                    return result with { Reason = (updated > 0 ? $"Updated {updated} on air; " : "") + $"{Label(row, instance)} kept its text on air: {Explain(result.Reason)}" };
                var revision = result.CurrentRevision > 0 ? result.CurrentRevision
                    : _observe()?.Instances.FirstOrDefault(i => i.InstanceId == instance.InstanceId)?.Revision ?? instance.Revision;
                // The new airing's baseline is the row as it is now: edited keys are on air; the others were not edited.
                RecordAired(state.CoreEpoch, instance.InstanceId, revision, values);
                updated++;
            }
            if (tileLookChanged)
                return Refuse((updated > 0 ? $"Updated {updated} on air; " : "") + GraphicsOperateWords.TileNamesLookShowAgain + ".");
            if (designChanged.Count > 0)
                return Refuse((updated > 0 ? $"Updated {updated} on air; " : "") + $"{string.Join(", ", designChanged)}: {GraphicsOperateWords.DesignChangedShowAgain}.");
            // Per person and honest (review fix round 2): a title gained on a drawn compact plate is said, never passed off as on air.
            var waits = IsTileNamesRow(row) ? TitlesWaitingForShow(row.Id, Current(state.CoreEpoch)).Select(p => GraphicsOperateWords.TitleWaitsUpdateNote(p.Name)).ToArray() : [];
            var reason = updated > 0 ? $"{row.Name} updated on air." : waits.Length > 0 ? $"{row.Name}: nothing else to update on air." : $"{row.Name} on air already shows its edits.";
            return new NativeGraphicsOperationResult { Accepted = true, Reason = waits.Length == 0 ? reason : reason + " " + string.Join(" ", waits) };
        }, onAirIds.Length > 0 ? onAirIds : [InstanceIdFor(rowId, "")]);
    }

    // ---- aired baselines ---------------------------------------------------------------------
    /// <summary>Records the row-resolved fields (never a Shot Layout's overrides) for a draft revision
    /// this service sent, so a later airing of that revision has an operator-edit baseline.</summary>
    private void RecordAired(string epoch, string instanceId, long revision, IReadOnlyDictionary<string, JsonElement> rowFields)
    {
        if (revision < 1) return;
        lock (_aired) {
            if (_airedEpoch != epoch) { _aired.Clear(); _airedEpoch = epoch; }
            if (!_aired.TryGetValue(instanceId, out var revisions)) _aired[instanceId] = revisions = [];
            revisions[revision] = rowFields.ToDictionary(p => p.Key, p => p.Value.Clone(), StringComparer.Ordinal);
            foreach (var old in revisions.Keys.OrderByDescending(r => r).Skip(AiredRevisionsKept).ToArray()) revisions.Remove(old);
        }
    }

    private Dictionary<string, JsonElement>? AiredBaseline(string epoch, string instanceId, long revision)
    {
        lock (_aired) return _airedEpoch == epoch && _aired.TryGetValue(instanceId, out var revisions) && revisions.TryGetValue(revision, out var fields) ? fields : null;
    }

    /// <summary>A new core epoch drops every baseline and pending-Update mark (called from Observe).</summary>
    private void ResetAiredOnEpoch(string epoch)
    {
        lock (_aired) { if (_airedEpoch == epoch) return; _aired.Clear(); _airedEpoch = epoch; }
        lock (_programUpdates) _programUpdates.Clear();
    }

    /// <summary>Marks an accepted operator Program update (row Update, palette Update on air, data publish: every
    /// <c>target:"program"</c> update goes through <see cref="Send"/>) as pending until Program adopts its revision.</summary>
    private void MarkProgramUpdate(string instanceId, long revision)
    {
        if (revision < 1) return;
        lock (_programUpdates) _programUpdates[instanceId] = revision;
    }

    /// <summary>An accepted operator Program update whose revision Program has not adopted yet (still preparing, or a
    /// crawl waiting for its loop boundary). A cue-target update would cancel it in the core.</summary>
    private bool UpdatePreparing(NativeGraphicsInstance instance)
    {
        lock (_programUpdates) {
            if (!_programUpdates.TryGetValue(instance.InstanceId, out var revision)) return false;
            if (instance.ProgramRevision >= revision || instance.ProgramRevision == 0) { _programUpdates.Remove(instance.InstanceId); return false; }
            return true;
        }
    }

    // ---- resolution (the same fields Ensure sends) ------------------------------------------
    /// <summary>The fields <see cref="Ensure"/> sends for a row entry on this installed template:
    /// row values, Guest / names-list bindings and Sources-column mappings, filtered to the template, then finished by
    /// <see cref="GraphicsQuestionFlags.FinishSentFields"/> (empty question keys, flag from the sent location, undeclared flag ""), here so
    /// Show, Cue, Update and the dirty comparison all see the same values.</summary>
    private Dictionary<string, JsonElement> RowFields(GraphicsPlaylistRow row, GraphicsPlaylistEntry entry, NativeGraphicsTemplate installed)
    {
        var fields = GraphicsLayoutResolver.CueFields(IsTileNamesRow(row) ? row with { FollowSources = true } : row, entry, installed.Runtime == "declarative", installed.Fields, _library.Document.SourceColumns);
        GraphicsQuestionFlags.FinishSentFields(row, fields, installed);
        return fields;
    }

    /// <summary>The playable entry behind one of a row's instances: a names-list line, a Guest entry
    /// from <see cref="AirEntries"/>, or the row itself; null when it cannot be resolved now.</summary>
    private GraphicsPlaylistEntry? EntryOf(GraphicsPlaylistRow row, string instanceId)
    {
        if (row.HasVariants) return VariantEntries(row).FirstOrDefault(e => InstanceIdFor(e) == instanceId);
        if (row.Kind == GraphicsPlaylistRow.Guest)
            return (AirEntries?.Invoke() ?? []).FirstOrDefault(e => e.RowId == row.Id && InstanceIdFor(e) == instanceId);
        // P4: a Tile names plate is the resolver's plate for that person (the shell's own, so a rename is dirty against what Program shows).
        if (IsTileNamesRow(row))
            return PlatesOf(row.Id).Where(p => InstanceIdFor(row.Id, p.SourceId) == instanceId).Select(p => GraphicsTileNames.Entry(row, p)).FirstOrDefault();
        var single = EntryFor(row);
        return InstanceIdFor(single) == instanceId ? single : null;
    }

    private NativeGraphicsTemplate? Installed(GraphicsPlaylistRow row, NativeGraphicsState state) =>
        Playable(row.Image?.TemplateId ?? row.TemplateId, row.Image?.TemplateVersion ?? row.TemplateVersion, state);

    private Dictionary<string, JsonElement>? WantedFields(GraphicsPlaylistRow row, NativeGraphicsInstance instance, NativeGraphicsState state) =>
        Installed(row, instance, state) is { } installed && EntryOf(row, instance.InstanceId) is { } entry ? RowFields(row, entry, installed) : null;

    /// <summary>The fields an Update sends: Program's value for every template field (name and title for a
    /// compatibility look), with only the keys the operator edited since this airing (<see cref="DirtyFields"/>)
    /// replaced by the row's new values. The clock-owned <c>time</c> is left to the core. Null when Program's text
    /// or the template is unknown.</summary>
    private Dictionary<string, JsonElement>? ProgramUpdateFields(GraphicsPlaylistRow row, NativeGraphicsInstance instance, NativeGraphicsState state,
        IReadOnlyDictionary<string, JsonElement> wanted)
    {
        if (instance.ProgramFields is not { } programFields || Installed(row, instance, state) is not { } installed) return null;
        var aired = FieldMap(programFields);
        var edited = DirtyFields(instance, state).ToHashSet(StringComparer.Ordinal);
        IEnumerable<string> keys = installed.Runtime == "declarative" ? installed.Fields.Select(f => f.Id) : ["name", "title"];
        var fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
        foreach (var key in keys) {
            if (edited.Contains(key) && wanted.TryGetValue(key, out var value)) fields[key] = value;
            else if (key != "time" && aired.TryGetValue(key, out var onAir)) fields[key] = onAir;
        }
        return fields;
    }

    /// <summary>Field ids whose current row value differs from the baseline of the airing on Program:
    /// the row-resolved fields recorded when that revision was sent, else the native Program fields.</summary>
    private IReadOnlyList<string> DirtyFields(NativeGraphicsInstance instance, NativeGraphicsState state)
    {
        if (!IsPresented(instance) || RowOf(instance.InstanceId) is not { } row || WantedFields(row, instance, state) is not { } wanted) return [];
        var baseline = AiredBaseline(state.CoreEpoch, instance.InstanceId, instance.ProgramRevision) ?? (instance.ProgramFields is { } program ? FieldMap(program) : null);
        if (baseline is null) return [];
        return wanted.Where(pair => (pair.Key != "time" || instance.Clock is null) && !(baseline.TryGetValue(pair.Key, out var value) && JsonElement.DeepEquals(value, pair.Value))).Select(pair => pair.Key).ToArray();
    }

    private bool PaletteStale(NativeGraphicsInstance instance) => IsPresented(instance) && DesiredPalette(instance) is { } want &&
        !GraphicsPalette.SameResolved(GraphicsPalette.FromWire(instance.ProgramPalette), want);

    /// <summary>The draft's design differs from Program's (template version, motion, style, placement,
    /// image): a Program update would carry it to air without its entrance, so Update refuses.</summary>
    private static bool DesignDiffers(NativeGraphicsInstance i) =>
        i.TemplateVersion != i.ProgramTemplateVersion || i.ProgramAnimations is null || i.Animations != i.ProgramAnimations ||
        // #1420: a styled revision reads in/out none on both sides, so the pack motion style is compared itself.
        i.MotionStyle != i.ProgramMotionStyle ||
        i.ProgramStyle is null || i.Style != i.ProgramStyle || i.Placement != i.ProgramPlacement || i.Image != i.ProgramImage;

    private bool ContentDirty(NativeGraphicsInstance instance, NativeGraphicsState state) => DirtyFields(instance, state).Count > 0 || PaletteStale(instance);
    private bool Dirty(NativeGraphicsInstance instance, NativeGraphicsState state) =>
        ContentDirty(instance, state) && !DesignDiffers(instance) && !UpdatePreparing(instance) && !TileLookChangedOnAir(instance, state) && !PinMovedOnAir(instance, RowOf(instance.InstanceId), state);

    private IEnumerable<NativeGraphicsInstance> OnAirOf(NativeGraphicsState state, string rowId) =>
        state.Instances.Where(i => IsPresented(i) && RowOf(i.InstanceId)?.Id == rowId);

    /// <summary>The last observed native state (the one the strip's chips render from), or null while the core is
    /// unavailable (no epoch): nothing is dirty then. A new core epoch replaces it whole on the next Observe.</summary>
    private NativeGraphicsState? Observed() => _observedGraphics is { CoreEpoch.Length: > 0 } state ? state : null;

    private static string Label(GraphicsPlaylistRow row, NativeGraphicsInstance instance) =>
        instance.ProgramFields?.Name is { Length: > 0 } name && (row.Kind == GraphicsPlaylistRow.Guest || row.HasVariants) ? row.Name + " · " + name : row.Name;

    private static string Explain(string reason) => reason switch {
        "required-field-empty" => "a required field is empty.",
        "revision-conflict" => "the graphic changed meanwhile. Press Update again.",
        "source-identity-changed" => "its source changed. Show it again from Preview.",
        "clock-time-controlled" => "its clock owns the time field.",
        _ => reason
    };
}
