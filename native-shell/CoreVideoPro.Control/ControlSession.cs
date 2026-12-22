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
        return state with { Lease = Lease.Current, LeaseRules = ControlLease.RulesVersion };
    }

    /// <summary>Blocking form of <see cref="GetStateAsync"/>; prefer the async one off the UI thread.</summary>
    public ControlState GetState() => GetStateAsync().GetAwaiter().GetResult();

    public async Task<ControlInvokeReply> InvokeAsync(
        string actionId,
        IReadOnlyList<object?> boundArgs,
        ControlClient? client = null,
        string? requestId = null,
        CancellationToken cancellationToken = default,
        ControlCatalog? catalog = null,
        int? rawArgCount = null)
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
                if (LocalMonitorRefusal(actionId, boundArgs, client, _surface is IControlClientAwareSurface) is { } monitorRefusal)
                {
                    result = ControlInvokeResult.Fail(monitorRefusal);
                    break;
                }

                // An exempt call on a graphics target that drives the switcher (a Tile names or scene-tied row, a slot group) is
                // covered: only the surface can resolve the target. Resolved only for actions the registry marks TargetChecked
                // (never audio, reads or control), for every remote call whether or not the lease is held (a GFX role never runs
                // one), against one lease snapshot taken first. A resolver failure is refused as target-unknown (retryable);
                // cancellation stays cancellation. Coverage is computed once per call.
                var snapshot = Lease.Snapshot();
                var covered = ControlLease.IsSwitcherAction(actionId, boundArgs, catalog, rawArgCount);
                var targetDrives = false;
                var remote = !(client ?? ControlClient.Local).IsLocal;
                if (remote && !covered && _surface is IControlLeaseTargets targets &&
                    (catalog ?? ControlCatalog.StaticOnly).TryGet(actionId, out var checkedAction) && checkedAction.TargetChecked)
                {
                    try
                    {
                        targetDrives = await targets.TargetDrivesSwitcherAsync(actionId, boundArgs, cancellationToken).ConfigureAwait(false);
                    }
                    catch (Exception error) when (error is not OutOfMemoryException and not OperationCanceledException)
                    {
                        // Only refuse when the target could change the decision: a caller that can never hold the switcher, or anyone
                        // while another client holds it. A switcher role with the lease free or held by itself runs either way.
                        var caller = client ?? ControlClient.Local;
                        var mayHold = caller.Role.Length == 0 || ControlLease.SwitcherRoles.Contains(caller.Role);
                        var heldByAnother = snapshot.Holder is { } holder && !string.Equals(holder.HolderId, caller.Id, StringComparison.Ordinal);
                        // Logged by the surface (StudioControlSurface: launch.log); traced here for any other surface.
                        System.Diagnostics.Trace.TraceWarning($"control: {actionId}: the lease target could not be resolved ({error.GetType().Name}: {error.Message})" +
                            (mayHold && !heldByAnother ? "; it cannot change this caller's decision, so the call runs" : "; refused as target-unknown"));
                        if (!mayHold || heldByAnother)
                        {
                            result = ControlInvokeResult.Fail(ControlLease.TargetUnknownError);
                            break;
                        }
                    }
                }

                if (Lease.Refusal(actionId, client, boundArgs, catalog, rawArgCount, targetDrives, snapshot, covered) is { } refusal)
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
        var changes = result.Ok && !ControlLease.IsReadOnlyAction(actionId, catalog);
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

    public const string LocalMonitorOnlyError = "local-monitor-only";

    /// <summary>Owner ruling 2026-12-19: no remote action may change the local monitor bus <c>mon</c> or the operator's
    /// headphones. A remote caller (any non-local client: the gateway's crew, an unauthenticated network caller) is
    /// refused <c>audio.monitor.set</c>, <c>audio.monitor.volume</c> and <c>audio.route.set</c> into <c>mon</c>. A remote
    /// <c>audio.monitor.source.set</c> drives the separate remote monitor bus <c>rmon</c> (#1475), so it is allowed when the
    /// surface routes it there (<paramref name="surfaceRoutesRemoteMonitor"/>: an <see cref="IControlClientAwareSurface"/>)
    /// and refused otherwise, where it would pick the LOCAL monitor's listen bus. Remote routes to program / aux / stream
    /// buses are allowed. The local operator (loopback, token LAN, trusted OSC: LAN Companion included) is never refused.</summary>
    public static string? LocalMonitorRefusal(string actionId, IReadOnlyList<object?> boundArgs, ControlClient? client,
        bool surfaceRoutesRemoteMonitor = false)
    {
        if (client is null || client.IsLocal) return null;
        return actionId switch
        {
            "audio.monitor.set" or "audio.monitor.volume" => LocalMonitorOnlyError,
            "audio.monitor.source.set" when !surfaceRoutesRemoteMonitor => LocalMonitorOnlyError,
            "audio.route.set" when boundArgs.Count > 1 && boundArgs[1] is string bus &&
                string.Equals(bus.Trim(), "mon", StringComparison.OrdinalIgnoreCase) => LocalMonitorOnlyError,
            _ => null
        };
    }

    /// <summary>The <c>control.lease.*</c> ids the session answers without the surface.</summary>
    public static IReadOnlySet<string> SessionActionIds { get; } = new HashSet<string>(StringComparer.Ordinal)
    {
        "control.lease.acquire", "control.lease.release", "control.lease.takeover",
    };
}
