using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the rail knows about the leased key preview, and how it renews the lease (W4 Task 4.5, fix round 1). XAML-free and
/// UI-thread-only except <see cref="SendLeaseAsync"/>.
///
/// The core announces a texture once per exporter and never again, while a snapshot's state word can be captured earlier than a fact and
/// arrive later. So a snapshot never erases a texture: only a newer fact replaces it, the shell stopping the lease retires it
/// (<see cref="LeaseStopped"/>; the exporter is gone, the handle is dead, and a new lease always re-announces), and the core saying
/// <c>unsupported</c> clears it. The renewal is the core's top-level request through <see cref="IGraphicsKeyPreviewTransport"/>: no
/// media-core-sync, no state capture, no shell snapshot.</summary>
internal sealed class GraphicsKeyPreviewFeed
{
    private readonly IGraphicsKeyPreviewTransport? _transport;
    private readonly Func<bool> _running;

    internal GraphicsKeyPreviewFeed(IGraphicsKeyPreviewTransport? transport, Func<bool> running)
    {
        _transport = transport;
        _running = running;
    }

    /// <summary>The newest texture the core announced, or null.</summary>
    internal GraphicsKeyPreviewSharedTexture? Texture { get; private set; }

    /// <summary>The core's state word (unsupported, off, starting, live), empty before the first snapshot.</summary>
    internal string State { get; private set; } = "";

    /// <summary>A fact always replaces the last one (facts share one ordered pipe, so the newest is the truth). True when it changed.</summary>
    internal bool ApplyTexture(GraphicsKeyPreviewSharedTexture texture)
    {
        if (!texture.IsValid) return false;
        var old = Texture;
        Texture = texture;
        return old is null || old.Epoch != texture.Epoch || old.Texture.SharedHandleHex != texture.Texture.SharedHandleHex ||
            old.Texture.Width != texture.Texture.Width || old.Texture.Height != texture.Texture.Height;
    }

    /// <summary>A snapshot's state word. It never erases a texture, except that <c>unsupported</c> means there is none to show.</summary>
    internal bool ApplyState(string? state)
    {
        state ??= "";
        var changed = state != State;
        State = state;
        if (state == "unsupported" && Texture is not null) { Texture = null; changed = true; }
        return changed;
    }

    /// <summary>The shell stopped the lease: the core retires the exporter, so the texture is no longer live.</summary>
    internal bool LeaseStopped()
    {
        var had = Texture is not null;
        Texture = null;
        return had;
    }

    /// <summary>Runs on a pool thread. A core that is not running, or a bridge without the transport, has nothing to renew.</summary>
    internal Task SendLeaseAsync(int leaseMs) =>
        _transport is null || !_running() ? Task.CompletedTask : _transport.SetGraphicsKeyPreviewDemandAsync(leaseMs);
}
