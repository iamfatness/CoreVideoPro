namespace CoreVideoPro.Control;

/// <summary>A surface that can tell, at dispatch, whether an action that is outside the switcher lease in itself hits a target that drives
/// the switcher (fourth review of #1500): a Tile names row or plate, a scene-tied row or instance, a slot group. Only CVP can resolve a
/// rowId or instanceId, so the gateway lets GFX send these calls and CVP decides.</summary>
public interface IControlLeaseTargets
{
    /// <summary>True when this call's target drives the switcher. Asked for every remote call of an action the registry marks
    /// <see cref="ControlAction.TargetChecked"/> (never audio, reads or control actions), whether or not the lease is held, after one lease
    /// snapshot. A target-covered call from a role that can never hold the switcher is refused <c>needs-switcher</c> (HTTP 409) whether
    /// or not the lease is held; from a TD it follows the lease. Throwing refuses the call as <c>target-unknown</c> (HTTP 503, retryable);
    /// cancellation propagates.</summary>
    Task<bool> TargetDrivesSwitcherAsync(string actionId, IReadOnlyList<object?> boundArgs, CancellationToken cancellationToken);
}
