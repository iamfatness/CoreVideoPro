using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W6 fix round 1: the graphics acceptance probe refuses to start its core unless LOCALAPPDATA, APPDATA and the browser host's
/// WebView2 user-data folder all resolve inside the run's evidence folder (owner rule: nothing under %LOCALAPPDATA%\CoreVideoPro is touched).</summary>
public sealed class OwnerDataGuardTests
{
    private static readonly string Evidence = Path.Combine(Path.GetTempPath(), "gfx-acceptance-guard-test");
    private const string OwnerLocal = @"C:\Users\owner\AppData\Local", OwnerRoaming = @"C:\Users\owner\AppData\Roaming";

    private static Dictionary<string, string> Redirected() => OwnerDataGuard.Redirect(Evidence).ToDictionary(p => p.Name, p => p.Value);

    [Fact]
    public void TheRedirectedEnvironmentPasses()
    {
        var environment = Redirected();
        Assert.Null(OwnerDataGuard.Refusal(environment, Evidence, OwnerLocal, OwnerRoaming));
        Assert.Equal(OwnerDataGuard.BrowserHostUserData(environment[OwnerDataGuard.LocalAppData]), environment[OwnerDataGuard.WebViewUserData]);
        Assert.Equal(OwnerDataGuard.BrowserHostUserData(environment[OwnerDataGuard.LocalAppData], environment[OwnerDataGuard.AppDataRoot]), environment[OwnerDataGuard.WebViewUserData]);
        Assert.StartsWith(Path.GetFullPath(Evidence), environment[OwnerDataGuard.WebViewUserData], StringComparison.OrdinalIgnoreCase);
    }

    [Theory]
    [InlineData(OwnerDataGuard.LocalAppData)]
    [InlineData(OwnerDataGuard.AppData)]
    [InlineData(OwnerDataGuard.AppDataRoot)]
    [InlineData(OwnerDataGuard.WebViewUserData)]
    public void AMissingVariableRefusesAndNamesIt(string name)
    {
        var environment = Redirected();
        environment.Remove(name);
        var refusal = OwnerDataGuard.Refusal(environment, Evidence, OwnerLocal, OwnerRoaming);
        Assert.NotNull(refusal);
        Assert.Contains(name, refusal);
    }

    [Fact]
    public void TheOwnersLocalAppDataRefusesAndNamesThePath()
    {
        var environment = Redirected();
        environment[OwnerDataGuard.LocalAppData] = OwnerLocal;
        var refusal = OwnerDataGuard.Refusal(environment, Evidence, OwnerLocal, OwnerRoaming);
        Assert.NotNull(refusal);
        Assert.Contains(OwnerLocal, refusal);
        Assert.Contains("was not started", refusal);
    }

    [Fact]
    public void AWebViewFolderOutsideTheEvidenceRefuses()
    {
        var environment = Redirected();
        environment[OwnerDataGuard.WebViewUserData] = Path.Combine(OwnerLocal, "CoreVideoPro", "browser-host");
        var refusal = OwnerDataGuard.Refusal(environment, Evidence, OwnerLocal, OwnerRoaming);
        Assert.Contains(Path.Combine(OwnerLocal, "CoreVideoPro", "browser-host"), refusal);
    }

    [Fact]
    public void ASiblingFolderWithTheSamePrefixIsOutside()
    {
        var environment = Redirected();
        environment[OwnerDataGuard.AppData] = Evidence + "-other";
        Assert.NotNull(OwnerDataGuard.Refusal(environment, Evidence, OwnerLocal, OwnerRoaming));
    }

    [Fact]
    public void AnEvidenceFolderTooLongForTheBrowserHostRefuses()
    {
        var evidence = Path.Combine(Path.GetTempPath(), new string('e', 250));
        var environment = OwnerDataGuard.Redirect(evidence).ToDictionary(p => p.Name, p => p.Value);
        var refusal = OwnerDataGuard.Refusal(environment, evidence, OwnerLocal, OwnerRoaming);
        Assert.NotNull(refusal);
        Assert.Contains("characters", refusal);
    }

    [Fact]
    public void AnEvidenceFolderInsideTheOwnersCoreVideoProFolderRefuses()
    {
        var evidence = Path.Combine(OwnerLocal, "CoreVideoPro", "probe");
        var environment = OwnerDataGuard.Redirect(evidence).ToDictionary(p => p.Name, p => p.Value);
        var refusal = OwnerDataGuard.Refusal(environment, evidence, OwnerLocal, OwnerRoaming);
        Assert.NotNull(refusal);
        Assert.Contains("overlaps the owner's", refusal);
    }

    /// <summary>The browser host honours COREVIDEO_APP_DATA_DIR before LOCALAPPDATA (2026-12-20), so an app folder override pointing
    /// at the owner's folder is refused even when LOCALAPPDATA is redirected.</summary>
    [Fact]
    public void AnAppFolderOverrideAtTheOwnersFolderIsRefused()
    {
        var environment = Redirected();
        environment[OwnerDataGuard.AppDataRoot] = Path.Combine(OwnerLocal, "CoreVideoPro");
        var refusal = OwnerDataGuard.Refusal(environment, Evidence, OwnerLocal, OwnerRoaming);
        Assert.NotNull(refusal);
        Assert.Contains(OwnerDataGuard.AppDataRoot, refusal);
    }
}
