using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>#1610: the operator's scene order (drag, Move up / Move down) and the scene hotkeys that stay with a scene
/// when it moves. Rules: <see cref="SceneOrderPolicy"/>. Reordering changes the rail, <c>scene.list</c> and
/// <c>state.scenes[]</c> (Remote TD); it never touches Program, Preview, routes or the core.</summary>
public sealed partial class StudioViewModel
{
    // Replaced whole, never mutated: SceneSummaries (state.scenes[]) may read it off the UI thread.
    private IReadOnlyDictionary<string, string> _sceneHotkeys = new Dictionary<string, string>(StringComparer.Ordinal);

    /// <summary>Scene id to its Remote TD hotkey (q..p). A scene past the tenth with no free letter has none.</summary>
    internal IReadOnlyDictionary<string, string> SceneHotkeys => _sceneHotkeys;

    private IReadOnlyList<string> VisibleSceneOrder => VisibleScenes.Select(scene => scene.Id).ToList();

    /// <summary>Why <paramref name="sceneId"/> cannot move one place (step -1 up, +1 down), or null when it can.</summary>
    internal string? SceneMoveRefusal(string sceneId, int step) => SceneOrderPolicy.MoveRefusal(VisibleSceneOrder, sceneId, step);

    /// <summary>The scene's place on the rail (0-based) and the number of rail scenes; -1 when it is not on the rail.</summary>
    internal (int Index, int Count) ScenePosition(string sceneId)
    {
        var order = VisibleSceneOrder;
        return (order.ToList().IndexOf(sceneId), order.Count);
    }

    /// <summary>Move up / Move down (the Scene menu, Alt+Up / Alt+Down on a scene row). False when nothing moved; the
    /// reason is on the status line.</summary>
    public bool MoveScene(string? sceneId, int step)
    {
        if (sceneId is not { Length: > 0 }) return false;
        var order = VisibleSceneOrder;
        if (SceneOrderPolicy.MoveRefusal(order, sceneId, step) is { } refusal)
        {
            CommandStatus = refusal;
            return false;
        }
        return ApplySceneMove(sceneId, SceneOrderPolicy.Moved(order, sceneId, step));
    }

    /// <summary>A drop of <paramref name="sceneId"/> on <paramref name="targetSceneId"/>'s row: the dragged scene takes that
    /// row's place. False when nothing moved (same row, or either scene is gone).</summary>
    public bool MoveSceneTo(string? sceneId, string? targetSceneId)
    {
        if (sceneId is not { Length: > 0 } || targetSceneId is not { Length: > 0 }) return false;
        return ApplySceneMove(sceneId, SceneOrderPolicy.MovedTo(VisibleSceneOrder, sceneId, targetSceneId));
    }

    private bool ApplySceneMove(string sceneId, IReadOnlyList<string>? order)
    {
        if (order is null) return false;
        ApplyVisibleSceneOrder(order);
        RefreshSceneItems();
        foreach (var property in new[] { nameof(Scenes), nameof(SceneRailDisplaySummary) }) OnPropertyChanged(property);
        var position = order.ToList().IndexOf(sceneId) + 1;
        var name = _scenes.FirstOrDefault(scene => scene.Id == sceneId)?.Name ?? sceneId;
        CommandStatus = $"{name} moved to {position} of {order.Count}";
        SaveProductionOutputPreferences();
        return true;
    }

    /// <summary>Puts the rail scenes in <paramref name="order"/>. The hidden multiview-solo scenes keep their own slots in
    /// <c>_scenes</c>; only the visible slots are refilled. ObservableCollection.Move raises a Move change per step, which
    /// pushes <c>state.scenes[]</c> to remote clients (StudioControlSurface.OnStructureChanged).</summary>
    private void ApplyVisibleSceneOrder(IReadOnlyList<string> order)
    {
        var slots = _scenes.Select((scene, index) => (scene, index)).Where(row => !IsInternalMultiviewSoloScene(row.scene.Id))
            .Select(row => row.index).ToList();
        var target = _scenes.Select(scene => scene.Id).ToList();
        var visible = order.Where(id => _scenes.Any(scene => scene.Id == id)).ToList();
        if (visible.Count != slots.Count) return; // a stale order (scenes changed underneath): leave the rail alone
        for (var i = 0; i < slots.Count; i++) target[slots[i]] = visible[i];
        for (var i = 0; i < target.Count; i++)
        {
            if (string.Equals(_scenes[i].Id, target[i], StringComparison.Ordinal)) continue;
            var from = -1;
            for (var j = i + 1; j < _scenes.Count; j++)
                if (string.Equals(_scenes[j].Id, target[i], StringComparison.Ordinal)) { from = j; break; }
            if (from > i) _scenes.Move(from, i);
        }
    }

    /// <summary>Keeps every scene's hotkey and hands free letters to scenes without one (RefreshSceneItems, after any scene
    /// is added, removed or moved).</summary>
    private void RefreshSceneHotkeys() => _sceneHotkeys = SceneOrderPolicy.Hotkeys(VisibleSceneOrder, _sceneHotkeys);

    private List<string> CaptureSceneOrder() => VisibleSceneOrder.ToList();

    private Dictionary<string, string> CaptureSceneHotkeys() => new(_sceneHotkeys, StringComparer.Ordinal);

    /// <summary>Launch: after custom scenes, catalog removals and names are back. A file saved before #1610 has neither
    /// field: the implicit order stands and keys are handed out in it (what Remote TD showed before the upgrade).</summary>
    private void RestoreSceneOrder(IReadOnlyList<string>? order, IReadOnlyDictionary<string, string>? hotkeys)
    {
        ApplyVisibleSceneOrder(SceneOrderPolicy.Apply(VisibleSceneOrder, order));
        _sceneHotkeys = SceneOrderPolicy.Hotkeys(VisibleSceneOrder, hotkeys);
        RefreshSceneItems();
    }
}
