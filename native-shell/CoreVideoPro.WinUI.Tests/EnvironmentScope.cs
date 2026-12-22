namespace CoreVideoPro.WinUI.Tests;

/// <summary>Snapshots environment variables and restores every one of them on dispose (a test that calls
/// VerificationIsolation.Apply restores all of <c>VerificationIsolation.Variables</c>, not a hand-picked few).</summary>
internal sealed class EnvironmentScope : IDisposable
{
    private readonly Dictionary<string, string?> _saved;

    private EnvironmentScope(IEnumerable<string> names) => _saved = names.Distinct().ToDictionary(n => n, Environment.GetEnvironmentVariable);

    public static EnvironmentScope Capture(IEnumerable<string> names) => new(names);

    public void Dispose()
    {
        foreach (var (name, value) in _saved) Environment.SetEnvironmentVariable(name, value);
    }
}
