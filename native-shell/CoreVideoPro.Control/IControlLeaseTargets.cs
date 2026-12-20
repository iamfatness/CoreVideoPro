namespace CoreVideoPro.Control;

/// <summary>A surface that can tell, at dispatch, whether an action that is outside the switcher lease in itself hits a target that drives
/// the switcher (fourth review of #1500): a Tile names row or plate, a scene-tied row or instance, a slot group. Only CVP can resolve a
/// rowId or instanceId, so the gateway lets GFX send these calls and CVP decides: such a call is covered like any switcher action.</summary>
public interface IControlLeaseTargets
{
    /// <summary>True when this call's target drives the switcher. Asked only for a remote caller while another client holds the lease.</summary>
    Task<bool> TargetDrivesSwitcherAsync(string actionId, IReadOnlyList<object?> boundArgs, CancellationToken cancellationToken);
}
