using System.Reflection;
using System.Text.Json;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// <c>--verify-licence-policy &lt;report.json&gt;</c>: writes <c>{enforcement, version, commit}</c> and exits 0. Every packaging path
/// (<c>scripts/package-native.ps1</c>, <c>scripts/package-alpha.ps1</c>, <c>.github/workflows/beta-candidate.yml</c>) runs it on the
/// published exe and fails unless <c>enforcement</c> is <c>enforced</c>. It opens no window, writes no app data or log and never
/// touches the account: Program dispatches it before anything else is configured, and it reads only this assembly.
/// </summary>
internal static class LicencePolicyProbe
{
    public const string Switch = "--verify-licence-policy";

    /// <summary>Writes the report; 0 when written, 1 when it could not be (the caller then has no report and fails).</summary>
    public static int Run(string reportPath)
    {
        try
        {
            var full = Path.GetFullPath(reportPath);
            Directory.CreateDirectory(Path.GetDirectoryName(full)!);
            File.WriteAllText(full, Report());
            return 0;
        }
        catch (Exception ex)
        {
            try { Console.Error.WriteLine($"licence policy probe: {ex.GetType().Name}"); } catch { }
            return 1;
        }
    }

    internal static string Report()
    {
        var (version, commit) = VersionAndCommit();
        return JsonSerializer.Serialize(new { enforcement = BuildLicencePolicy.Enforcement, version, commit },
            new JsonSerializerOptions { WriteIndented = true });
    }

    /// <summary>The informational version split at <c>+</c> (<c>SourceRevisionId</c>): <c>("1.5.0", "abc1234")</c>; unknown parts are <c>unknown</c>.</summary>
    internal static (string Version, string Commit) VersionAndCommit()
    {
        var informational = typeof(LicencePolicyProbe).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
        if (string.IsNullOrWhiteSpace(informational)) return ("unknown", "unknown");
        var plus = informational.IndexOf('+');
        return plus < 0 ? (informational, "unknown") : (informational[..plus], informational[(plus + 1)..] is { Length: > 0 } c ? c : "unknown");
    }
}
