using System.Runtime.CompilerServices;

namespace CoreVideoPro.Control;

/// <summary>The reply to one control request: the outcome, the <c>/ws</c> seq at which its effect is visible, and
/// the caller's request id (remote protocol v0, section 1).</summary>
public sealed record ControlInvokeReply(string? RequestId, ControlInvokeResult Result, long Seq);

/// <summary>Implemented by a surface that logs state-feed failures (the WinUI surface writes launch.log, rate-limited).</summary>
public interface IControlFeedObserver
{
    void OnStateFeedReadFailed(Exception error, ControlFeedHealth health);
    void OnStateFeedRecovered(ControlFeedHealth stalled);
}

/// <summary>Per-surface control session shared by every transport (HTTP <c>/invoke</c>, OSC, the gateway client):
/// one switcher <see cref="Lease"/> and one numbered state <see cref="Feed"/>. <see cref="For"/> returns the SAME
/// session for the same surface, so transports created independently agree on who holds the lease and on seq.
///
/// <see cref="InvokeAsync"/> takes already-bound args (see <see cref="ControlCatalog.TryBind"/>). It answers the
/// <c>control.lease.*</c> actions itself, refuses switcher actions while another remote client holds the lease,
/// otherwise runs the action on the surface, and always returns the seq of the frame that shows the outcome.</summary>
public sealed class ControlSession
{
    private static readonly ConditionalWeakTable<IControlSurface, ControlSession> Sessions = new();

    private readonly IControlSurface _surface;

    public ControlSession(IControlSurface surface, ControlLease? lease = null, TimeSpan? coalesce = null, TimeSpan? readTimeout = null)
    {
        _surface = surface;
        Lease = lease ?? new ControlLease();
        Feed = new ControlStateFeed(GetStateAsync, coalesce, readTimeout);
        _surface.StateChanged += (_, _) => Feed.RequestPublish();
        if (surface is IControlFeedObserver observer)
        {
            Feed.ReadFailed += observer.OnStateFeedReadFailed;
            Feed.Recovered += observer.OnStateFeedRecovered;
        }
        Lease.Changed += (_, _) => Feed.RequestPublish();
    }

    /// <summary>The one session for <paramref name="surface"/> (created on first use).</summary>
    public static ControlSession For(IControlSurface surface) => Sessions.GetValue(surface, s => new ControlSession(s));

    public IControlSurface Surface => _surface;
    public ControlLease Lease { get; }
    public ControlStateFeed Feed { get; }

    /// <summary>The surface's state with the session's lease overlaid (<c>state.lease</c>), read where the surface
    /// says (<see cref="IControlStateReader"/>: the WinUI surface reads on its UI thread).</summary>
    public async Task<ControlState> GetStateAsync(CancellationToken cancellationToken = default)
    {
        var state = _surface is IControlStateReader reader
            ? await reader.ReadStateAsync(cancellationToken).ConfigureAwait(false)
            : _surface.GetState();
        return state with { Lease = Lease.Current };
    }

    /// <summary>Blocking form of <see cref="GetStateAsync"/>; prefer the async one off the UI thread.</summary>
    public ControlState GetState() => GetStateAsync().GetAwaiter().GetResult();

    public async Task<ControlInvokeReply> InvokeAsync(
        string actionId,
        IReadOnlyList<object?> boundArgs,
        ControlClient? client = null,
        string? requestId = null,
        CancellationToken cancellationToken = default)
    {
        ControlInvokeResult result;
        switch (actionId)
        {
            case "control.lease.acquire":
                result = Lease.Acquire(client) is { } acquireError ? ControlInvokeResult.Fail(acquireError) : ControlInvokeResult.Success;
                break;
            case "control.lease.release":
                result = Lease.Release(client) is { } releaseError ? ControlInvokeResult.Fail(releaseError) : ControlInvokeResult.Success;
                break;
            case "control.lease.takeover":
                result = Lease.Takeover(client) is { } takeoverError ? ControlInvokeResult.Fail(takeoverError) : ControlInvokeResult.Success;
                break;
            default:
                if (Lease.Refusal(actionId, client) is { } refusal)
                {
                    result = ControlInvokeResult.Fail(refusal);
                    break;
                }

                try
                {
                    result = _surface is IControlClientAwareSurface aware
                        ? await aware.InvokeAsync(actionId, boundArgs, client, cancellationToken).ConfigureAwait(false)
                        : await _surface.InvokeAsync(actionId, boundArgs, cancellationToken).ConfigureAwait(false);
                }
                catch (Exception error) when (error is not OutOfMemoryException)
                {
                    result = ControlInvokeResult.Fail(error.Message);
                }
                break;
        }

        // A read or a refusal changes nothing: answer with the last published seq instead of building and broadcasting
        // a full snapshot per poll.
        var changes = result.Ok && !ControlLease.IsReadOnlyAction(actionId);
        return new ControlInvokeReply(requestId, result, changes ? Feed.RequestPublish() : Feed.LastSeq);
    }

    /// <summary>The current meters frame, or null when the surface has no meters or the read failed. Its seq is the
    /// meter source's <see cref="ControlMeterReading.Revision"/>, which moves only when new measurements arrived, so
    /// every consumer (the <c>/ws/meters</c> loop, the gateway client) sends a frame only when its seq differs from the
    /// last one it sent. A faster meter source (a core meter stream) just moves the revision more often.</summary>
    public ControlMeterFrame? ReadMeterFrame()
    {
        if (_surface is not IControlMeterSource source) return null;
        ControlMeterReading reading;
        try { reading = source.ReadMeters(); }
        catch { return null; }
        return new ControlMeterFrame(reading.Revision, DateTimeOffset.UtcNow.ToUnixTimeMilliseconds(), reading.Strips, reading.Buses);
    }

    /// <summary>The <c>control.lease.*</c> ids the session answers without the surface.</summary>
    public static IReadOnlySet<string> SessionActionIds { get; } = new HashSet<string>(StringComparer.Ordinal)
    {
        "control.lease.acquire", "control.lease.release", "control.lease.takeover",
    };
}
