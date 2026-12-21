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
    private const string BS = "\\";

    [Fact]
    public void TheRootIsTheOverrideWhenSetAndTheAppFolderOtherwise()
    {
        var local = Path.Combine(Path.GetTempPath(), "fake-local");
        Assert.Equal(Path.Combine(local, "CoreVideoPro"), CoreVideoAppData.ResolveRoot(null, local));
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
                ["media bin"] = MediaBinClassifier.ResolveDefaultMediaRoot(null, "C:\\unused", isolated),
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

    // Fix round 3 (re-review 1): the read-only owner-token mode is gone. A meeting run uses a drill-owned token file, written normally.
    [Fact]
    public async Task TheTokenStoreWritesARefreshedTokenToItsOwnFile()
    {
        var dir = Path.Combine(Path.GetTempPath(), $"cvp-token-{Guid.NewGuid():N}");
        var file = Path.Combine(dir, "zoom-oauth.json");
        try
        {
            var store = new FileZoomTokenStore(file);
            await store.SaveAsync(new ZoomOAuthTokens { AccessToken = "a2", RefreshToken = "r2", ExpiresAt = 9 });
            Assert.Equal("r2", (await new FileZoomTokenStore(file).LoadAsync())?.RefreshToken);
            Assert.Null(typeof(FileZoomTokenStore).GetProperty("ReadOnly"));
            Assert.Null(typeof(FileZoomTokenStore).GetField("ReadOnlyVariable"));
        }
        finally { if (Directory.Exists(dir)) Directory.Delete(dir, true); }
    }

    // Fix round 3 (re-review 3): an override must be an absolute path; blank or relative is refused loudly, never used and never ignored.
    [Theory]
    [InlineData(null, false)]
    [InlineData("", false)]
    [InlineData("   ", true)]
    [InlineData("relative" + BS + "app", true)]
    [InlineData(BS + "rooted-no-drive", true)]
    [InlineData("C:" + BS + "drill" + BS + "app", false)]
    public void AnOverrideMustBeAnAbsolutePath(string? value, bool refused)
    {
        var refusal = CoreVideoAppData.OverrideRefusal(CoreVideoAppData.RootVariable, value);
        Assert.Equal(refused, refusal is not null);
        if (refused) Assert.Contains(CoreVideoAppData.RootVariable, refusal);
    }

    [Theory]
    [InlineData(CoreVideoAppData.RootVariable)]
    [InlineData(FileZoomTokenStore.PathVariable)]
    public void ABlankOrRelativeOverrideRefusesStartupAndIsNeverUsed(string variable)
    {
        var previous = Environment.GetEnvironmentVariable(variable);
        try
        {
            foreach (var bad in new[] { "   ", "relative-folder" })
            {
                Environment.SetEnvironmentVariable(variable, bad);
                var refusal = CoreVideoAppData.StartupRefusal();
                Assert.NotNull(refusal);
                Assert.Contains(variable, refusal);
                if (variable == CoreVideoAppData.RootVariable)
                {
                    Assert.Throws<InvalidOperationException>(() => CoreVideoAppData.Root);
                    Assert.Throws<InvalidOperationException>(() => DiagnosticLog.ResolveLogPath("launch.log").Length);
                }
                Assert.Throws<InvalidOperationException>(() => FileZoomTokenStore.DefaultTokenStorePath());
            }
            Environment.SetEnvironmentVariable(variable, Path.Combine(Path.GetTempPath(), "cvp-ok"));
            Assert.Null(CoreVideoAppData.StartupRefusal());
        }
        finally { Environment.SetEnvironmentVariable(variable, previous); }
    }

    // Platform phase 2 (P1): the account folder is <app folder>\account, or COREVIDEO_ACCOUNT_DIR, which must be absolute.
    [Fact]
    public void Account_dir_override_blank_or_relative_refuses_startup()
    {
        var previous = Environment.GetEnvironmentVariable(CoreVideoAppData.AccountDirVariable);
        try
        {
            Assert.Equal("COREVIDEO_ACCOUNT_DIR", CoreVideoAppData.AccountDirVariable);
            Environment.SetEnvironmentVariable(CoreVideoAppData.AccountDirVariable, null);
            Assert.Equal(CoreVideoAppData.PathOf("account"), CoreVideoAppData.AccountDirectory());

            foreach (var bad in new[] { "   ", "relative-folder", BS + "rooted-no-drive" })
            {
                Environment.SetEnvironmentVariable(CoreVideoAppData.AccountDirVariable, bad);
                var refusal = CoreVideoAppData.StartupRefusal();
                Assert.NotNull(refusal);
                Assert.Contains("COREVIDEO_ACCOUNT_DIR", refusal);
                Assert.Throws<InvalidOperationException>(() => CoreVideoAppData.AccountDirectory());
            }

            var isolated = Path.Combine(Path.GetTempPath(), $"cvp-account-{Guid.NewGuid():N}");
            Environment.SetEnvironmentVariable(CoreVideoAppData.AccountDirVariable, isolated);
            Assert.Null(CoreVideoAppData.StartupRefusal());
            Assert.Equal(isolated, CoreVideoAppData.AccountDirectory());
        }
        finally { Environment.SetEnvironmentVariable(CoreVideoAppData.AccountDirVariable, previous); }
    }
}
