using System.Reflection;
using System.Threading;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Process identity shared by shell, child-pipe and performance logs.</summary>
public static class DiagnosticLog
{
    private static readonly string Session = Guid.NewGuid().ToString("N");
    private static readonly string Build = typeof(DiagnosticLog).Assembly
        .GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion ?? "unknown";
    private static readonly string Identity = $"pid={Environment.ProcessId} session={Session} build={Build}";
    private static readonly DiagnosticExceptionLimiter Exceptions = new();
    private static int _verboseEnabled;
    private static string? _verificationDirectory;

    /// <summary>Explicit verification hosts keep their logs beside their report, away from the installed app.</summary>
    public static void ConfigureVerificationDirectory(string directory) =>
        _verificationDirectory = Path.GetFullPath(directory);

    /// <summary>The configured verification directory, or null. Child hosts are handed it (EngineHost:
    /// <c>COREVIDEO_ENGINE_HOST_LOG_DIR</c>) so their logs land beside this process's, never in the owner's folder.</summary>
    public static string? VerificationDirectory => _verificationDirectory;

    /// <summary>
    /// Session-scoped diagnostic detail. It deliberately resets off at process
    /// startup and is never persisted into production preferences.
    /// </summary>
    public static bool VerboseEnabled
    {
        get => Volatile.Read(ref _verboseEnabled) != 0;
        set => Volatile.Write(ref _verboseEnabled, value ? 1 : 0);
    }

    // Resolve once: do not enumerate assemblies on hot render/pipe log paths.
    public static bool IsTestHost { get; } = AppDomain.CurrentDomain.GetAssemblies().Any(assembly =>
        IsTestAssembly(assembly.GetName().Name));

    public static bool IsTestAssembly(string? name) => name is "testhost" or "testhost.x86"
        || (name?.StartsWith("CoreVideoPro.", StringComparison.Ordinal) == true
            && name.EndsWith(".Tests", StringComparison.Ordinal))
        || name?.StartsWith("xunit.runner", StringComparison.OrdinalIgnoreCase) == true;

    public static string ResolvePath(string root, string fileName, bool isTestHost, string session) =>
        isTestHost ? Path.Combine(root, "test-logs", session, fileName) : Path.Combine(root, fileName);

    /// <summary>Where logs go: an explicit verification directory; else, for a test host, the temp folder (final review I2:
    /// a test run never writes under the owner's %LOCALAPPDATA%\CoreVideoPro); else the app's own folder.</summary>
    /// <param name="appDataOverride">The <see cref="CoreVideoAppData.RootVariable"/> folder of an isolated run (final fix round 2: the
    /// outputs drill's launch.log, media-core.log and perf.log stay in its evidence folder).</param>
    public static string ResolveRoot(string? verificationDirectory, bool isTestHost, string localAppData, string tempPath, string? appDataOverride = null) =>
        verificationDirectory ?? (isTestHost ? Path.Combine(tempPath, "CoreVideoPro-test-logs") : CoreVideoAppData.ResolveRoot(appDataOverride, localAppData));

    /// <summary>The file a <see cref="Write"/> to <paramref name="fileName"/> lands in from this process.</summary>
    public static string ResolveLogPath(string fileName) =>
        ResolvePath(ResolveRoot(_verificationDirectory, IsTestHost,
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), Path.GetTempPath(),
            // An invalid override throws here (Write swallows it): a log never lands beside the install or in the owner's folder instead.
            CoreVideoAppData.ValidatedOverride()), fileName, IsTestHost, Session);

    public static void Write(string fileName, string message)
    {
        try
        {
            var test = IsTestHost;
            var path = ResolveLogPath(fileName);
            BoundedLogFile.Append(path,
                $"[{DateTimeOffset.Now:O}] [{Identity} role={(test ? "test" : "app")}] {message}{Environment.NewLine}");
        }
        catch { /* Diagnostics must never disrupt the studio. */ }
    }

    public static void WriteVerbose(string fileName, string message)
    {
        if (VerboseEnabled)
        {
            Write(fileName, message);
        }
    }

    public static void WriteException(string fileName, string context, Exception exception, string? requestId = null)
    {
        try
        {
            // Do not include request IDs in the bucket key: a failing retry loop
            // produces a new ID each time. Keep the emitted request ID as evidence.
            var key = $"{fileName}|{context}|{exception.GetType().FullName}|{exception.Message}";
            if (!Exceptions.ShouldWrite(key, Environment.TickCount64, out var suppressed)) return;
            Write(fileName, $"{context} request={requestId ?? "none"} suppressedSinceLast={suppressed}: {exception}");
        }
        catch { }
    }
}

/// <summary>First error is retained, then one example plus count every ten seconds.</summary>
public sealed class DiagnosticExceptionLimiter
{
    private readonly object _gate = new();
    private readonly Dictionary<string, (long Last, int Suppressed)> _entries = new();

    public bool ShouldWrite(string key, long nowMs, out int suppressed)
    {
        lock (_gate)
        {
            if (_entries.TryGetValue(key, out var previous))
            {
                if (nowMs - previous.Last < 10_000)
                {
                    _entries[key] = (previous.Last, previous.Suppressed + 1);
                    suppressed = 0;
                    return false;
                }
                suppressed = previous.Suppressed;
            }
            else
            {
                // Bound memory even when every error carries a different message.
                if (_entries.Count >= 256) _entries.Clear();
                suppressed = 0;
            }
            _entries[key] = (nowMs, 0);
            return true;
        }
    }
}
