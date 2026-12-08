using System.Runtime.CompilerServices;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Final review I2: every log this test assembly writes goes to a temp folder, set before any test runs, so nothing depends
/// on detecting the test host and nothing lands under the owner's %LOCALAPPDATA%\CoreVideoPro.</summary>
internal static class TestLogIsolation
{
    [ModuleInitializer]
    internal static void RedirectLogs() =>
        DiagnosticLog.ConfigureVerificationDirectory(Path.Combine(Path.GetTempPath(), "CoreVideoPro-test-logs", "mediacore-tests"));
}
