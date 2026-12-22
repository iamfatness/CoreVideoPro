using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Show graphics export and import (P5). One <see cref="GraphicsShowFileService"/> serves the Manage dialogs and the control API.
/// The decisions live in MediaCore and are unit-tested there; this partial only wires the service to the live library, designs,
/// playout, image folder, snapshot and scene names.</summary>
public sealed partial class StudioViewModel
{
    private GraphicsShowFileService? _graphicsShowFile;

    public GraphicsShowFileService GraphicsShowFile => _graphicsShowFile ??= new(GraphicsLibrary, GraphicsDesigns, GraphicsPlayout,
        () => GraphicsWorkspace.AssetRootPath, () => _bridge.LastSnapshot?.Graphics, () => GraphicsTieSceneNames,
        GraphicsShowFileAppVersion(), () => DateTimeOffset.Now, () => Guid.NewGuid().ToString("N")[..6]);

    /// <summary>The build version written into an export's manifest (the informational version, without its commit suffix).</summary>
    private static string GraphicsShowFileAppVersion() => Services.AppAbout.Version;
}
