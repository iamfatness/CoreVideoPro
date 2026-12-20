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
    internal static string RunFolder { get; private set; } = "";

    [ModuleInitializer]
    internal static void RedirectLogs()
    {
        DiagnosticLog.ConfigureVerificationDirectory(Path.Combine(Path.GetTempPath(), "CoreVideoPro-test-logs", "winui-tests"));
        RunFolder = CoreVideoAppData.IsolateForTests("winui");
        VerificationIsolation.Apply(RunFolder);  // the shell's own stores, inside the same run folder
    }
}
