namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// QA only (#1426 Task 8): lets the control API's <c>zoom.join</c> join the SYNTHETIC meeting without a Zoom sign-in, the same
/// owned join (<c>sdkJwt: "synthetic"</c>) every in-app fake-engine probe uses. Both must hold: the app was launched with
/// <c>COREVIDEO_ZOOM_ENGINE_PATH</c> naming <c>corevideo-zoom-engine-fake.exe</c>, and <c>COREVIDEO_SYNTHETIC_ZOOM_JOIN=1</c>.
/// The fake engine cannot reach a real meeting, so this never bypasses sign-in for a real Zoom join.
/// </summary>
public static class SyntheticZoomJoin
{
    public const string FlagEnvVar = "COREVIDEO_SYNTHETIC_ZOOM_JOIN";
    public const string FakeEngineFileName = "corevideo-zoom-engine-fake.exe";
    public const string SyntheticSdkJwt = "synthetic";

    public static bool Allowed(string? explicitEnginePath, string? flag) =>
        flag == "1"
        && !string.IsNullOrWhiteSpace(explicitEnginePath)
        && string.Equals(Path.GetFileName(explicitEnginePath.Trim()), FakeEngineFileName, StringComparison.OrdinalIgnoreCase);

    public static bool AllowedNow() =>
        Allowed(Environment.GetEnvironmentVariable(MediaCorePaths.ZoomEnginePathEnvVar), Environment.GetEnvironmentVariable(FlagEnvVar));
}
