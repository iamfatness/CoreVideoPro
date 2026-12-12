using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Routes media-core frame metadata to program, preview, and multiview surfaces.
/// Computes FPS locally; shared-texture handles are queued but not presented yet.
/// </summary>
public sealed class VideoSurfaceCoordinator : IDisposable
{
    private const int UiUpdateIntervalMs = 16;

    /// <summary>
    /// The structural identity of a multiview layout: the ordered tiles' slot, source, rect AND
    /// label. A change in any of them is a structural change that must reach the overlay
    /// (#478 L4: without the label, a "no video: subscription limit" notice on a PGM/PVW cell or
    /// a wall tile reached <c>MultiviewTileRects</c> only when something else refreshed).
    /// </summary>
    public static string MultiviewLayoutSignature(IReadOnlyList<MultiviewTile> tiles) =>
        string.Join(
            "|",
            tiles.Select(tile =>
                $"{tile.Slot}:{tile.SourceId}:{tile.X:F3},{tile.Y:F3},{tile.W:F3},{tile.H:F3}:{tile.Label}"));

    private readonly object _gate = new();
    private readonly Dictionary<string, FrameRateTracker> _trackers = new(StringComparer.Ordinal);
    private readonly Dictionary<string, VideoSurfaceState> _participantSurfaces = new(StringComparer.Ordinal);
    private readonly Dictionary<string, SharedTextureHandle> _participantSharedHandles = new(StringComparer.Ordinal);
    private readonly Dictionary<string, VideoSurfaceState> _captureDeviceSurfaces = new(StringComparer.Ordinal);
    private readonly Dictionary<string, ZoomVideoFrame> _pendingFrames = new(StringComparer.Ordinal);
    private readonly Dictionary<string, long> _lastUiUpdateMs = new(StringComparer.Ordinal);
    // Milliseconds clock for the UI throttle and frame timestamps. Tests pass a manual clock so the
    // 16 ms throttle window is decided by the test, not by how fast a CI machine runs (#1403).
    private readonly Func<long> _nowMs;
    private readonly Dictionary<string, int> _lastAppliedFrameId = new(StringComparer.Ordinal);
    private readonly Timer? _uiFlushTimer;
    private readonly Action<string, Exception>? _reportCallbackFailure;
    private VideoSurfaceState _programSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Program, "program", "Program");
    private string _lastProgramSharedSignature = "";
    private VideoSurfaceState _previewSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Preview, "preview", "Preview");
    // The core-composited PREVIEW bus surface (its own single swap chain), fed by the
    // preview-shared-texture event — separate from _previewSurface (the single-source
    // fallback slate) so retiring the composite reverts cleanly to that path.
    private VideoSurfaceState _previewCompositeSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Preview, "preview", "Preview");
    private string _lastPreviewSharedSignature = "";
    private bool _hasPreviewComposite;
    private VideoSurfaceState _multiviewSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Multiview, "multiview", "Multiview");
    private IReadOnlyList<MultiviewTile> _multiviewTileRects = [];
    private string _lastMultiviewSharedSignature = "";
    private string _previewParticipantId = string.Empty;
    private string _compositorRenderer = "software";

    // The media core / compositor is ALWAYS ON. This flag tracks whether the operator has
    // subscribed the raw Zoom capture spine. It only gates per-participant Zoom frames — the
    // always-on program/compositor output is never gated on it.
    private bool _zoomCaptureSubscribed;

    public event Action? SurfacesChanged;

    public VideoSurfaceCoordinator() : this(startUiFlushTimer: true) { }

    /// <param name="startUiFlushTimer">Tests drive <see cref="OnUiFlushTimer"/> directly instead of the thread-pool timer.</param>
    /// <param name="reportCallbackFailure">Where a failed timer flush is reported; null = launch.log.</param>
    /// <param name="nowMs">Milliseconds clock; null = <see cref="Environment.TickCount64"/>.</param>
    internal VideoSurfaceCoordinator(bool startUiFlushTimer, Action<string, Exception>? reportCallbackFailure = null, Func<long>? nowMs = null)
    {
        _reportCallbackFailure = reportCallbackFailure;
        _nowMs = nowMs ?? (static () => Environment.TickCount64);
        if (startUiFlushTimer)
        {
            _uiFlushTimer = new Timer(_ => OnUiFlushTimer(), null, UiUpdateIntervalMs, UiUpdateIntervalMs);
        }
    }

    public VideoSurfaceState ProgramSurface
    {
        get
        {
            lock (_gate)
            {
                return _programSurface;
            }
        }
    }

    public VideoSurfaceState PreviewSurface
    {
        get
        {
            lock (_gate)
            {
                return _previewSurface;
            }
        }
    }

    /// <summary>
    /// The ONE core-composited PREVIEW shared-texture surface (single swap chain), mirroring
    /// the program path. Valid only while <see cref="HasPreviewComposite"/> is true; otherwise
    /// the operator preview falls back to the single-source <see cref="PreviewSurface"/> path.
    /// </summary>
    public VideoSurfaceState PreviewCompositeSurface
    {
        get
        {
            lock (_gate)
            {
                return _previewCompositeSurface;
            }
        }
    }

    /// <summary>
    /// True once the core has composited a multi-layer PREVIEW scene into its own shared
    /// texture. The single-source preview resolution is used only while this is false.
    /// </summary>
    public bool HasPreviewComposite
    {
        get
        {
            lock (_gate)
            {
                return _hasPreviewComposite;
            }
        }
    }

    /// <summary>
    /// The ONE core-composited multiview shared texture surface (single swap chain), mirroring
    /// the program path. Presented by a single VideoSurfaceHost with a transparent click overlay.
    /// </summary>
    public VideoSurfaceState MultiviewSurface
    {
        get
        {
            lock (_gate)
            {
                return _multiviewSurface;
            }
        }
    }

    /// <summary>
    /// Normalized [0,1] tile rects for the multiview click overlay + labels. Updated only on a
    /// structural layout change (rare), never per frame.
    /// </summary>
    public IReadOnlyList<MultiviewTile> MultiviewTileRects
    {
        get
        {
            lock (_gate)
            {
                return _multiviewTileRects;
            }
        }
    }

    public IReadOnlyList<ParticipantSurfaceTile> BuildMultiviewTiles(IReadOnlyList<Participant> participants)
    {
        lock (_gate)
        {
            return participants
                .Select((participant, index) =>
                {
                    var key = ParticipantKey(participant.Id);
                    var surface = _participantSurfaces.TryGetValue(key, out var existing)
                        ? existing
                        : VideoSurfaceState.Waiting(VideoSurfaceKind.Multiview, key, participant.Name);
                    // Prefer the participant's GPU shared texture (smooth multiview)
                    // over the base64 thumbnail when available.
                    if (_participantSharedHandles.TryGetValue(key, out var gpuHandle) && gpuHandle.IsValid)
                    {
                        surface = surface.WithSharedHandle(gpuHandle);
                    }
                    return new ParticipantSurfaceTile
                    {
                        Participant = participant,
                        Surface = surface,
                        SourceIndex = index + 1
                    };
                })
                .ToList();
        }
    }

    public IReadOnlyDictionary<string, VideoSurfaceState> CaptureDeviceSurfaces
    {
        get
        {
            lock (_gate)
            {
                return _captureDeviceSurfaces.ToDictionary(pair => pair.Key, pair => pair.Value, StringComparer.Ordinal);
            }
        }
    }

    public void SetZoomCaptureSubscribed(bool subscribed, string? compositorRenderer = null)
    {
        lock (_gate)
        {
            _zoomCaptureSubscribed = subscribed;
            if (!string.IsNullOrWhiteSpace(compositorRenderer))
            {
                _compositorRenderer = compositorRenderer;
            }

            if (!subscribed)
            {
                // Drop per-participant Zoom frame state, but keep the program surface as-is:
                // the compositor is always on and keeps publishing program frames. The preview
                // (which mirrors a participant feed) falls back to a "capture paused" slate
                // instead of a hard "waiting for compositor output".
                _trackers.Remove("program");
                foreach (var key in _participantSurfaces.Keys.ToList())
                {
                    _trackers.Remove(key);
                }

                _participantSurfaces.Clear();
                _pendingFrames.Clear();
                _lastUiUpdateMs.Clear();
                _lastAppliedFrameId.Clear();
                _compositorRenderer = "software";
                _previewSurface = VideoSurfaceState.CapturePaused(VideoSurfaceKind.Preview, "preview", "Preview");
            }
        }

        NotifyChanged();
    }

    public void SetPreviewParticipant(string? participantId)
    {
        lock (_gate)
        {
            _previewParticipantId = string.IsNullOrWhiteSpace(participantId) ? string.Empty : participantId;
            if (_participantSurfaces.TryGetValue(ParticipantKey(_previewParticipantId), out var participantSurface) &&
                participantSurface.LastFrame is not null)
            {
                _previewSurface = participantSurface with
                {
                    SurfaceKey = "preview",
                    Kind = VideoSurfaceKind.Preview,
                    Title = "Preview"
                };
            }
        }

        NotifyChanged();
    }

    public void OnZoomVideoFrame(ZoomVideoFrame frame)
    {
        // Per-participant raw frames only arrive while capture is subscribed.
        if (!_zoomCaptureSubscribed || frame.Bgra.Length == 0)
        {
            return;
        }

        var trackerKey = ParticipantKey(frame.ParticipantId);
        lock (_gate)
        {
            // Keep the base64 CPU pixels fresh for every participant. The multiview tiles
            // now render on the CPU (no per-tile GPU swap chain) for stability — N
            // concurrent 1080p swap chains churning on a live Zoom join/active-speaker
            // change is what fail-fasts the WinUI (CoreMessagingXP 0xc000027b). The
            // OnSurfacesChanged refresh is rate-throttled (~12.5/s), so feeding base64 to
            // the CPU tiles no longer floods the dispatcher. (Program/preview stay GPU via
            // the core's single composite texture.)
            if (_lastAppliedFrameId.TryGetValue(trackerKey, out var appliedFrameId) &&
                frame.FrameId <= appliedFrameId &&
                !_pendingFrames.ContainsKey(trackerKey))
            {
                return;
            }

            _pendingFrames[trackerKey] = frame;
            if (!TryApplyPendingFrameUnlocked(trackerKey, frame, force: false))
            {
                return;
            }
        }

        NotifyChanged();
    }

    public bool OnCaptureDeviceFrame(CaptureDeviceFrame frame)
    {
        if (frame.Bgra.Length == 0 || frame.Width <= 0 || frame.Height <= 0)
        {
            return false;
        }

        var trackerKey = CaptureDeviceKey(frame.DeviceId);
        var now = _nowMs();
        lock (_gate)
        {
            if (_lastAppliedFrameId.TryGetValue(trackerKey, out var appliedFrameId) && frame.FrameId <= appliedFrameId)
            {
                return false;
            }

            if (_lastUiUpdateMs.TryGetValue(trackerKey, out var lastUpdateMs) &&
                now - lastUpdateMs < UiUpdateIntervalMs)
            {
                return false;
            }

            var fps = frame.Fps > 0 ? frame.Fps : TrackFps(trackerKey, frame.FrameId);
            var metadata = new VideoFrameMetadata
            {
                ParticipantId = frame.DeviceId,
                Width = frame.Width,
                Height = frame.Height,
                FrameId = frame.FrameId,
                Fps = fps,
                Renderer = "winrt-mediaframe",
                Health = "live",
                TimestampMs = frame.TimestampMs
            };

            _captureDeviceSurfaces[frame.DeviceId] = VideoSurfaceState
                .Waiting(VideoSurfaceKind.Multiview, trackerKey, frame.DeviceId)
                .WithFrame(metadata, "Capture feed live", $"Frame {frame.FrameId} - {metadata.ResolutionLabel} - {metadata.FpsLabel}")
                .WithPreviewPixels(
                    frame.Bgra,
                    frame.Width,
                    frame.Height,
                    frame.NaturalSourceWidth > 0 ? frame.NaturalSourceWidth : frame.Width,
                    frame.NaturalSourceHeight > 0 ? frame.NaturalSourceHeight : frame.Height);
            _lastUiUpdateMs[trackerKey] = now;
            _lastAppliedFrameId[trackerKey] = frame.FrameId;
        }

        NotifyChanged();
        return true;
    }

    public void OnProgramFramePreview(ProgramFramePreview preview)
    {
        // Program frames come from the always-on compositor — never gated on capture.
        if (SharedTextureInteropRules.ShouldPreferGpuSurface(preview.SharedTexture))
        {
            ApplyProgramSharedTexture(
                preview.SharedTexture!,
                preview.RenderPlanId,
                preview.Renderer,
                preview.Health);
        }

        if (preview.Bgra is { Length: > 0 })
        {
            ApplyProgramPreview(preview.FrameNumber, preview.Width, preview.Height, preview.RenderPlanId, preview.Renderer, preview.Health, preview.Bgra);
        }
    }

    public void OnProgramSharedTexture(ProgramSharedTexture texture)
    {
        // Program GPU surfaces come from the always-on compositor — never gated on capture.
        if (!SharedTextureInteropRules.IsPresentable(texture))
        {
            return;
        }

        ApplyProgramSharedTexture(texture);
    }

    /// <summary>
    /// Handles the preview-shared-texture event: binds the ONE preview composite surface to the
    /// core's preview keyed-mutex texture, mirroring <see cref="ApplyProgramSharedTexture"/>.
    /// An empty/invalid handle retires the composite so the operator preview reverts to the
    /// single-source path. Only fires SurfacesChanged on a structural change (never per frame).
    /// </summary>
    public void OnPreviewSharedTexture(ProgramSharedTexture texture)
    {
        var presentable = SharedTextureInteropRules.IsPresentable(texture);
        var frameNumber = texture.FrameNumber > 0 ? texture.FrameNumber : 0;
        var measuredFps = presentable && frameNumber > 0 ? TrackFps("preview", frameNumber) : 0;
        var metadata = new VideoFrameMetadata
        {
            Width = texture.Width,
            Height = texture.Height,
            FrameId = frameNumber,
            Fps = measuredFps,
            Renderer = "d3d11",
            Health = "live",
            TimestampMs = _nowMs()
        };

        var handle = ToSharedTextureHandle(texture);
        bool structuralChange;
        lock (_gate)
        {
            var previouslyHad = _hasPreviewComposite;
            _hasPreviewComposite = presentable && handle.IsValid;

            if (_hasPreviewComposite)
            {
                var next = _previewCompositeSurface
                    .WithFrame(metadata, "Preview GPU surface live", $"Frame {frameNumber} · {metadata.ResolutionLabel} · d3d11")
                    .WithSharedHandle(handle);
                _previewCompositeSurface = next;
            }
            else
            {
                _previewCompositeSurface = VideoSurfaceState.Slate(VideoSurfaceKind.Preview, "preview", "Preview");
            }

            // The compositor reuses the same shared texture across frames (stable handle),
            // presented every vsync off that handle. Only fire the heavy surface-binding
            // refresh on a structural change (handle value/size, or composite on/off).
            var signature = _hasPreviewComposite
                ? $"{handle.NtHandle:X}:{texture.Width}x{texture.Height}"
                : "none";
            structuralChange = signature != _lastPreviewSharedSignature || previouslyHad != _hasPreviewComposite;
            _lastPreviewSharedSignature = signature;
        }

        if (structuralChange)
        {
            NotifyChanged();
        }
    }

    public void OnMediaCoreSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        // The compositor is always on, so program frames from every snapshot are accepted
        // regardless of whether the Zoom capture subscription is active.
        if (snapshot.ProgramFramePreview?.Bgra is { Length: > 0 } snapshotPreview)
        {
            ApplyProgramPreview(
                snapshot.ProgramFramePreview.FrameNumber,
                snapshot.ProgramFramePreview.Width,
                snapshot.ProgramFramePreview.Height,
                snapshot.ProgramFramePreview.RenderPlanId,
                snapshot.ProgramFramePreview.Renderer,
                snapshot.ProgramFramePreview.Health,
                snapshotPreview);
        }

        var programFrame = snapshot.ProgramFrame;
        if (programFrame is null && snapshot.ProgramFrameCount <= 0)
        {
            lock (_gate)
            {
                _programSurface = VideoSurfaceState.WaitingForFirstFrame(VideoSurfaceKind.Program, "program", "Program");
            }

            NotifyChanged();
            return;
        }

        var frameNumber = programFrame?.FrameNumber ?? snapshot.ProgramFrameCount;
        var width = programFrame?.Width ?? snapshot.OutputProfile.Width;
        var height = programFrame?.Height ?? snapshot.OutputProfile.Height;
        var fps = programFrame?.Fps ?? snapshot.OutputProfile.Fps;
        var renderer = ResolveRenderer(snapshot);
        var health = programFrame?.Health ?? snapshot.Compositor.Status;
        var renderPlanId = programFrame?.RenderPlanId ?? snapshot.Compositor.RenderPlanId;
        var layerCount = programFrame?.LayerCount ?? 0;

        var trackerKey = "program";
        var measuredFps = TrackFps(trackerKey, frameNumber);
        var metadata = new VideoFrameMetadata
        {
            Width = width,
            Height = height,
            FrameId = frameNumber,
            Fps = measuredFps > 0 ? measuredFps : fps,
            Renderer = renderer,
            Health = health,
            RenderPlanId = renderPlanId,
            LayerCount = layerCount,
            TimestampMs = (long)(programFrame?.TimestampMs ?? snapshot.Diagnostics.GeneratedAtMs)
        };

        var status = DescribeProgramStatus(snapshot.Compositor.Status);
        var detail = $"Frame {frameNumber} · {metadata.ResolutionLabel} · {renderer} · {metadata.FpsLabel}";

        lock (_gate)
        {
            var next = _programSurface.WithFrame(metadata, status, detail);
            _programSurface = next;
        }

        NotifyChanged();
    }

    private static string DescribeProgramStatus(string compositorStatus) =>
        compositorStatus switch
        {
            "failed" or "error" or "dropped" => "Compositor output error",
            "degraded" => "Program compositor degraded",
            "live" => "Program rendering live",
            _ => "Waiting for first compositor frame"
        };

    private void ApplyProgramSharedTexture(
        ProgramSharedTexture texture,
        string? renderPlanId = null,
        string renderer = "d3d11",
        string health = "live")
    {
        var frameNumber = texture.FrameNumber > 0 ? texture.FrameNumber : 0;
        var trackerKey = "program";
        var measuredFps = frameNumber > 0 ? TrackFps(trackerKey, frameNumber) : 0;
        var metadata = new VideoFrameMetadata
        {
            Width = texture.Width,
            Height = texture.Height,
            FrameId = frameNumber,
            Fps = measuredFps,
            Renderer = renderer,
            Health = health,
            RenderPlanId = renderPlanId,
            TimestampMs = _nowMs()
        };

        var handle = ToSharedTextureHandle(texture);
        bool structuralChange;
        lock (_gate)
        {
            var next = _programSurface
                .WithFrame(metadata, "Program GPU surface live", $"Frame {frameNumber} · {metadata.ResolutionLabel} · {renderer}");
            if (health is not "live")
            {
                next = next.WithFrame(metadata, DescribeProgramStatus(health), next.DetailLine);
            }

            if (handle.IsValid)
            {
                next = next.WithSharedHandle(handle);
            }

            _programSurface = next;

            // The compositor reuses the same shared texture across frames, so the
            // handle value is stable; the GPU present runs every vsync off that
            // handle (VideoSurfaceHost). Only fire the heavy surface-binding refresh
            // when something structural actually changes (handle value, size, or
            // health) — not on every 60fps frame, which would bog the UI thread.
            var signature = $"{handle.NtHandle:X}:{texture.Width}x{texture.Height}:{health}";
            structuralChange = signature != _lastProgramSharedSignature;
            _lastProgramSharedSignature = signature;
        }

        if (structuralChange)
        {
            NotifyChanged();
        }
    }

    private void ApplyProgramPreview(
        int frameNumber,
        int width,
        int height,
        string? renderPlanId,
        string renderer,
        string health,
        byte[] bgra)
    {
        var trackerKey = "program";
        var measuredFps = TrackFps(trackerKey, frameNumber);
        var metadata = new VideoFrameMetadata
        {
            Width = width,
            Height = height,
            FrameId = frameNumber,
            Fps = measuredFps,
            Renderer = renderer,
            Health = health,
            RenderPlanId = renderPlanId,
            TimestampMs = _nowMs()
        };

        lock (_gate)
        {
            _programSurface = _programSurface
                .WithFrame(metadata, "Program preview live", $"Frame {frameNumber} · {metadata.ResolutionLabel} · {renderer}")
                .WithPreviewPixels(bgra, width, height);
            if (health is not "live")
            {
                _programSurface = _programSurface
                    .WithFrame(metadata, DescribeProgramStatus(health), _programSurface.DetailLine)
                    .WithPreviewPixels(bgra, width, height);
            }
        }

        NotifyChanged();
    }

    public void Dispose()
    {
        _uiFlushTimer?.Dispose();
    }

    internal void OnUiFlushTimer() =>
        CallbackFaultBarrier.Run(UiFlushFailureContext, FlushPendingUiUpdates, _reportCallbackFailure);

    private const string UiFlushFailureContext = "video-surfaces: UI flush timer callback threw (crash averted; later flushes continue)";

    private void FlushPendingUiUpdates()
    {
        // Only participant (capture) frames are buffered here.
        if (!_zoomCaptureSubscribed)
        {
            return;
        }

        var changed = false;
        lock (_gate)
        {
            foreach (var participantKey in _pendingFrames.Keys.ToList())
            {
                if (!_pendingFrames.TryGetValue(participantKey, out var frame))
                {
                    continue;
                }

                if (TryApplyPendingFrameUnlocked(participantKey, frame, force: false))
                {
                    changed = true;
                }
            }
        }

        if (changed)
        {
            NotifyChanged();
        }
    }

    private bool TryApplyPendingFrameUnlocked(string trackerKey, ZoomVideoFrame frame, bool force)
    {
        if (_lastAppliedFrameId.TryGetValue(trackerKey, out var appliedFrameId) && frame.FrameId <= appliedFrameId)
        {
            _pendingFrames.Remove(trackerKey);
            return false;
        }

        var now = _nowMs();
        if (!force &&
            _lastUiUpdateMs.TryGetValue(trackerKey, out var lastUpdateMs) &&
            now - lastUpdateMs < UiUpdateIntervalMs)
        {
            return false;
        }

        var fps = TrackFps(trackerKey, frame.FrameId);
        var metadata = new VideoFrameMetadata
        {
            ParticipantId = frame.ParticipantId,
            Width = frame.Width,
            Height = frame.Height,
            FrameId = frame.FrameId,
            Fps = fps,
            Renderer = "zoom-shm",
            Health = "live",
            TimestampMs = now
        };

        var participantSurface = VideoSurfaceState
            .Waiting(VideoSurfaceKind.Participant, trackerKey, frame.ParticipantId)
            .WithFrame(metadata, "Participant feed live", $"Frame {frame.FrameId} · {metadata.ResolutionLabel} · {metadata.FpsLabel}")
            .WithPreviewPixels(
                frame.Bgra,
                frame.Width,
                frame.Height,
                frame.Width,
                frame.Height);
        _participantSurfaces[trackerKey] = participantSurface;

        if (frame.ParticipantId == _previewParticipantId)
        {
            _previewSurface = participantSurface with
            {
                SurfaceKey = "preview",
                Kind = VideoSurfaceKind.Preview,
                Title = "Preview"
            };
        }

        _lastUiUpdateMs[trackerKey] = now;
        _lastAppliedFrameId[trackerKey] = frame.FrameId;
        _pendingFrames.Remove(trackerKey);
        return true;
    }

    private static string CaptureDeviceKey(string deviceId) => $"capture:{deviceId}";

    private string ResolveRenderer(NativeMediaCoreStateSnapshot snapshot)
    {
        if (snapshot.Compositor.Status is "live" or "degraded" && !string.Equals(_compositorRenderer, "software", StringComparison.Ordinal))
        {
            return _compositorRenderer;
        }

        return snapshot.Compositor.Status is "live" or "degraded" ? "gpu-compositor" : _compositorRenderer;
    }

    private double TrackFps(string key, int frameId)
    {
        lock (_gate)
        {
            if (!_trackers.TryGetValue(key, out var tracker))
            {
                tracker = new FrameRateTracker();
                _trackers[key] = tracker;
            }

            return tracker.Record(frameId, _nowMs());
        }
    }

    private static string ParticipantKey(string participantId) => $"participant:{participantId}";

    private static SharedTextureHandle ToSharedTextureHandle(ProgramSharedTexture texture) =>
        new()
        {
            NtHandle = CoreProtocolParser.ParseSharedHandleHex(texture.SharedHandleHex),
            Width = texture.Width,
            Height = texture.Height,
            Format = texture.Format,
            FrameNumber = texture.FrameNumber
        };

    // Per-participant GPU shared texture for the multiview tiles. The handle value is
    // stable (the core reuses the texture), so only refresh bindings when it changes;
    // the per-tile VideoSurfaceHost then presents each new keyed-mutex frame (skip-present).
    public void OnParticipantSharedTexture(ParticipantSharedTexture texture)
    {
        if (texture is null || !texture.IsValid)
        {
            return;
        }

        var handle = new SharedTextureHandle
        {
            NtHandle = CoreProtocolParser.ParseSharedHandleHex(texture.SharedHandleHex),
            Width = texture.Width,
            Height = texture.Height,
            Format = texture.Format,
            FrameNumber = texture.FrameNumber
        };
        if (!handle.IsValid)
        {
            return;
        }

        var key = ParticipantKey(texture.ParticipantId);
        bool structuralChange;
        lock (_gate)
        {
            var previous = _participantSharedHandles.TryGetValue(key, out var existingHandle) ? existingHandle.NtHandle : 0;
            _participantSharedHandles[key] = handle;
            var surface = _participantSurfaces.TryGetValue(key, out var existing)
                ? existing
                : VideoSurfaceState.Waiting(VideoSurfaceKind.Multiview, key, texture.ParticipantId);
            _participantSurfaces[key] = surface.WithSharedHandle(handle);
            structuralChange = previous != handle.NtHandle;
        }

        if (structuralChange)
        {
            NotifyChanged();
        }
    }

    /// <summary>
    /// The single GPU shared texture carrying the whole composited multiview grid. Stores ONE
    /// MultiviewSurface (like ApplyProgramSharedTexture) + the latest normalized tile rects. The
    /// handle value is stable (the core reuses the texture), so the single multiview VideoSurfaceHost
    /// presents each new keyed-mutex frame off its own present loop; we only fire the structural
    /// SurfacesChanged when the handle, size, or tile layout actually changes — never per frame.
    /// </summary>
    public void OnMultiviewSharedTexture(MultiviewSharedTexture multiview)
    {
        if (multiview is null || !multiview.IsValid)
        {
            return;
        }

        var texture = multiview.Texture;
        var handle = ToSharedTextureHandle(texture);
        if (!handle.IsValid)
        {
            return;
        }

        var frameNumber = texture.FrameNumber > 0 ? texture.FrameNumber : 0;
        var measuredFps = frameNumber > 0 ? TrackFps("multiview", frameNumber) : 0;
        var metadata = new VideoFrameMetadata
        {
            Width = texture.Width,
            Height = texture.Height,
            FrameId = frameNumber,
            Fps = measuredFps,
            Renderer = "d3d11-multiview",
            Health = "live",
            TimestampMs = _nowMs()
        };

        // Build a compact signature of the layout so the overlay/bindings only rebuild on a
        // STRUCTURAL change (handle, size, or the ordered tile identities + rects + labels).
        // The LABEL is part of it (#478 L4): the core only changes a label on a structural
        // emit (a subscription-limit notice on a PGM/PVW cell or a wall tile), so a
        // label-only change is still structural cadence, never frame rate.
        var layoutSignature = MultiviewLayoutSignature(multiview.Tiles);
        var signature = $"{handle.NtHandle:X}:{texture.Width}x{texture.Height}:{layoutSignature}";

        bool structuralChange;
        lock (_gate)
        {
            _multiviewSurface = VideoSurfaceState
                .Slate(VideoSurfaceKind.Multiview, "multiview", "Multiview")
                .WithFrame(metadata, "Multiview GPU surface live", $"Frame {frameNumber} · {metadata.ResolutionLabel} · {metadata.Renderer}")
                .WithSharedHandle(handle);
            _multiviewTileRects = multiview.Tiles;
            structuralChange = signature != _lastMultiviewSharedSignature;
            _lastMultiviewSharedSignature = signature;
        }

        if (structuralChange)
        {
            NotifyChanged();
        }
    }

    private void NotifyChanged() => SurfacesChanged?.Invoke();

    private sealed class FrameRateTracker
    {
        private int _lastFrameId;
        private long _lastTimestampMs;
        private double _fps;
        private int _sampleCount;

        public double Record(int frameId, long timestampMs)
        {
            if (_lastTimestampMs > 0 && frameId > _lastFrameId)
            {
                var deltaMs = timestampMs - _lastTimestampMs;
                if (deltaMs > 0)
                {
                    var framesAdvanced = Math.Max(1, frameId - _lastFrameId);
                    var instantFps = Math.Clamp(framesAdvanced * 1000.0 / deltaMs, 1.0, 240.0);
                    _sampleCount++;
                    _fps = _fps <= 0 ? instantFps : (_fps * 0.86) + (instantFps * 0.14);
                }
            }

            _lastFrameId = frameId;
            _lastTimestampMs = timestampMs;
            return SnapFrameRate(_fps, _sampleCount);
        }

        private static double SnapFrameRate(double fps, int sampleCount)
        {
            if (fps <= 0)
            {
                return 0;
            }

            if (sampleCount >= 6)
            {
                foreach (var standard in new[] { 24, 25, 30, 50, 60, 120 })
                {
                    if (Math.Abs(fps - standard) <= Math.Max(1.5, standard * 0.06))
                    {
                        return standard;
                    }
                }
            }

            return Math.Round(fps, 1);
        }
    }
}
