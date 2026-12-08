using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the rail knows about the leased key preview, and how it renews the lease (W4 Task 4.5, fix round 1). XAML-free and
/// UI-thread-only except <see cref="SendLeaseAsync"/>.
///
/// The core announces a texture once per exporter and never again, while a snapshot's state word can be captured earlier than a fact and
/// arrive later. So a snapshot never erases a texture: only a newer fact replaces it, a replaced core (<see cref="IGraphicsKeyPreviewTransport.CoreGeneration"/>)
/// takes its predecessor's texture with it and its late or replayed facts are dropped, the shell stopping the lease retires it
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

    private GraphicsKeyPreviewSharedTexture? _texture;
    private int _seenGeneration;

    /// <summary>The newest texture the core announced, or null. Reading it first checks that the core is still the one that announced it:
    /// a respawned core takes its predecessor's frozen picture away, so the rail says "Starting the key preview…" until the new core's fact.</summary>
    internal GraphicsKeyPreviewSharedTexture? Texture { get { ObserveCore(); return _texture; } private set => _texture = value; }

    /// <summary>True when the core was replaced since the last look (and a texture went away with it).</summary>
    private bool ObserveCore()
    {
        var generation = _transport?.CoreGeneration ?? 0;
        if (generation == _seenGeneration) return false;
        _seenGeneration = generation;
        var had = _texture is not null;
        _texture = null;
        return had;
    }

    /// <summary>The core's state word (unsupported, off, starting, live), empty before the first snapshot.</summary>
    internal string State { get; private set; } = "";

    /// <summary>A fact always replaces the last one (facts share one ordered pipe, so the newest is the truth). True when it changed.</summary>
    internal bool ApplyTexture(GraphicsKeyPreviewSharedTexture texture)
    {
        ObserveCore(); // a fact from the new core arriving before anything noticed the respawn first retires the old picture
        if (!texture.IsValid) return false;
        // A fact stamped by a core that has since been replaced (late, or replayed from a cache) must never come back. 0 = unstamped.
        if (texture.CoreGeneration != 0 && texture.CoreGeneration < _seenGeneration) return false;
        var old = _texture;
        Texture = texture;
        return old is null || old.Epoch != texture.Epoch || old.Texture.SharedHandleHex != texture.Texture.SharedHandleHex ||
            old.Texture.Width != texture.Texture.Width || old.Texture.Height != texture.Texture.Height;
    }

    /// <summary>A snapshot's state word. It never erases a texture, except that <c>unsupported</c> means there is none to show.</summary>
    internal bool ApplyState(string? state)
    {
        state ??= "";
        var changed = ObserveCore() | state != State;
        State = state;
        if (state == "unsupported" && _texture is not null) { _texture = null; changed = true; }
        return changed;
    }

    /// <summary>The shell stopped the lease: the core retires the exporter, so the texture is no longer live.</summary>
    internal bool LeaseStopped()
    {
        var had = _texture is not null;
        _texture = null;
        return had;
    }

    /// <summary>Runs on a pool thread. A core that is not running, or a bridge without the transport, has nothing to renew.</summary>
    internal Task SendLeaseAsync(int leaseMs) =>
        _transport is null || !_running() ? Task.CompletedTask : _transport.SetGraphicsKeyPreviewDemandAsync(leaseMs);
}
