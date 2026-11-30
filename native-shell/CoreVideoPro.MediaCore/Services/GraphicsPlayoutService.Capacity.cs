using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Programme final review I3: the core holds at most <see cref="CoreInstanceCap"/> graphics, and row graphics stay in the core after
/// Hide. So a common show (a migrated Tile names row holding hidden plates, a Guest row per guest, early-armed tied rows) can fill it, and the
/// next Cue or Show would be refused. Before refusing, an operator press releases ONE hidden graphic nothing refers to (least recently used
/// first, untied rows before tied ones) and retries once; a Hide of an ordinary row releases its graphic after its exit while the core is
/// nearly full. Nothing on Program, Preview, held, pending, automated, tied to the current or Preview scene, or a plate of a Tile names row
/// in use is ever released, so Program never changes.</summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>"Nearly full": fewer free core graphics than this, a Hide releases the ordinary row graphic it hid once its exit is over.</summary>
    internal const int CapacityPressureFree = 4;
    private readonly Dictionary<string, DateTime> _lastUsed = new(StringComparer.Ordinal);
    private readonly HashSet<string> _releaseAfterExit = new(StringComparer.Ordinal);

    internal static bool IsCapacity(NativeGraphicsOperationResult result) => !result.Accepted && GraphicsOperateWords.IsCapacityCode(result.Reason);

    private void MarkUsed(string[]? ids)
    {
        if (ids is null) return;
        var now = _utcNow();
        lock (_lastUsed) foreach (var id in ids) _lastUsed[id] = now;
    }

    /// <summary>True when <paramref name="instance"/> is a hidden row graphic nothing refers to: not on Program, Preview or held (slot, scene
    /// hold, tie preview), no Show or press pending, no automation rule, not tied to the Program or Preview scene, and not a plate of a Tile
    /// names row in use. Only these may be released.</summary>
    private bool Releasable(NativeGraphicsInstance instance, NativeGraphicsState state, IReadOnlyList<GraphicsPlaylistRow> rows, ISet<string> busy, IReadOnlyCollection<string> scenes)
    {
        if (RowOf(instance.InstanceId, rows) is not { } row || row.IsNonInstance) return false;
        if (instance.Visibility != "hidden" || IsPresented(instance) || IsArmed(instance) || IsHeld(instance) || instance.ShowPending || instance.CuePending
            || instance.CueRevision > 0 || instance.Cued || instance.CueOwner.Length > 0 || instance.TieHold.Length > 0 || instance.TiePreview) return false;
        if (busy.Contains(instance.InstanceId) || ShowsPending(row.Id).Count > 0) return false;
        if ((state.Automation?.Configuration.Rules ?? []).Any(r => r.InstanceId == instance.InstanceId)) return false;
        if (IsTileNamesRow(row) && RowInUse(row, PlatesInCore(state, row.Id))) return false;
        if (row.SceneTies is { } ties && scenes.Count > 0) {
            var listed = ties.Scenes.Select(t => t.SceneId).ToHashSet(StringComparer.Ordinal);
            if (ties.Mode == GraphicsSceneTies.Only ? scenes.Any(listed.Contains) : scenes.Any(s => !listed.Contains(s))) return false;
        }
        return true;
    }

    private IReadOnlyCollection<string> ProgramAndPreviewScenes(NativeGraphicsState state)
    {
        var scenes = new HashSet<string>(CurrentSceneIds?.Invoke() ?? [], StringComparer.Ordinal);
        if (state.SceneTies?.PreviewSceneId is { Length: > 0 } preview) scenes.Add(preview);
        return scenes;
    }

    /// <summary>Behind the playout gate (inside an operator press): remove the least recently used releasable row graphic other than
    /// <paramref name="keep"/>. Untied rows go first; a tied row's graphic released here gets its lasting "Not armed" note and is armed again
    /// when the core has room. True when one was removed.</summary>
    private async Task<bool> ReleaseIdleAsync(string keep, string epoch, CancellationToken cancellation)
    {
        var state = Current(epoch); var rows = Playlist;
        HashSet<string> busy; lock (_pendingIds) busy = new(_pendingIds.Keys, StringComparer.Ordinal);
        busy.Remove(keep);
        var scenes = ProgramAndPreviewScenes(state);
        Dictionary<string, DateTime> used; lock (_lastUsed) used = new(_lastUsed, StringComparer.Ordinal);
        var victim = state.Instances
            .Where(i => i.InstanceId != keep && Releasable(i, state, rows, busy, scenes))
            .OrderBy(i => RowOf(i.InstanceId, rows)!.SceneTies is null ? 0 : 1)
            .ThenBy(i => used.GetValueOrDefault(i.InstanceId, DateTime.MinValue))
            .ThenBy(i => i.InstanceId, StringComparer.Ordinal)
            .FirstOrDefault();
        if (victim is null) return false;
        var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = victim.InstanceId, ["expectedRevision"] = victim.Revision }, cancellation);
        if (!removed.Accepted) return false;
        Forget(victim.InstanceId);
        try { CapacityLog?.Invoke($"graphics: released idle {victim.InstanceId} to make room for {keep} (the core holds {CoreInstanceCap} graphics)"); }
        catch (Exception) { /* a failing log must not break playout */ }
        if (RowOf(victim.InstanceId, rows) is { SceneTies: not null } tied) {
            lock (_armGate) { _notArmed[tied.Id] = GraphicsOperateWords.NotArmed; _armedKey = ""; }
            RefusalChanged?.Invoke(tied.Id);
        }
        return true;
    }

    /// <summary>Optional log line for each release (the view model writes it to launch.log).</summary>
    public Action<string>? CapacityLog { get; set; }

    private void Forget(string instanceId)
    {
        lock (_lastUsed) _lastUsed.Remove(instanceId);
        lock (_releaseAfterExit) _releaseAfterExit.Remove(instanceId);
    }

    /// <summary>After an accepted operator Hide: an ordinary row's graphic (not tied, not Tile names, no automation rule) is watched until
    /// its exit is over; then, if the core is nearly full, it is released (<see cref="ReleaseExitedUnderPressure"/>).</summary>
    private void ReleaseAfterExit(string instanceId)
    {
        if (RowOf(instanceId) is not { } row || row.IsNonInstance || row.SceneTies is not null || IsTileNamesRow(row)) return;
        if ((_observe()?.Automation?.Configuration.Rules ?? []).Any(r => r.InstanceId == instanceId)) return;
        lock (_releaseAfterExit) _releaseAfterExit.Add(instanceId);
    }

    /// <summary>Called from every snapshot. A watched graphic shown or cued again is no longer watched; one whose exit is over is released
    /// once, in the background, one gate step at a time, only while fewer than <see cref="CapacityPressureFree"/> core graphics are free.</summary>
    private void ReleaseExitedUnderPressure(NativeGraphicsState state)
    {
        string[] ready;
        lock (_releaseAfterExit)
        {
            if (_releaseAfterExit.Count == 0 || state.CoreEpoch.Length == 0) return;
            _releaseAfterExit.RemoveWhere(id => state.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } i
                || (IsPresented(i) && i.Visibility != "exiting") || i.ShowPending || i.CueRevision > 0 || i.Cued);
            if (CoreInstanceCap - state.Instances.Count >= CapacityPressureFree) return;
            ready = [.. _releaseAfterExit.Where(id => state.Instances.First(i => i.InstanceId == id).Visibility == "hidden")];
            foreach (var id in ready) _releaseAfterExit.Remove(id);
        }
        if (ready.Length > 0) _ = ReleaseExitedAsync(ready, state.CoreEpoch);
    }

    private async Task ReleaseExitedAsync(IReadOnlyList<string> ids, string epoch)
    {
        var changed = false;
        foreach (var id in ids)
            changed |= await Step(async token =>
            {
                var state = Current(epoch); _epoch = epoch; var rows = Playlist;
                HashSet<string> busy; lock (_pendingIds) busy = new(_pendingIds.Keys, StringComparer.Ordinal);
                if (state.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } instance || !Releasable(instance, state, rows, busy, ProgramAndPreviewScenes(state))) return false;
                var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = id, ["expectedRevision"] = instance.Revision }, token);
                if (removed.Accepted) Forget(id);
                return removed.Accepted;
            }, CancellationToken.None);
        if (changed) { Observe(_observe()); Changed?.Invoke(this, EventArgs.Empty); }
    }
}
