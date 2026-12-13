using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Graphics operate P3 Task 6: the shell's side of scene ties. Playout sends a row's ties (on create, and as a tie-metadata update
/// that travels alone), arms "only in" rows as hidden instances so the core can enter them on a cut, and reads the core's tie facts for the
/// strip. It never cues, shows or hides because of a tie: the core decides every entry and exit on the cut.</summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>The core's reserved <c>suspendedBy</c> token for a scene hold; never an instance id.</summary>
    internal const string SceneHold = "@scene";
    private readonly object _armGate = new();
    private string _armedKey = "";
    /// <summary>The outcome of the arm that <see cref="_armedKey"/> belongs to: a caller that finds the key already armed gets this, not a fresh success.</summary>
    private NativeGraphicsOperationResult _lastArm = new() { Accepted = true, Reason = "Tied graphics are armed." };
    /// <summary>Rows the core refused to arm for capacity, with the words shown on the row until a later arm succeeds (a lasting state, not the 6 s flash).</summary>
    private readonly Dictionary<string, string> _notArmed = new(StringComparer.Ordinal);
    /// <summary>Rows the last arm could not make ready for a reason other than capacity, with the core's words (final review T6). Replaced on
    /// every arm that runs.</summary>
    private readonly Dictionary<string, string> _armFailures = new(StringComparer.Ordinal);

    /// <summary>Why the last arm could not make this row ready (not capacity: that is <see cref="NotArmedReason"/>), or null.</summary>
    public string? ArmFailure(string rowId) { lock (_armGate) return _armFailures.GetValueOrDefault(rowId); }
    /// <summary>The saved row's own non-capacity arm failure, named, for the ties.set reply; null when it armed (or is only capacity-unarmed).</summary>
    public (string Name, string Reason)? SavedRowArmFailure(string rowId) => ArmFailure(rowId) is { } reason ? (Row(rowId)?.Name ?? rowId, reason) : null;

    /// <summary>The lasting "Not armed" note of a tied row the core could not take (its <see cref="GraphicsOperateWords.CoreGraphicsCapacity"/>-instance cap), or null once it is armed.</summary>
    public string? NotArmedReason(string rowId)
    {
        lock (_armGate)
            return _notArmed.GetValueOrDefault(rowId)
                ?? _refreshRefused.Values.Where(r => r.RowId == rowId).Select(r => RefreshRefusedNote(r.Reason)).FirstOrDefault()
                // Operator-only: a tied Q&A row with no question is not armed. Computed from the row, so loading a question ends it.
                ?? (Row(rowId) is { SceneTies.Mode: GraphicsSceneTies.Only } row && GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Only) is null
                    ? GraphicsSceneTieRules.ArmRefusal(row) : null);
    }

    /// <summary>Operator-only: the first tied row's no-question note, for the footer status line (never drawn on Program or Preview).</summary>
    internal string? NoQuestionNote()
    {
        foreach (var row in Playlist) if (NotArmedReason(row.Id) is { } note && note == GraphicsSceneTieRules.NoQuestionLoaded) return note;
        return null;
    }
    /// <summary>The ids of the tied rows the core refused to arm, in playlist order.</summary>
    public IReadOnlyList<string> NotArmedRowIds() { lock (_armGate) return Playlist.Select(r => r.Id).Where(_notArmed.ContainsKey).ToArray(); }
    /// <summary>P3 residual (C2): the row content key each armed instance's draft was last refreshed to, by "epoch|instanceId".</summary>
    private readonly Dictionary<string, string> _armedContent = new(StringComparer.Ordinal);
    /// <summary>P3 residual (C2): armed instances of "Only in" rows the arm had to skip (on Program, exiting, held by a layout cue, cued)
    /// while their row's content differed from their draft. While any is listed the arm key is not recorded as done; when the snapshot
    /// shows one undrawn again, <see cref="ReArmWhenStaleGoesOffAir"/> asks for one arm, which refreshes it before the next cut.</summary>
    private readonly HashSet<string> _staleOnAir = new(StringComparer.Ordinal);
    private string _staleAskedKey = "";
    /// <summary>P3 residual-2: a stale refresh the core refused, by instance id: the "epoch|content" it was refused for, its row and the
    /// core's reason. It is attempted at most once per (instance, row content, epoch): neither the snapshot observer nor a later arm asks
    /// again until the row's content or the core epoch changes. The row shows <see cref="RefreshRefusedNote"/> meanwhile.</summary>
    private readonly Dictionary<string, (string Key, string RowId, string Reason)> _refreshRefused = new(StringComparer.Ordinal);

    /// <summary>The lasting row note while a refused refresh means the next cut would enter the row's previous version.</summary>
    internal static string RefreshRefusedNote(string reason) => "The next cut into its scene shows the previous version; it could not be updated: " + reason;

    /// <summary>True when this stale instance's refresh was already refused for the row's current content in this epoch.</summary>
    private bool RefreshAlreadyRefused(string instanceId, string epoch, string content) =>
        _refreshRefused.TryGetValue(instanceId, out var refused) && refused.Key == epoch + "|" + content;

    /// <summary>The instance count the last arm (or the last snapshot that asked for one) saw; a snapshot with a different count re-arms while a row is unarmed.</summary>
    private int _armedCount = -1;

    /// <summary>Called from every snapshot: while a tied row is not armed, a change in the core's instance count (a graphic removed from anywhere,
    /// not only from the playlist) asks for one bounded re-arm. The same count never asks again, so a core that stays full does not spin.</summary>
    private void ReArmWhenCapacityChanges(NativeGraphicsState state)
    {
        bool ask;
        lock (_armGate) { ask = _notArmed.Count > 0 && state.CoreEpoch.Length > 0 && state.Instances.Count != _armedCount; if (ask) _armedCount = state.Instances.Count; }
        if (ask) _ = ArmTiedRowsAsync().ContinueWith(_ => { }, TaskScheduler.Default);
    }

    /// <summary>Called from every snapshot: a stale armed instance that is now undrawn (off Program, its exit finished, no cue) asks for one
    /// arm, which refreshes its draft with the row's current saved content. The same set of ready instances never asks twice, so a refresh
    /// the core refuses does not spin. While an instance is on air nothing is sent: Program changes only through Update on air or Show.</summary>
    private void ReArmWhenStaleGoesOffAir(NativeGraphicsState state)
    {
        bool ask;
        lock (_armGate)
        {
            if (_staleOnAir.Count == 0 || state.CoreEpoch.Length == 0) return;
            _staleOnAir.RemoveWhere(id => state.Instances.All(i => i.InstanceId != id));
            // A refresh already refused for the row's current content in this epoch is not asked for again (no re-arm loop).
            var ready = string.Join(',', _staleOnAir.Where(id => state.Instances.First(i => i.InstanceId == id) is var i && ArmedOffAir(i) &&
                !(Row(RowOf(id)?.Id ?? "") is { } row && RefreshAlreadyRefused(id, state.CoreEpoch, ContentKey(row)))).Order(StringComparer.Ordinal));
            ask = ready.Length > 0 && ready != _staleAskedKey;
            if (ask) _staleAskedKey = ready;
        }
        if (ask) _ = ArmTiedRowsAsync().ContinueWith(_ => { }, TaskScheduler.Default);
    }

    // ---- W6 Task 6.2 fix round 2: an operator Hide's group hold survives a core respawn ----------------------------------------
    private readonly object _holdGate = new();
    private string _holdsEpoch = "";
    private HashSet<string> _groupHolds = new(StringComparer.Ordinal);
    /// <summary>Holds the previous core had that this core has not confirmed yet, with the attempts made (at most <see cref="HoldReassertAttempts"/>).</summary>
    private readonly Dictionary<string, int> _holdsToReassert = new(StringComparer.Ordinal);
    internal const int HoldReassertAttempts = 3;

    /// <summary>Pure decision: on a new core epoch, the previous core's group holds that the new core lacks, for rows that are still Tile names
    /// rows. The first core of a session (no previous epoch) re-asserts nothing.</summary>
    internal static IReadOnlyList<string> HoldsToReassert(string previousEpoch, IReadOnlySet<string> previousHolds, string epoch, IReadOnlyList<string> holds,
        Func<string, bool> isTileNamesRow) =>
        previousEpoch.Length == 0 || epoch.Length == 0 || previousEpoch == epoch ? []
            : [.. previousHolds.Where(g => !holds.Contains(g, StringComparer.Ordinal) && isTileNamesRow(g)).Order(StringComparer.Ordinal)];

    /// <summary>Called from every snapshot. The core keeps an operator Hide's group hold (<c>sceneTies.groupHolds</c>); a respawned core starts
    /// without it, so the shell re-asserts it with <c>graphics.group.trigger {action:"hold"}</c>, as it re-installs designs and re-arms ties.
    /// Bounded: a hold is asked for at most <see cref="HoldReassertAttempts"/> times per epoch, and only while the new core does not list it.</summary>
    private void ReassertGroupHolds(NativeGraphicsState state)
    {
        if (state.CoreEpoch.Length == 0 || state.SceneTies?.GroupHolds is not { } holds) return;
        List<string> send;
        lock (_holdGate)
        {
            if (state.CoreEpoch != _holdsEpoch)
            {
                _holdsToReassert.Clear();
                foreach (var group in HoldsToReassert(_holdsEpoch, _groupHolds, state.CoreEpoch, holds, id => Row(id)?.Kind == GraphicsPlaylistRow.TileNames))
                    _holdsToReassert[group] = 0;
                _holdsEpoch = state.CoreEpoch;
            }
            foreach (var confirmed in holds) _holdsToReassert.Remove(confirmed);
            // What this core holds plus what is still owed to it: a second respawn before the re-assert lands keeps the hold.
            _groupHolds = new HashSet<string>(holds.Concat(_holdsToReassert.Keys), StringComparer.Ordinal);
            send = [.. _holdsToReassert.Where(p => p.Value < HoldReassertAttempts && !_holdsInFlight.Contains(p.Key)).Select(p => p.Key)];
            foreach (var group in send) { _holdsToReassert[group]++; _holdsInFlight.Add(group); }
        }
        foreach (var group in send) _ = ReassertHoldAsync(group, state.CoreEpoch);
    }
    private readonly HashSet<string> _holdsInFlight = new(StringComparer.Ordinal);

    /// <summary>Fix round 3 (review I2): one re-assert, under the playout gate that serializes every operator command, and only while it is
    /// still owed. An operator Show or Hide of the row on this core drops the owed entry (<see cref="SupersedeOwedHold"/>) under the same
    /// gate, so a re-assert either lands before that command or is never sent. Addressed to the observed core's epoch (the playout's own
    /// epoch may still name the core that died). Accepted: the next snapshot lists the hold and confirms it. Refused or faulted: a later
    /// snapshot asks again while attempts remain.</summary>
    private async Task ReassertHoldAsync(string group, string epoch)
    {
        try {
            await _gate.WaitAsync();
            try {
                lock (_holdGate) if (_holdsEpoch != epoch || !_holdsToReassert.ContainsKey(group)) return;
                await _invoke("graphics.group.trigger", JsonSerializer.Serialize(new Dictionary<string, object?> { ["schemaVersion"] = 1, ["clientId"] = ClientId,
                    ["requestId"] = "playout-hold-" + Guid.NewGuid().ToString("N"), ["coreEpoch"] = epoch, ["slotGroup"] = group, ["action"] = "hold" }, Json),
                    CancellationToken.None);
            }
            finally { _gate.Release(); }
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { }
        finally { lock (_holdGate) _holdsInFlight.Remove(group); }
    }

    /// <summary>Called under the playout gate by the operator's Show and Hide of a Tile names row, before the command is sent: the row's owed
    /// respawn re-assert is dropped (the operator's latest action on this core decides), and the shell's view of the hold follows it.</summary>
    private void SupersedeOwedHold(string rowId, bool shown)
    {
        lock (_holdGate) {
            _holdsToReassert.Remove(rowId);
            if (shown) _groupHolds.Remove(rowId); else _groupHolds.Add(rowId);
        }
    }

    /// <summary>Tests: the groups owed a respawn re-assert.</summary>
    internal IReadOnlyList<string> OwedHolds() { lock (_holdGate) return [.. _holdsToReassert.Keys.Order(StringComparer.Ordinal)]; }

    /// <summary>A tied row the next cut brings: the core marks it <c>tiePreview</c> and no operator cue is behind it.</summary>
    private static bool IsTiePreview(NativeGraphicsInstance instance) => instance.TiePreview && instance.CueRevision == 0;

    /// <summary>The strip signature's tie part: a hold changes nothing a chip draws but the rail's row note reads it.</summary>
    private static string TieSignature(NativeGraphicsState state) =>
        string.Join('|', state.Instances.Where(i => i.TiePreview || i.TieHold.Length > 0).Select(i => $"{i.InstanceId}:{i.TiePreview}:{i.TieHold}"));

    /// <summary>True when the row has an instance the core holds down until Program next enters its scenes (an operator Hide, or Clear all).</summary>
    public bool IsTieHeld(string rowId) => (_observedGraphics ?? _observe())?.Instances.Any(i => i.TieHold.Length > 0 && RowOf(i.InstanceId)?.Id == rowId) == true;

    /// <summary>The scene the core says Preview holds (what a "with ..." chip is with); "" before the core reports ties.</summary>
    public string TiePreviewSceneId => (_observedGraphics ?? _observe())?.SceneTies?.PreviewSceneId ?? "";

    /// <summary>The row's rail position (its playlist index), which an "Only in" row sends as <c>tieOrder</c> (final review I1).</summary>
    internal int RailOrder(string rowId)
    {
        var rows = Playlist;
        for (var i = 0; i < rows.Count; i++) if (rows[i].Id == rowId) return i;
        return 0;
    }

    private void AddTieFields(Dictionary<string, object?> body, GraphicsPlaylistRow row)
    {
        var wire = GraphicsSceneTieRules.Wire(row, RailOrder(row.Id));
        body["scope"] = wire.Scope; body["sceneId"] = "";
        body["sceneIds"] = wire.SceneIds; body["exceptSceneIds"] = wire.ExceptSceneIds; body["followScene"] = wire.FollowScene;
        if (wire.TieOrder > 0) body["tieOrder"] = wire.TieOrder;
    }

    /// <summary>Send the row's ties alone, with <c>target:"cue"</c> (the core refuses them mixed with anything else). A full replacement:
    /// an untied row sends global with no exceptions, and the rail order always travels (absent resets it to 0). Never bumps Program.</summary>
    private Task<NativeGraphicsOperationResult> SyncTies(GraphicsPlaylistRow row, NativeGraphicsInstance existing, string epoch, CancellationToken cancellation)
    {
        var wire = GraphicsSceneTieRules.Wire(row, RailOrder(row.Id));
        return Send("graphics.instance.update", new() { ["instanceId"] = existing.InstanceId, ["expectedRevision"] = existing.Revision, ["target"] = "cue",
            ["scope"] = wire.Scope, ["sceneIds"] = wire.SceneIds, ["exceptSceneIds"] = wire.ExceptSceneIds, ["followScene"] = wire.FollowScene,
            ["tieOrder"] = wire.TieOrder }, cancellation);
    }

    /// <summary>The arm key's row part: ties in playlist order (so a rail move re-sends <c>tieOrder</c>) and, for an "Only in" row, the content
    /// its armed hidden instance must carry (final review C2): the row itself and the palette it resolves to. An edit, a palette change or a
    /// design re-pin changes the key, so the next arm refreshes the off-air instance before the next cut can enter it.</summary>
    private string TiesKey(IReadOnlyList<GraphicsPlaylistRow> rows) =>
        string.Join(';', rows.Select(r => r.Id + (r.SceneTies is { } ties ? ":" + ties.Mode + ":" + string.Join(',', ties.Scenes.Select(s => s.SceneId)) : ":-")
            + (r.SceneTies is { Mode: GraphicsSceneTies.Only } ? ":" + ContentKey(r) : "")
            + (IsTileNamesRow(r) && r.SceneTies is not null ? ":" + string.Join(',', PlatesOf(r.Id).Select(p => p.SourceId + "=" + p.Name + "/" + p.Title)) : "")));

    private string ContentKey(GraphicsPlaylistRow row)
    {
        var palette = RowPalette(row);
        var text = System.Text.Json.JsonSerializer.Serialize(row, Json) + "|" +
            string.Join(',', palette.OrderBy(p => p.Key, StringComparer.Ordinal).Select(p => p.Key + "=" + p.Value));
        return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text)))[..16];
    }

    /// <summary>An armed tied instance nothing has put on Program or Preview: not presented, no Show pending, not cued. Only these take a
    /// content refresh from the arm; Program's copy changes only through Show or Update on air, and a cue through Cue.</summary>
    private static bool ArmedOffAir(NativeGraphicsInstance instance) =>
        instance.ProgramRevision == 0 && !instance.ShowPending && instance.CueRevision == 0 && !instance.Cued && instance.CueOwner.Length == 0;

    /// <summary>The arm key: core epoch and ties; while a row is not armed, also how many instances the core holds, so freeing capacity
    /// (the count drops) tries again and a core that is still full does not.</summary>
    private string ArmKey(NativeGraphicsState state)
    {
        lock (_armGate) return state.CoreEpoch + "|" + TiesKey(Playlist) + (_notArmed.Count > 0 ? "|n" + state.Instances.Count : "");
    }

    /// <summary>Make the core carry every row's ties, once per (core epoch, ties). An "only in" row with no instance gets a HIDDEN one (it counts
    /// toward the core's 32-instance cap); an existing instance whose ties differ gets the tie metadata alone. Never cues, triggers or shows
    /// anything, and never touches Program. A core that respawned is empty under a new epoch and is armed again. A row the core refuses for
    /// capacity is "not armed" (a lasting note on the row) until a later arm succeeds; the arm is retried when the core's instance count drops.
    /// A caller that finds the ties already armed gets the outcome of that arm, so a refusal is never reported as success.
    /// Programme final review I4: the arm takes the playout gate one instance step at a time (like the tile sync's <c>Step</c>), so an
    /// operator press waiting on the gate runs between two steps instead of after the whole arm. Requests are coalesced: one arm runs at a
    /// time, and a request that arrives while it runs makes it pass once more (with the newest rows and ties) and shares that outcome.</summary>
    public Task<NativeGraphicsOperationResult> ArmTiedRowsAsync(CancellationToken cancellation = default)
    {
        TaskCompletionSource<NativeGraphicsOperationResult> started;
        lock (_armGate)
        {
            if (_armRunning is { } running) { _armAgain = true; return running.Task; }
            _armRunning = started = new(TaskCreationOptions.RunContinuationsAsynchronously);
            _armAgain = false;
        }
        _ = ArmLoopAsync(started, cancellation);
        return started.Task;
    }

    /// <summary>The single in-flight arm (I4 coalescing) and whether another request arrived while it ran.</summary>
    private TaskCompletionSource<NativeGraphicsOperationResult>? _armRunning;
    private bool _armAgain;

    private async Task ArmLoopAsync(TaskCompletionSource<NativeGraphicsOperationResult> done, CancellationToken cancellation)
    {
        NativeGraphicsOperationResult result;
        try
        {
            while (true)
            {
                result = await ArmOnceAsync(cancellation);
                lock (_armGate)
                {
                    if (!_armAgain) { _armRunning = null; break; }
                    _armAgain = false;
                }
            }
        }
        catch (Exception ex)
        {
            lock (_armGate) _armRunning = null;
            done.TrySetException(ex);
            return;
        }
        done.TrySetResult(result);
    }

    /// <summary>One arm step under the playout gate, in <paramref name="epoch"/> (a changed core ends the arm: the next epoch arms again).</summary>
    private async Task<T> ArmStep<T>(string epoch, Func<NativeGraphicsState, Task<T>> work, CancellationToken cancellation)
    {
        await _gate.WaitAsync(cancellation);
        try { var state = Current(epoch); _epoch = epoch; return await work(state); }
        finally { _gate.Release(); }
    }

    private async Task<NativeGraphicsOperationResult> ArmOnceAsync(CancellationToken cancellation)
    {
        if (_observe() is not { CoreEpoch.Length: > 0 } observed) return Refuse("Native Graphics is unavailable.");
        await _library.LoadAsync();
        var epoch = observed.CoreEpoch;
        var noop = false; string key = "";
        try
        {
            key = ArmKey(Current(epoch));
            var tiesAtStart = TiesKey(Playlist);
            lock (_armGate) { if (_armedKey == key) noop = true; }
            if (noop) return _lastArm;
            NativeGraphicsOperationResult first = new() { Accepted = true, Reason = "Tied graphics are armed. Program is unchanged." };
            var retry = false; // anything but the core's capacity answer may be transient: the next change tries again
            lock (_armGate) _armFailures.Clear();
            // Each step re-reads the row and the core: an operator press may have run in between.
            foreach (var rowId in Playlist.Select(r => r.Id).ToArray())
            {
                if (Row(rowId) is not { } row) continue;
                // Solo names S12: a Tile names row "All except" follows cuts too, so it is armed like an Only in row.
                var armsHidden = GraphicsSceneTieRules.Follows(row) && GraphicsSceneTieRules.Refusal(row, row.SceneTies!.Mode) is null
                    && GraphicsSceneTieRules.ArmRefusal(row) is null; // a tied Q&A row with no question is withdrawn (its ties sync as untied)
                // P4: a tied Tile names row is armed as hidden plates, one per current person who can have one, each carrying the row's ties
                // (Ensure sends them on create). An "Only in" row is always in use (final review I2: a direct cut into a tied scene must find
                // the plates), so the sync's release rule and this arm agree.
                var tileRow = IsTileNamesRow(row);
                if (tileRow && armsHidden && RowInUse(row, PlatesInCore(Current(epoch), row.Id)))
                {
                    foreach (var plate in PlatesOf(row.Id).ToArray())
                    {
                        var plateId = InstanceIdFor(row.Id, plate.SourceId);
                        var ensuredPlate = await ArmStep<NativeGraphicsOperationResult?>(epoch, async state =>
                        {
                            var free = CoreInstanceCap - state.Instances.Count;
                            if (state.Instances.Any(i => i.InstanceId == plateId) || NotStageable(state, plate, plateId, ref free) is not null) return null;
                            return await Ensure(GraphicsTileNames.Entry(row, plate), cancellation);
                        }, cancellation);
                        if (ensuredPlate is { Accepted: false }) { var capacity = NoteArmFailure(row, ensuredPlate); retry |= !capacity; if (first.Accepted) first = capacity ? Refuse(GraphicsOperateWords.NotArmed) : ensuredPlate; break; }
                    }
                }
                var instanceIds = Current(epoch).Instances.Where(i => RowOf(i.InstanceId)?.Id == row.Id).Select(i => i.InstanceId).ToArray();
                if (instanceIds.Length == 0)
                {
                    if (!armsHidden || tileRow) continue;
                    var ensured = await ArmStep(epoch, state =>
                        state.Instances.Any(i => RowOf(i.InstanceId)?.Id == row.Id) ? Task.FromResult(new NativeGraphicsOperationResult { Accepted = true }) : Ensure(EntryFor(row), cancellation), cancellation);
                    if (!ensured.Accepted) { var capacity = NoteArmFailure(row, ensured); retry |= !capacity; if (first.Accepted) first = capacity ? Refuse(GraphicsOperateWords.NotArmed) : ensured; }
                    else lock (_armGate) _armedContent[epoch + "|" + InstanceIdFor(EntryFor(row))] = ContentKey(row);
                    continue;
                }
                var order = RailOrder(row.Id);
                var content = armsHidden ? ContentKey(row) : "";
                foreach (var instanceId in instanceIds)
                {
                    // Final review C2: the armed hidden instance of an "Only in" row is what the next cut enters, so it takes the row's current
                    // fields, palette and design (Ensure: a cue-target update of its draft) while nothing has it on Program or Preview. An
                    // instance on air or cued is left alone: Program changes only through Show or Update on air, Preview through Cue.
                    // P3 residual: a skipped instance whose draft predates the row's content is remembered, so it is refreshed once it is
                    // undrawn again (an edit typed while the row was on air without Update on air must not re-enter with the old text).
                    // I4: the instance is re-read inside the step, so a press that cued or showed it in between is respected.
                    var result = await ArmStep<NativeGraphicsOperationResult?>(epoch, async state =>
                    {
                        if (state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is not { } instance) return null; // removed meanwhile
                        var contentKey = epoch + "|" + instance.InstanceId;
                        if (armsHidden && ArmedOffAir(instance))
                        {
                            bool stale, refusedBefore;
                            lock (_armGate) { stale = _staleOnAir.Contains(instance.InstanceId); refusedBefore = stale && RefreshAlreadyRefused(instance.InstanceId, epoch, content); }
                            if (refusedBefore) return null;  // tried once for this content and epoch; its note stays on the row
                            var refreshed = await Ensure(ArmEntry(row, instance), cancellation);
                            bool noteChanged;
                            lock (_armGate)
                            {
                                if (refreshed.Accepted)
                                {
                                    _armedContent[contentKey] = content; _staleOnAir.Remove(instance.InstanceId);
                                    noteChanged = _refreshRefused.Remove(instance.InstanceId);
                                }
                                else
                                {
                                    noteChanged = stale;
                                    if (stale) _refreshRefused[instance.InstanceId] = (epoch + "|" + content, row.Id, refreshed.Reason);
                                }
                            }
                            if (noteChanged) RefusalChanged?.Invoke(row.Id);
                            return refreshed;
                        }
                        if (armsHidden) lock (_armGate) { if (_armedContent.GetValueOrDefault(contentKey) != content) _staleOnAir.Add(instance.InstanceId); }
                        return GraphicsSceneTieRules.SameWire(row, instance, order) ? null : await SyncTies(row, instance, epoch, cancellation);
                    }, cancellation);
                    if (result is { Accepted: false }) { retry |= !NoteArmFailure(row, result); if (first.Accepted) first = result; }
                }
            }
            return await ArmStep(epoch, state =>
            {
                ClearArmed(state);
                var clearedNotes = new List<string>();
                lock (_armGate)
                {
                    // Stale entries of rows no longer armable (untied, deleted, no longer "Only in", a names list or Guest) or of another epoch
                    // need no refresh: their stale mark and any refused-refresh note end.
                    var live = state.Instances.Where(i => Row(RowOf(i.InstanceId)?.Id ?? "") is { SceneTies.Mode: GraphicsSceneTies.Only } armable &&
                        GraphicsSceneTieRules.Refusal(armable, GraphicsSceneTies.Only) is null && GraphicsSceneTieRules.ArmRefusal(armable) is null).Select(i => i.InstanceId).ToHashSet(StringComparer.Ordinal);
                    _staleOnAir.RemoveWhere(id => !live.Contains(id));
                    foreach (var (id, refused) in _refreshRefused.Where(r => !_staleOnAir.Contains(r.Key) || !r.Value.Key.StartsWith(epoch + "|", StringComparison.Ordinal)).ToArray())
                    {
                        _refreshRefused.Remove(id);
                        clearedNotes.Add(refused.RowId);
                    }
                    foreach (var old in _armedContent.Keys.Where(k => !k.StartsWith(epoch + "|", StringComparison.Ordinal)).ToArray()) _armedContent.Remove(old);
                    _staleAskedKey = "";
                    _lastArm = first;
                    // A skipped stale instance keeps the arm open: the key is not recorded as done until it has been refreshed. Nor is it when
                    // the rows or ties changed while this pass ran (it armed the earlier ones): the next request arms the new ones.
                    _armedKey = retry || _staleOnAir.Count > 0 || TiesKey(Playlist) != tiesAtStart ? "" : ArmKey(state);
                    _armedCount = state.Instances.Count;
                }
                foreach (var rowId in clearedNotes.Distinct(StringComparer.Ordinal)) RefusalChanged?.Invoke(rowId);
                return Task.FromResult(first);
            }, cancellation);
        }
        catch (InvalidOperationException ex) { lock (_armGate) { if (_armedKey == key) _armedKey = ""; } return Refuse(ex.Message); }
        catch (OperationCanceledException) { lock (_armGate) { if (_armedKey == key) _armedKey = ""; } return Refuse("Graphics playout cancelled. Retry explicitly when ready."); }
        finally { if (!noop) Observe(_observe()); }
    }

    /// <summary>The entry that refreshes <paramref name="instance"/> of <paramref name="row"/>: a Tile names plate's own person, else the row's.</summary>
    private GraphicsPlaylistEntry ArmEntry(GraphicsPlaylistRow row, NativeGraphicsInstance instance) =>
        IsTileNamesRow(row) && PlatesOf(row.Id).FirstOrDefault(p => InstanceIdFor(row.Id, p.SourceId) == instance.InstanceId) is { } plate ? GraphicsTileNames.Entry(row, plate) : EntryFor(row);

    /// <summary>A "Not armed" note ends when its row is armed (an instance exists) or no longer needs arming (deleted, untied, not "only in").</summary>
    private void ClearArmed(NativeGraphicsState state)
    {
        string[] cleared;
        lock (_armGate)
        {
            cleared = _notArmed.Keys.Where(id => Row(id) is not { SceneTies.Mode: GraphicsSceneTies.Only } row
                || GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Only) is not null
                || state.Instances.Any(i => RowOf(i.InstanceId)?.Id == id)).ToArray();
            foreach (var id in cleared) _notArmed.Remove(id);
        }
        foreach (var id in cleared) RefusalChanged?.Invoke(id);
    }

    /// <summary>The core's 32-instance cap becomes the row's lasting "Not armed" note; any other refusal shows the core's own words for
    /// <see cref="RefusalVisible"/>. True when it was the capacity answer.</summary>
    private bool NoteArmFailure(GraphicsPlaylistRow row, NativeGraphicsOperationResult result)
    {
        var capacity = IsCapacity(result);
        if (capacity) lock (_armGate) _notArmed[row.Id] = GraphicsOperateWords.NotArmed;
        else { lock (_armGate) _armFailures[row.Id] = result.Reason; lock (_refusals) SetRefusal(row.Id, result.Reason); }
        RefusalChanged?.Invoke(row.Id);
        return capacity;
    }

    /// <summary>P3 Task 8, ruling 4: a layout that changes the scene arms the next cut into it. <c>PlayOutOthers</c> suppresses every tie entry
    /// for that Take; otherwise the arm is cleared so an earlier layout's suppression never leaks. A layout without a scene sends nothing.
    /// Null = done; otherwise the refusal that refuses the layout whole, before any cue.</summary>
    private async Task<NativeGraphicsOperationResult?> ArmCutTiesAsync(ShotLayout layout, CancellationToken cancellation)
    {
        if (layout.SceneId.Length == 0) return null;
        var sent = await Send("graphics.cut.ties", new() { ["sceneId"] = layout.SceneId, ["suppressEntries"] = layout.PlayOutOthers }, cancellation);
        return sent.Accepted ? null : Refuse($"{layout.Name}: could not set the scene's tied graphics for this Take: {sent.Reason}");
    }

    /// <summary>Clears the arm a layout set (cancel of a prepared layout, or a preparation that did not finish). Best effort: the core also
    /// drops the arm when Preview moves to another scene, so a failure here is reported but never blocks the cancel.</summary>
    private async Task<string> ClearCutTiesAsync()
    {
        try
        {
            var cleared = await Send("graphics.cut.ties", new() { ["sceneId"] = "", ["suppressEntries"] = false }, CancellationToken.None);
            return cleared.Accepted ? "" : $" Could not clear the scene's tied graphics: {cleared.Reason}";
        }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException) { return " Could not clear the scene's tied graphics: " + ex.Message; }
    }
}
