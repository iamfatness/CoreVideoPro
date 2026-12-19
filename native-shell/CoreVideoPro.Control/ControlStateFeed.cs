using System.Text.Json;
using System.Threading.Channels;

namespace CoreVideoPro.Control;

/// <summary>One numbered state frame: <c>{type: "state", seq, state}</c> (remote protocol v0, section 2).</summary>
public sealed record ControlStateFrame(long Seq, ControlState State)
{
    public string ToJson() => JsonSerializer.Serialize(new { type = "state", seq = Seq, state = State }, ControlJson.Options);
}

/// <summary>Camel-case JSON shared by every control transport (HTTP, WS, gateway).</summary>
public static class ControlJson
{
    public static readonly JsonSerializerOptions Options = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        PropertyNameCaseInsensitive = true
    };
}

/// <summary>Implemented by a surface whose state must be read on its own thread (the WinUI surface reads UI-owned
/// collections, so it marshals the read to the UI thread). Without it the feed calls <see cref="IControlSurface.GetState"/>.</summary>
public interface IControlStateReader
{
    Task<ControlState> ReadStateAsync(CancellationToken cancellationToken = default);
}

/// <summary>The numbered state stream behind <c>/ws/v2</c> (and the gateway). Every frame is a full snapshot with a
/// monotonic <see cref="ControlStateFrame.Seq"/>.
///
/// <see cref="RequestPublish"/> returns the seq of the frame that will carry the caller's effect: if a frame is
/// already pending (not yet read) the caller joins it, otherwise a new one is allocated. One consumer loop
/// publishes frames strictly in seq order: it waits <see cref="Coalesce"/> (so a burst of requests and state
/// changes becomes one frame), clears the pending slot, THEN reads the state. A request that arrives after the
/// clear gets the next frame, so a reply's seq never names a frame read before its effect.
///
/// A read that fails or takes longer than <see cref="ReadTimeout"/> is retried for the SAME seq (backing off to 1 s);
/// nothing is published until a read succeeds, so a frame never carries an older state under a newer seq. A failing
/// feed is never silent: <see cref="ReadFailed"/> fires per failed attempt, <see cref="Health"/> says it is stalled
/// (since when, how many attempts, the last error) and <see cref="Recovered"/> fires when a read succeeds again.
/// <see cref="Published"/> is raised on the loop, in order; subscribers must not block.</summary>
public sealed class ControlStateFeed
{
    public static readonly TimeSpan DefaultCoalesce = TimeSpan.FromMilliseconds(15);
    public static readonly TimeSpan DefaultReadTimeout = TimeSpan.FromSeconds(2);
    private static readonly TimeSpan MaxRetryDelay = TimeSpan.FromSeconds(1);

    private readonly Func<CancellationToken, Task<ControlState>> _read;
    private readonly object _gate = new();
    private readonly Channel<long> _requests = Channel.CreateUnbounded<long>(new UnboundedChannelOptions { SingleReader = true });
    private long _allocated;
    private long _pending;
    private ControlStateFrame? _last;
    private bool _running;

    public ControlStateFeed(Func<CancellationToken, Task<ControlState>> read, TimeSpan? coalesce = null, TimeSpan? readTimeout = null)
    {
        _read = read;
        Coalesce = coalesce ?? DefaultCoalesce;
        ReadTimeout = readTimeout ?? DefaultReadTimeout;
    }

    /// <summary>How long one state read may take before it counts as failed (a wedged UI thread).</summary>
    public TimeSpan ReadTimeout { get; }

    private ControlFeedHealth _health = ControlFeedHealth.Ok;

    /// <summary>Whether the feed is stalled on a failing state read (reported by <c>GET /health</c>, the invoke reply and the gateway).</summary>
    public ControlFeedHealth Health
    {
        get { lock (_gate) return _health; }
    }

    /// <summary>Raised when a read succeeds after one or more failures (with the health it leaves).</summary>
    public event Action<ControlFeedHealth>? Recovered;

    /// <summary>A feed over a synchronous read (tests, surfaces whose state is thread-safe).</summary>
    public ControlStateFeed(Func<ControlState> read, TimeSpan? coalesce = null)
        : this(_ => Task.FromResult(read()), coalesce)
    {
    }

    public TimeSpan Coalesce { get; }

