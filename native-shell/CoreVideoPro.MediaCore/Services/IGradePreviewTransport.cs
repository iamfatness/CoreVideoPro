using CoreVideoPro.MediaCore.Models;
namespace CoreVideoPro.MediaCore.Services;
/// <summary>Control-only transport for leased native editor monitors.</summary>
public interface IGradePreviewTransport
{
    event Action<GradePreviewObservation>? GradePreviewReceived;
    event Action<MediaCoreHealth>? HealthChanged;
    Task SetGradePreviewAsync(string instanceId, string sourceId, long revision, bool enabled,
        MediaCoreColorGradeWire grade, CancellationToken cancellationToken = default);
    Task RenewGradePreviewAsync(string instanceId, string sourceId, long revision, MediaCoreColorGradeWire grade,
        CancellationToken cancellationToken = default) => SetGradePreviewAsync(instanceId,sourceId,revision,true,grade,cancellationToken);
    /// <summary>Like <see cref="SetGradePreviewAsync"/>, returning the Designer delta base the core now holds for this
    /// preview (its <c>heldBase</c> acknowledgement), or null when it holds none or cannot take deltas. The shell
    /// sends a delta only against a base the core confirmed (perf/designer-delta-edits). Throws
    /// <see cref="GradePreviewBaseMismatchException"/> when a delta named a base the core does not hold.</summary>
    async Task<string?> SetGradePreviewAcknowledgedAsync(string instanceId, string sourceId, long revision, bool enabled,
        MediaCoreColorGradeWire grade, CancellationToken cancellationToken = default)
    {
        await SetGradePreviewAsync(instanceId, sourceId, revision, enabled, grade, cancellationToken).ConfigureAwait(false);
        return null;
    }
}

/// <summary>The core refused a Designer delta because it does not hold the named base; send the whole document.</summary>
public sealed class GradePreviewBaseMismatchException(string message) : InvalidOperationException(message);

