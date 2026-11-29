using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Per-row Update on air (P1 Studio graphics rail, owner ruling): an edit to a row that is
/// on air shows on Preview at once (<see cref="RefreshRowCueAsync"/>) and reaches Program only when
/// the operator presses Update (<see cref="UpdateRowOnAirAsync"/>). Update is the palette
/// Update-on-air contract with fields added: <c>graphics.instance.update target=program</c>, which
/// swaps the content without a trigger, so the entrance never replays and a waiting cue is left
/// exactly as it was. Dirty state is derived from native truth on every read (the on-Program
/// instance's <c>programFields</c>/<c>programPalette</c> in the last observed snapshot against the fields
/// <see cref="Ensure"/> would send now), so no flag is stored and a core restart (new epoch, no instances) clears it.</summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>The resolved Guest entries (Sources text per roster slot) the shell projects; the
    /// service needs them to know what text a Guest plate should carry now. Null = no Guest text
    /// known, so Guest plates never read as dirty.</summary>
    public Func<IReadOnlyList<GraphicsPlaylistEntry>>? AirEntries { get; set; }

    /// <summary>True when this playlist instance is on Program and its Program copy differs from the
    /// row's current fields or palette.</summary>
    public bool InstanceDirtyOnAir(string instanceId) => Observed() is { } state &&
        state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } instance && RowOf(instanceId) is not null && Dirty(instance, state);

    /// <summary>True when any on-Program instance of the row has Program fields that differ from the
    /// row's resolved fields, or a stale palette (<see cref="PaletteStaleOnAir"/>).</summary>
    public bool RowDirtyOnAir(string rowId) => Observed() is { } state && OnAirOf(state, rowId).Any(i => Dirty(i, state));

    /// <summary>The row's field ids whose Program value differs from the edited value (the amber
    /// field outline); empty when nothing is on air or nothing differs.</summary>
    public IReadOnlyList<string> DirtyFieldsOnAir(string rowId) => Observed() is { } state
        ? OnAirOf(state, rowId).SelectMany(i => DirtyFields(i, state)).Distinct(StringComparer.Ordinal).ToArray() : [];

    /// <summary>After a row edit: every ordinary cue of the row (not a Shot Layout's guarded cue) is
    /// updated and re-cued, so Preview shows the edit now. Program is never touched here.</summary>
    public Task<NativeGraphicsOperationResult> RefreshRowCueAsync(string rowId, CancellationToken cancellation = default)
    {
        var ids = _observe()?.Instances.Where(i => IsOnPreview(i) && i.CueOwner.Length == 0 && RowOf(i.InstanceId)?.Id == rowId).Select(i => i.InstanceId).ToArray() ?? [];
        if (ids.Length == 0) return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = "Nothing cued needed the edit." });
        return Run(async () => {
            await _library.LoadAsync();
            if (Row(rowId) is not { } row) return Refuse("That playlist row no longer exists.");
            var refreshed = 0;
            foreach (var id in ids) {
                var state = Available();
                if (state.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } instance || !IsOnPreview(instance) || instance.CueOwner.Length > 0 ||
                    EntryOf(row, id) is not { } entry) continue;
                var ensured = await Ensure(entry, cancellation);
                if (!ensured.Accepted) return ensured with { Reason = $"{row.Name}: Preview kept its text: {ensured.Reason}" };
                if (ensured.CurrentRevision == instance.CueRevision) continue;
                var cued = await Send("graphics.instance.cue", new() { ["instanceId"] = id, ["expectedRevision"] = ensured.CurrentRevision, ["rideTake"] = instance.RideTake }, cancellation);
                if (!cued.Accepted) return cued with { Reason = $"{row.Name}: Preview kept its text: {cued.Reason}" };
                refreshed++;
            }
            return new NativeGraphicsOperationResult { Accepted = true, Reason = refreshed == 0 ? "Nothing cued needed the edit." : $"{row.Name}: the edit is on Preview." };
        }, ids);
    }

    /// <summary>Update on air for one row: every dirty on-Program instance of the row (a Guest row has
    /// one per source) gets <c>graphics.instance.update {instanceId, expectedRevision, target:"program",
    /// fields, palette}</c> with the row's resolved fields and palette. No trigger is sent, so the
    /// entrance does not replay; a waiting cue (Revision != ProgramRevision) is not shown, uncued or
    /// re-cued. Instances already showing the edits are not sent. A core refusal (for example
    /// required-field-empty) leaves Program as it was and shows on the row.</summary>
    public Task<NativeGraphicsOperationResult> UpdateRowOnAirAsync(string rowId, CancellationToken cancellation = default)
    {
        var onAirIds = _observe()?.Instances.Where(i => IsOnProgram(i) && RowOf(i.InstanceId)?.Id == rowId).Select(i => i.InstanceId).ToArray() ?? [];
        return Run(async () => {
            await _library.LoadAsync();
            if (Row(rowId) is not { } row) return Refuse("That playlist row no longer exists.");
            var state = Available(); _epoch = state.CoreEpoch;
            var onAir = OnAirOf(state, rowId).ToArray();
            if (onAir.Length == 0) return Refuse($"{row.Name} is not on air. Show it instead.");
            var updated = 0;
            foreach (var instance in onAir) {
                if (!Dirty(instance, state)) continue;
                var body = new Dictionary<string, object?> { ["instanceId"] = instance.InstanceId, ["expectedRevision"] = instance.Revision, ["target"] = "program" };
                if (WantedFields(row, instance, state) is { } values) body["fields"] = JsonSerializer.SerializeToElement(values, Json);
                if (DesiredPalette(instance) is { } palette) body["palette"] = palette;
                var result = await Send("graphics.instance.update", body, cancellation);
                if (!result.Accepted)
                    return result with { Reason = (updated > 0 ? $"Updated {updated} on air; " : "") + $"{Label(row, instance)} kept its text on air: {Explain(result.Reason)}" };
                updated++;
            }
            return new NativeGraphicsOperationResult { Accepted = true, Reason = updated == 0 ? $"{row.Name} on air already shows its edits." : $"{row.Name} updated on air." };
        }, onAirIds.Length > 0 ? onAirIds : [InstanceIdFor(rowId, "")]);
    }

    // ---- resolution (the same fields Ensure sends) ------------------------------------------
    /// <summary>The fields <see cref="Ensure"/> sends for a row entry on this installed template:
    /// row values, Guest / names-list bindings and Sources-column mappings, filtered to the template.</summary>
    private Dictionary<string, JsonElement> RowFields(GraphicsPlaylistRow row, GraphicsPlaylistEntry entry, NativeGraphicsTemplate installed) =>
        GraphicsLayoutResolver.CueFields(row, entry, installed.Runtime == "declarative", installed.Fields, _library.Document.SourceColumns);

    /// <summary>The playable entry behind one of a row's instances: a names-list line, a Guest entry
    /// from <see cref="AirEntries"/>, or the row itself; null when it cannot be resolved now.</summary>
    private GraphicsPlaylistEntry? EntryOf(GraphicsPlaylistRow row, string instanceId)
    {
        if (row.HasVariants) return VariantEntries(row).FirstOrDefault(e => InstanceIdFor(e) == instanceId);
        if (row.Kind == GraphicsPlaylistRow.Guest)
            return (AirEntries?.Invoke() ?? []).FirstOrDefault(e => e.RowId == row.Id && InstanceIdFor(e) == instanceId);
        var single = EntryFor(row);
        return InstanceIdFor(single) == instanceId ? single : null;
    }

    private Dictionary<string, JsonElement>? WantedFields(GraphicsPlaylistRow row, NativeGraphicsInstance instance, NativeGraphicsState state)
    {
        var templateId = row.Image?.TemplateId ?? row.TemplateId; var version = row.Image?.TemplateVersion ?? row.TemplateVersion;
        if (templateId.Length == 0 || state.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) is not { } installed) return null;
        return EntryOf(row, instance.InstanceId) is { } entry ? RowFields(row, entry, installed) : null;
    }

    private IReadOnlyList<string> DirtyFields(NativeGraphicsInstance instance, NativeGraphicsState state)
    {
        if (!IsOnProgram(instance) || instance.ProgramFields is not { } program || RowOf(instance.InstanceId) is not { } row ||
            WantedFields(row, instance, state) is not { } wanted) return [];
        var current = FieldMap(program);
        return wanted.Where(pair => !(current.TryGetValue(pair.Key, out var value) && JsonElement.DeepEquals(value, pair.Value))).Select(pair => pair.Key).ToArray();
    }

    private bool PaletteStale(NativeGraphicsInstance instance) => IsOnProgram(instance) && DesiredPalette(instance) is { } want &&
        !GraphicsPalette.SameResolved(GraphicsPalette.FromWire(instance.ProgramPalette), want);

    private bool Dirty(NativeGraphicsInstance instance, NativeGraphicsState state) => DirtyFields(instance, state).Count > 0 || PaletteStale(instance);

    private IEnumerable<NativeGraphicsInstance> OnAirOf(NativeGraphicsState state, string rowId) =>
        state.Instances.Where(i => IsOnProgram(i) && RowOf(i.InstanceId)?.Id == rowId);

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
