namespace CoreVideoPro.MediaCore.Services;

/// <summary>The app's own data folder, <c>%LOCALAPPDATA%\CoreVideoPro</c>, or the folder <see cref="RootVariable"/> names.
/// .NET resolves LocalApplicationData through the Known Folder API, which ignores a redirected <c>LOCALAPPDATA</c>, so an isolated run
/// (the outputs drill, final fix round 2) sets this variable and every shell store that defaults into the app folder follows it: the
/// logs, recent meetings, crash watermark and crash folder, telemetry consent, update dismissal, OAuth callback relay, support bundles,
/// RTMP ingest sources, graphics credentials and the Zoom token. Stores with their own override keep it (it wins).
/// Fix round 3: an override must be an absolute path. A blank or relative value is refused loudly (<see cref="StartupRefusal"/> stops the
/// app; <see cref="Root"/> throws), never used and never silently ignored, so it can neither write beside the install folder nor fall
/// back to the owner's folder.</summary>
public static class CoreVideoAppData
{
    public const string RootVariable = "COREVIDEO_APP_DATA_DIR";

    /// <summary>True when <see cref="RootVariable"/> is set (to any value; an invalid one is refused, not treated as unset).</summary>
    public static bool Overridden => Environment.GetEnvironmentVariable(RootVariable) is { Length: > 0 };

    public static string Root
    {
        get
        {
            var value = Environment.GetEnvironmentVariable(RootVariable);
            if (OverrideRefusal(RootVariable, value) is { } refusal) throw new InvalidOperationException(refusal);
            return ResolveRoot(value, Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData));
        }
    }

    /// <summary>The validated override folder, or null when it is not set. Throws with the refusal when it is set but invalid.</summary>
    public static string? ValidatedOverride()
    {
        var value = Environment.GetEnvironmentVariable(RootVariable);
        if (OverrideRefusal(RootVariable, value) is { } refusal) throw new InvalidOperationException(refusal);
        return string.IsNullOrEmpty(value) ? null : value;
    }

    public static string ResolveRoot(string? overrideRoot, string localAppData) =>
        string.IsNullOrWhiteSpace(overrideRoot) ? Path.Combine(localAppData, "CoreVideoPro") : overrideRoot;

    /// <summary>The owner's real app folder, <c>%LOCALAPPDATA%\CoreVideoPro</c> from the Known Folder API, whatever any override says.
    /// Tests and probes compare against it; nothing writes through it.</summary>
    public static string OwnerRoot() =>
        Path.GetFullPath(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CoreVideoPro"));

    /// <summary>True when <paramref name="path"/> is the owner's real app folder or inside it.</summary>
    public static bool IsUnderOwnerRoot(string path)
    {
        var owner = OwnerRoot().TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
        var full = Path.GetFullPath(path).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
        return full.StartsWith(owner, StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>Owner rule: tests and probes never touch real CoreVideoPro data. Points this process's app folder (and the media bin) at
    /// <paramref name="appDataFolder"/> through environment variables, so every store that defaults into the app folder follows it, and so
    /// does every child process this one starts (they inherit the environment): EngineHost and its logs, the native core, and the browser
    /// host's WebView2 profile (native/browser-host userDataFolder). Refuses a folder inside the owner's real app folder.</summary>
    public static string Isolate(string appDataFolder, string? mediaFolder = null)
    {
        var folder = Path.GetFullPath(appDataFolder);
        if (IsUnderOwnerRoot(folder))
            throw new InvalidOperationException($"Refusing to isolate into the owner's app folder: {folder}");
        Directory.CreateDirectory(folder);
        Environment.SetEnvironmentVariable(RootVariable, folder);
        Environment.SetEnvironmentVariable(MediaBinClassifier.MediaRootVariable, Path.GetFullPath(mediaFolder ?? Path.Combine(folder, "media")));
        return folder;
    }

    /// <summary>A path inside <see cref="Root"/>.</summary>
    public static string PathOf(params string[] parts) => Path.Combine([Root, .. parts]);

    /// <summary>Null when the folder override <paramref name="name"/> is unset or an absolute path; otherwise the refusal in words.</summary>
    public static string? OverrideRefusal(string name, string? value)
    {
        if (string.IsNullOrEmpty(value)) return null;
        if (string.IsNullOrWhiteSpace(value)) return $"{name} is set but blank; set it to an absolute folder or unset it. CoreVideo Pro did not start.";
        if (!Path.IsPathFullyQualified(value)) return $"{name} must be an absolute path, not '{value}'. CoreVideo Pro did not start.";
        return null;
    }

    /// <summary>The refusal for any invalid path override the app honours at startup (the app folder and the Zoom token file), or null.</summary>
    public static string? StartupRefusal() =>
        OverrideRefusal(RootVariable, Environment.GetEnvironmentVariable(RootVariable)) ??
        OverrideRefusal(FileZoomTokenStore.PathVariable, Environment.GetEnvironmentVariable(FileZoomTokenStore.PathVariable));
}
