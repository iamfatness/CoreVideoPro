namespace CoreVideoPro.WinUI.Services;

/// <summary>Owner rule: a verification run (<c>--verify-*</c>) never touches the owner's real settings or data. Every store that defaults
/// into %LOCALAPPDATA%\CoreVideoPro (sources workspace, Studio layout, the graphics document, the graphics asset cache, the production
/// output preferences, the Input roster and the media bin) honours an environment override, and <see cref="Apply"/> points all of them at the probe's report directory, so no
/// migration, backup flag or write can land in the real data.</summary>
internal static class VerificationIsolation
{
    internal const string OutputPreferencesFolderVariable = "COREVIDEO_OUTPUT_PREFS_DIR";
    internal const string GraphicsDocumentVariable = "COREVIDEO_GRAPHICS_DOCUMENT_PATH";
    internal const string GraphicsAssetRootVariable = "COREVIDEO_GRAPHICS_ASSET_ROOT";
    /// <summary>The Input 1-16 roster (final review I6: the outputs drill's input.assign calls persist into it).</summary>
    internal const string ShowInputRosterFolderVariable = "COREVIDEO_SHOW_INPUT_ROSTER_DIR";

    /// <summary>The folder an override names, or null when it is unset or empty.</summary>
    internal static string? IsolatedFolder(string variable) =>
        Environment.GetEnvironmentVariable(variable) is { Length: > 0 } folder ? folder : null;

    internal static bool IsVerificationRun(string[] args) => args.Length >= 2 && args[0].StartsWith("--verify-", StringComparison.Ordinal);

    /// <summary>Every variable <see cref="Apply"/> sets (tests snapshot and restore exactly these).</summary>
    internal static IReadOnlyList<string> Variables { get; } =
    [
        SourcesWorkspacePreferenceStore.PathEnvironmentVariable, StudioLayoutPreferenceService.PathEnvironmentVariable,
        GraphicsDocumentVariable, GraphicsAssetRootVariable, OutputPreferencesFolderVariable, ShowInputRosterFolderVariable,
        CoreVideoPro.MediaCore.Services.MediaBinClassifier.MediaRootVariable, CoreVideoPro.MediaCore.Services.CoreVideoAppData.RootVariable,
    ];

    /// <summary>The refusal for a verification run whose report folder would put its logs or data in the owner's app folder (or is not
    /// a usable path), or null. Program checks it before anything is configured, so a refusal writes nothing to owner paths.</summary>
    internal static string? Refusal(string[] args)
    {
        if (!IsVerificationRun(args)) return null;
        string folder;
        try
        {
            folder = Path.GetDirectoryName(Path.GetFullPath(args[^1])) ?? "";
        }
        catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException)
        {
            return $"The verification report path '{args[^1]}' is not usable ({ex.Message}). CoreVideo Pro did not start.";
        }

        // A root path (C:\) has no folder to put the run's logs and data in.
        if (folder.Length == 0)
            return $"The verification report path '{args[^1]}' is not a file in a folder. CoreVideo Pro did not start.";

        return CoreVideoPro.MediaCore.Services.CoreVideoAppData.IsUnderOwnerRoot(folder)
            ? $"The verification report folder {folder} is inside the owner's app folder; a probe never writes there. CoreVideo Pro did not start."
            : null;
    }

    internal static void Apply(string isolatedDirectory)
    {
        Directory.CreateDirectory(isolatedDirectory);
        Environment.SetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable, Path.Combine(isolatedDirectory, "isolated-sources-workspace.json"));
        Environment.SetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable, Path.Combine(isolatedDirectory, "isolated-studio-layout.json"));
        Environment.SetEnvironmentVariable(GraphicsDocumentVariable, Path.Combine(isolatedDirectory, "isolated-graphics", "default.json"));
        Environment.SetEnvironmentVariable(GraphicsAssetRootVariable, Path.Combine(isolatedDirectory, "isolated-graphics-assets"));
        Environment.SetEnvironmentVariable(OutputPreferencesFolderVariable, Path.Combine(isolatedDirectory, "isolated-output-preferences"));
        Environment.SetEnvironmentVariable(ShowInputRosterFolderVariable, Path.Combine(isolatedDirectory, "isolated-show-input-roster"));
        // The media bin and everything else that defaults into the app folder (recent meetings, crash watermark, consent, update dismissal,
        // OAuth relay, logs, ...), for this process and every child it starts (EngineHost, the core, the browser host).
        CoreVideoPro.MediaCore.Services.CoreVideoAppData.Isolate(Path.Combine(isolatedDirectory, "isolated-app-data"), Path.Combine(isolatedDirectory, "isolated-media"));
    }
}
