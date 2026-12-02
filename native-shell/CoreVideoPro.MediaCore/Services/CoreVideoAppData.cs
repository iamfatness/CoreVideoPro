namespace CoreVideoPro.MediaCore.Services;

/// <summary>The app's own data folder, <c>%LOCALAPPDATA%\CoreVideoPro</c>, or the folder <see cref="RootVariable"/> names.
/// .NET resolves LocalApplicationData through the Known Folder API, which ignores a redirected <c>LOCALAPPDATA</c>, so an isolated run
/// (the outputs drill, final fix round 2) sets this variable and every shell store that defaults into the app folder follows it: the
/// logs, recent meetings, crash watermark and crash folder, telemetry consent, update dismissal, OAuth callback relay, support bundles,
/// OHG show config, RTMP ingest sources, graphics credentials and the Zoom token. Stores with their own override keep it (it wins).</summary>
public static class CoreVideoAppData
{
    public const string RootVariable = "COREVIDEO_APP_DATA_DIR";

    /// <summary>True when <see cref="RootVariable"/> points the app at another folder.</summary>
    public static bool Overridden => !string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable(RootVariable));

    public static string Root =>
        ResolveRoot(Environment.GetEnvironmentVariable(RootVariable), Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData));

    public static string ResolveRoot(string? overrideRoot, string localAppData) =>
        string.IsNullOrWhiteSpace(overrideRoot) ? Path.Combine(localAppData, "CoreVideoPro") : overrideRoot;

    /// <summary>A path inside <see cref="Root"/>.</summary>
    public static string PathOf(params string[] parts) => Path.Combine([Root, .. parts]);
}
