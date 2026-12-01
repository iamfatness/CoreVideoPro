using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Foundation;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class VideoSurfaceHost : UserControl, IVideoSurfacePresenter, IDirect3DVideoSurfaceHost
{
    public static readonly DependencyProperty SurfaceStateProperty =
        DependencyProperty.Register(
            nameof(SurfaceState),
            typeof(VideoSurfaceState),
            typeof(VideoSurfaceHost),
            new PropertyMetadata(null, OnSurfaceStateChanged));

    public static readonly DependencyProperty SourceFitProperty =
        DependencyProperty.Register(
            nameof(SourceFit),
            typeof(string),
            typeof(VideoSurfaceHost),
            new PropertyMetadata("fit", OnSourceFitChanged));

    public static readonly DependencyProperty SourceScaleProperty =
        DependencyProperty.Register(
            nameof(SourceScale),
            typeof(double),
            typeof(VideoSurfaceHost),
            new PropertyMetadata(1d, OnSourceFramingChanged));

    public static readonly DependencyProperty SourceOffsetXProperty =
        DependencyProperty.Register(
            nameof(SourceOffsetX),
            typeof(double),
            typeof(VideoSurfaceHost),
            new PropertyMetadata(0d, OnSourceFramingChanged));

    public static readonly DependencyProperty SourceOffsetYProperty =
        DependencyProperty.Register(
            nameof(SourceOffsetY),
            typeof(double),
            typeof(VideoSurfaceHost),
            new PropertyMetadata(0d, OnSourceFramingChanged));

    public static readonly DependencyProperty SourceCropRectProperty =
        DependencyProperty.Register(nameof(SourceCropRect), typeof(Rect), typeof(VideoSurfaceHost),
            new PropertyMetadata(new Rect(0, 0, 1, 1), OnSourceFramingChanged));

    private VideoSurfaceRenderPresenter? _renderPresenter;
    private readonly VideoSurfacePresentationLifecycle _presentationLifecycle;
    private nint _direct3DDevicePointer;
    private bool _refreshingPathBindings;
    private bool _sourceFramingRefreshScheduled;
    private bool _renderingHooked;
    // Set true at the very start of OnUnloaded (before the interop is torn down) and
    // reset false in OnLoaded. The per-vsync CompositionTarget.Rendering present can
    // be invoked/queued around unload; presenting onto a disposing/disposed D3D
    // interop is a native fail-fast (CoreMessagingXP stowed exception 0xc000027b),
    // so every present entry point early-returns while disposed.
    private bool _disposed;
    private XamlRoot? _observedRoot;
    private string? _lastPreviewSurfaceKey;
    private bool _cpuPreviewRequired;

    private void UpdateCpuPreviewDemand()
    {
        var required = !_disposed && IsLoaded && IsEffectivelyVisible && !IsGpuPathActive && !HasMediaAssetPreview;
        if (required == _cpuPreviewRequired) return;
        _cpuPreviewRequired = required;
        CpuPreviewDemand.Consumers.Set(this, required);
    }

    public VideoSurfaceHost()
    {
        _presentationLifecycle = new(AttachGpuPresenter, DetachGpuPresenter);
        InitializeComponent();
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
        SizeChanged += OnSizeChanged;
    }

    public VideoSurfaceState? SurfaceState
    {
        get => (VideoSurfaceState?)GetValue(SurfaceStateProperty);
        set => SetValue(SurfaceStateProperty, value);
    }

    public string SourceFit
    {
        get => (string)GetValue(SourceFitProperty);
        set => SetValue(SourceFitProperty, value);
    }

    public double SourceScale
    {
        get => (double)GetValue(SourceScaleProperty);
        set => SetValue(SourceScaleProperty, value);
    }

    public double SourceOffsetX
    {
        get => (double)GetValue(SourceOffsetXProperty);
        set => SetValue(SourceOffsetXProperty, value);
    }

    public double SourceOffsetY
    {
        get => (double)GetValue(SourceOffsetYProperty);
        set => SetValue(SourceOffsetYProperty, value);
    }

    public Rect SourceCropRect
    {
        get => (Rect)GetValue(SourceCropRectProperty);
        set => SetValue(SourceCropRectProperty, value);
    }

    /// <summary>A surface that carries alpha (the rail's key preview) lets what sits behind it show through the picture's clear parts.</summary>
    internal void UseTransparentBackdrop() => Backdrop.Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);

    internal long PresentedFramesForProbe => _renderPresenter?.PresentedFrames ?? 0;
    internal void BeginPresentationProbeInterval() => _renderPresenter?.BeginProbeInterval();
    internal double MaximumPresentationProbeGapMs => _renderPresenter?.MaximumGapMs ?? 0;
    internal object? DiagnosticsForProbe => _renderPresenter?.Diagnostics;
    internal bool IsEffectivelyVisible
    {
        get
        {
            for (DependencyObject? current = this; current is not null; current = VisualTreeHelper.GetParent(current))
                if (current is UIElement { Visibility: Visibility.Collapsed }) return false;
            return XamlRoot?.IsHostVisible == true;
        }
    }
    internal bool PictureVisibleForProbe => SwapChainHost.Visibility == Visibility.Visible;
    internal uint? ReadPixelForProbe() => _renderPresenter?.ReadPixelForProbe();

    public string SurfaceKey => SurfaceState?.SurfaceKey ?? "unknown";

    public string Title => SurfaceState?.Title ?? "Video";

    public string StatusLine => SurfaceState?.StatusLine ?? "Waiting for frames";

    public string DetailLine => SurfaceState?.DetailLine ?? "Video will appear when the source is ready.";

    public bool HasFrameStats => SurfaceState?.LastFrame is not null;

    public string ParticipantLine =>
        SurfaceState?.LastFrame?.ParticipantId is { Length: > 0 } participantId
            ? $"Participant {participantId}"
            : SurfaceState?.Kind switch
            {
                VideoSurfaceKind.Preview => "Preview output",
                VideoSurfaceKind.Multiview => "Multiview output",
                VideoSurfaceKind.Participant => "Participant output",
                _ => "Program output"
            };

    public string ResolutionLine =>
        SurfaceState?.LastFrame is { } frame
            ? $"{frame.ResolutionLabel} · frame {frame.FrameId}"
            : string.Empty;

    public string FpsLine =>
        SurfaceState?.LastFrame is { } frame
            ? $"{frame.FpsLabel} · {frame.Health}"
            : string.Empty;

    public string RendererLine =>
        SurfaceState?.LastFrame is { } frame
            ? $"Renderer {frame.Renderer}"
            : string.Empty;

    public bool ShowPathBadge =>
        IsProgramSurface &&
        (IsGpuPathActive || IsCpuFallbackActive || (SurfaceState?.AwaitingDirect3D == true && IsDirect3DReady));

    public string PathBadgeText =>
        IsGpuPathActive
            ? "GPU · full-res"
            : IsCpuFallbackActive
                ? "CPU · BGRA preview"
                : SurfaceState?.AwaitingDirect3D == true && IsDirect3DReady
                    ? "GPU · waiting for handle"
                    : string.Empty;

    public Brush PathBadgeForeground =>
        IsGpuPathActive
            ? (Brush)Application.Current.Resources["StudioAccentBrush"]
            : IsCpuFallbackActive
                ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 240, 168, 92))
                : (Brush)Application.Current.Resources["StudioMutedBrush"];

    public bool HasPreviewBitmap => SurfaceState?.HasPreviewBitmap == true;

    public string? MediaAssetPath => SurfaceState?.MediaAssetPath;

    public string? MediaAssetKind => SurfaceState?.MediaAssetKind;

    public bool MediaAssetPlaying => SurfaceState?.MediaAssetPlaying == true;

    public string? MediaPlaybackKey => SurfaceState?.MediaPlaybackKey ?? SurfaceState?.SurfaceKey;

    public bool HasMediaAssetPreview => !string.IsNullOrWhiteSpace(SurfaceState?.MediaAssetPath);

    public bool IsDirect3DReady => _renderPresenter?.IsReady == true || _direct3DDevicePointer != 0;

    public bool IsGpuPathActive => SurfaceState?.PendingSharedHandle is { } handle &&
        _renderPresenter?.IsPresenting(handle.NtHandle) == true;

    public bool IsCpuFallbackActive =>
        (SurfaceState?.PendingSharedHandle is { IsValid: true } && !IsGpuPathActive && HasPreviewBitmap);

    public void UpdateMetadata(VideoFrameMetadata metadata, string statusLine, string? detailLine = null)
    {
        var current = SurfaceState ?? VideoSurfaceState.Waiting(VideoSurfaceKind.Program, SurfaceKey, Title);
        SurfaceState = current.WithFrame(metadata, statusLine, detailLine);
    }

    public bool TryAcceptSharedTextureHandle(SharedTextureHandle handle)
    {
        if (!handle.IsValid)
        {
            return false;
        }

        var current = SurfaceState ?? VideoSurfaceState.Waiting(VideoSurfaceKind.Program, SurfaceKey, Title);
        SurfaceState = current.WithSharedHandle(handle);

        if (IsDirect3DReady)
        {
            return PresentSharedHandle(handle);
        }

        return false;
    }

    public void Clear()
    {
        var kind = SurfaceState?.Kind ?? VideoSurfaceKind.Program;
        SurfaceState = VideoSurfaceState.Waiting(kind, SurfaceKey, Title);
        _direct3DDevicePointer = 0;
        SwapChainHost.Visibility = Visibility.Collapsed;
        BgraPreviewHelper.ClearPreview(PreviewImage);
        _lastPreviewSurfaceKey = null;
        PreviewImage.Visibility = Visibility.Collapsed;
    }

    public void RefreshSourceFraming()
    {
        ApplySourceFraming();
        ScheduleSourceFramingRefresh();
    }

    public void SetDirect3DDevice(nint devicePointer)
    {
        _direct3DDevicePointer = devicePointer;
        if (devicePointer != 0 || _renderPresenter?.IsReady == true)
        {
            SwapChainHost.Visibility = Visibility.Visible;
        }
    }

    public bool PresentSharedHandle(SharedTextureHandle handle)
    {
        if (_disposed || !IsLoaded || !UsesGpuSharedTexture || !handle.IsValid || !IsEffectivelyVisible)
        {
            _renderPresenter?.Suspend();
            return false;
        }

        if (_renderPresenter is null || _renderPresenter.HandleKey != handle.NtHandle || _renderPresenter.SourceKey != SurfaceKey)
        {
            RetireRenderPresenter();
            _renderPresenter = new VideoSurfaceRenderPresenter(SwapChainHost, SurfaceKey, handle.NtHandle);
            _renderPresenter.Changed += OnRenderPresenterChanged;
        }
        _renderPresenter.Submit(handle, SourceFit == "tile-crop");
        if (IsGpuPathActive)
        {
            SwapChainHost.Visibility = Visibility.Visible;
            PreviewImage.Visibility = Visibility.Collapsed;
            PlaceholderPanel.Visibility = Visibility.Collapsed;
            return true;
        }

        UpdatePreviewBitmap();
        return false;
    }

    private static void OnSurfaceStateChanged(DependencyObject sender, DependencyPropertyChangedEventArgs args)
    {
        if (sender is VideoSurfaceHost host)
        {
            // An old source's backbuffer must never remain visible while the new
            // identity has no published GPU frame (or the row was unassigned).
            if (VideoSurfacePresentationRules.IsSourceThumbnail((args.OldValue as VideoSurfaceState)?.SurfaceKey) ||
                VideoSurfacePresentationRules.IsSourceThumbnail(host.SurfaceState?.SurfaceKey))
                host.SwapChainHost.Visibility = Visibility.Collapsed;
            host._presentationLifecycle.Refresh(host.UsesGpuSharedTexture);
            host.TryPresentPendingSharedHandle();
            host.UpdatePreviewBitmap();
            host.ApplySourceFraming();
            host.ScheduleSourceFramingRefresh();
            host.RefreshPathBindings();
        }
    }

    private static void OnSourceFitChanged(DependencyObject sender, DependencyPropertyChangedEventArgs args)
    {
        if (sender is VideoSurfaceHost host)
        {
            host.ApplySourceFit();
            host.ScheduleSourceFramingRefresh();
        }
    }

    private static void OnSourceFramingChanged(DependencyObject sender, DependencyPropertyChangedEventArgs args)
    {
        if (sender is VideoSurfaceHost host)
        {
            host.ApplySourceFraming();
            host.ScheduleSourceFramingRefresh();
        }
    }

    private bool IsProgramSurface =>
        VideoSurfacePresentationRules.IsProgramSurface(SurfaceKey, SurfaceState?.Kind);

    // Surfaces that present a GPU shared texture directly through the SwapChainPanel:
    // PROGRAM, PREVIEW, and MULTIVIEW each present the core's single composite texture
    // through one stable swap chain. The multiview grid is core-composited into ONE
    // keyed-mutex texture (the proven program model) — never N per-tile swap chains,
    // which fail-fast the WinUI under roster/active-speaker churn (CoreMessagingXP
    // 0xc000027b). When a surface only carries CPU BGRA pixels (no valid shared handle),
    // the GPU present is a no-op and the CPU BGRA preview (PreviewImage, above the
    // SwapChainPanel in the visual tree) renders instead — safe with or without a handle.
    // NOTE (2026-08-15 investigation): the scene canvas editor's per-layer surfaces
    // ("scene-layer-N:<tileKey>", Kind=Multiview) match NONE of these clauses, so
    // OnLoaded below early-returns: no swap chain is attached, no per-vsync present
    // loop is hooked, and the core's per-source GPU export
    // (D3D11CompositorAdapter::exportParticipantTextures) is never presented there.
    // Those layers can only ever show CPU BGRA pixels. The pure rule lives in
    // VideoSurfacePresentationRules (see SceneCanvasLayerSurfaceTests).
    private bool UsesGpuSharedTexture =>
        VideoSurfacePresentationRules.UsesGpuSharedTexture(SurfaceKey, SurfaceState?.Kind);

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        _disposed = false;
        _observedRoot = XamlRoot;
        if (_observedRoot is not null) _observedRoot.Changed += OnRootChanged;
        RefreshSourceFraming();
        _presentationLifecycle.Load(UsesGpuSharedTexture);
        UpdateCpuPreviewDemand();
    }

    private bool AttachGpuPresenter()
    {
        // Native render work and device retirement run on persistent workers.
        // XAML publishes geometry/handles and attaches an AddRef'd chain only.
        TryPresentPendingSharedHandle();
        if (!_renderingHooked)
        {
            Microsoft.UI.Xaml.Media.CompositionTarget.Rendering += OnCompositionRendering;
            _renderingHooked = true;
        }
        RefreshPathBindings();
        return true;
    }

    private void RetireRenderPresenter()
    {
        if (_renderPresenter is not { } presenter) return;
        _renderPresenter = null;
        presenter.Changed -= OnRenderPresenterChanged;
        presenter.Dispose();
    }

    private void OnRenderPresenterChanged()
    {
        if (_disposed) return;
        if (IsGpuPathActive)
        {
            SwapChainHost.Visibility = Visibility.Visible;
            PreviewImage.Visibility = Visibility.Collapsed;
            PlaceholderPanel.Visibility = Visibility.Collapsed;
        }
        else UpdatePreviewBitmap();
        RefreshPathBindings();
    }

    private void OnUnloaded(object sender, RoutedEventArgs e)
    {
        // Mark disposed FIRST so any in-flight/queued Rendering callback that races
        // teardown bails out before touching the interop being disposed.
        _disposed = true;
        UpdateCpuPreviewDemand();
        if (_observedRoot is not null) _observedRoot.Changed -= OnRootChanged;
        _observedRoot = null;
        _presentationLifecycle.Unload();
    }

    private void OnRootChanged(XamlRoot sender, XamlRootChangedEventArgs args)
    {
        TryPresentPendingSharedHandle();
        UpdateCpuPreviewDemand();
    }

    private void DetachGpuPresenter()
    {
        if (_renderingHooked)
        {
            Microsoft.UI.Xaml.Media.CompositionTarget.Rendering -= OnCompositionRendering;
            _renderingHooked = false;
        }
        RetireRenderPresenter();
        _direct3DDevicePointer = 0;
    }

    private void OnCompositionRendering(object? sender, object e)
    {
        if (_disposed)
        {
            return;
        }

        TryPresentPendingSharedHandle();
        UpdateCpuPreviewDemand();
    }

    private void OnSizeChanged(object sender, SizeChangedEventArgs e)
    {
        RefreshSourceFraming();
    }

    private void TryPresentPendingSharedHandle()
    {
        // Visibility on this control alone misses a collapsed page ancestor.
        // Hidden composites must not spend presentation credits or copy pixels.
        if (!IsLoaded || ActualWidth <= 0 || ActualHeight <= 0 || !IsEffectivelyVisible)
        {
            _renderPresenter?.Suspend();
            return;
        }
        if (_disposed || !UsesGpuSharedTexture || SurfaceState?.PendingSharedHandle is not { IsValid: true } handle)
        {
            _renderPresenter?.Suspend();
            return;
        }

        PresentSharedHandle(handle);
    }

    private void UpdatePreviewBitmap()
    {
        if (SurfaceState is null)
        {
            BgraPreviewHelper.ClearPreview(PreviewImage);
            _lastPreviewSurfaceKey = null;
            PlaceholderPanel.Visibility = Visibility.Visible;
            ScheduleSourceFramingRefresh();
            return;
        }

        if (HasMediaAssetPreview)
        {
            BgraPreviewHelper.ClearPreview(PreviewImage);
            PreviewImage.Visibility = Visibility.Collapsed;
            PlaceholderPanel.Visibility = Visibility.Collapsed;
            ScheduleSourceFramingRefresh();
            return;
        }

        if (IsGpuPathActive)
        {
            // The GPU swap chain is presenting real frames (e.g. a capture input).
            // Hide the BGRA preview and the "waiting / choose a source" placeholder so
            // they don't paint on top of the live video.
            PreviewImage.Visibility = Visibility.Collapsed;
            PlaceholderPanel.Visibility = Visibility.Collapsed;
            ScheduleSourceFramingRefresh();
            return;
        }

        if (!string.Equals(_lastPreviewSurfaceKey, SurfaceState.SurfaceKey, StringComparison.Ordinal))
        {
            BgraPreviewHelper.ClearPreview(PreviewImage);
            _lastPreviewSurfaceKey = SurfaceState.SurfaceKey;
        }

        BgraPreviewHelper.SetPreview(
            PreviewImage,
            SurfaceState.PreviewBgra,
            SurfaceState.PreviewWidth,
            SurfaceState.PreviewHeight);

        if (SurfaceState.HasPreviewBitmap || BgraPreviewHelper.HasPresentedFrame(PreviewImage))
        {
            PreviewImage.Visibility = Visibility.Visible;
            PlaceholderPanel.Visibility = Visibility.Collapsed;
            ScheduleSourceFramingRefresh();
            return;
        }

        PreviewImage.Visibility = Visibility.Collapsed;
        PlaceholderPanel.Visibility = Visibility.Visible;
        ScheduleSourceFramingRefresh();
    }

    private void ApplySourceFit()
    {
        ApplySourceFraming();
    }

    private void ApplySourceFraming()
    {
        var viewportWidth = SurfaceViewport.ActualWidth > 0 ? SurfaceViewport.ActualWidth : ActualWidth;
        var viewportHeight = SurfaceViewport.ActualHeight > 0 ? SurfaceViewport.ActualHeight : ActualHeight;
        if (viewportWidth <= 0 || viewportHeight <= 0)
        {
            return;
        }

        SurfaceViewport.Clip = new RectangleGeometry
        {
            Rect = new Rect(0, 0, viewportWidth, viewportHeight)
        };
        SourceLayerCanvas.Width = viewportWidth;
        SourceLayerCanvas.Height = viewportHeight;

        var layout = SourceFit == "tile-crop"
            ? SourceFramingLayoutService.ResolveTileCrop(viewportWidth, viewportHeight, SourceCropRect)
            : SourceFramingLayoutService.Resolve(
            viewportWidth,
            viewportHeight,
            SurfaceState?.FramingSourceWidth ?? 0,
            SurfaceState?.FramingSourceHeight ?? 0,
            SourceFit,
            SourceScale,
            SourceOffsetX,
            SourceOffsetY);

        PreviewImage.Width = layout.Width;
        PreviewImage.Height = layout.Height;
        PreviewImage.RenderTransform = null;
        Canvas.SetLeft(PreviewImage, layout.TranslateX);
        Canvas.SetTop(PreviewImage, layout.TranslateY);
        SwapChainHost.Width = layout.Width;
        SwapChainHost.Height = layout.Height;
        SwapChainHost.RenderTransform = null;
        Canvas.SetLeft(SwapChainHost, layout.TranslateX);
        Canvas.SetTop(SwapChainHost, layout.TranslateY);
        MediaPreview.Width = layout.Width;
        MediaPreview.Height = layout.Height;
        MediaPreview.RenderTransform = null;
        Canvas.SetLeft(MediaPreview, layout.TranslateX);
        Canvas.SetTop(MediaPreview, layout.TranslateY);
    }

    private void ScheduleSourceFramingRefresh()
    {
        if (_sourceFramingRefreshScheduled)
        {
            return;
        }

        _sourceFramingRefreshScheduled = true;
        UiDispatch.Run(DispatcherQueue, () =>
        {
            _sourceFramingRefreshScheduled = false;
            ApplySourceFraming();
        }, "VideoSurfaceHost.ApplySourceFraming");
    }

    private void RefreshPathBindings()
    {
        UpdateCpuPreviewDemand();
        if (_refreshingPathBindings)
        {
            return;
        }

        _refreshingPathBindings = true;
        try
        {
            Bindings.Update();
        }
        finally
        {
            _refreshingPathBindings = false;
        }
    }
}
