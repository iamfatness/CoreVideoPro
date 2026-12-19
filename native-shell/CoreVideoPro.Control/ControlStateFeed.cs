using System.Text.Json;
using System.Threading.Channels;

namespace CoreVideoPro.Control;

/// <summary>One <c>/ws</c> state frame: <c>{type: "state", seq, state}</c> (remote protocol v0, section 2).</summary>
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

/// <summary>The numbered state stream behind <c>/ws</c> (and the gateway). Every push is a full snapshot with a
/// monotonic <see cref="ControlStateFrame.Seq"/>.
///
/// <see cref="RequestPublish"/> returns the seq of the frame that will carry the caller's effect: if a frame is
/// already pending (not yet read) the caller joins it, otherwise a new one is allocated. One consumer loop
/// publishes frames strictly in seq order: it waits <see cref="Coalesce"/> (so a burst of requests and state
/// changes becomes one frame), clears the pending slot, THEN reads the state. A request that arrives after the
/// clear gets the next frame, so a reply's seq never names a frame read before its effect.
/// <see cref="Published"/> is raised on the loop, in order; subscribers must not block.</summary>
public sealed class ControlStateFeed
{
    public static readonly TimeSpan DefaultCoalesce = TimeSpan.FromMilliseconds(15);

    private readonly Func<ControlState> _read;
    private readonly object _gate = new();
    private readonly Channel<long> _requests = Channel.CreateUnbounded<long>(new UnboundedChannelOptions { SingleReader = true });
    private long _allocated;
    private long _pending;
    private long _lastPublished;
    private bool _running;

    public ControlStateFeed(Func<ControlState> read, TimeSpan? coalesce = null)
    {
        _read = read;
        Coalesce = coalesce ?? DefaultCoalesce;
    }

    public TimeSpan Coalesce { get; }

    /// <summary>Raised once per frame, in seq order, on the feed's loop.</summary>
    public event Action<ControlStateFrame>? Published;

    /// <summary>The seq of the last frame published (0 before the first).</summary>
    public long LastSeq
    {
        get { lock (_gate) return _lastPublished; }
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

    /// <summary>A fresh state labelled with the last published seq: what a new subscriber gets on connect. The
    /// state is at least as new as that frame, so the client's seq order still holds.</summary>
    public ControlStateFrame Snapshot()
    {
        var seq = LastSeq;
        return new ControlStateFrame(seq, ReadSafely());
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

            var frame = new ControlStateFrame(seq, ReadSafely());
            lock (_gate) _lastPublished = seq;
            try { Published?.Invoke(frame); }
            catch
            {
                // A subscriber failure must never stop the feed.
            }
        }
    }

    private ControlState? _lastGood;

    /// <summary>The surface's state; if reading it throws, the last state read (never an invented empty one).</summary>
    private ControlState ReadSafely()
    {
        try { return _lastGood = _read(); }
        catch { return _lastGood ?? ControlState.Empty; }
    }
}
