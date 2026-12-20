using System.Runtime.CompilerServices;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.Control.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Before any test runs, the app folder and media bin point at a per-run
/// temp folder through the shared resolver (<see cref="CoreVideoAppData.Isolate"/>: the same override and owner-folder refusal the app
/// uses), inherited by every child process. The folder is deleted when the process exits.</summary>
internal static class TestDataIsolation
{
    internal static string RunFolder { get; } =
        Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests", $"control-{Environment.ProcessId}-{Guid.NewGuid():N}");

    [ModuleInitializer]
    internal static void Isolate()
    {
        CoreVideoAppData.Isolate(Path.Combine(RunFolder, "app-data"));
        AppDomain.CurrentDomain.ProcessExit += (_, _) =>
        {
            try { Directory.Delete(RunFolder, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        };
    }
}
