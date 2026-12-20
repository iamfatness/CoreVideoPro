using System.Runtime.CompilerServices;

namespace CoreVideoPro.Control.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. The control project does not reference the media core, so this sets the
/// app folder override (<c>CoreVideoAppData.RootVariable</c>) by name before any test runs: any store or child process reached from these
/// tests resolves into a per-run temp folder, never the owner's %LOCALAPPDATA%\CoreVideoPro.</summary>
internal static class TestDataIsolation
{
    internal const string AppDataVariable = "COREVIDEO_APP_DATA_DIR";
    internal const string MediaBinVariable = "COREVIDEO_MEDIA_BIN_DIR";

    internal static string RunFolder { get; } =
        Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"control-{Environment.ProcessId}-{Guid.NewGuid():N}");

    [ModuleInitializer]
    internal static void Isolate()
    {
        var appData = Path.Combine(RunFolder, "app-data");
        Directory.CreateDirectory(appData);
        Environment.SetEnvironmentVariable(AppDataVariable, appData);
        Environment.SetEnvironmentVariable(MediaBinVariable, Path.Combine(appData, "media"));
    }
}
