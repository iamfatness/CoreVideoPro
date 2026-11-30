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

    /// <summary>The lasting "Not armed" note of a tied row the core could not take (its 8-instance cap), or null once it is armed.</summary>
    public string? NotArmedReason(string rowId) { lock (_armGate) return _notArmed.GetValueOrDefault(rowId); }
    /// <summary>The ids of the tied rows the core refused to arm, in playlist order.</summary>
    public IReadOnlyList<string> NotArmedRowIds() { lock (_armGate) return Playlist.Select(r => r.Id).Where(_notArmed.ContainsKey).ToArray(); }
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

    /// <summary>A tied row the next cut brings: the core marks it <c>tiePreview</c> and no operator cue is behind it.</summary>
    private static bool IsTiePreview(NativeGraphicsInstance instance) => instance.TiePreview && instance.CueRevision == 0;

    /// <summary>The strip signature's tie part: a hold changes nothing a chip draws but the rail's row note reads it.</summary>
    private static string TieSignature(NativeGraphicsState state) =>
        string.Join('|', state.Instances.Where(i => i.TiePreview || i.TieHold.Length > 0).Select(i => $"{i.InstanceId}:{i.TiePreview}:{i.TieHold}"));

    /// <summary>True when the row has an instance the core holds down until Program next enters its scenes (an operator Hide, or Clear all).</summary>
    public bool IsTieHeld(string rowId) => (_observedGraphics ?? _observe())?.Instances.Any(i => i.TieHold.Length > 0 && RowOf(i.InstanceId)?.Id == rowId) == true;

    /// <summary>The scene the core says Preview holds (what a "with ..." chip is with); "" before the core reports ties.</summary>
    public string TiePreviewSceneId => (_observedGraphics ?? _observe())?.SceneTies?.PreviewSceneId ?? "";

    private static void AddTieFields(Dictionary<string, object?> body, GraphicsPlaylistRow row)
    {
        var wire = GraphicsSceneTieRules.Wire(row);
        body["scope"] = wire.Scope; body["sceneId"] = "";
        body["sceneIds"] = wire.SceneIds; body["exceptSceneIds"] = wire.ExceptSceneIds; body["followScene"] = wire.FollowScene;
    }

    /// <summary>Send the row's ties alone, with <c>target:"cue"</c> (the core refuses them mixed with anything else). A full replacement:
    /// an untied row sends global with no exceptions. Never bumps Program.</summary>
    private Task<NativeGraphicsOperationResult> SyncTies(GraphicsPlaylistRow row, NativeGraphicsInstance existing, string epoch, CancellationToken cancellation)
    {
        var wire = GraphicsSceneTieRules.Wire(row);
        return Send("graphics.instance.update", new() { ["instanceId"] = existing.InstanceId, ["expectedRevision"] = existing.Revision, ["target"] = "cue",
            ["scope"] = wire.Scope, ["sceneIds"] = wire.SceneIds, ["exceptSceneIds"] = wire.ExceptSceneIds, ["followScene"] = wire.FollowScene }, cancellation);
    }

    private static string TiesKey(IReadOnlyList<GraphicsPlaylistRow> rows) =>
        string.Join(';', rows.Select(r => r.Id + (r.SceneTies is { } ties ? ":" + ties.Mode + ":" + string.Join(',', ties.Scenes.Select(s => s.SceneId)) : ":-")));

    /// <summary>The arm key: core epoch and ties; while a row is not armed, also how many instances the core holds, so freeing capacity
    /// (the count drops) tries again and a core that is still full does not.</summary>
    private string ArmKey(NativeGraphicsState state)
    {
        lock (_armGate) return state.CoreEpoch + "|" + TiesKey(Playlist) + (_notArmed.Count > 0 ? "|n" + state.Instances.Count : "");
    }

    /// <summary>Make the core carry every row's ties, once per (core epoch, ties). An "only in" row with no instance gets a HIDDEN one (it counts
    /// toward the core's 8-instance cap); an existing instance whose ties differ gets the tie metadata alone. Never cues, triggers or shows
    /// anything, and never touches Program. A core that respawned is empty under a new epoch and is armed again. A row the core refuses for
    /// capacity is "not armed" (a lasting note on the row) until a later arm succeeds; the arm is retried when the core's instance count drops.
    /// A caller that finds the ties already armed gets the outcome of that arm, so a refusal is never reported as success.</summary>
    public async Task<NativeGraphicsOperationResult> ArmTiedRowsAsync(CancellationToken cancellation = default)
    {
        if (_observe() is not { CoreEpoch.Length: > 0 } observed) return Refuse("Native Graphics is unavailable.");
        await _library.LoadAsync();
        var epoch = observed.CoreEpoch;
        // Behind the playout gate, so a caller that arrives while the same ties are being armed waits for that result.
        await _gate.WaitAsync(cancellation);
        var noop = false; string key = "";
        try
        {
            var state = Available(); _epoch = state.CoreEpoch;
            if (state.CoreEpoch != epoch) throw new InvalidOperationException("Native core changed. Graphics playout cancelled; no automatic replay.");
            key = ArmKey(state);
            lock (_armGate) { if (_armedKey == key) noop = true; }
            if (noop) return _lastArm;
            NativeGraphicsOperationResult first = new() { Accepted = true, Reason = "Tied graphics are armed. Program is unchanged." };
            var retry = false; // anything but the core's capacity answer may be transient: the next change tries again
            foreach (var row in Playlist.ToArray())
            {
                var armsHidden = row.SceneTies is { Mode: GraphicsSceneTies.Only } && GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Only) is null;
                var instances = Current(epoch).Instances.Where(i => RowOf(i.InstanceId)?.Id == row.Id).ToArray();
                if (instances.Length == 0)
                {
                    if (!armsHidden) continue;
                    var ensured = await Ensure(EntryFor(row), cancellation);
                    if (!ensured.Accepted) { var capacity = NoteArmFailure(row, ensured); retry |= !capacity; if (first.Accepted) first = capacity ? Refuse(GraphicsOperateWords.NotArmed) : ensured; }
                    continue;
                }
                foreach (var instance in instances.Where(i => !GraphicsSceneTieRules.SameWire(row, i)))
                {
                    var synced = await SyncTies(row, instance, epoch, cancellation);
                    if (!synced.Accepted) { retry |= !NoteArmFailure(row, synced); if (first.Accepted) first = synced; }
                }
            }
            ClearArmed(Current(epoch));
            lock (_armGate) { _lastArm = first; _armedKey = retry ? "" : ArmKey(Current(epoch)); _armedCount = Current(epoch).Instances.Count; }
            return first;
        }
        catch (InvalidOperationException ex) { lock (_armGate) { if (_armedKey == key) _armedKey = ""; } return Refuse(ex.Message); }
        catch (OperationCanceledException) { lock (_armGate) { if (_armedKey == key) _armedKey = ""; } return Refuse("Graphics playout cancelled. Retry explicitly when ready."); }
        finally { _gate.Release(); if (!noop) Observe(_observe()); }
    }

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

    /// <summary>The core's 8-instance cap becomes the row's lasting "Not armed" note; any other refusal shows the core's own words for
    /// <see cref="RefusalVisible"/>. True when it was the capacity answer.</summary>
    private bool NoteArmFailure(GraphicsPlaylistRow row, NativeGraphicsOperationResult result)
    {
        var capacity = result.Reason.Contains("instance-capacity", StringComparison.Ordinal);
        if (capacity) lock (_armGate) _notArmed[row.Id] = GraphicsOperateWords.NotArmed;
        else lock (_refusals) SetRefusal(row.Id, result.Reason);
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
