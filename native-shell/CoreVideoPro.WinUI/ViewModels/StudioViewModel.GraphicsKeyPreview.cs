using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>The rail's live key preview seam (graphics 1.3.0, W4 Task 4.5), kept out of StudioViewModel.cs (strangler rule). The state and the
/// renewal live in <see cref="GraphicsKeyPreviewFeed"/>; this file only wires the bridge's events to it on the UI thread.</summary>
public sealed partial class StudioViewModel
{
    private Action? _graphicsKeyPreviewChanged;
    private GraphicsKeyPreviewFeed? _graphicsKeyPreview;

    private GraphicsKeyPreviewFeed KeyPreviewFeed => _graphicsKeyPreview ??= new GraphicsKeyPreviewFeed(_bridge as IGraphicsKeyPreviewTransport, () => _bridge.Running);

    /// <summary>The last key preview texture the core announced, or null before one arrived or after the lease stopped.</summary>
    internal GraphicsKeyPreviewSharedTexture? GraphicsKeyPreviewTexture => KeyPreviewFeed.Texture;

    /// <summary>The core's key preview state: <c>unsupported</c>, <c>off</c>, <c>starting</c> or <c>live</c>; empty before a snapshot.</summary>
    internal string GraphicsKeyPreviewState => KeyPreviewFeed.State;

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
        KeyPreviewFeed.ApplyState(_bridge.LastSnapshot?.GraphicsKeyPreview?.State);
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
        if (KeyPreviewFeed.ApplyTexture(texture)) _graphicsKeyPreviewChanged?.Invoke();
    });

    private void OnGraphicsKeyPreviewSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var state = snapshot.GraphicsKeyPreview?.State ?? "";
        RunOnUiThread(() => { if (KeyPreviewFeed.ApplyState(state)) _graphicsKeyPreviewChanged?.Invoke(); });
    }

    /// <summary>The layout probe's seam: the core's key preview state word, applied as a snapshot would.</summary>
    internal void ApplyGraphicsKeyPreviewStateForProbe(string state) { if (KeyPreviewFeed.ApplyState(state)) _graphicsKeyPreviewChanged?.Invoke(); }

    /// <summary>The rail stopped the lease (collapsed, tab left, window hidden): the old texture is no longer live.</summary>
    internal void GraphicsKeyPreviewLeaseStopped() => KeyPreviewFeed.LeaseStopped();

    /// <summary>Renews (<paramref name="leaseMs"/> &gt; 0) or ends (0) the lease with the core's own request. Runs on a pool thread.</summary>
    internal Task SendGraphicsKeyPreviewLeaseAsync(int leaseMs) => KeyPreviewFeed.SendLeaseAsync(leaseMs);
}
