namespace CoreVideoPro.WinUI.Services;

/// <summary>The four things that must all hold for the rail's key preview to be worth drawing. Any one missing stops the lease.</summary>
internal readonly record struct GraphicsKeyPreviewConditions(bool StudioPresent, bool RailExpanded, bool StudioTabActive, bool WindowVisible)
{
    internal bool Active => StudioPresent && RailExpanded && StudioTabActive && WindowVisible;
}

/// <summary>The shell side of the leased key preview (W4 Task 4.5). While the picture can be seen it renews
/// <c>set-graphics-key-preview-demand {leaseMs:3000}</c> once a second; the core stops rendering within 3 s of the last renewal, so a crashed
/// shell cannot leave GPU work running. Every other case (no Studio, rail collapsed, Studio tab left, window minimized, core respawned)
/// sends <c>leaseMs:0</c> once and nothing after. The command goes out on the thread pool in order, never on the UI thread, and a failed send
/// is dropped: the next renewal is the retry. It sends no Program-targeted command (Global Constraints).</summary>
internal sealed class GraphicsKeyPreviewLease : IDisposable
{
    internal const int LeaseMs = 3000;
    internal static readonly TimeSpan RenewEvery = TimeSpan.FromSeconds(1);

    private readonly Func<int, Task> _send;
    private readonly Func<TimeSpan, Action, IDisposable> _timerFactory;
    private readonly Action<string>? _log;
    private readonly object _gate = new();
    private GraphicsKeyPreviewConditions _conditions;
    private IDisposable? _timer;
    private string _epoch = "";
    private Task _tail = Task.CompletedTask;
    private bool _disposed;

    internal GraphicsKeyPreviewLease(Func<int, Task> send, Func<TimeSpan, Action, IDisposable>? timerFactory = null, Action<string>? log = null)
    {
        _send = send;
        _timerFactory = timerFactory ?? ((every, tick) => new Timer(_ => tick(), null, every, every));
        _log = log;
    }

    internal bool Running { get { lock (_gate) return _timer is not null; } }

    /// <summary>Completes when every send queued so far has finished (tests await it).</summary>
    internal Task Idle { get { lock (_gate) return _tail; } }

    /// <summary>The newest answer to "can the picture be seen?". The same answer twice changes nothing.</summary>
    internal void Update(GraphicsKeyPreviewConditions conditions)
    {
        lock (_gate)
        {
            if (_disposed) return;
            _conditions = conditions;
            if (conditions.Active) Start(); else Stop();
        }
    }

    /// <summary>A new core epoch (the core respawned): the old lease died with it. Stop, then start again on the new core only if the
    /// picture can still be seen. The first epoch seen is just remembered.</summary>
    internal void CoreEpochChanged(string? epoch)
    {
        epoch ??= "";
        lock (_gate)
        {
            if (_disposed || epoch == _epoch) return;
            var hadEpoch = _epoch.Length > 0;
            _epoch = epoch;
            if (!hadEpoch) return;
            Stop();
            if (_conditions.Active) Start();
        }
    }

    private void Start()
    {
        if (_timer is not null) return;
        Enqueue(LeaseMs);
        _timer = _timerFactory(RenewEvery, Renew);
    }

    private void Stop()
    {
        if (_timer is null) return;
        _timer.Dispose();
        _timer = null;
        Enqueue(0);
    }

    private void Renew()
    {
        lock (_gate)
        {
            if (_disposed || _timer is null) return;
            Enqueue(LeaseMs);
        }
    }

    private void Enqueue(int leaseMs)
    {
        // Chained on the default (pool) scheduler: ordered, and never inline on the caller, which is usually the UI thread.
        _tail = _tail.ContinueWith(async _ =>
        {
            try { await _send(leaseMs).ConfigureAwait(false); }
            catch (Exception error) { _log?.Invoke($"graphics: key preview lease {leaseMs} ms not sent: {error.Message}"); }
        }, CancellationToken.None, TaskContinuationOptions.None, TaskScheduler.Default).Unwrap();
    }

    /// <summary>Stops the timer. Sends nothing: the caller's last <see cref="Update"/> already queued the zero when it mattered, and the core
    /// expires a lease that is no longer renewed.</summary>
    public void Dispose()
    {
        lock (_gate)
        {
            _disposed = true;
            _timer?.Dispose();
            _timer = null;
        }
    }
}
