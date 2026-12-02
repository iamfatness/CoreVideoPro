using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Fix round 4 (re-review A): the hand-registered <c>"exe" "%1"</c> protocol makes the browser-launched copy redirect a Launch
/// activation, whose arguments carry the callback. The running app now reads them as an extra source after the pending file, and each
/// callback is handled once. A normal user's path is unchanged: the pending file still comes first and is still consumed.</summary>
[Collection("PreferenceEnvironment")]
public sealed class OAuthActivationCallbackTests
{
    private const string Callback = "corevideo://oauth/callback?code=abc&state=xyz";

    [Theory]
    [InlineData("\"" + Callback + "\"", Callback)]
    [InlineData("\"C:\\Program Files\\CoreVideo Pro\\CoreVideoPro.WinUI.exe\" \"" + Callback + "\"", Callback)]
    [InlineData(Callback, Callback)]
    [InlineData("corevideopro://oauth/callback?code=1", "corevideopro://oauth/callback?code=1")]
    public void ALaunchActivationsArgumentsCarryTheCallback(string arguments, string expected) =>
        Assert.Equal(expected, OAuthCallbackRelay.FindCallbackInLaunchArguments(arguments));

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("--verify-studio-layout report.json")]
    [InlineData("\"https://corevideo.iamfatness.us/oauth/callback?code=1\"")]
    public void ALaunchWithoutACallbackGivesNone(string? arguments) =>
        Assert.Null(OAuthCallbackRelay.FindCallbackInLaunchArguments(arguments));

    [Fact]
    public void TheNormalPathIsUnchangedThePendingFileComesFirstAndTheArgumentsCopyIsADuplicate()
    {
        var drained = 0;
        var plan = OAuthCallbackRelay.ActivationCallbacks(activationCallback: null, commandLine: ["CoreVideoPro.WinUI.exe"],
            drainPending: () => { drained++; return Callback; }, launchArguments: () => "\"" + Callback + "\"", log: _ => { });
        Assert.Equal([Callback, Callback], plan);   // the file's copy first, as today; the arguments copy after it
        Assert.Equal(1, drained);                  // the pending file is still consumed
        var dedup = new OAuthCallbackDedup();
        Assert.Equal([Callback], plan.Where(dedup.TryClaim));   // handled exactly once
    }

    [Fact]
    public void AnIsolatedPrimaryWithNoPendingFileHandlesTheArgumentsCopy()
    {
        var plan = OAuthCallbackRelay.ActivationCallbacks(null, ["CoreVideoPro.WinUI.exe"], () => null, () => "\"" + Callback + "\"", _ => { });
        Assert.Equal([Callback], plan);
    }

    [Fact]
    public void AProtocolActivationIsHandledAloneAsBefore()
    {
        var drained = 0;
        var plan = OAuthCallbackRelay.ActivationCallbacks(Callback, [], () => { drained++; return null; }, () => null, _ => { });
        Assert.Equal([Callback], plan);
        Assert.Equal(0, drained);
    }

    [Fact]
    public void ALaunchWithNoCallbackAnywhereHandlesNothing() =>
        Assert.Empty(OAuthCallbackRelay.ActivationCallbacks(null, ["CoreVideoPro.WinUI.exe"], () => null, () => null, _ => { }));

    // Fix round 5: the coordinator's HandleActivationArguments passes ExtractFromActivation(args) as activationCallback; for a Launch
    // that is the primary's own command line. A callback there is handled alone, before the pending file is touched, as before.
    [Fact]
    public void ACallbackOnThePrimarysOwnCommandLineIsHandledAloneAsBefore()
    {
        var drained = 0;
        string[] commandLine = ["CoreVideoPro.WinUI.exe", Callback];
        var plan = OAuthCallbackRelay.ActivationCallbacks(AppActivationCoordinator.FindOAuthCallbackUrl(commandLine), commandLine,
            () => { drained++; return "corevideo://oauth/callback?code=other"; }, () => "\"corevideo://oauth/callback?code=launch\"", _ => { });
        Assert.Equal([Callback], plan);
        Assert.Equal(0, drained);
    }

    // Fix round 5: reading the Launch arguments on the activation worker thread can never throw into the running app.
    [Fact]
    public void AThrowingLaunchArgumentsReadIsLoggedAndTheOtherSourcesStillCount()
    {
        var log = new List<string>();
        var plan = OAuthCallbackRelay.ActivationCallbacks(null, ["CoreVideoPro.WinUI.exe"], () => Callback,
            () => throw new InvalidOperationException("RPC_E_WRONG_THREAD"), log.Add);
        Assert.Equal([Callback], plan);
        Assert.Contains(log, l => l.Contains("launch arguments") && l.Contains("RPC_E_WRONG_THREAD"));
    }

    [Fact]
    public void TheDedupClaimsEachCallbackOnceAndStaysBounded()
    {
        var dedup = new OAuthCallbackDedup();
        Assert.True(dedup.TryClaim(Callback));
        Assert.False(dedup.TryClaim(Callback));
        Assert.True(dedup.TryClaim(Callback + "2"));
        for (var i = 0; i < 100; i++) dedup.TryClaim("corevideo://oauth/callback?code=" + i);
        Assert.True(dedup.Count <= OAuthCallbackDedup.Capacity);
    }

    // Re-review B: only the outputs drill's app raises the isolated-primary marker, never a --verify-* probe.
    [Theory]
    [InlineData("1", true)]
    [InlineData(null, false)]
    [InlineData("", false)]
    [InlineData("0", false)]
    [InlineData("true", false)]
    public void OnlyTheDrillVariableRaisesTheMarker(string? value, bool drill) =>
        Assert.Equal(drill, AppActivationCoordinator.IsOutputsDrillRun(value));

    [Fact]
    public void AVerificationRunNeverSetsTheDrillVariable()
    {
        var folder = Path.Combine(Path.GetTempPath(), $"corevideo-verify-{Guid.NewGuid():N}");
        var names = new[] { AppActivationCoordinator.OutputsDrillVariable, CoreVideoPro.MediaCore.Services.CoreVideoAppData.RootVariable };
        var saved = names.ToDictionary(n => n, Environment.GetEnvironmentVariable);
        try
        {
            Environment.SetEnvironmentVariable(AppActivationCoordinator.OutputsDrillVariable, null);
            VerificationIsolation.Apply(folder);
            Assert.False(AppActivationCoordinator.IsOutputsDrillRun(Environment.GetEnvironmentVariable(AppActivationCoordinator.OutputsDrillVariable)));
        }
        finally
        {
            foreach (var (name, value) in saved) Environment.SetEnvironmentVariable(name, value);
            try { Directory.Delete(folder, true); } catch (IOException) { }
        }
    }

    // Re-review D: the browser-launched copy keeps its log out of the owner's folder while the drill's marker is up.
    [Theory]
    [InlineData(true, true, false, true)]
    [InlineData(true, false, false, false)]
    [InlineData(false, true, false, false)]
    [InlineData(true, true, true, false)]
    public void TheCallbackCopyLogsAsideOnlyWhileTheDrillMarkerIsUp(bool markerUp, bool hasCallback, bool isDrillItself, bool aside) =>
        Assert.Equal(aside, AppActivationCoordinator.ShouldLogAside(markerUp, hasCallback, isDrillItself));
}
