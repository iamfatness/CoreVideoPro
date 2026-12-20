using System.Runtime.CompilerServices;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Before any test runs, every log this assembly writes goes to a temp
/// folder (final review I2), and every store override a verification run uses (<see cref="VerificationIsolation.Apply"/>: the app folder,
/// media bin, sources workspace, Studio layout, graphics document and assets, output preferences, Input roster) points at a per-run temp
/// folder, inherited by every child process, so nothing reaches the owner's %LOCALAPPDATA%\CoreVideoPro even when a developer forgets.
/// <see cref="TestDataIsolationGuardTests"/> fails if anything resolves under the owner's folder.</summary>
internal static class TestLogIsolation
{
    internal static string RunFolder { get; } =
        Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"winui-{Environment.ProcessId}-{Guid.NewGuid():N}");

    [ModuleInitializer]
    internal static void RedirectLogs()
    {
        DiagnosticLog.ConfigureVerificationDirectory(Path.Combine(Path.GetTempPath(), "CoreVideoPro-test-logs", "winui-tests"));
        VerificationIsolation.Apply(RunFolder);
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
