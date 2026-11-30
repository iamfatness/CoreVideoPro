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

    /// <summary>Make the core carry every row's ties, once per (core epoch, ties). An "only in" row with no instance gets a HIDDEN one (it counts
    /// toward the core's 8-instance cap; a refusal shows on the row); an existing instance whose ties differ gets the tie metadata alone.
    /// Never cues, triggers or shows anything, and never touches Program. A core that respawned is empty under a new epoch and is armed again.</summary>
    public async Task<NativeGraphicsOperationResult> ArmTiedRowsAsync(CancellationToken cancellation = default)
    {
        if (_observe() is not { CoreEpoch.Length: > 0 } observed) return Refuse("Native Graphics is unavailable.");
        await _library.LoadAsync();
        var epoch = observed.CoreEpoch;
        var key = epoch + "|" + TiesKey(Playlist);
        // Behind the playout gate, so a caller that arrives while the same ties are being armed waits for that result instead of
        // reporting success early, and the key is checked against what the earlier operation left.
        await _gate.WaitAsync(cancellation);
        var noop = false;
        try
        {
            lock (_armGate) { if (_armedKey == key) noop = true; else _armedKey = key; }
            if (noop) return new() { Accepted = true, Reason = "Tied graphics are armed." };
            var state = Available(); _epoch = state.CoreEpoch;
            if (state.CoreEpoch != epoch) throw new InvalidOperationException("Native core changed. Graphics playout cancelled; no automatic replay.");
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
                    if (!ensured.Accepted) { retry |= !NoteArmFailure(row, ensured); if (first.Accepted) first = ensured; }
                    continue;
                }
                foreach (var instance in instances.Where(i => !GraphicsSceneTieRules.SameWire(row, i)))
                {
                    var synced = await SyncTies(row, instance, epoch, cancellation);
                    if (!synced.Accepted) { retry |= !NoteArmFailure(row, synced); if (first.Accepted) first = synced; }
                }
            }
            if (retry) lock (_armGate) { if (_armedKey == key) _armedKey = ""; }
            return first;
        }
        catch (InvalidOperationException ex) { lock (_armGate) { if (_armedKey == key) _armedKey = ""; } return Refuse(ex.Message); }
        catch (OperationCanceledException) { lock (_armGate) { if (_armedKey == key) _armedKey = ""; } return Refuse("Graphics playout cancelled. Retry explicitly when ready."); }
        finally { _gate.Release(); if (!noop) Observe(_observe()); }
    }

    /// <summary>The core's 8-instance cap says "Not armed"; any other refusal shows the core's own words. Shown on the row for <see cref="RefusalVisible"/>.
    /// True when it was the capacity answer (retrying cannot help).</summary>
    private bool NoteArmFailure(GraphicsPlaylistRow row, NativeGraphicsOperationResult result)
    {
        var capacity = result.Reason.Contains("instance-capacity", StringComparison.Ordinal);
        lock (_refusals) SetRefusal(row.Id, capacity ? GraphicsOperateWords.NotArmed : result.Reason);
        RefusalChanged?.Invoke(row.Id);
        return capacity;
    }
}