    /// <summary>Raised once per frame, in seq order, on the feed's loop.</summary>
    public event Action<ControlStateFrame>? Published;

    /// <summary>Raised on every failed or timed-out state read, with the health after it (the read is retried).</summary>
    public event Action<Exception, ControlFeedHealth>? ReadFailed;

    /// <summary>The seq of the last frame published (0 before the first).</summary>
    public long LastSeq
    {
        get { lock (_gate) return _last?.Seq ?? 0; }
    }

    /// <summary>The last frame published, or null before the first.</summary>
    public ControlStateFrame? LastFrame
    {
        get { lock (_gate) return _last; }
    }

    /// <summary>Asks for a frame and returns its seq (an already pending frame is shared).</summary>
    public long RequestPublish()
    {
        lock (_gate)
        {
            if (_pending != 0) return _pending;
            _pending = ++_allocated;
            _requests.Writer.TryWrite(_pending);
            if (!_running)
            {
                _running = true;
                _ = Task.Run(RunAsync);
            }
            return _pending;
        }
    }

    /// <summary>What a new subscriber gets on connect: a state read now, labelled with the last published seq (the
    /// state is at least as new as that frame, so the client's seq order still holds).</summary>
    public async Task<ControlStateFrame> SnapshotAsync(CancellationToken cancellationToken = default)
    {
        var seq = LastSeq;
        var state = await _read(cancellationToken).ConfigureAwait(false);
        return new ControlStateFrame(seq, state);
    }

    /// <summary>The last published frame; before the first one, a state read now (blocking) labelled seq 0.</summary>
    public ControlStateFrame Snapshot() => LastFrame ?? SnapshotAsync().GetAwaiter().GetResult();

    private async Task<ControlState> ReadBoundedAsync()
    {
        using var timeout = new CancellationTokenSource(ReadTimeout);
        try
        {
            return await _read(timeout.Token).WaitAsync(ReadTimeout).ConfigureAwait(false);
        }
        catch (Exception error) when (error is OperationCanceledException or TimeoutException)
        {
            throw new TimeoutException($"The state read took longer than {ReadTimeout.TotalMilliseconds:0} ms (is the UI thread blocked?).", error);
        }
    }

    private async Task RunAsync()
    {
        await foreach (var seq in _requests.Reader.ReadAllAsync().ConfigureAwait(false))
        {
            if (Coalesce > TimeSpan.Zero)
            {
                try { await Task.Delay(Coalesce).ConfigureAwait(false); } catch { }
            }

            lock (_gate)
            {
                if (_pending == seq) _pending = 0;
            }

            var delay = TimeSpan.FromMilliseconds(50);
            ControlState state;
            while (true)
            {
                try
                {
                    state = await ReadBoundedAsync().ConfigureAwait(false);
                    break;
                }
                catch (Exception error)
                {
                    ControlFeedHealth failed;
                    lock (_gate)
                    {
                        failed = _health = new ControlFeedHealth(true, _health.StalledSince ?? DateTimeOffset.UtcNow,
                            _health.ConsecutiveFailures + 1, error.Message, seq);
                    }
                    try { ReadFailed?.Invoke(error, failed); } catch { }
                    await Task.Delay(delay).ConfigureAwait(false);
                    delay = TimeSpan.FromTicks(Math.Min(delay.Ticks * 2, MaxRetryDelay.Ticks));
                }
            }

            ControlFeedHealth? recovered = null;
            lock (_gate)
            {
                if (_health.Stalled)
                {
                    recovered = _health;
                    _health = ControlFeedHealth.Ok;
                }
            }
            if (recovered is not null)
            {
                try { Recovered?.Invoke(recovered); } catch { }
            }

            var frame = new ControlStateFrame(seq, state);
            lock (_gate) _last = frame;
            try { Published?.Invoke(frame); }
            catch
            {
                // A subscriber failure must never stop the feed.
            }
        }
    }
}

/// <summary>The state feed's health. <paramref name="Stalled"/>: the last read failed and the feed is retrying
/// <paramref name="PendingSeq"/>; every remote command stays pending until it recovers.</summary>
public sealed record ControlFeedHealth(bool Stalled, DateTimeOffset? StalledSince, int ConsecutiveFailures, string? LastError, long? PendingSeq)
{
    public static ControlFeedHealth Ok { get; } = new(false, null, 0, null, null);
}
