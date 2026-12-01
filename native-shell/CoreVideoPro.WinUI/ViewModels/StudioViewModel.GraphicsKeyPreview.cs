using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>The rail's live key preview seam (graphics 1.3.0, W4 Task 4.5), kept out of StudioViewModel.cs (strangler rule). It hands the
/// rail's ON AIR section three things: the leased core texture, the core's own state word, and the command that renews the lease.</summary>
public sealed partial class StudioViewModel
{
    private Action? _graphicsKeyPreviewChanged;
    private GraphicsKeyPreviewSharedTexture? _graphicsKeyPreviewTexture;
    private string _graphicsKeyPreviewStateSeen = "";

    /// <summary>The last key preview texture the core announced, or null before one arrived.</summary>
    internal GraphicsKeyPreviewSharedTexture? GraphicsKeyPreviewTexture => _graphicsKeyPreviewTexture;

    /// <summary>The core's key preview state: <c>unsupported</c>, <c>off</c>, <c>starting</c> or <c>live</c>; empty before a snapshot.</summary>
    internal string GraphicsKeyPreviewState => _bridge.LastSnapshot?.GraphicsKeyPreview?.State ?? "";

    /// <summary>The core epoch of the newest graphics snapshot; a new value means the core respawned.</summary>
    internal string GraphicsCoreEpoch => _bridge.LastSnapshot?.Graphics?.CoreEpoch ?? "";

    /// <summary>Raised on the UI thread when the texture or the state word changed. The first subscriber hooks the bridge; the last
    /// one leaving unhooks it, so a rail that is gone leaves no handler behind.</summary>
    internal event Action GraphicsKeyPreviewChanged
    {
        add { if (_graphicsKeyPreviewChanged is null) HookGraphicsKeyPreview(); _graphicsKeyPreviewChanged += value; }
        remove { _graphicsKeyPreviewChanged -= value; if (_graphicsKeyPreviewChanged is null) UnhookGraphicsKeyPreview(); }
    }

    private void HookGraphicsKeyPreview()
    {
        _bridge.GraphicsKeyPreviewSharedTextureReceived += OnGraphicsKeyPreviewTexture;
        _bridge.SnapshotChanged += OnGraphicsKeyPreviewSnapshot;
    }

    private void UnhookGraphicsKeyPreview()
    {
        _bridge.GraphicsKeyPreviewSharedTextureReceived -= OnGraphicsKeyPreviewTexture;
        _bridge.SnapshotChanged -= OnGraphicsKeyPreviewSnapshot;
    }

    private void OnGraphicsKeyPreviewTexture(GraphicsKeyPreviewSharedTexture texture) => RunOnUiThread(() =>
    {
        _graphicsKeyPreviewTexture = texture.IsValid ? texture : null;
        _graphicsKeyPreviewChanged?.Invoke();
    });

    private void OnGraphicsKeyPreviewSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var state = snapshot.GraphicsKeyPreview?.State ?? "";
        RunOnUiThread(() =>
        {
            if (state == _graphicsKeyPreviewStateSeen) return;
            _graphicsKeyPreviewStateSeen = state;
            // The core stopped rendering (lease ended or the core respawned): the old picture is no longer live.
            if (state is "off" or "starting" or "unsupported") _graphicsKeyPreviewTexture = null;
            _graphicsKeyPreviewChanged?.Invoke();
        });
    }

    /// <summary>Renews (<paramref name="leaseMs"/> &gt; 0) or ends (0) the core's key preview lease. Runs on a pool thread; a core that is
    /// not running has nothing to renew.</summary>
    internal Task SendGraphicsKeyPreviewLeaseAsync(int leaseMs) =>
        !_bridge.Running ? Task.CompletedTask : _bridge.SyncAsync([new NativeMediaCoreCommand
        {
            Type = "set-graphics-key-preview-demand",
            ExtensionData = new() { ["leaseMs"] = JsonSerializer.SerializeToElement(leaseMs) }
        }]);
}
