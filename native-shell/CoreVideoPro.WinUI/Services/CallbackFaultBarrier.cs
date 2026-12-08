using System.Collections.Concurrent;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The background-thread counterpart of <see cref="UiDispatch"/> (hardening related to #1381).
/// An exception escaping a thread-pool <see cref="Timer"/> callback or a dedicated thread's loop
/// terminates the whole process; <c>Application.UnhandledException</c> never sees it. A callback
/// that runs other code (event subscribers, queued delegates) goes through here: the failure is
/// written to launch.log with its full stack and the caller keeps running later work.
/// Policy as in UiDispatch: every "crash averted" line is a real bug at its tag; the catch is not the fix.
/// See docs/reference/winui-crash-class-0xc000027b.md.
/// </summary>
internal static class CallbackFaultBarrier
{
    /// <summary>Default sink: rate-limited per (context, type, message), first occurrence in full.
    /// A 16 ms timer that fails every tick cannot flood the log or the disk.</summary>
    internal static void ReportToLaunchLog(string context, Exception error) =>
        LaunchLog.WriteException(context + " [crash averted]", error);

    /// <summary>Runs <paramref name="action"/>; returns false when it threw (reported, not rethrown).</summary>
    internal static bool Run(string context, Action action, Action<string, Exception>? report = null)
    {
        try
        {
            action();
            return true;
        }
        catch (Exception error)
        {
            Report(context, error, report);
            return false;
        }
    }

    /// <summary>Drains every queued command; one that throws is reported and the rest still run.</summary>
    internal static void DrainCommands(ConcurrentQueue<Action> commands, string context, Action<string, Exception>? report = null)
    {
        while (commands.TryDequeue(out var command))
        {
            Run(context, command, report);
        }
    }

    private static void Report(string context, Exception error, Action<string, Exception>? report)
    {
        try
        {
            (report ?? ReportToLaunchLog)(context, error);
        }
        catch
        {
            // The sink itself failed (LaunchLog never throws). Do not let reporting become the crash.
        }
    }
}
