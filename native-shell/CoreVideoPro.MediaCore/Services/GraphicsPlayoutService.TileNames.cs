using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>P4 Task 7: Tile names on air. A Tile names row is one plate instance per named person (plate id
/// <c>playlist-&lt;rowId&gt;-&lt;sha256(sourceId)[:12]&gt;</c>, slot "tile-names", slot group = the row id, bound to the person's source).
/// Show and Hide are ONE <c>graphics.group.trigger</c> each (atomic in the core); a joiner while the group is up is shown alone; a
/// rename of a drawn plate waits for Update (the row turns amber); an armed plate (group up, tile not drawn) takes the rename straight
/// to Program guarded by <c>whileUndrawn</c>. The shell decides who and what name (<see cref="GraphicsTileNames"/>), the core decides
/// where, every frame.</summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>The core's instance cap (<c>kMaxGraphicsInstances</c>, P4 Task 1).</summary>
    public const int CoreInstanceCap = 32;
    public const string NobodyNamedReason = "Tile names: nobody on the show has a name yet. Fix names in the Tile names list.";
    /// <summary>What a layout holding only Tile names says until Task 8 stages their plates (the P2 layout wording, kept).</summary>
    public const string TileNamesLayoutNotYet = "Tile names arrive with smart tile names; nothing was shown.";
    public const string NoRoomCode = "no-room";

    private IReadOnlyList<GraphicsTileNameCandidate> _tileCandidates = [];
    private readonly Dictionary<string, (IReadOnlyList<GraphicsTileNamePlate> Plates, IReadOnlyList<GraphicsTileNameSkip> Skipped)> _tileByRow = new(StringComparer.Ordinal);
    private readonly Dictionary<string, List<GraphicsTileNameSkip>> _tileExtraSkips = new(StringComparer.Ordinal);

    /// <summary>The plates the first Tile names row would show now (resolver output), in slot order.</summary>
    public IReadOnlyList<GraphicsTileNamePlate> TilePlates { get; private set; } = [];
    /// <summary>People without a plate: resolver reasons ("no-name", "hidden", "over-limit") plus honest per-person reasons found while
    /// staging ("no-room", or the core's words). <see cref="TileSkipText"/> turns a code into words.</summary>
    public IReadOnlyList<GraphicsTileNameSkip> TileSkipped { get; private set; } = [];

    public static string TileSkipText(string reason) => reason switch
    {
        "no-name" => "no name",
        "hidden" => "tile name hidden",
        "over-limit" => "more than " + GraphicsTileNames.MaxPlates + " people",
        NoRoomCode => "not enough room for more tile names",
        _ => reason,
    };

    public static bool IsTileNamesRow(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.TileNames;

    /// <summary>Armed (ruling 5): the group is up but this plate's tile is not drawn (a one-up, no multi-up scene, a stalled camera).
    /// A plate with a Program revision that is not held and not on its way out. Never counts for tally.</summary>
    public static bool IsArmed(NativeGraphicsInstance instance) =>
        instance.Tile is { Drawn: false } && instance.ProgramRevision > 0 && instance.Visibility is not ("hidden" or "building-out") && !IsHeld(instance);

    /// <summary>What a toggle treats as up: on Program or held, and for a Tile names row also armed (a press hides it).</summary>
    public IReadOnlyList<GraphicsStripItem> ToggleUp(string rowId) =>
        Row(rowId) is { Kind: GraphicsPlaylistRow.TileNames } ? RowUp(rowId).Concat(Strip.Armed.Where(i => i.RowId == rowId)).DistinctBy(i => i.InstanceId).ToArray() : RowUp(rowId);

    /// <summary>True when the row's group is armed (Companion/OSC flag <c>armed</c>): a plate is armed and none is drawn.</summary>
    public static bool RowArmed(GraphicsStripState strip, string rowId) =>
        strip.Armed.Any(i => i.RowId == rowId) && !strip.OnProgram.Any(i => i.RowId == rowId);

    public IReadOnlyList<GraphicsTileNamePlate> PlatesOf(string rowId) => _tileByRow.TryGetValue(rowId, out var entry) ? entry.Plates : [];

    // ---- who ---------------------------------------------------------------------------
    /// <summary>The routed people now (the view model's candidates). Resolves every Tile names row's plates with its hidden people.</summary>
    public void ObserveTileNames(IReadOnlyList<GraphicsTileNameCandidate> candidates)
    {
        _tileCandidates = candidates;
        RecomputeTilePlates();
        Changed?.Invoke(this, EventArgs.Empty);
    }

    private void RecomputeTilePlates()
    {
        var rows = Playlist.Where(IsTileNamesRow).ToArray();
        foreach (var gone in _tileByRow.Keys.Where(k => rows.All(r => r.Id != k)).ToArray()) { _tileByRow.Remove(gone); _tileExtraSkips.Remove(gone); }
        foreach (var row in rows) _tileByRow[row.Id] = GraphicsTileNames.Resolve(_tileCandidates, row.HiddenSourceIds ?? []);
        PublishTileSkips(rows);
    }

    private void PublishTileSkips(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var first = rows.FirstOrDefault();
        TilePlates = first is null ? [] : PlatesOf(first.Id);
        TileSkipped = first is null ? [] : [.. (_tileByRow.TryGetValue(first.Id, out var e) ? e.Skipped : []), .. _tileExtraSkips.GetValueOrDefault(first.Id) ?? []];
    }

    // ---- Show / Hide / Cue / toggle ------------------------------------------------------
    private string[] TileIds(string rowId) => [InstanceIdFor(rowId, ""), .. PlatesOf(rowId).Select(p => InstanceIdFor(rowId, p.SourceId))];

    /// <summary>Show: Ensure every plate (creating the missing ones), then ONE <c>graphics.group.trigger show</c>. Nobody named is a plain refusal.</summary>
    public Task<NativeGraphicsOperationResult> ShowTileNamesAsync(string rowId, CancellationToken cancellation = default) =>
        TrackShow(InstanceIdFor(rowId, ""), () => Run(() => ShowTileNames(rowId, cancellation), TileIds(rowId)));

    /// <summary>Hide: one <c>graphics.group.trigger hide</c>. Each plate plays its own pack exit.</summary>
    public Task<NativeGraphicsOperationResult> HideTileNamesAsync(string rowId, CancellationToken cancellation = default) =>
        Run(() => HideTileNames(rowId, cancellation), TileIds(rowId));

    /// <summary>Cue: Ensure, then <c>graphics.instance.cue</c> per plate (rideTake), so one Take carries the plates.</summary>
    public Task<NativeGraphicsOperationResult> CueTileNamesAsync(string rowId, CancellationToken cancellation = default) =>
        Run(() => CueTileNames(rowId, cancellation), TileIds(rowId));

    /// <summary>The toggle (F-key, graphics.row.toggle, the row menu): up = on Program, held or armed, then Hide; else Show (ruling 5).
    /// <paramref name="direction"/> is a menu item's labelled direction: a row that changed since the label was drawn does nothing.</summary>
    public async Task<NativeGraphicsOperationResult> ToggleTileNamesAsync(string rowId, string? direction = null, CancellationToken cancellation = default)
    {
        var pending = ShowsPending(rowId);
        var hide = pending.Count > 0 || ToggleUp(rowId).Count > 0;
        if (direction is "show" or "hide" && hide != (direction == "hide")) return new() { Accepted = true, Reason = hide ? "Tile names are already up." : "Tile names are not up." };
        if (pending.Count > 0) return await HideAfterShowAsync(rowId, pending, cancellation);
        return hide ? await HideTileNamesAsync(rowId, cancellation) : await ShowTileNamesAsync(rowId, cancellation);
    }

    private GraphicsPlaylistRow? TileRow(string rowId) => Row(rowId) is { Kind: GraphicsPlaylistRow.TileNames } row ? row : null;

    private async Task<NativeGraphicsOperationResult> ShowTileNames(string rowId, CancellationToken cancellation)
    {
        await _library.LoadAsync();
        if (TileRow(rowId) is not { } row) return Refuse("That playlist row is not a Tile names row.");
        if (PlatesOf(rowId).Count == 0) return Refuse(NobodyNamedReason);
        var ready = await EnsurePlates(row, cancellation);
        if (ready.Ready == 0) return ready.Failure ?? Refuse(NobodyNamedReason);
        var state = Available(); _epoch = state.CoreEpoch;
        var sent = await Send("graphics.group.trigger", new() { ["slotGroup"] = rowId, ["action"] = "show" }, cancellation);
        if (!sent.Accepted) return sent;
        lock (_showsInFlight) foreach (var id in PlatesOf(rowId).Select(p => InstanceIdFor(rowId, p.SourceId))) _showsAwaitingProgram[id] = (_utcNow(), _epoch);
        var note = TileSkipped.Count(s => s.Reason == NoRoomCode) is var noRoom and > 0 ? $" {noRoom} could not be shown: {TileSkipText(NoRoomCode)}." : "";
        return sent with { Reason = $"Tile names shown for {Plural(ready.Ready)}.{note}" };
        static string Plural(int n) => n == 1 ? "1 person" : n + " people";
    }

    private async Task<NativeGraphicsOperationResult> HideTileNames(string rowId, CancellationToken cancellation)
    {
        if (TileRow(rowId) is null) return Refuse("That playlist row is not a Tile names row.");
        var state = Available(); _epoch = state.CoreEpoch;
        lock (_showsInFlight) foreach (var id in TileIds(rowId)) _showsAwaitingProgram.Remove(id);
        var sent = await Send("graphics.group.trigger", new() { ["slotGroup"] = rowId, ["action"] = "hide" }, cancellation);
        if (!sent.Accepted && sent.Reason == "graphics-group-empty") return new() { Accepted = true, Reason = "Tile names are not up." };
        return sent.Accepted ? sent with { Reason = "Tile names hidden." } : sent;
    }

    private async Task<NativeGraphicsOperationResult> CueTileNames(string rowId, CancellationToken cancellation)
    {
        await _library.LoadAsync();
        if (TileRow(rowId) is not { } row) return Refuse("That playlist row is not a Tile names row.");
        if (PlatesOf(rowId).Count == 0) return Refuse(NobodyNamedReason);
        NativeGraphicsOperationResult last = Refuse(NobodyNamedReason); var cued = 0;
        foreach (var plate in PlatesOf(rowId).ToArray()) {
            last = await Cue(GraphicsTileNames.Entry(row, plate), cancellation);
            if (!last.Accepted) return last;
            cued++;
        }
        return last with { Reason = cued == 1 ? "1 name plate cued; it rides the next Take." : $"{cued} name plates cued; they ride the next Take." };
    }

    /// <summary>Ensure each plate within the core's instance cap: as many as fit, each person left out gets an honest reason. A plate that
    /// already exists needs no room. Returns how many are ready and the first refusal (for the case where none is).</summary>
    private async Task<(int Ready, NativeGraphicsOperationResult? Failure)> EnsurePlates(GraphicsPlaylistRow row, CancellationToken cancellation)
    {
        var skips = new List<GraphicsTileNameSkip>(); NativeGraphicsOperationResult? failure = null; var ready = 0;
        var state = Available(); var free = CoreInstanceCap - state.Instances.Count;
        foreach (var plate in PlatesOf(row.Id).ToArray()) {
            var id = InstanceIdFor(row.Id, plate.SourceId);
            if (state.Instances.All(i => i.InstanceId != id)) {
                if (free <= 0) { skips.Add(new(plate.SourceId, NoRoomCode)); continue; }
                free--;
            }
            var result = await Ensure(GraphicsTileNames.Entry(row, plate), cancellation);
            if (!result.Accepted) { skips.Add(new(plate.SourceId, result.Reason == "instance-capacity" ? NoRoomCode : result.Reason)); failure ??= result; continue; }
            ready++;
        }
        _tileExtraSkips[row.Id] = skips; PublishTileSkips(Playlist.Where(IsTileNamesRow).ToArray());
        return (ready, failure);
    }

    // ---- who changed: roster and names ---------------------------------------------------
    /// <summary>Keep plates in step with the roster and the names, serialized by the playout gate (never on the press path). Joiners while
    /// the group is up are shown alone; a rename of a drawn plate becomes a draft (the row turns amber), of an armed plate goes to
    /// Program guarded by <c>whileUndrawn</c>; a person who left is removed once their plate is not presented; a hidden person's plate
    /// is hidden with its own exit.</summary>
    public async Task SyncTileNamesAsync(CancellationToken cancellation = default)
    {
        if (Playlist.All(r => !IsTileNamesRow(r)) || _observe() is not { CoreEpoch.Length: > 0 }) return;
        await _gate.WaitAsync(cancellation).ConfigureAwait(false);
        var changed = false;
        try {
            foreach (var row in Playlist.Where(IsTileNamesRow).ToArray())
                changed |= await SyncRow(row, cancellation);
        }
        catch (InvalidOperationException ex) { Status = ex.Message; changed = true; }
        catch (OperationCanceledException) { }
        finally { _gate.Release(); }
        Observe(_observe());
        if (changed) Changed?.Invoke(this, EventArgs.Empty);
    }

    private async Task<bool> SyncRow(GraphicsPlaylistRow row, CancellationToken cancellation)
    {
        await _library.LoadAsync();
        RecomputeTilePlates();
        var state = Available(); var epoch = _epoch = state.CoreEpoch; var changed = false;
        var prefix = InstancePrefix + row.Id + "-";
        NativeGraphicsInstance[] Mine(NativeGraphicsState s) => [.. s.Instances.Where(i => i.Tile is not null && i.InstanceId.StartsWith(prefix, StringComparison.Ordinal))];
        var mine = Mine(state);
        var groupUp = mine.Any(i => IsPresented(i) || IsArmed(i)) || ShowsPending(row.Id).Count > 0;
        var plates = PlatesOf(row.Id).ToArray(); var skips = new List<GraphicsTileNameSkip>();
        var free = CoreInstanceCap - state.Instances.Count;
        foreach (var plate in plates) {
            var id = InstanceIdFor(row.Id, plate.SourceId); var entry = GraphicsTileNames.Entry(row, plate);
            var existing = mine.FirstOrDefault(i => i.InstanceId == id);
            if (existing is null) {
                if (free <= 0) { skips.Add(new(plate.SourceId, NoRoomCode)); continue; }
                free--;
            }
            else if (IsArmed(existing) && ProgramTextDiffers(existing, plate)) {
                // Ruling 6: an undrawn plate takes the rename straight to Program; the core refuses once it is drawn.
                var wanted = PlateFields(plate, existing);
                var guarded = await Send("graphics.instance.update", new() { ["instanceId"] = id, ["expectedRevision"] = existing.Revision, ["target"] = "program",
                    ["whileUndrawn"] = true, ["fields"] = JsonSerializer.SerializeToElement(wanted, Json) }, cancellation);
                if (guarded.Accepted) { changed = true; if (guarded.CurrentRevision > 0 && Installed(row, existing, state) is { } installed) RecordAired(epoch, id, guarded.CurrentRevision, RowFields(row, entry, installed)); continue; }
                // graphics-plate-drawn (or any refusal): the draft path, the row turns amber and waits for Update.
            }
            var before = existing?.Revision ?? 0;
            var result = await Ensure(entry, cancellation);
            if (!result.Accepted) { skips.Add(new(plate.SourceId, result.Reason == "instance-capacity" ? NoRoomCode : result.Reason)); continue; }
            changed |= result.CurrentRevision != before || existing is null;
            var current = Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id) ?? existing;
            // A new plate, or a person un-hidden, while the group is up: shown alone (no group trigger, the others are untouched).
            if (groupUp && current is not null && current.Visibility == "hidden" && !current.ShowPending && !IsArmed(current) && !IsPresented(current) && !ShowsPending(row.Id).Contains(id)) {
                var shown = await Send("graphics.instance.trigger", new() { ["instanceId"] = id, ["expectedRevision"] = current.Revision, ["action"] = "show" }, cancellation);
                if (shown.Accepted) { lock (_showsInFlight) _showsAwaitingProgram[id] = (_utcNow(), epoch); changed = true; }
            }
        }
        // People no longer plates: left, unassigned, hidden or renamed to nothing.
        var hiddenIds = (row.HiddenSourceIds ?? []).ToHashSet(StringComparer.Ordinal);
        foreach (var leaver in Mine(Current(epoch)).Where(i => plates.All(p => InstanceIdFor(row.Id, p.SourceId) != i.InstanceId))) {
            var source = leaver.Binding?.SourceId ?? "";
            if ((IsPresented(leaver) || IsArmed(leaver)) && hiddenIds.Contains(source)) {
                var hidden = await Send("graphics.instance.trigger", new() { ["instanceId"] = leaver.InstanceId, ["expectedRevision"] = leaver.Revision, ["action"] = "hide" }, cancellation);
                changed |= hidden.Accepted;
            }
            else if (!IsPresented(leaver) && !IsArmed(leaver) && !leaver.ShowPending && leaver.Visibility != "building-out") {
                var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = leaver.InstanceId, ["expectedRevision"] = leaver.Revision }, cancellation);
                changed |= removed.Accepted;
            }
            // Presented otherwise (their tile is still drawn, or fading): left to the core, removed after the group's next Hide.
        }
        _tileExtraSkips[row.Id] = skips; PublishTileSkips(Playlist.Where(IsTileNamesRow).ToArray());
        return changed;
    }

    /// <summary>The fields a plate's template carries: the name, and the title only on the full template.</summary>
    private static Dictionary<string, JsonElement> PlateFields(GraphicsTileNamePlate plate, NativeGraphicsInstance instance)
    {
        var fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["name"] = JsonSerializer.SerializeToElement(plate.Name) };
        if (plate.HasTitle && !instance.TemplateId.EndsWith("-compact", StringComparison.Ordinal)) fields["title"] = JsonSerializer.SerializeToElement(plate.Title);
        return fields;
    }

    private static bool ProgramTextDiffers(NativeGraphicsInstance instance, GraphicsTileNamePlate plate)
    {
        if (instance.ProgramFields is not { } program) return false;
        var onAir = FieldMap(program);
        return PlateFields(plate, instance).Any(p => !(onAir.TryGetValue(p.Key, out var value) && JsonElement.DeepEquals(value, p.Value)));
    }

    private static NativeGraphicsTemplate? Installed(GraphicsPlaylistRow row, NativeGraphicsInstance instance, NativeGraphicsState state) =>
        IsTileNamesRow(row) ? state.Templates.FirstOrDefault(t => t.TemplateId == instance.TemplateId && t.TemplateVersion == instance.TemplateVersion) : Installed(row, state);
}
