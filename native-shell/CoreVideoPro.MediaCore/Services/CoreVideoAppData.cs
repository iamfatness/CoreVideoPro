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

    /// <summary>The owner's real app folder, <c>%LOCALAPPDATA%\CoreVideoPro</c> from the Known Folder API, whatever any override says;
    /// null when the profile has no local application data folder (a service account), never a path resolved against the working
    /// directory. Tests and probes compare against it; nothing writes through it.</summary>
    public static string? OwnerRoot() => OwnerRootFrom(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData));

    /// <summary><see cref="OwnerRoot"/> for a given local application data folder ("" or relative: none).</summary>
    public static string? OwnerRootFrom(string? localAppData) =>
        string.IsNullOrWhiteSpace(localAppData) || !Path.IsPathFullyQualified(localAppData)
            ? null
            : Path.GetFullPath(Path.Combine(localAppData, "CoreVideoPro"));

    /// <summary>True when <paramref name="path"/> is the owner's real app folder or inside it (never when there is no owner folder).</summary>
    public static bool IsUnderOwnerRoot(string path) => IsUnder(path, OwnerRoot());

    /// <summary>True when <paramref name="path"/> is <paramref name="root"/> or inside it; false when either is missing.</summary>
    public static bool IsUnder(string? path, string? root)
    {
        if (string.IsNullOrWhiteSpace(path) || string.IsNullOrWhiteSpace(root)) return false;
        var owner = root.TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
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

    /// <summary>The one isolation every test project runs before any test (module initializers): a per-run folder
    /// <c>%TEMP%\CoreVideoPro-tests\&lt;prefix&gt;-&lt;pid&gt;-&lt;guid&gt;</c> becomes the app folder (<see cref="Isolate"/>), it is deleted
    /// when the process exits, and run folders older than a day (a killed run) are swept. Returns the run folder.</summary>
    public static string IsolateForTests(string prefix)
    {
        var parent = Path.Combine(Path.GetTempPath(), "CoreVideoPro-tests");
        var run = Path.Combine(parent, $"{prefix}-{Environment.ProcessId}-{Guid.NewGuid():N}");
        try
        {
            if (Directory.Exists(parent))
                foreach (var old in Directory.EnumerateDirectories(parent))
                    if (Directory.GetLastWriteTimeUtc(old) < DateTime.UtcNow.AddDays(-1))
                        try { Directory.Delete(old, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }

        Isolate(Path.Combine(run, "app-data"));
        AppDomain.CurrentDomain.ProcessExit += (_, _) =>
        {
            try { Directory.Delete(run, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        };
        return run;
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

    /// <summary>The refusal for any invalid path override the app honours at startup (the app folder, the Zoom token file and the
    /// account folder), or null.</summary>
    public static string? StartupRefusal() =>
        OverrideRefusal(RootVariable, Environment.GetEnvironmentVariable(RootVariable)) ??
        OverrideRefusal(FileZoomTokenStore.PathVariable, Environment.GetEnvironmentVariable(FileZoomTokenStore.PathVariable)) ??
        OverrideRefusal(AccountDirVariable, Environment.GetEnvironmentVariable(AccountDirVariable));

    /// <summary>Overrides the platform account folder (sign-in, lease, refresh credential, JWKS cache; platform phase 2 P1). Absolute only.</summary>
    public const string AccountDirVariable = "COREVIDEO_ACCOUNT_DIR";

    /// <summary>The platform account folder: <see cref="AccountDirVariable"/> when set, else <c>&lt;app folder&gt;\account</c>.
    /// Throws with the refusal when the override is blank or relative (never falls back to the owner's folder).</summary>
    public static string AccountDirectory()
    {
        var value = Environment.GetEnvironmentVariable(AccountDirVariable);
        if (OverrideRefusal(AccountDirVariable, value) is { } refusal) throw new InvalidOperationException(refusal);
        return string.IsNullOrEmpty(value) ? PathOf("account") : value;
    }
}
