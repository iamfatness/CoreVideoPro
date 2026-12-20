using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Tests of the production defaults run with this run's app folder override cleared, restored on dispose. Only inside the
/// non-parallel AppDataEnvironment collection (xunit runs it after the parallel ones, alone), and only by tests that resolve paths
/// without writing to them.</summary>
internal static class AppDataOverride
{
    public static IDisposable Cleared()
    {
        var saved = new[] { CoreVideoAppData.RootVariable, MediaBinClassifier.MediaRootVariable }
            .ToDictionary(n => n, Environment.GetEnvironmentVariable);
        foreach (var name in saved.Keys) Environment.SetEnvironmentVariable(name, null);
        return new Restore(saved);
    }

    private sealed class Restore(Dictionary<string, string?> saved) : IDisposable
    {
        public void Dispose()
        {
            foreach (var (name, value) in saved) Environment.SetEnvironmentVariable(name, value);
        }
    }
}
