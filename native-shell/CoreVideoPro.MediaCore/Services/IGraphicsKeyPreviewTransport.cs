namespace CoreVideoPro.MediaCore.Services;

/// <summary>The Studio key preview lease (graphics 1.3.0, W4 Task 4.5). A top-level core request, like the source preview demand: the core
/// answers it with one assignment under its lock, no state capture and no shell snapshot, so a renewal every second costs the operator
/// lane nothing. A bridge without it (a test fake) simply has no preview to lease.</summary>
public interface IGraphicsKeyPreviewTransport
{
    /// <summary>The generation of the core the shell is talking to now (<c>CoreGenerationCounter</c>); a fact stamped with an older one came from a dead core.</summary>
    int CoreGeneration { get; }

    /// <summary>Renews (<paramref name="leaseMs"/> greater than 0, capped by the core at 3000) or ends (0) the lease.</summary>
    Task SetGraphicsKeyPreviewDemandAsync(int leaseMs, CancellationToken cancellationToken = default);
}
