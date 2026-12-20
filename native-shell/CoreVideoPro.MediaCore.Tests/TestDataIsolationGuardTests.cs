using System.Diagnostics;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Owner rule: tests and probes never touch real CoreVideoPro data. 2026-12-20: an EngineHost test run with LOCALAPPDATA set to a
/// scratch folder still appended to the owner's engine-host.log and media-core.log, because .NET resolves LocalApplicationData through the
/// Known Folder API and the EngineHost child resolved its own logs. These fail if anything a test run writes resolves under the owner's
/// %LOCALAPPDATA%\CoreVideoPro, in this process or in a child it starts.</summary>
[Collection("AppDataEnvironment")]
public sealed class TestDataIsolationGuardTests
{
    [Fact]
    public void TheAppFolderIsAPerRunTempFolderBeforeAnyTestRuns()
    {
        var root = Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable);
        Assert.False(string.IsNullOrEmpty(root), $"{CoreVideoAppData.RootVariable} is not set: the module initializer did not isolate this run.");
        Assert.StartsWith(Path.GetFullPath(Path.GetTempPath()).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar,
            Path.GetFullPath(root!).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase);
        Assert.False(CoreVideoAppData.IsUnderOwnerRoot(CoreVideoAppData.Root), CoreVideoAppData.Root);
    }

    [Fact]
    public void NoStoreDefaultOrLogResolvesUnderTheOwnersFolder()
    {
        var paths = new Dictionary<string, string>
        {
            ["app folder"] = CoreVideoAppData.Root,
            ["engine-host.log"] = DiagnosticLog.ResolveLogPath("engine-host.log"),
            ["media-core.log"] = DiagnosticLog.ResolveLogPath("media-core.log"),
            ["launch.log"] = DiagnosticLog.ResolveLogPath("launch.log"),
            ["crash watermark"] = CrashReportWatermarkStore.DefaultPath(),
            ["telemetry consent"] = TelemetryConsentStore.DefaultPath(),
            ["recent meetings"] = FileRecentZoomMeetingStore.DefaultStorePath(),
            ["update dismissal"] = DismissedUpdateVersionStore.DefaultStorePath(),
            ["zoom token"] = FileZoomTokenStore.DefaultTokenStorePath(),
            ["crash folder"] = CrashDumpScanner.InstallerCrashDumpDirectory(),
            ["media bin"] = MediaBinClassifier.DefaultMediaRoot,
            ["graphics"] = CoreVideoAppData.PathOf("graphics"),
            ["support bundles"] = CoreVideoAppData.PathOf("support-bundles"),
            ["browser host profile"] = CoreVideoAppData.PathOf("browser-host"),
            ["recordings (Videos)"] = RecordingFolderPolicy.Resolve(null, RecordingFolderPolicy.DefaultVideosFolder()),
            ["recordings (no Videos folder)"] = RecordingFolderPolicy.Resolve(null, null),
        };
        // Recordings default into the user's Videos folder outside a test: inside one they follow the app folder.
        var videos = Environment.GetFolderPath(Environment.SpecialFolder.MyVideos);
        if (!string.IsNullOrEmpty(videos))
            Assert.False(paths["recordings (Videos)"].StartsWith(videos, StringComparison.OrdinalIgnoreCase), paths["recordings (Videos)"]);
        Assert.All(paths, pair => Assert.False(CoreVideoAppData.IsUnderOwnerRoot(pair.Value), $"{pair.Key} resolves to the owner's folder: {pair.Value}"));
    }

    [Fact]
    public void AChildProcessInheritsTheIsolatedAppFolder()
    {
        var expected = Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable);
        var start = OperatingSystem.IsWindows()
            ? new ProcessStartInfo("cmd.exe", $"/d /c echo %{CoreVideoAppData.RootVariable}%")
            : new ProcessStartInfo("/bin/sh", ["-c", $"echo ${CoreVideoAppData.RootVariable}"]);
        start.UseShellExecute = false;
        start.RedirectStandardOutput = true;
        start.CreateNoWindow = true;
        using var child = Process.Start(start)!;
        var seen = child.StandardOutput.ReadToEnd().Trim();
        Assert.True(child.WaitForExit(30_000));
        Assert.Equal(expected, seen);
    }

    [Fact]
    public void TheEngineHostChildIsHandedThisRunsLogFolder()
    {
        // A pre-filled environment (a value inherited from the parent) never wins over this run's folder.
        var environment = new Dictionary<string, string?>
        {
            ["COREVIDEO_ENGINE_HOST"] = "1",
            [EngineHostClient.EngineHostLogDirectoryVariable] = Path.Combine(CoreVideoAppData.OwnerRoot() ?? Path.GetTempPath(), "stale"),
        };
        EngineHostClient.PrepareChildEnvironment(environment);
        Assert.False(environment.ContainsKey("COREVIDEO_ENGINE_HOST"));
        Assert.Equal(DiagnosticLog.VerificationDirectory, environment[EngineHostClient.EngineHostLogDirectoryVariable]);
        Assert.False(CoreVideoAppData.IsUnderOwnerRoot(environment[EngineHostClient.EngineHostLogDirectoryVariable]!));
    }

    [Fact]
    public void WithoutALocalAppDataFolderThereIsNoOwnerRoot_NeverOneResolvedAgainstTheWorkingDirectory()
    {
        Assert.Null(CoreVideoAppData.OwnerRootFrom(""));
        Assert.Null(CoreVideoAppData.OwnerRootFrom(null));
        Assert.Null(CoreVideoAppData.OwnerRootFrom("relative"));
        Assert.False(CoreVideoAppData.IsUnder(Environment.CurrentDirectory, CoreVideoAppData.OwnerRootFrom("")));
        var local = Path.Combine(Path.GetTempPath(), "fake-local");
        Assert.Equal(Path.Combine(local, "CoreVideoPro"), CoreVideoAppData.OwnerRootFrom(local));
    }

    [Fact]
    public void WhenNotVerifyingAnInheritedEngineHostLogFolderIsRemoved()
    {
        var environment = new Dictionary<string, string?> { [EngineHostClient.EngineHostLogDirectoryVariable] = @"C:\somewhere\stale" };
        EngineHostClient.PrepareChildEnvironment(environment, verificationDirectory: null);
        Assert.False(environment.ContainsKey(EngineHostClient.EngineHostLogDirectoryVariable));
    }

    [Fact]
    public void IsolatingIntoTheOwnersFolderIsRefused()
    {
        var previous = Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable);
        var previousMedia = Environment.GetEnvironmentVariable(MediaBinClassifier.MediaRootVariable);
        try
        {
            Assert.Throws<InvalidOperationException>(() => CoreVideoAppData.Isolate(Path.Combine(CoreVideoAppData.OwnerRoot()!, "nested")));
            Assert.Equal(previous, Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable));
        }
        finally
        {
            Environment.SetEnvironmentVariable(CoreVideoAppData.RootVariable, previous);
            Environment.SetEnvironmentVariable(MediaBinClassifier.MediaRootVariable, previousMedia);
        }
    }
}
