using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Hardening related to #1381. The XAML <c>Application.UnhandledException</c> only sees UI-thread failures; a throw on a
/// thread-pool or dedicated thread ended the process with nothing in launch.log. The process-wide handlers log it.
/// </summary>
public sealed class ProcessFaultLoggingTests
{
    [Fact]
    public void ALastChanceExceptionIsWrittenInFullWithItsThread()
    {
        var lines = new List<string>();
        var error = new InvalidOperationException("worker defect");
        ProcessFaultLogging.WriteLastChance(error, isTerminating: true, lines.Add);

        var line = Assert.Single(lines);
        Assert.StartsWith("fatal-unhandled:", line, StringComparison.Ordinal);
        Assert.Contains("isTerminating=True", line, StringComparison.Ordinal);
        Assert.Contains("thread=", line, StringComparison.Ordinal);
        Assert.Contains("System.InvalidOperationException: worker defect", line, StringComparison.Ordinal);
    }

    [Fact]
    public void ANonExceptionThrowableIsStillWritten()
    {
        var lines = new List<string>();
        ProcessFaultLogging.WriteLastChance("not an exception", isTerminating: true, lines.Add);
        Assert.Contains("not an exception", Assert.Single(lines), StringComparison.Ordinal);
        ProcessFaultLogging.WriteLastChance(null, isTerminating: true, lines.Add);
        Assert.Contains("<null>", lines[1], StringComparison.Ordinal);
    }

    [Fact]
    public void AnUnobservedTaskFailureIsReportedWithItsException()
    {
        var reports = new List<(string Context, Exception Error)>();
        var error = new AggregateException(new TimeoutException("lost task"));
        ProcessFaultLogging.ReportUnobservedTask(error, (context, exception) => reports.Add((context, exception)));

        var report = Assert.Single(reports);
        Assert.Same(error, report.Error);
        Assert.StartsWith("unobserved-task:", report.Context, StringComparison.Ordinal);
    }

    [Fact]
    public void InstallIsIdempotent()
    {
        ProcessFaultLogging.Install();
        ProcessFaultLogging.Install();
        Assert.True(ProcessFaultLogging.Installed);
    }

    [Fact]
    public void ProgramInstallsTheProcessWideHandlersBeforeAnythingElseRuns()
    {
        var source = ReadShellSource("Program.cs");
        var install = source.IndexOf("ProcessFaultLogging.Install();", StringComparison.Ordinal);
        Assert.True(install > 0, "Program.Main must install the process-wide fault logging");
        Assert.True(install < source.IndexOf("Application.Start(", StringComparison.Ordinal));
        Assert.True(install < source.IndexOf("Services.EngineHostCrashProbe.RunAsync(args[1])", StringComparison.Ordinal));
    }

    private static string ReadShellSource(string fileName)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", fileName);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException($"Could not locate {fileName} from the test output directory.");
    }
}
