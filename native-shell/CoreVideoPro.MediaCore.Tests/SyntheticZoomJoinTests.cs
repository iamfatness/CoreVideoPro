using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The QA-only synthetic join (#1426 Task 8): the control API's zoom.join may skip the Zoom sign-in only when the app is
/// explicitly launched against the fake engine AND with the synthetic flag, the same owned join every in-app fake-engine probe uses.
/// Anything else keeps the sign-in gate.</summary>
public sealed class SyntheticZoomJoinTests
{
    private const string Fake = @"C:\repo\native\build-dev\corevideo-zoom-engine-fake.exe";

    [Theory]
    [InlineData(Fake, "1", true)]
    [InlineData(@"C:\repo\native\build-dev\CoreVideo-Zoom-Engine-FAKE.exe", "1", true)]
    [InlineData(Fake, null, false)]                                    // the flag alone decides nothing...
    [InlineData(Fake, "0", false)]
    [InlineData(Fake, "true", false)]                                  // ...and only "1" counts
    [InlineData(@"C:\repo\native\build-dev\corevideo-zoom-engine.exe", "1", false)] // the real engine never skips sign-in
    [InlineData(null, "1", false)]                                     // no explicit engine override: never
    [InlineData("", "1", false)]
    [InlineData(@"C:\evil\corevideo-zoom-engine-fake.exe.real.exe", "1", false)]
    public void OnlyTheExplicitFakeEngineWithTheFlagSkipsSignIn(string? enginePath, string? flag, bool expected) =>
        Assert.Equal(expected, SyntheticZoomJoin.Allowed(enginePath, flag));
}
