using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsAuthoringCanvas
{
    private readonly Rectangle _widthGrip = Grip(6, 16), _heightGrip = Grip(16, 6);
    private static Rectangle Grip(double width, double height) => new() {
        Width = width, Height = height, RadiusX = 2, RadiusY = 2, Fill = StudioBrushes.Accent,
        IsHitTestVisible = false, Visibility = Visibility.Collapsed
    };

    private sealed record FrameStart(NativeGraphicsScratch Document, double Width, double Height, bool Horizontal, double Grip);
    private FrameStart? _frameStart;
    private bool _editFrame;
    private string? _frameHash;
    private (double Width, double Height)? _frameSize;

    internal bool EditFrame
    {
        get => _editFrame;
        set { if (_editFrame == value) return; Cancel(); EndNudge(); _editFrame = value; Draw(); }
    }

    private bool FrameEditable => EditFrame && _session is { OperatorTestActive: false, CompareOriginal: false,
        PreviewSample: "current" or GraphicsWorkspaceSession.QueueItemSample, Draft.Declarative: true };

    private (double Width, double Height)? FrameSize()
    {
        var document = _session?.TemplateDocument;
        if (_frameHash != document?.Hash) {
            _frameHash = document?.Hash;
            _frameSize = document is null ? null : GraphicsTemplateEditor.GraphicSize(document);
        }
        return _frameSize;
    }

    private static (Point Width, Point Height) GripPositions(Rect rect, NativeGraphicsPlacement placement)
    {
        var anchor = Anchor(placement);
        return (new(anchor.X == 1 ? rect.Left : rect.Right, rect.Top + rect.Height / 2),
                new(rect.Left + rect.Width / 2, anchor.Y == 1 ? rect.Top : rect.Bottom));
    }

    private void PositionFrameGrips(Rect rect, NativeGraphicsPlacement placement, double fit)
    {
        var (width, height) = GripPositions(rect, placement);
        Canvas.SetLeft(_widthGrip, width.X * fit - _widthGrip.Width / 2);
        Canvas.SetTop(_widthGrip, width.Y * fit - _widthGrip.Height / 2);
        Canvas.SetLeft(_heightGrip, height.X * fit - _heightGrip.Width / 2);
        Canvas.SetTop(_heightGrip, height.Y * fit - _heightGrip.Height / 2);
    }

    private bool TryBeginFrameEdge(Point reference, NativeGraphicsPlacement placement, double fit)
    {
        if (!FrameEditable || _session is not { Busy: false, TemplateDocument: { } document } ||
            _before is not null || FrameSize() is not { } size) return false;
        var (width, height) = GripPositions(Bounds(placement), placement);
        bool Hit(Point grip) => Math.Abs(reference.X - grip.X) * fit <= 10 && Math.Abs(reference.Y - grip.Y) * fit <= 10;
        var horizontal = Hit(width);
        if (!horizontal && !Hit(height)) return false;
        _frameStart = new(document, size.Width, size.Height, horizontal, horizontal ? width.X : height.Y);
        _start = reference;
        _before = placement;
        _session.BeginGesture();
        return true;
    }

    private void ResizeFrame(FrameStart frame, NativeGraphicsPlacement placement, double dx, double dy)
    {
        var anchor = Anchor(placement);
        var (length, guide) = frame.Horizontal
            ? GraphicsSnap.ResizeFrameEdge('x', frame.Width, anchor.X, placement.Scale, frame.Grip, dx, Snapping)
            : GraphicsSnap.ResizeFrameEdge('y', frame.Height, anchor.Y, placement.Scale, frame.Grip, dy, Snapping);
        var width = frame.Horizontal ? length : frame.Width;
        var height = frame.Horizontal ? frame.Height : length;
        if (FrameSize() != (width, height)) {
            var refusal = _session!.EditTemplateSynced(_ => GraphicsTemplateEditor.ResizeGraphic(frame.Document, width, height));
            if (refusal.Length > 0) guide = null;
        }
        ShowSnap(guide is null ? [] : [guide]);
    }

    internal bool ProbeBeginFrameEdgeDrag(bool width)
    {
        if (!FrameEditable) return false;
        var placement = Placement();
        var grips = GripPositions(Bounds(placement), placement);
        return TryBeginFrameEdge(width ? grips.Width : grips.Height, placement, _viewport.Width / 1920);
    }
}
