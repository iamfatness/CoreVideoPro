using System.Collections.Concurrent;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Threading;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>#1705 (measurement only): where a graphics press spends its time in the shell. The
/// control surface begins a trace on the UI thread (with the moment the invoke arrived, before it
/// was queued for the UI thread); it flows through the awaits into
/// <c>MediaCoreSupervisor.SendAsync</c>, which marks each core request's entry, stdin gate and
/// write; the stdout reader stamps that request's reply line, parse and resolve. The press then
/// writes one <c>latency:</c> line (ms from the invoke's arrival, plus its UTC instant, to line it
/// up with the core's <c>programExitTiming.requestReceivedUtcMs</c>).</summary>
public sealed class ShellLatencyTrace
{
    private static readonly AsyncLocal<ShellLatencyTrace?> CurrentTrace = new();
    // Reply stamps for traced request ids, written by the stdout reader (no AsyncLocal there).
    private static readonly ConcurrentDictionary<string, ShellLatencyTrace> TracedRequests = new();

    private readonly long _startTicks;
    private readonly DateTime _startUtc;
    private readonly object _lock = new();
    private readonly List<(string Name, long Ticks)> _marks = new();
    // Set by End(): a task that outlives the press (a late send or mark) adds nothing, so no request id is re-registered.
    private bool _ended;

    private ShellLatencyTrace(string action, long startTicks, DateTime startUtc)
    {
        Action = action;
        _startTicks = startTicks;
        _startUtc = startUtc;
    }

    public string Action { get; }

    /// <summary>The trace of the press running in this async flow, if any.</summary>
    public static ShellLatencyTrace? Current => CurrentTrace.Value;

    /// <summary>Starts a trace in this async flow; <paramref name="invokeArrivedTicks"/> and
    /// <paramref name="invokeArrivedUtc"/> are when the invoke arrived (before the UI-thread queue).</summary>
    public static ShellLatencyTrace Begin(string action, long invokeArrivedTicks, DateTime invokeArrivedUtc)
    {
        var trace = new ShellLatencyTrace(action, invokeArrivedTicks, invokeArrivedUtc);
        CurrentTrace.Value = trace;
        trace.Mark("uiStart");
        return trace;
    }

    /// <summary>Ends the trace in this flow and forgets its request ids. Later marks and sends are ignored.</summary>
    public void End()
    {
        lock (_lock)
        {
            _ended = true;
            foreach (var (name, _) in _marks)
                if (name.StartsWith("send:", StringComparison.Ordinal)) TracedRequests.TryRemove(name[5..], out _);
        }
        if (ReferenceEquals(CurrentTrace.Value, this)) CurrentTrace.Value = null;
    }

    public void Mark(string name)
    {
        var now = Stopwatch.GetTimestamp();
        lock (_lock) { if (!_ended) _marks.Add((name, now)); }
    }

    /// <summary>A core request sent in this flow: its reply will be stamped by the reader.</summary>
    public void MarkSend(string requestId)
    {
        var now = Stopwatch.GetTimestamp();
        // Registered under the same lock End() forgets ids under, so a send racing End() never leaves an entry behind.
        lock (_lock)
        {
            if (_ended) return;
            TracedRequests[requestId] = this;
            _marks.Add(("send:" + requestId, now));
        }
    }

    /// <summary>Stdout reader: a traced request's reply line arrived / was parsed / resolved its waiter.</summary>
    public static void MarkReply(string requestId, string step, long ticks)
    {
        if (!TracedRequests.TryGetValue(requestId, out var trace)) return;
        lock (trace._lock) { if (!trace._ended) trace._marks.Add(($"{step}:{requestId}", ticks)); }
    }

    /// <summary>One log line: every mark in ms from the invoke's arrival, in order.</summary>
    public string Format()
    {
        var sb = new StringBuilder();
        sb.Append("latency: ").Append(Action)
          .Append(" invokeUtc=").Append(_startUtc.ToString("yyyy-MM-ddTHH:mm:ss.ffffffZ", CultureInfo.InvariantCulture));
        lock (_lock)
        {
            foreach (var (name, ticks) in _marks.OrderBy(m => m.Ticks))
            {
                var ms = (ticks - _startTicks) * 1000.0 / Stopwatch.Frequency;
                sb.Append(' ').Append(name).Append("=+").Append(ms.ToString("0.00", CultureInfo.InvariantCulture));
            }
        }
        return sb.ToString();
    }
}
