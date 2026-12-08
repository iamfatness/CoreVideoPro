namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Process-wide last-chance logging (hardening related to #1381). The XAML
/// <c>Application.UnhandledException</c> in App.xaml.cs only sees UI-thread failures; a throw on a
/// thread-pool or dedicated thread ended the process with nothing in launch.log.
/// <list type="bullet">
/// <item><see cref="AppDomain.UnhandledException"/>: logs the full exception and its thread. It does NOT try to keep
/// the process alive: the runtime terminates it after the handler returns. <see cref="LaunchLog.Write"/> appends and
/// closes the file synchronously, so the line is in the OS file cache (which survives process death) before that.</item>
/// <item><see cref="TaskScheduler.UnobservedTaskException"/>: logs (rate-limited). It does not call SetObserved: on
/// .NET 9 an unobserved task exception is already non-fatal, so SetObserved changes nothing today, and if anyone opts
/// into ThrowUnobservedTaskExceptions that is a deliberate choice to make them fatal which a logger must not undo.</item>
/// </list>
/// Neither handler can see a native access violation (0xc0000005, #1381) or a WinUI stowed-exception fail-fast
/// (0xc000027b): those never become managed exceptions. Only the WER dump (CrashDumpScanner) has evidence for them.
/// </summary>
internal static class ProcessFaultLogging
{
    private static int _installed;

    internal static bool Installed => Volatile.Read(ref _installed) != 0;

    /// <summary>Idempotent; called first in Program.Main so probes and the Studio are both covered.</summary>
    internal static void Install()
    {
        if (Interlocked.Exchange(ref _installed, 1) != 0) return;
        AppDomain.CurrentDomain.UnhandledException += (_, e) =>
            WriteLastChance(e.ExceptionObject, e.IsTerminating, LaunchLog.Write);
        TaskScheduler.UnobservedTaskException += (_, e) =>
            ReportUnobservedTask(e.Exception, (context, error) => LaunchLog.WriteException(context, error));
    }

    /// <summary>Unconditional (never rate-limited): there is only one of these per process.</summary>
    internal static void WriteLastChance(object? exceptionObject, bool isTerminating, Action<string> write)
    {
        try
        {
            var thread = Thread.CurrentThread;
            write($"fatal-unhandled: process-wide last chance isTerminating={isTerminating} " +
                  $"thread={Environment.CurrentManagedThreadId} name={thread.Name ?? "unnamed"} " +
                  $"pool={thread.IsThreadPoolThread} :: {exceptionObject?.ToString() ?? "<null>"}");
        }
        catch
        {
            // Never turn the last-chance logger into a second fault.
        }
    }

    internal static void ReportUnobservedTask(AggregateException exception, Action<string, Exception> report)
    {
        try
        {
            report("unobserved-task: a faulted Task was never awaited or observed (not fatal; logged, not marked observed)", exception);
        }
        catch
        {
        }
    }
}
