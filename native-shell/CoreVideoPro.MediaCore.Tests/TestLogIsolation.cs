using System.Runtime.CompilerServices;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Before any test runs, every log this assembly writes goes to a temp
/// folder (final review I2), and the shared <see cref="CoreVideoAppData.IsolateForTests"/> points the app folder and media bin at a per-run
/// temp folder (deleted at exit; stale ones swept), so no store default and no child process (EngineHost, the core, the browser host)
/// can reach the owner's %LOCALAPPDATA%\CoreVideoPro even when a developer forgets. 2026-12-20: before this, an EngineHost test's child
/// appended to the owner's engine-host.log and media-core.log. <see cref="TestDataIsolationGuardTests"/> fails if anything resolves under
/// the owner's folder.</summary>
internal static class TestLogIsolation
{
    internal static string RunFolder { get; private set; } = "";

    [ModuleInitializer]
    internal static void RedirectLogs()
    {
        DiagnosticLog.ConfigureVerificationDirectory(Path.Combine(Path.GetTempPath(), "CoreVideoPro-test-logs", "mediacore-tests"));
        RunFolder = CoreVideoAppData.IsolateForTests("mediacore");
    }
}
