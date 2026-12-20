using System.Runtime.CompilerServices;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Before any test runs, every log this assembly writes goes to a temp
/// folder (final review I2), and the app folder and media bin point at a per-run temp folder (<see cref="CoreVideoAppData.Isolate"/>), so
/// no store default and no child process (EngineHost, the core, the browser host) can reach the owner's %LOCALAPPDATA%\CoreVideoPro even
/// when a developer forgets. 2026-12-20: before this, an EngineHost test's child appended to the owner's engine-host.log and
/// media-core.log. <see cref="TestDataIsolationGuardTests"/> fails if anything resolves under the owner's folder.</summary>
internal static class TestLogIsolation
{
    internal static string RunFolder { get; } =
        Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"mediacore-{Environment.ProcessId}-{Guid.NewGuid():N}");

    [ModuleInitializer]
    internal static void RedirectLogs()
    {
        DiagnosticLog.ConfigureVerificationDirectory(Path.Combine(Path.GetTempPath(), "CoreVideoPro-test-logs", "mediacore-tests"));
        CoreVideoAppData.Isolate(Path.Combine(RunFolder, "app-data"));
        CleanUpRunFolders(RunFolder);
    }

    /// <summary>Removes this run's folder when the test process exits, and any run folder older than a day left by a run that was
    /// killed, so %TEMP%\CoreVideoPro-tests stays bounded.</summary>
    private static void CleanUpRunFolders(string runFolder)
    {
        var parent = Path.GetDirectoryName(runFolder)!;
        try
        {
            if (Directory.Exists(parent))
                foreach (var old in Directory.EnumerateDirectories(parent))
                    if (Directory.GetLastWriteTimeUtc(old) < DateTime.UtcNow.AddDays(-1))
                        try { Directory.Delete(old, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }

        AppDomain.CurrentDomain.ProcessExit += (_, _) =>
        {
            try { Directory.Delete(runFolder, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        };
    }
}
