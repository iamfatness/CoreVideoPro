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
    public const string NoRoomCode = "no-room", VideoOffCode = "video-off";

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
        GraphicsTileNames.SelfView => "your own video never gets a tile name",
        "hidden" => "tile name hidden",
        "over-limit" => "more than " + GraphicsTileNames.MaxPlates + " people",
        NoRoomCode => "not enough room for more tile names",
        VideoOffCode => "its video is off, so it has no tile to name yet",
        _ => reason,
    };

    public static bool IsTileNamesRow(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.TileNames;

    private const string NobodyNamedNote = "nobody is named yet";
    public const string NotATileNamesRow = "That playlist row is not a Tile names row.";
    public const string NameLengthRefusal = "Name must be 1–128 characters.";

    /// <summary>Fix name (control API, unauthenticated): null when <paramref name="name"/> is 1-128 characters after trimming and the
    /// source is on this show, else the refusal. Pure: it touches no file and no state.</summary>
    public static string? FixNameRefusal(string sourceId, string name, Func<string, bool> sourceKnown)
    {
        if (name is null || name.Trim().Length is 0 or > 128) return NameLengthRefusal;
        if (sourceId is not { Length: > 0 and <= 128 } || !sourceKnown(sourceId)) return $"No source {sourceId} on this show.";
        return null;
    }

    /// <summary>Per-person show/hide (control API): the rows with the Tile names row's <c>HiddenSourceIds</c> edited. Rows are null when the
    /// row's list empties (it is stored as absent); a row that is not a Tile names row is refused. A hidden person keeps no plate.</summary>
    public static (IReadOnlyList<GraphicsPlaylistRow>? Rows, string? Refusal) WithPersonShown(IReadOnlyList<GraphicsPlaylistRow> rows, string rowId, string sourceId, bool shown)
    {
        if (rows.FirstOrDefault(r => r.Id == rowId) is not { Kind: GraphicsPlaylistRow.TileNames } row) return (null, NotATileNamesRow);
        if (sourceId is not { Length: > 0 and <= 128 }) return (null, $"No source {sourceId} on this show.");
        var edited = shown ? row.WithoutHiddenSource(sourceId) : row.WithHiddenSource(sourceId);
        return ([.. rows.Select(r => r.Id == rowId ? edited : r)], null);
    }

    /// <summary>Stage a layout's Tile names row: one entry per person who can have a plate now. People who cannot (video off, no room) are
    /// left out with an honest note; nobody named is a note too. No side effect: the core is only read.</summary>
    private void StageTilePlates(GraphicsPlaylistRow row, List<GraphicsPlaylistEntry> entries, List<string> notes, ref NativeGraphicsState? state, ref int free)
    {
        var plates = PlatesOf(row.Id);
        if (plates.Count == 0) { notes.Add(NobodyNamedNote); return; }
        if (state is null) { state = Available(); free = CoreInstanceCap - state.Instances.Count; }
        var skipped = new List<string>();
        foreach (var plate in plates) {
            if (NotStageable(state, plate, InstanceIdFor(row.Id, plate.SourceId), ref free) is { } why) { skipped.Add($"{(plate.Name.Length > 0 ? plate.Name : plate.SourceId)} ({TileSkipText(why)})"); continue; }
            entries.Add(GraphicsTileNames.Entry(row, plate));
        }
        if (skipped.Count > 0) notes.Add("skipped " + string.Join(", ", skipped));
    }

    private static string TileNote(IReadOnlyList<string> notes) => notes.Count == 0 ? "" : " Tile names: " + string.Join("; ", notes) + ".";

    /// <summary>Armed (ruling 5): the group is up but this plate's tile is not drawn (the person is not on screen as a multi-up tile or a solo shot, a stalled camera, a Lower third names them).
    /// A plate with a Program revision that is not held and not on its way out. Never counts for tally.</summary>
    public static bool IsArmed(NativeGraphicsInstance instance) =>
        instance.Tile is { Drawn: false } && instance.ProgramRevision > 0 && instance.Visibility is not ("hidden" or "exiting") && !IsHeld(instance);

    /// <summary>What a toggle treats as up: on Program or held, and for a Tile names row also armed (a press hides it).</summary>
    public IReadOnlyList<GraphicsStripItem> ToggleUp(string rowId) =>
        Row(rowId) is { Kind: GraphicsPlaylistRow.TileNames } ? RowUp(rowId).Concat(Strip.Armed.Where(i => i.RowId == rowId)).Where(i => i.Visibility != "exiting").DistinctBy(i => i.InstanceId).ToArray() : RowUp(rowId);

    /// <summary>True when the row's group is armed (Companion/OSC flag <c>armed</c>): a plate is armed and none is drawn.</summary>
    public static bool RowArmed(GraphicsStripState strip, string rowId) =>
        strip.Armed.Any(i => i.RowId == rowId) && !strip.OnProgram.Any(i => i.RowId == rowId);

    /// <summary>The people list of a Tile names row (rail expander and Manage): every routed person in slot order with origin, junk flags, the
    /// core's tile state of their plate and, for a person with no plate, why. Read from what the shell last observed; cheap, no I/O.</summary>
    public IReadOnlyList<GraphicsTilePerson> TilePeople(string rowId)
    {
        if (TileRow(rowId) is not { } row) return [];
        Dictionary<string, string> staging;
        lock (_tileLock) staging = (_tileExtraSkips.GetValueOrDefault(rowId) ?? []).GroupBy(s => s.SourceId, StringComparer.Ordinal).ToDictionary(g => g.Key, g => g.First().Reason, StringComparer.Ordinal);
        var state = Observed();
        string TileState(string sourceId) => state?.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(rowId, sourceId))?.Tile?.State ?? "";
        // S10: what a plate steps aside for, by that graphic's row name (else its label, else its id).
        string Aside(string sourceId)
        {
            var aside = state?.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(rowId, sourceId))?.Tile?.AsideFor ?? "";
            if (aside.Length == 0) return "";
            if (RowOf(aside) is { } other) return other.Name;
            return state?.Instances.FirstOrDefault(i => i.InstanceId == aside) is { Label.Length: > 0 } labelled ? labelled.Label : aside;
        }
        var people = GraphicsTileNames.People(_tileCandidates, row.HiddenSourceIds ?? [], staging, TileState, Aside, TileRecency);
        // Review fix round 2: a person whose new title waits for the next Show says so on their line.
        var waiting = TitlesWaitingForShow(rowId).Select(p => p.SourceId).ToHashSet(StringComparer.Ordinal);
        return waiting.Count == 0 ? people : [.. people.Select(p => waiting.Contains(p.SourceId) ? p with { PendingText = GraphicsOperateWords.TitleWaitsForShow } : p)];
    }

    /// <summary>Ruling 12: does Program route a screen capture named like a Zoom window? Set by the shell (it knows the routes); null = never warn.
    /// Asked on a successful Tile names Show until it has warned once this session.</summary>
    public Func<bool>? ProgramShowsZoomWindow { get; set; }
    private bool _burnedInWarned;

    /// <summary>The one-time burned-in names notice, through the P1 refusal path (row line, rail footer, 6 s). It changes nothing.</summary>
    private void WarnBurnedInNames(string rowId)
    {
        if (_burnedInWarned || ProgramShowsZoomWindow is not { } check) return;
        bool shows; try { shows = check(); } catch (Exception ex) when (ex is not OutOfMemoryException) { return; }
        if (!shows) return;
        _burnedInWarned = true;
        bool changed; lock (_refusals) changed = SetRefusal(rowId, GraphicsOperateWords.BurnedInZoomNames);
        if (changed) RefusalChanged?.Invoke(rowId);
    }

    /// <summary>True for a "Tile names: ..." status that no longer describes the people: nobody-named once any row has a plate, or a
    /// none-could-be-shown reason once no person is skipped.</summary>
    private bool TileStatusStale(string status)
    {
        if (!status.StartsWith("Tile names:", StringComparison.Ordinal)) return false;
        if (status == NobodyNamedReason) { lock (_tileLock) return _tileByRow.Values.Any(e => e.Plates.Count > 0); }
        if (!status.Contains("video off", StringComparison.Ordinal) && !status.Contains("not enough room", StringComparison.Ordinal) && !status.StartsWith("Tile names: none could be shown", StringComparison.Ordinal)) return false;
        lock (_tileLock) return _tileExtraSkips.Values.All(l => l.Count == 0);
    }

    public IReadOnlyList<GraphicsTileNamePlate> PlatesOf(string rowId) { lock (_tileLock) return _tileByRow.TryGetValue(rowId, out var entry) ? entry.Plates : []; }

    /// <summary>S15: when each person's plate was last drawn on Program (a snapshot sequence; larger = more recent). Past the 16-plate cap the
    /// least recently visible person gives up their pre-created plate first.</summary>
    private readonly Dictionary<string, long> _tileLastVisible = new(StringComparer.Ordinal);
    private long _tileVisibleTick;
    private long TileRecency(string sourceId) { lock (_tileLastVisible) return _tileLastVisible.GetValueOrDefault(sourceId); }

    /// <summary>Called from every snapshot: stamps each person whose plate is drawn now.</summary>
    private void ObserveTileVisibility(NativeGraphicsState state)
    {
        lock (_tileLastVisible)
        {
            _tileVisibleTick++;
            foreach (var instance in state.Instances)
                if (instance.Tile is { Drawn: true } && instance.Binding?.SourceId is { Length: > 0 } source) _tileLastVisible[source] = _tileVisibleTick;
        }
    }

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
        lock (_tileLock) {
            foreach (var gone in _tileByRow.Keys.Where(k => rows.All(r => r.Id != k)).ToArray()) { _tileByRow.Remove(gone); _tileExtraSkips.Remove(gone); }
            foreach (var row in rows) _tileByRow[row.Id] = GraphicsTileNames.Resolve(_tileCandidates, row.HiddenSourceIds ?? [], TileRecency);
        }
        PublishTileSkips(rows);
    }

    private void PublishTileSkips(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var first = rows.FirstOrDefault();
        TilePlates = first is null ? [] : PlatesOf(first.Id);
        lock (_tileLock) TileSkipped = first is null ? [] : [.. (_tileByRow.TryGetValue(first.Id, out var e) ? e.Skipped : []), .. _tileExtraSkips.GetValueOrDefault(first.Id) ?? []];
    }

    // ---- Show / Hide / Cue / toggle ------------------------------------------------------
    private string[] TileIds(string rowId) => [InstanceIdFor(rowId, ""), .. PlatesOf(rowId).Select(p => InstanceIdFor(rowId, p.SourceId))];

    /// <summary>Show: Ensure every plate (creating the missing ones), then ONE <c>graphics.group.trigger show</c>. Nobody named is a plain refusal.</summary>
    public async Task<NativeGraphicsOperationResult> ShowTileNamesAsync(string rowId, CancellationToken cancellation = default)
    {
        var result = await TrackShow(InstanceIdFor(rowId, ""), () => Run(() => ShowTileNames(rowId, cancellation), TileIds(rowId)));
        if (result.Accepted) WarnBurnedInNames(rowId);
        return result;
    }

    /// <summary>Owner defect 2026-12-02 (coordinator ruling 2): an operator's change to "Participant names" (the Tile names row's scene
    /// ties) for the scene on Program takes effect at once. Null when the change does not alter whether a cut into
    /// <paramref name="programSceneId"/> enters the row (every other scene keeps the core's "enter at cut" rule). Otherwise the new ties (and
    /// any plates the row now needs) reach the core first (<see cref="ArmTiedRowsAsync"/>), then ONE <c>graphics.group.trigger follow</c> has
    /// the core apply them to Program now by the cut's own rules: plates enter unless the operator's Hide holds them down, or leave with their
    /// own exit. Never called for the solo names upgrade (not an operator change).</summary>
    public async Task<NativeGraphicsOperationResult?> ApplyTileNamesTiesToProgramAsync(GraphicsPlaylistRow? before, GraphicsPlaylistRow? after, string? programSceneId,
        CancellationToken cancellation = default)
    {
        if (string.IsNullOrEmpty(programSceneId) || after is not { Kind: GraphicsPlaylistRow.TileNames } row) return null;
        var on = GraphicsSceneTieRules.EntersOn(after, programSceneId);
        if (GraphicsSceneTieRules.EntersOn(before, programSceneId) == on) return null;
        var armed = await ArmTiedRowsAsync(cancellation);
        var followed = await Run(async () =>
        {
            _epoch = Available().CoreEpoch;
            return await Send("graphics.group.trigger", new() { ["slotGroup"] = row.Id, ["action"] = "follow" }, cancellation);
        }, TileIds(row.Id));
        if (!followed.Accepted) return followed with { Reason = "Program did not follow the change at once (" + GraphicsCoreReasons.Describe(followed.Reason) + "); it applies at the next cut." };
        var note = armed.Accepted ? "" : " Some names could not be made ready: " + armed.Reason;
        return followed with { Reason = (on ? "Participant names are enabled on Program." : "Names leave Program now.") + note };
    }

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

    /// <summary>P4 Task 10 (round 2): the operator's Show (Program) or Cue (Preview) of a Tile names row first turns off the old per-tile name
    /// line of the scene it lands on, and has it sent to the core, so the line and the plates are never up together. Returns null when done or
    /// nothing to do, else the reason it could not (the Show or Cue is then refused and nothing is triggered).</summary>
    public Func<string, bool, CancellationToken, Task<string?>>? RetireLegacyNameLine { get; set; }

    private GraphicsPlaylistRow? TileRow(string rowId) => Row(rowId) is { Kind: GraphicsPlaylistRow.TileNames } row ? row : null;

    private async Task<NativeGraphicsOperationResult> ShowTileNames(string rowId, CancellationToken cancellation)
    {
        await _library.LoadAsync();
        if (TileRow(rowId) is not { } row) return Refuse("That playlist row is not a Tile names row.");
        if (PlatesOf(rowId).Count == 0) return Refuse(NobodyNamedReason);
        var ready = await EnsurePlates(row, cancellation);
        if (ready.Ready == 0) return ready.Failure ?? Refuse(NoneStageableReason(ready.Skips));
        if (RetireLegacyNameLine is { } retire && await retire(rowId, true, cancellation) is { } retireFailure) return Refuse(retireFailure);
        // The group trigger shows every instance of the group, so nobody who must not air may still be in it: a person whose tile name is
        // hidden (or who left) is hidden or removed first, under this same gate, before the trigger. A second pass removes the plates the
        // first one only hid (an undrawn plate has no exit to wait for).
        await SweepLeavers(rowId, cancellation); await SweepLeavers(rowId, cancellation);
        var state = Available(); _epoch = state.CoreEpoch;
        _tileGroupDown.Remove(rowId); // an explicit Show: the group's intent is up again
        SupersedeOwedHold(rowId, shown: true); // no respawn re-assert may land after this Show (fix round 3, review I2)
        // A hidden person's plate (or a leaver's) that is still in the core, even one finishing its exit, is never presented by the Show:
        // the core's group Show re-presents every member it is not told to leave alone.
        var show = new Dictionary<string, object?> { ["slotGroup"] = rowId, ["action"] = "show" };
        if (ExcludedFromShow(row, state) is { Length: > 0 } excluded) show["excludeIds"] = excluded;
        var sent = await Send("graphics.group.trigger", show, cancellation);
        if (!sent.Accepted) return sent;
        lock (_showsInFlight) foreach (var id in PlatesOf(rowId).Select(p => InstanceIdFor(rowId, p.SourceId))) _showsAwaitingProgram[id] = (_utcNow(), _epoch);
        var note = TileSkipped.Count(s => s.Reason == NoRoomCode) is var noRoom and > 0 ? $" {noRoom} could not be shown: {TileSkipText(NoRoomCode)}." : "";
        return sent with { Reason = $"Tile names shown for {Plural(ready.Ready)}.{note}" };
        static string Plural(int n) => n == 1 ? "1 person" : n + " people";
    }

    /// <summary>The plate ids a group Show must leave alone: every plate of this row in the core that is not a current plate (hidden people,
    /// people who left). Bounded by the core's instance cap.</summary>
    private string[] ExcludedFromShow(GraphicsPlaylistRow row, NativeGraphicsState state)
    {
        var current = PlatesOf(row.Id).Select(p => InstanceIdFor(row.Id, p.SourceId)).ToHashSet(StringComparer.Ordinal);
        return [.. PlatesInCore(state, row.Id).Select(i => i.InstanceId).Where(id => !current.Contains(id)).Order(StringComparer.Ordinal).Take(CoreInstanceCap)];
    }

    /// <summary>The true reason nothing could be staged: every person skipped for room, every one for video, or a mix.</summary>
    private static string NoneStageableReason(IReadOnlyList<GraphicsTileNameSkip> skips)
    {
        var reasons = skips.Select(s => s.Reason).Distinct(StringComparer.Ordinal).ToArray();
        if (reasons.Length == 0) return NobodyNamedReason;
        if (reasons.Length == 1) return reasons[0] == VideoOffCode ? "Tile names: the named people have their video off, so there is no tile to name yet." : "Tile names: " + TileSkipText(reasons[0]) + ".";
        return "Tile names: none could be shown (" + string.Join("; ", reasons.Select(TileSkipText)) + ").";
    }

    private async Task<NativeGraphicsOperationResult> HideTileNames(string rowId, CancellationToken cancellation)
    {
        if (TileRow(rowId) is null) return Refuse("That playlist row is not a Tile names row.");
        var state = Available(); _epoch = state.CoreEpoch;
        lock (_showsInFlight) foreach (var id in TileIds(rowId)) _showsAwaitingProgram.Remove(id);
        SupersedeOwedHold(rowId, shown: false); // the operator's own Hide sets the hold on this core
        var sent = await Send("graphics.group.trigger", new() { ["slotGroup"] = rowId, ["action"] = "hide" }, cancellation);
        if (!sent.Accepted && sent.Reason == "graphics-group-empty") return new() { Accepted = true, Reason = "Tile names are not up." };
        if (sent.Accepted) _tileGroupDown.Add(rowId); // down until the next explicit Show: a joiner during or after the exit is never shown
        return sent.Accepted ? sent with { Reason = "Tile names hidden." } : sent with { Reason = GraphicsCoreReasons.Describe(sent.Reason) };
    }

    private async Task<NativeGraphicsOperationResult> CueTileNames(string rowId, CancellationToken cancellation)
    {
        await _library.LoadAsync();
        if (TileRow(rowId) is not { } row) return Refuse("That playlist row is not a Tile names row.");
        if (PlatesOf(rowId).Count == 0) return Refuse(NobodyNamedReason);
        if (RetireLegacyNameLine is { } retire && await retire(rowId, false, cancellation) is { } retireFailure) return Refuse(retireFailure);
        // Per person, like Show: cue everyone who can be cued, skip the rest with their own reasons, never stop half way.
        var skips = new List<GraphicsTileNameSkip>(); NativeGraphicsOperationResult? failure = null; var cued = 0; NativeGraphicsOperationResult last = Refuse(NobodyNamedReason);
        var state = Available(); var free = CoreInstanceCap - state.Instances.Count;
        foreach (var plate in PlatesOf(rowId).ToArray()) {
            if (NotStageable(state, plate, InstanceIdFor(rowId, plate.SourceId), ref free) is { } why) { skips.Add(new(plate.SourceId, why)); continue; }
            var result = await Cue(GraphicsTileNames.Entry(row, plate), cancellation);
            if (!result.Accepted) { skips.Add(new(plate.SourceId, IsCapacity(result) ? NoRoomCode : result.Reason)); failure ??= result; continue; }
            last = result; cued++;
        }
        lock (_tileLock) _tileExtraSkips[rowId] = skips; PublishTileSkips(Playlist.Where(IsTileNamesRow).ToArray());
        if (cued == 0) return failure ?? Refuse(NoneStageableReason(skips));
        var names = PlatesOf(rowId).ToDictionary(p => p.SourceId, p => p.Name, StringComparer.Ordinal);
        var skipped = skips.Count == 0 ? "" : $"; {skips.Count} skipped: " + string.Join(", ", skips.Select(s => $"{(names.GetValueOrDefault(s.SourceId) is { Length: > 0 } n ? n : s.SourceId)} ({TileSkipText(s.Reason)})"));
        return last with { Reason = (cued == 1 ? "Cued 1 tile name" : $"Cued {cued} tile names") + skipped + (skips.Count == 0 ? "; they ride the next Take." : ".") };
    }

    /// <summary>Ensure each plate within the core's instance cap: as many as fit, each person left out gets an honest reason. A plate that
    /// already exists needs no room. Returns how many are ready, the skips and the first refusal (for the case where none is).</summary>
    private async Task<(int Ready, IReadOnlyList<GraphicsTileNameSkip> Skips, NativeGraphicsOperationResult? Failure)> EnsurePlates(GraphicsPlaylistRow row, CancellationToken cancellation)
    {
        var skips = new List<GraphicsTileNameSkip>(); NativeGraphicsOperationResult? failure = null; var ready = 0;
        var state = Available(); var free = CoreInstanceCap - state.Instances.Count;
        foreach (var plate in PlatesOf(row.Id).ToArray()) {
            if (NotStageable(state, plate, InstanceIdFor(row.Id, plate.SourceId), ref free) is { } why) { skips.Add(new(plate.SourceId, why)); continue; }
            var result = await Ensure(GraphicsTileNames.Entry(row, plate), cancellation);
            if (!result.Accepted) { skips.Add(new(plate.SourceId, IsCapacity(result) ? NoRoomCode : result.Reason)); failure ??= result; continue; }
            ready++;
        }
        lock (_tileLock) _tileExtraSkips[row.Id] = skips; PublishTileSkips(Playlist.Where(IsTileNamesRow).ToArray());
        return (ready, skips, failure);
    }

    // ---- who changed: roster and names ---------------------------------------------------
    /// <summary>Passes the background sync has run (coalesced: a burst of roster changes is one running pass plus at most one more).</summary>
    public int TileSyncPasses { get; private set; }
    private readonly object _syncLock = new();
    private bool _syncRunning, _syncDirty;
    private TaskCompletionSource? _syncDone;
    private readonly HashSet<string> _tileGroupDown = new(StringComparer.Ordinal);
    private readonly object _tileLock = new();
    /// <summary>The Program and Preview scene ids (set by the view model). Used only for an "All except" row (in use while a current scene
    /// is not excepted); an "Only in" row is in use whatever these are (final review I2).</summary>
    public Func<IReadOnlyCollection<string>>? CurrentSceneIds { get; set; }

    /// <summary>Keep plates in step with the roster and the names. Coalesced: one running pass and at most one pending (latest state wins).
    /// The pass runs on the caller's context (no thread hop: it raises UI events) and takes the playout gate one step at a time (one
    /// plate, or one sweep), so an operator Show or Hide waits at most for the step in flight, never for queued passes. Joiners while the
    /// group is up are shown alone; a rename of a drawn plate becomes a draft (the row turns amber), of an armed plate goes to Program
    /// guarded by <c>whileUndrawn</c>; a person who left is removed once their plate is not presented; a hidden person's plate is
    /// hidden with its own exit; a row not in use holds no hidden plates; a deleted row's plates are removed.</summary>
    public Task SyncTileNamesAsync(CancellationToken cancellation = default)
    {
        TaskCompletionSource done;
        lock (_syncLock) {
            _syncDirty = true;
            if (_syncRunning) return _syncDone!.Task;
            _syncRunning = true; done = _syncDone = new(TaskCreationOptions.RunContinuationsAsynchronously);
        }
        _ = SyncLoop(done, cancellation);
        return done.Task;
    }

    private async Task SyncLoop(TaskCompletionSource done, CancellationToken cancellation)
    {
        try {
            while (true) {
                lock (_syncLock) { if (!_syncDirty) { _syncRunning = false; break; } _syncDirty = false; }
                TileSyncPasses++;
                await SyncPass(cancellation);
                lock (_syncLock) _lastTileSyncFailure = ""; // a pass that completes ends the failure run
            }
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) {
            // Loud failure (never swallowed silently): logged, and the next snapshot tries again (not only the next roster change).
            lock (_syncLock) { _syncRunning = false; _tileSyncRetry = true; }
            ReportTileSyncFailure(ex);
        }
        finally { done.TrySetResult(); }
    }

    /// <summary>Where a failed Tile names sync is reported (default: the shell's diagnostic log). Settable for tests.</summary>
    public Action<Exception> TileSyncFailureLog { get; set; } = ex => DiagnosticLog.WriteException("media-core.log", "graphics: Tile names sync failed", ex);
    private bool _tileSyncRetry;
    private string _lastTileSyncFailure = "";

    private void ReportTileSyncFailure(Exception ex)
    {
        // A failure that repeats on every snapshot is logged once per distinct cause, not once per snapshot.
        var key = ex.GetType().FullName + ":" + ex.Message;
        lock (_syncLock) { if (key == _lastTileSyncFailure) return; _lastTileSyncFailure = key; }
        try { TileSyncFailureLog(ex); } catch (Exception) { /* a failing log must not break playout */ }
    }

    /// <summary>Called from every snapshot: a sync that failed is retried once per snapshot until it succeeds.</summary>
    private void RetryTileSyncAfterFailure()
    {
        lock (_syncLock) { if (!_tileSyncRetry) return; _tileSyncRetry = false; }
        _ = SyncTileNamesAsync();
    }

    private async Task SyncPass(CancellationToken cancellation)
    {
        if (_observe() is not { CoreEpoch.Length: > 0 }) return;
        await _library.LoadAsync();
        RecomputeTilePlates();
        var changed = await Step(SweepOrphans, cancellation);
        foreach (var row in Playlist.Where(IsTileNamesRow).ToArray()) {
            lock (_tileLock) _tileExtraSkips[row.Id] = [];
            foreach (var plate in PlatesOf(row.Id).ToArray())
                changed |= await Step(token => SyncPlate(row.Id, plate.SourceId, token), cancellation);
            changed |= await Step(token => SweepLeavers(row.Id, token), cancellation);
            PublishTileSkips(Playlist.Where(IsTileNamesRow).ToArray());
        }
        Observe(_observe());
        if (changed) Changed?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>One unit of sync work under the playout gate. A core change or an unavailable core ends the step quietly (it is
    /// background work: never an operator-facing status).</summary>
    private async Task<bool> Step(Func<CancellationToken, Task<bool>> work, CancellationToken cancellation)
    {
        await _gate.WaitAsync(cancellation);
        try { return await work(cancellation); }
        catch (InvalidOperationException) { return false; }
        catch (OperationCanceledException) { return false; }
        finally { _gate.Release(); }
    }

    private NativeGraphicsInstance[] PlatesInCore(NativeGraphicsState state, string rowId) =>
        [.. state.Instances.Where(i => i.Tile is not null && i.InstanceId.StartsWith(InstancePrefix + rowId + "-", StringComparison.Ordinal))];

    /// <summary>Up for group intent: drawn or armed and not on its way out. The core reports <c>exiting</c> while a plate leaves.</summary>
    private static bool IsUp(NativeGraphicsInstance i) => (IsPresented(i) || IsArmed(i)) && i.Visibility != "exiting";

    private bool GroupUp(string rowId, IEnumerable<NativeGraphicsInstance> mine)
    {
        var all = mine as NativeGraphicsInstance[] ?? [.. mine];
        // The operator's Hide holds the group down while its plates exit; once none is exiting the intent is spent.
        if (_tileGroupDown.Contains(rowId)) { if (all.Any(i => i.Visibility == "exiting")) return false; _tileGroupDown.Remove(rowId); }
        return all.Any(IsUp) || ShowsPending(rowId).Count > 0;
    }

    /// <summary>The row is in use when its plates are on air, armed or cued, a Show is pending, or it is tied. Final review I2: an "Only in"
    /// row is in use whatever Program and Preview show, so its hidden plates stay pre-created (like P3's early-armed Only-in rows, within
    /// the core's 32 instances; a person who does not fit gets "no-room"). The core enters tied graphics only at a cut and only if they
    /// exist, so a cut that never passes Preview (Magic Scene, OHG, multiview solo, <c>scene.*</c>, a quick Take) must find them. An "All
    /// except" row is in use while a current scene is not excepted. An untied row holds no hidden plates.</summary>
    private bool RowInUse(GraphicsPlaylistRow row, IEnumerable<NativeGraphicsInstance> mine)
    {
        if (mine.Any(i => IsUp(i) || i.CueRevision > 0 || i.ShowPending) || ShowsPending(row.Id).Count > 0) return true;
        if (row.SceneTies is not { } ties) return false;
        if (ties.Mode == GraphicsSceneTies.Only) return ties.Scenes.Count > 0;
        // Solo names S12: an "All except" Tile names row follows every scene a cut can enter, so its plates stay pre-created like Only in.
        if (GraphicsSceneTieRules.Follows(row)) return true;
        if (CurrentSceneIds?.Invoke() is not { } current) return false;
        var excepted = ties.Scenes.Select(t => t.SceneId).ToHashSet(StringComparer.Ordinal);
        return current.Any(id => !excepted.Contains(id));
    }

    /// <summary>Plates whose Tile names row no longer exists (deleted or replaced) are removed.</summary>
    private async Task<bool> SweepOrphans(CancellationToken cancellation)
    {
        var state = Available(); _epoch = state.CoreEpoch; var rows = Playlist.Where(IsTileNamesRow).Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
        var changed = false;
        foreach (var orphan in state.Instances.Where(i => i.Tile is not null && i.InstanceId.StartsWith(InstancePrefix, StringComparison.Ordinal) && !rows.Contains(i.SlotGroup)).ToArray()) {
            var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = orphan.InstanceId, ["expectedRevision"] = orphan.Revision }, cancellation);
            changed |= removed.Accepted;
        }
        return changed;
    }

    /// <summary>The honest per-person reason a plate cannot be staged now, or null: no live video to bind, or no free core instance.</summary>
    private static string? NotStageable(NativeGraphicsState state, GraphicsTileNamePlate plate, string id, ref int free)
    {
        if (state.Instances.Any(i => i.InstanceId == id)) return null;
        if (!state.Sources.Any(s => s.VideoOn && s.Identity?.SourceId == plate.SourceId)) return VideoOffCode;
        if (free <= 0) return NoRoomCode;
        free--; return null;
    }

    private async Task<bool> SyncPlate(string rowId, string sourceId, CancellationToken cancellation)
    {
        if (TileRow(rowId) is not { } row || PlatesOf(rowId).FirstOrDefault(p => p.SourceId == sourceId) is not { } plate) return false;
        var state = Available(); var epoch = _epoch = state.CoreEpoch;
        var mine = PlatesInCore(state, rowId);
        var id = InstanceIdFor(rowId, sourceId); var entry = GraphicsTileNames.Entry(row, plate);
        var existing = mine.FirstOrDefault(i => i.InstanceId == id);
        var inUse = RowInUse(row, mine);
        if (!inUse) {
            // Not on air, cued or tied: release a hidden plate so other rows have room.
            if (existing is not null && !IsPresented(existing) && !IsArmed(existing) && !existing.ShowPending && existing.Visibility != "exiting") {
                var released = await Send("graphics.instance.remove", new() { ["instanceId"] = id, ["expectedRevision"] = existing.Revision }, cancellation);
                return released.Accepted;
            }
            if (existing is null) return false;
        }
        var groupUp = GroupUp(rowId, mine);
        var free = CoreInstanceCap - state.Instances.Count;
        if (NotStageable(state, plate, id, ref free) is { } why) { AddSkip(rowId, plate.SourceId, why); return false; }
        if (existing is not null && IsArmed(existing) && ProgramTextDiffers(existing, plate)) {
            // Ruling 6: an undrawn plate takes the rename straight to Program; the core refuses once it is drawn.
            var guarded = await Send("graphics.instance.update", new() { ["instanceId"] = id, ["expectedRevision"] = existing.Revision, ["target"] = "program",
                ["whileUndrawn"] = true, ["fields"] = JsonSerializer.SerializeToElement(PlateFields(plate, existing), Json) }, cancellation);
            if (guarded.Accepted) { if (guarded.CurrentRevision > 0 && Installed(row, existing, state) is { } installed) RecordAired(epoch, id, guarded.CurrentRevision, RowFields(row, entry, installed)); return true; }
            // graphics-plate-drawn (or any refusal): the draft path, the row turns amber and waits for Update.
        }
        var before = existing?.Revision ?? 0;
        // Review ruling (task 3.5): a plate that is only cued (on Preview, not on Program, not a Shot Layout's guarded cue) follows the row at
        // once. Ensure re-creates it on a re-pinned pair (or updates its draft), and it is cued again with its own Take riding, so Preview
        // shows what the next Take carries. Program is never touched.
        var cuedOnly = existing is { CueRevision: > 0, CueOwner.Length: 0, ShowPending: false } && !IsPresented(existing) && !IsArmed(existing);
        var result = await Ensure(entry, cancellation);
        if (!result.Accepted) { AddSkip(rowId, plate.SourceId, IsCapacity(result) ? NoRoomCode : result.Reason); return false; }
        var changed = result.CurrentRevision != before || existing is null;
        var current = Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id) ?? existing;
        if (cuedOnly && current is not null && current.CueRevision != result.CurrentRevision && result.CurrentRevision > 0) {
            var recued = await Send("graphics.instance.cue", new() { ["instanceId"] = id, ["expectedRevision"] = result.CurrentRevision, ["rideTake"] = existing!.RideTake }, cancellation);
            if (!recued.Accepted) { AddSkip(rowId, plate.SourceId, recued.Reason); return changed; }
            return true;
        }
        // A new plate, or a person un-hidden, while the group is up (and the operator has not hidden it): shown alone, no group trigger.
        if (groupUp && current is not null && current.Visibility == "hidden" && !current.ShowPending && !IsArmed(current) && !IsPresented(current) && !ShowsPending(rowId).Contains(id)) {
            var shown = await Send("graphics.instance.trigger", new() { ["instanceId"] = id, ["expectedRevision"] = current.Revision, ["action"] = "show" }, cancellation);
            if (shown.Accepted) { lock (_showsInFlight) _showsAwaitingProgram[id] = (_utcNow(), epoch); changed = true; }
        }
        return changed;
    }

    private void AddSkip(string rowId, string sourceId, string reason)
    {
        lock (_tileLock) { if (!_tileExtraSkips.TryGetValue(rowId, out var list)) _tileExtraSkips[rowId] = list = []; if (list.All(s => s.SourceId != sourceId)) list.Add(new(sourceId, reason)); }
    }

    /// <summary>People no longer plates: left, unassigned, hidden or renamed to nothing.</summary>
    private async Task<bool> SweepLeavers(string rowId, CancellationToken cancellation)
    {
        if (TileRow(rowId) is not { } row) return false;
        var state = Available(); _epoch = state.CoreEpoch; var changed = false;
        var plates = PlatesOf(rowId); var hiddenIds = (row.HiddenSourceIds ?? []).ToHashSet(StringComparer.Ordinal);
        foreach (var leaver in PlatesInCore(state, rowId).Where(i => plates.All(p => InstanceIdFor(rowId, p.SourceId) != i.InstanceId))) {
            var source = leaver.Binding?.SourceId ?? "";
            // A hidden person's plate goes with its own exit. S16 (solo names round 2): so does a plate pushed out past the 16-plate cap
            // that is up but not drawn (armed), so repeated speaker changes never pile plates up in the core; it is removed on a later
            // pass once it is down. A drawn plate is never pulled while it is drawn: it waits until it is undrawn.
            if ((IsPresented(leaver) || IsArmed(leaver)) && leaver.Visibility != "exiting" && (hiddenIds.Contains(source) || IsArmed(leaver))) {
                var hidden = await Send("graphics.instance.trigger", new() { ["instanceId"] = leaver.InstanceId, ["expectedRevision"] = leaver.Revision, ["action"] = "hide" }, cancellation);
                changed |= hidden.Accepted;
            }
            else if (!IsPresented(leaver) && !IsArmed(leaver) && !leaver.ShowPending && leaver.Visibility != "exiting") {
                var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = leaver.InstanceId, ["expectedRevision"] = leaver.Revision }, cancellation);
                changed |= removed.Accepted;
            }
            // Presented otherwise (their tile is still drawn, or fading): left to the core, removed after the group's next Hide.
        }
        return changed;
    }

    /// <summary>The fields a plate's template carries: the name, and the title only on the full template. A plate drawn with its compact
    /// template (a pack's <c>-compact</c>, or the row's compact design, which is the plate's own <c>tile</c>) gets no title.</summary>
    private static Dictionary<string, JsonElement> PlateFields(GraphicsTileNamePlate plate, NativeGraphicsInstance instance)
    {
        var fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) { ["name"] = JsonSerializer.SerializeToElement(plate.Name) };
        var compact = instance.TemplateId.EndsWith("-compact", StringComparison.Ordinal) || instance.Tile?.CompactTemplateId == instance.TemplateId;
        if (!compact) fields["title"] = JsonSerializer.SerializeToElement(plate.Title); // a cleared title is sent as "".
        return fields;
    }

    private static bool ProgramTextDiffers(NativeGraphicsInstance instance, GraphicsTileNamePlate plate)
    {
        if (instance.ProgramFields is not { } program) return false;
        var onAir = FieldMap(program);
        return PlateFields(plate, instance).Any(p => !(onAir.TryGetValue(p.Key, out var value) && JsonElement.DeepEquals(value, p.Value)));
    }

    private NativeGraphicsTemplate? Installed(GraphicsPlaylistRow row, NativeGraphicsInstance instance, NativeGraphicsState state) =>
        IsTileNamesRow(row) ? Playable(instance.TemplateId, instance.TemplateVersion, state) : Installed(row, state);
}
