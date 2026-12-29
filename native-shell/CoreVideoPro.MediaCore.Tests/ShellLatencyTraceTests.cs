using System.Diagnostics;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>#1705: the shell latency trace of a graphics press (measurement only).</summary>
public sealed class ShellLatencyTraceTests
{
    [Fact]
    public void ARequestSentInThePressHasItsReplyStamped()
    {
        var trace = ShellLatencyTrace.Begin("graphics.row.toggle", Stopwatch.GetTimestamp(), DateTime.UtcNow);
        trace.MarkSend("core-t1");
        ShellLatencyTrace.MarkReply("core-t1", "replyLine", Stopwatch.GetTimestamp());
        trace.End();
        var line = trace.Format();
        Assert.StartsWith("latency: graphics.row.toggle invokeUtc=", line);
        Assert.Contains(" uiStart=+", line);
        Assert.Contains(" send:core-t1=+", line);
        Assert.Contains(" replyLine:core-t1=+", line);
        Assert.Null(ShellLatencyTrace.Current);
    }

    /// <summary>Review hardening: a task that outlives the press (a send or mark after End) re-registers nothing, so a
    /// later reply to that request id stamps nothing and no entry is left behind.</summary>
    [Fact]
    public void ASendAfterEndIsIgnored()
    {
        var trace = ShellLatencyTrace.Begin("graphics.row.toggle", Stopwatch.GetTimestamp(), DateTime.UtcNow);
        trace.End();
        trace.MarkSend("core-late");
        trace.Mark("late");
        ShellLatencyTrace.MarkReply("core-late", "replyLine", Stopwatch.GetTimestamp());
        var line = trace.Format();
        Assert.DoesNotContain("core-late", line);
        Assert.DoesNotContain(" late=", line);
        // A new press reusing the id is not stamped by the ended trace.
        var next = ShellLatencyTrace.Begin("graphics.row.toggle", Stopwatch.GetTimestamp(), DateTime.UtcNow);
        ShellLatencyTrace.MarkReply("core-late", "replyLine", Stopwatch.GetTimestamp());
        next.End();
        Assert.DoesNotContain("core-late", next.Format());
    }
}
