using System.Text.Json;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

[CollectionDefinition("AppDataEnvironment", DisableParallelization = true)]
public sealed class AppDataEnvironmentCollection;

/// <summary>Final fix round 2 (I6): an isolated run sets COREVIDEO_APP_DATA_DIR and every store that defaults into the app folder follows it,
/// so the outputs drill writes no log, recent meeting, crash watermark, consent or update file into the owner's %LOCALAPPDATA%\CoreVideoPro.</summary>
[Collection("AppDataEnvironment")]
public sealed class CoreVideoAppDataTests
{
    [Fact]
    public void TheRootIsTheOverrideWhenSetAndTheAppFolderOtherwise()
    {
        var local = Path.Combine(Path.GetTempPath(), "fake-local");
        Assert.Equal(Path.Combine(local, "CoreVideoPro"), CoreVideoAppData.ResolveRoot(null, local));
        Assert.Equal(Path.Combine(local, "CoreVideoPro"), CoreVideoAppData.ResolveRoot(" ", local));
        var isolated = Path.Combine(Path.GetTempPath(), "drill", "app");
        Assert.Equal(isolated, CoreVideoAppData.ResolveRoot(isolated, local));
        Assert.Equal(isolated, DiagnosticLog.ResolveRoot(null, isTestHost: false, local, Path.GetTempPath(), isolated));
        Assert.Equal(Path.Combine(local, "CoreVideoPro"), DiagnosticLog.ResolveRoot(null, isTestHost: false, local, Path.GetTempPath(), null));
    }

    [Fact]
    public void EveryAppFolderStoreFollowsTheOverride()
    {
        var isolated = Path.Combine(Path.GetTempPath(), $"cvp-appdata-{Guid.NewGuid():N}");
        var previous = Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable);
        var previousToken = Environment.GetEnvironmentVariable(FileZoomTokenStore.PathVariable);
        try
        {
            Environment.SetEnvironmentVariable(CoreVideoAppData.RootVariable, isolated);
            Environment.SetEnvironmentVariable(FileZoomTokenStore.PathVariable, null);
            Assert.True(CoreVideoAppData.Overridden);
            var paths = new Dictionary<string, string>
            {
                ["recent meetings"] = FileRecentZoomMeetingStore.DefaultStorePath(),
                ["crash watermark"] = CrashReportWatermarkStore.DefaultPath(),
                ["telemetry consent"] = TelemetryConsentStore.DefaultPath(),
                ["update dismissal"] = DismissedUpdateVersionStore.DefaultStorePath(),
                ["zoom token"] = FileZoomTokenStore.DefaultTokenStorePath(),
                ["crash folder"] = CrashDumpScanner.InstallerCrashDumpDirectory(),
                ["media bin"] = MediaBinClassifier.ResolveDefaultMediaRoot(null, "C:\\unused"),
            };
            foreach (var (name, path) in paths)
                Assert.True(path.StartsWith(isolated, StringComparison.OrdinalIgnoreCase), $"{name} resolves to {path}, not under {isolated}");
            // The crash scan lists only the run's own folder (never the owner's WER folders).
            Assert.Equal([CrashDumpScanner.InstallerCrashDumpDirectory()], CrashDumpScanner.ResolveDumpDirectories(_ => "C:\\owner\\dumps"));
            // An explicit token path wins (the drill in a meeting names the owner's file read-only).
            Environment.SetEnvironmentVariable(FileZoomTokenStore.PathVariable, "C:\\owner\\zoom-oauth.json");
            Assert.Equal("C:\\owner\\zoom-oauth.json", FileZoomTokenStore.DefaultTokenStorePath());
        }
        finally
        {
            Environment.SetEnvironmentVariable(CoreVideoAppData.RootVariable, previous);
            Environment.SetEnvironmentVariable(FileZoomTokenStore.PathVariable, previousToken);
        }
    }

    [Fact]
    public async Task AReadOnlyTokenStoreReadsTheFileButNeverWritesIt()
    {
        var dir = Path.Combine(Path.GetTempPath(), $"cvp-token-{Guid.NewGuid():N}");
        Directory.CreateDirectory(dir);
        var file = Path.Combine(dir, "zoom-oauth.json");
        try
        {
            // A legacy plaintext file would normally be re-saved encrypted on load; read-only must not.
            await File.WriteAllTextAsync(file, JsonSerializer.Serialize(new { AccessToken = "a1", RefreshToken = "r1", ExpiresAt = 5L }));
            var before = await File.ReadAllBytesAsync(file);
            var store = new FileZoomTokenStore(file, encrypt: s => "enc:" + s, decrypt: s => s) { ReadOnly = true };

            var loaded = await store.LoadAsync();
            Assert.Equal("a1", loaded?.AccessToken);
            await store.SaveAsync(new ZoomOAuthTokens { AccessToken = "a2", RefreshToken = "r2", ExpiresAt = 9 });
            Assert.Equal("a2", (await store.LoadAsync())?.AccessToken);   // the refreshed token lives in memory for the run
            await store.ClearAsync();
            Assert.Null(await store.LoadAsync());

            Assert.Equal(before, await File.ReadAllBytesAsync(file));     // the file was never written
        }
        finally { Directory.Delete(dir, true); }
    }
}
