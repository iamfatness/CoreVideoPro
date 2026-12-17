namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// #1415 (lossless cold cut follow-up): the core stages a program-tally-fact on the render tick
/// whose delivered Program frame first shows a new scene. For a cold Take that is the tick the hold
/// released, not the press. The shell's "Taking…" label and its scene-rail Program tally come from
/// the snapshot, which is polled every 250 ms, so they could lag the real cut by up to a poll. This
/// type says when a fact shows Program on a different scene than the last one seen, so the bridge
/// polls a snapshot at once. It adds no timer: it reacts to the core's own event.
/// Thread-safe (facts arrive on the stdout reader thread).
/// </summary>
public sealed class ProgramCutSnapshotTrigger
{
    private readonly object _gate = new();
    private string? _epoch;
    private string? _programSceneId;

    /// <summary>True when <paramref name="fact"/> shows Program on a scene other than the last fact of
    /// the same core epoch (a cut, held or not). The first fact of an epoch only records the scene.</summary>
    public bool Observe(ProgramTallyFact fact)
    {
        lock (_gate)
        {
            var scene = fact.Program.SceneId;
            if (!string.Equals(_epoch, fact.CoreEpoch, StringComparison.Ordinal))
            {
                _epoch = fact.CoreEpoch;
                _programSceneId = scene;
                return false;
            }
            if (string.IsNullOrEmpty(scene) || string.Equals(scene, _programSceneId, StringComparison.Ordinal))
                return false;
            _programSceneId = scene;
            return true;
        }
    }
}
