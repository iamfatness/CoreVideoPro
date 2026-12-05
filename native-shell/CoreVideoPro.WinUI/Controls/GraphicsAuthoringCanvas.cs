using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;
using Windows.System;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Editor chrome over native pixels. Layer hit boxes come from native
/// resolved layout; the shell does not reproduce flow, clipping or text layout.
/// The selection outline follows <see cref="GraphicsHandleHold"/>: at the pointer during a drag, at the draft's
/// position otherwise, and on the native layout only once the pixels on screen show the newest draft revision
/// (<see cref="ObservePreview"/>), so it neither trails the pointer nor snaps back.</summary>
public sealed partial class GraphicsAuthoringCanvas : UserControl
{
    private readonly Grid _root=new(),_viewport=new();
    private readonly VideoSurfaceHost _video=new();
    private readonly Canvas _guides=new() {Background=new SolidColorBrush(Microsoft.UI.Colors.Transparent)};
    private readonly Rectangle _safe=new() {Stroke=new SolidColorBrush(Windows.UI.Color.FromArgb(140,180,190,205)),StrokeThickness=1,IsHitTestVisible=false,StrokeDashArray=new DoubleCollection {4,4}};
    private readonly Rectangle _selection=new() {Stroke=new SolidColorBrush(Microsoft.UI.Colors.DeepSkyBlue),StrokeThickness=2,IsHitTestVisible=false};
    private readonly Rectangle _handle=new() {Width=10,Height=10,Fill=new SolidColorBrush(Microsoft.UI.Colors.DeepSkyBlue),IsHitTestVisible=false};
    private GraphicsWorkspaceSession? _session;
    // The reference layout (GraphicsHandleHold): the native layout the outline is drawn from, and the draft document and
    // values it described. Replaced only when no gesture runs and the displayed preview is current.
    private NativeGraphicsLayout? _lastLayout;private string _layoutContext="";
    private NativeGraphicsScratch? _referenceDocument;private JsonElement _referenceFields;
    private readonly TextBlock _hint=new() {HorizontalAlignment=HorizontalAlignment.Left,VerticalAlignment=VerticalAlignment.Bottom,Margin=new Thickness(8),FontSize=11,IsHitTestVisible=false};
    private readonly Line _vertical=new() {Stroke=new SolidColorBrush(Windows.UI.Color.FromArgb(90,180,190,205)),StrokeThickness=1,IsHitTestVisible=false,StrokeDashArray=new DoubleCollection {3,5}};
    private readonly Line _horizontal=new() {Stroke=new SolidColorBrush(Windows.UI.Color.FromArgb(90,180,190,205)),StrokeThickness=1,IsHitTestVisible=false,StrokeDashArray=new DoubleCollection {3,5}};
    private static readonly SolidColorBrush SnapBrush=new(Windows.UI.Color.FromArgb(255,0x44,0xC1,0xA1));
    private readonly Line _snapX=new() {Stroke=SnapBrush,StrokeThickness=1,IsHitTestVisible=false,Visibility=Visibility.Collapsed};
    private readonly Line _snapY=new() {Stroke=SnapBrush,StrokeThickness=1,IsHitTestVisible=false,Visibility=Visibility.Collapsed};
    /// <summary>The Designer turns this on; Ctrl held while dragging suspends snapping.</summary>
    public bool SnapToGuides {get;set;}
    internal bool IsDragging => _before is not null;
    /// <summary>A pointer drag or a held arrow-key nudge is running: one undo step, opened at its start and closed at its end.</summary>
    internal bool InGesture => _before is not null || _nudging;
    /// <summary>A drag (released or cancelled) or a nudge burst (arrow released, Escape or focus lost) ended; InGesture is already false.</summary>
    internal event EventHandler? GestureEnded;
    internal Size PreviewViewport => new(_viewport.ActualWidth, _viewport.ActualHeight);
    private Point _start;private NativeGraphicsPlacement? _before;
    private NativeGraphicsNodeGeometry? _nodeBefore;private Rect? _optimistic;
    private double _localX,_localY,_localWidth,_localHeight,_width=1050,_height=176;
    private bool _resize;private string _dragLayer="";
    private bool _nudging;
    private long _previewRequested=-1,_previewDisplayed=-1;
    // Pending style: shown only when the pixels stay behind the draft for PendingDelay outside a gesture, so an
    // ordinary release (frame ~30 ms later) never flickers.
    private static readonly TimeSpan PendingDelay=TimeSpan.FromMilliseconds(120);
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _pendingTimer;private bool _pendingShown;
    private bool _wholeGraphic;
    public bool WholeGraphic {get=>_wholeGraphic;set {Cancel();EndNudge();_wholeGraphic=value;_optimistic=null;Draw();}}
    private bool Whole=>EditFrame || _wholeGraphic || Down(VirtualKey.Menu);
    public VideoSurfaceState? SurfaceState {get=>_video.SurfaceState;set=>_video.SurfaceState=value;}
    public GraphicsWorkspaceSession? Session {
        get=>_session;
        set {Cancel();EndNudge();if(_session is not null) _session.Changed-=Changed;_session=value;if(_session is not null) _session.Changed+=Changed;Draw();}
    }
    public GraphicsAuthoringCanvas()
    {
        IsTabStop=true;_viewport.HorizontalAlignment=HorizontalAlignment.Center;_viewport.VerticalAlignment=VerticalAlignment.Center;
        _viewport.Children.Add(_video);_viewport.Children.Add(_guides);_viewport.Children.Add(_hint);_root.Children.Add(_viewport);Content=_root;
        _guides.Children.Add(_safe);_guides.Children.Add(_vertical);_guides.Children.Add(_horizontal);_guides.Children.Add(_selection);_guides.Children.Add(_handle);_guides.Children.Add(_widthGrip);_guides.Children.Add(_heightGrip);_guides.Children.Add(_snapX);_guides.Children.Add(_snapY);
        SizeChanged+=(_,_)=>Draw();_guides.PointerPressed+=Pressed;_guides.PointerMoved+=Moved;
        _guides.PointerReleased+=Released;_guides.PointerCaptureLost+=(_,_)=>Cancel();KeyDown+=Key;KeyUp+=KeyReleased;LostFocus+=(_,_)=>EndNudge();
        AutomationProperties.SetName(this,"Graphics native canvas. Click a layer; drag to move; drag its corner to resize. Alt drags the whole graphic. Arrows nudge; Shift nudges ten pixels; Escape cancels.");
    }
    private void Changed(object? sender,EventArgs e) {if(_before is null) _optimistic=null;Draw();}
    /// <summary>The owner's private preview: the newest revision it sent for the current draft and the newest whose native
    /// pixels are displayed. While the second is behind the first, the outline stays where the draft says.</summary>
    internal void ObservePreview(long requestedRevision,long displayedRevision)
    {
        if(requestedRevision==_previewRequested && displayedRevision==_previewDisplayed) return;
        _previewRequested=requestedRevision;_previewDisplayed=displayedRevision;Draw();
    }
    private NativeGraphicsPlacement Placement()
    {
        if(_session?.Preview is not { } draft) return new();
        return draft.Placement ?? new() {Anchor=draft.Style.Anchor,X=draft.Style.SafeOffsetX*1920*(draft.Style.Anchor.Contains("right",StringComparison.Ordinal)?-1:1),Y=draft.Style.SafeOffsetY*1080*(draft.Style.Anchor.Contains("upper",StringComparison.Ordinal)?1:-1)};
    }
    private static (double X,double Y) Anchor(NativeGraphicsPlacement p)=>(p.Anchor.Contains("right",StringComparison.Ordinal)?1:p.Anchor.Contains("left",StringComparison.Ordinal)?0:.5,p.Anchor.Contains("upper",StringComparison.Ordinal)?0:p.Anchor.Contains("lower",StringComparison.Ordinal)?1:.5);
    private Rect Bounds(NativeGraphicsPlacement p) {var a=Anchor(p);return new(a.X*(1920-_width*p.Scale)+p.X,a.Y*(1080-_height*p.Scale)+p.Y,_width*p.Scale,_height*p.Scale);}
    private Rect CanvasRect(NativeGraphicsNodeGeometry n,NativeGraphicsPlacement p,bool clip=false)
    {
        var root=Bounds(p);return clip?new(root.X+n.ClipX*p.Scale,root.Y+n.ClipY*p.Scale,n.ClipWidth*p.Scale,n.ClipHeight*p.Scale):new(root.X+n.X*p.Scale,root.Y+n.Y*p.Scale,n.Width*p.Scale,n.Height*p.Scale);
    }
    private Rect SelectionBounds()
    {
        if(_optimistic is { } pending) return pending; // the drag's own pointer-rate rectangle, snapping included
        var p=Placement();if(Whole) return Bounds(p);
        var id=_session?.SelectedLayerId;var node=id is null?null:_lastLayout?.Nodes.FirstOrDefault(n=>n.Id==id);
        if(node is null || _session is null) return Bounds(p);
        // The reference rectangle moved by the draft's own change since the reference document: the draft's position now.
        var r=CanvasRect(node,p);
        var predicted=GraphicsHandleHold.Predict(new(r.X,r.Y,r.Width,r.Height),Box(_referenceDocument,_referenceFields,node),Box(_session.TemplateDocument,_session.Draft?.Fields ?? default,node),p.Scale);
        return new(predicted.X,predicted.Y,predicted.Width,predicted.Height);
    }
    private static GraphicsLayerBox Box(NativeGraphicsScratch? document,JsonElement fields,NativeGraphicsNodeGeometry node)
    {
        var layer=default(JsonElement);
        if(document is not null) {try {layer=GraphicsTemplateEditor.Layer(document,node.Id);} catch(Exception ex) when(ex is InvalidDataException or InvalidOperationException or JsonException) {}}
        return new(LocalNumber(layer,fields,"x",0),LocalNumber(layer,fields,"y",0),LocalNumber(layer,fields,"width",node.Width),LocalNumber(layer,fields,"height",node.Height));
    }
    private void Draw()
    {
        var fit=Math.Min(ActualWidth/1920,ActualHeight/1080);if(fit<=0 || !double.IsFinite(fit)) return;
        var context=_session?.State?.CoreEpoch+":"+_session?.SelectedId+":"+_session?.Preview?.TemplateId+":"+_session?.Preview?.TemplateVersion+":"+_session?.CompareOriginal;
        if(context!=_layoutContext) {_layoutContext=context;_lastLayout=null;_referenceDocument=null;_optimistic=null;}
        var current=_session?.AuthoringLayout;
        if(current is not null && !ReferenceEquals(current,_lastLayout) && GraphicsHandleHold.ShouldAdopt(_lastLayout is not null,InGesture,_previewRequested,_previewDisplayed))
            {_lastLayout=current;_referenceDocument=_session!.TemplateDocument;_referenceFields=_session.Draft?.Fields ?? default;}
        var original = _session?.CompareOriginal == true;
        _hint.Text=_session?.OperatorTestActive == true ? "Click a text field to test its copy" : original ? "Original · monitor only" : EditFrame ? "Drag an edge to reshape • corner to scale" : _session?.Preview?.Declarative==true && current is null ? "Updating native layer layout…" : Whole ? "Whole graphic — drag to move; corner to scale" : "Click a layer; drag to move; corner to resize" + (SnapToGuides ? "; Ctrl bypasses snap" : "");
        var queuedSample = _session?.PreviewSample == GraphicsWorkspaceSession.QueueItemSample;
        if (queuedSample && _session?.OperatorTestActive == false && !original)
            _hint.Text = EditFrame ? "Queued question · Drag an edge to reshape" : "Queued question · Choose Edit frame to reshape";
        _vertical.X1=_vertical.X2=960*fit;_vertical.Y1=0;_vertical.Y2=1080*fit;
        _horizontal.Y1=_horizontal.Y2=540*fit;_horizontal.X1=0;_horizontal.X2=1920*fit;
        _viewport.Width=1920*fit;_viewport.Height=1080*fit;_guides.Clip=new RectangleGeometry {Rect=new(0,0,_viewport.Width,_viewport.Height)};
        _safe.Width=1728*fit;_safe.Height=972*fit;Canvas.SetLeft(_safe,96*fit);Canvas.SetTop(_safe,54*fit);
        var draft=_session?.Preview;
        _selection.Visibility=_handle.Visibility=draft is null || original || _session?.OperatorTestActive == true?Visibility.Collapsed:Visibility.Visible;
        if (queuedSample) _handle.Visibility = Visibility.Collapsed;
        _widthGrip.Visibility=_heightGrip.Visibility=FrameEditable && _session?.OperatorTestActive != true ? Visibility.Visible : Visibility.Collapsed;
        if(draft is null || original) {_pendingTimer?.Stop();ShowPending(false);return;}
        if(FrameEditable && FrameSize() is { } size) { _width=size.Width;_height=size.Height; }
        else if((_lastLayout ?? current) is { } layout) {_width=layout.Width;_height=layout.Height;}
        else if(_session?.Template?.Bounds is { } bounds) {_width=bounds.GetProperty("width").GetDouble();_height=bounds.GetProperty("height").GetDouble();}
        else {_width=Math.Min(draft.Style.Width,1-draft.Style.SafeOffsetX)*1920;_height=Math.Min(.4,(draft.Style.NameSize+draft.Style.TitleSize+draft.Style.Padding*3)/1080)*1080;}
        var rect=SelectionBounds();_selection.Width=Math.Max(0,rect.Width*fit);_selection.Height=Math.Max(0,rect.Height*fit);
        Canvas.SetLeft(_selection,rect.X*fit);Canvas.SetTop(_selection,rect.Y*fit);Canvas.SetLeft(_handle,rect.Right*fit-5);Canvas.SetTop(_handle,rect.Bottom*fit-5);
        if(FrameEditable) PositionFrameGrips(rect,Placement(),fit);
        UpdatePending();
    }
    private void UpdatePending()
    {
        if(InGesture || !GraphicsHandleHold.PixelsBehind(_previewRequested,_previewDisplayed)) {_pendingTimer?.Stop();ShowPending(false);return;}
        if(_pendingShown) return;
        if(_pendingTimer is null && DispatcherQueue is { } queue) {
            _pendingTimer=queue.CreateTimer();_pendingTimer.Interval=PendingDelay;_pendingTimer.IsRepeating=false;
            _pendingTimer.Tick+=(_,_)=>ShowPending(!InGesture && GraphicsHandleHold.PixelsBehind(_previewRequested,_previewDisplayed) && _session?.Preview is not null);
        }
        if(_pendingTimer is {IsRunning:false}) _pendingTimer.Start();
    }
    // A dashed outline and a dimmed handle: the outline is at the draft's position but the pixels under it are older.
    private void ShowPending(bool on)
    {
        if(on==_pendingShown) return;_pendingShown=on;
        if(on) _selection.StrokeDashArray=new DoubleCollection {4,3};else _selection.ClearValue(Shape.StrokeDashArrayProperty);
        _handle.Opacity=on?.5:1;
    }
    private static bool Down(VirtualKey key)=>Microsoft.UI.Input.InputKeyboardSource.GetKeyStateForCurrentThread(key).HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down);
    private double LocalNumber(string id,string property,double fallback)
    {
        if(_session?.TemplateDocument is not { } document) return fallback;
        return LocalNumber(GraphicsTemplateEditor.Layer(document,id),_session.Draft?.Fields ?? default,property,fallback);
    }
    // A layer's own number, or the draft value of the variable it is bound to.
    private static double LocalNumber(JsonElement layer,JsonElement fields,string property,double fallback)
    {
        if(layer.ValueKind!=JsonValueKind.Object || !layer.TryGetProperty(property,out var value)) return fallback;
        if(value.ValueKind==JsonValueKind.Object && value.TryGetProperty("field",out var field) && fields.ValueKind==JsonValueKind.Object && fields.TryGetProperty(field.GetString()!,out var bound)) value=bound;
        return value.ValueKind==JsonValueKind.Number?value.GetDouble():fallback;
    }
    internal Func<string, bool>? PickOperatorField { get; set; }

    private bool PickOperatorFieldAt(Point point, NativeGraphicsPlacement placement)
    {
        if (_session?.OperatorTestActive != true || _session.AuthoringLayout is not { } layout || PickOperatorField is null) return false;
        return layout.Nodes.Reverse().Any(node => node.Visible && CanvasRect(node, placement, true).Contains(point) && PickOperatorField(node.Id));
    }

    internal bool ProbePickOperatorField(string layer)
    {
        if (_session?.AuthoringLayout?.Nodes.FirstOrDefault(n => n.Id == layer) is not { } node) return false;
        var placement = Placement();
        var rect = CanvasRect(node, placement, true);
        return PickOperatorFieldAt(new(rect.X + rect.Width / 2, rect.Y + rect.Height / 2), placement);
    }

    private void Pressed(object sender,PointerRoutedEventArgs e)
    {
        if(_session?.Draft is null || _session.Busy || _session.CompareOriginal || !e.GetCurrentPoint(_guides).Properties.IsLeftButtonPressed) return;
        var fit=_viewport.Width/1920;if(fit<=0 || !double.IsFinite(fit)) return;
        EndNudge();
        Focus(FocusState.Pointer);var point=e.GetCurrentPoint(_guides).Position;var reference=new Point(point.X/fit,point.Y/fit);var p=Placement();
        if (_session.OperatorTestActive) {
            PickOperatorFieldAt(reference, p);
            e.Handled = true;
            return;
        }
        var selection=Whole?Bounds(p):SelectionBounds();_resize=Math.Abs(reference.X-selection.Right)*fit<14 && Math.Abs(reference.Y-selection.Bottom)*fit<14;
        var layout=_session.AuthoringLayout;
        NativeGraphicsNodeGeometry? node=null;
        if((!_resize || _session.PreviewSample == GraphicsWorkspaceSession.QueueItemSample) && TryBeginFrameEdge(reference,p,fit)) {
            if(!_guides.CapturePointer(e.Pointer)) Cancel();e.Handled=true;return;
        }
        if (_session.PreviewSample != "current") return;
        if(!Whole && layout is not null) node=_resize?layout.Nodes.FirstOrDefault(n=>n.Id==_session.SelectedLayerId):layout.Nodes.Reverse().FirstOrDefault(n=>n.Visible && CanvasRect(n,p,true).Contains(reference));
        if(node is not null) {
            if(_session.TemplateDocument is not { } document || GraphicsTemplateEditor.Layers(document).FirstOrDefault(l=>l.Id==node.Id)?.Locked==true) return;
            _session.SelectLayer(node.Id);_dragLayer=node.Id;_nodeBefore=node;
            _localX=LocalNumber(node.Id,"x",0);_localY=LocalNumber(node.Id,"y",0);_localWidth=LocalNumber(node.Id,"width",node.Width);_localHeight=LocalNumber(node.Id,"height",node.Height);
        } else {
            if(_session.Draft.Declarative && !Whole) return;
            if(!_resize && !Bounds(p).Contains(reference)) return;_dragLayer="";_nodeBefore=null;
        }
        _start=reference;_before=p;_session.BeginGesture();if(!_guides.CapturePointer(e.Pointer)) Cancel();e.Handled=true;
    }
    private bool Snapping=>SnapToGuides && !Down(VirtualKey.Control);
    private void ShowSnap(IReadOnlyList<GraphicsGuide> guides)
    {
        var fit=_viewport.Width/1920;_snapX.Visibility=_snapY.Visibility=Visibility.Collapsed;if(fit<=0 || !double.IsFinite(fit)) return;
        foreach(var g in guides) {
            if(g.Axis=='x') {_snapX.X1=_snapX.X2=g.Position*fit;_snapX.Y1=0;_snapX.Y2=1080*fit;_snapX.Visibility=Visibility.Visible;}
            else {_snapY.Y1=_snapY.Y2=g.Position*fit;_snapY.X1=0;_snapY.X2=1920*fit;_snapY.Visibility=Visibility.Visible;}
        }
    }
    private void Moved(object sender,PointerRoutedEventArgs e)
    {
        if(_before is null || _session is null) return;var fit=_viewport.Width/1920;if(fit<=0) return;
        var point=e.GetCurrentPoint(_guides).Position;MoveTo(new(point.X/fit,point.Y/fit));e.Handled=true;
    }
    /// <summary>Shell time per pointer move (the whole synchronous edit: session, every Changed subscriber, chrome).</summary>
    internal GraphicsMoveTimings MoveTimings {get;}=new();
    private void MoveTo(Point reference)
    {
        var started=System.Diagnostics.Stopwatch.GetTimestamp();
        try {MoveCore(reference);} finally {MoveTimings.Add(System.Diagnostics.Stopwatch.GetElapsedTime(started).TotalMilliseconds);}
    }
    private void MoveCore(Point reference)
    {
        if(_before is not { } before || _session is null) return;
        var dx=reference.X-_start.X;var dy=reference.Y-_start.Y;
        if(_frameStart is { } frame) { ResizeFrame(frame,before,dx,dy); }
        else if(_nodeBefore is { } node) {
            if(!_resize) {
                var x=Math.Clamp(_localX+dx/before.Scale,0,8192);var y=Math.Clamp(_localY+dy/before.Scale,0,8192);var rect=CanvasRect(node,before);
                if(Snapping) {
                    var snap=GraphicsSnap.MoveLayer(new(rect.X,rect.Y,rect.Width,rect.Height),_localX,_localY,x,y,before.Scale);
                    x=snap.X;y=snap.Y;ShowSnap(snap.Guides);
                } else ShowSnap([]);
                _optimistic=new(rect.X+(x-_localX)*before.Scale,rect.Y+(y-_localY)*before.Scale,rect.Width,rect.Height);
                _session.SetLayerNumbers(_dragLayer,new Dictionary<string,double> {{"x",x},{"y",y}});
            } else {
                var w=Math.Clamp(_localWidth+dx/before.Scale,1,8192);var h=Math.Clamp(_localHeight+dy/before.Scale,1,8192);
                if(node.Type=="image" || Down(VirtualKey.Shift)) {var desired=Math.Abs(dx/_localWidth)>=Math.Abs(dy/_localHeight)?w/_localWidth:h/_localHeight;var scale=Math.Clamp(desired,1/Math.Min(_localWidth,_localHeight),8192/Math.Max(_localWidth,_localHeight));w=_localWidth*scale;h=_localHeight*scale;}
                var rect=CanvasRect(node,before);
                if(Snapping && node.Type!="image" && !Down(VirtualKey.Shift)) {
                    var snap=GraphicsSnap.ResizeLayer(new(rect.X,rect.Y,rect.Width,rect.Height),w,h,before.Scale);
                    w=snap.X;h=snap.Y;ShowSnap(snap.Guides);
                } else ShowSnap([]);
                _optimistic=new(rect.X,rect.Y,w*before.Scale,h*before.Scale);
                _session.SetLayerNumbers(_dragLayer,new Dictionary<string,double> {{"width",w},{"height",h}});
            }
        } else if(!_resize) {
            var origin=Bounds(before);
            var snap=Snapping?GraphicsSnap.MoveGraphic(new(origin.X,origin.Y,origin.Width,origin.Height),before.X,before.Y,dx,dy):new(Math.Clamp(before.X+dx,-3840,3840),Math.Clamp(before.Y+dy,-2160,2160),[]);
            ShowSnap(snap.Guides);
            _session.SetPlacement(before with {X=snap.X,Y=snap.Y});
        }
        else {
            var delta=Math.Abs(dx/Math.Max(_width,1))>=Math.Abs(dy/Math.Max(_height,1))?dx/Math.Max(_width,1):dy/Math.Max(_height,1);var scale=Math.Clamp(before.Scale+delta,.1,4);var a=Anchor(before);
            _session.SetPlacement(before with {Scale=scale,X=Math.Clamp(before.X+a.X*_width*(scale-before.Scale),-3840,3840),Y=Math.Clamp(before.Y+a.Y*_height*(scale-before.Scale),-2160,2160)});
        }
        Draw();
    }
    // Release: the drag is one undo step. The outline leaves the pointer rectangle for the draft's position (the same
    // place: the drag's last edit is the draft) and switches to the native layout once the pixels show it.
    private void EndDrag()
    {
        if(_before is null) return;_before=null;_frameStart=null;_nodeBefore=null;_optimistic=null;ShowSnap([]);_session?.EndGesture();Draw();GestureEnded?.Invoke(this,EventArgs.Empty);
    }
    private void Released(object sender,PointerRoutedEventArgs e) {if(_before is null) return;EndDrag();_guides.ReleasePointerCapture(e.Pointer);e.Handled=true;}
    private void Cancel() {if(_before is null) return;_before=null;_frameStart=null;_nodeBefore=null;ShowSnap([]);_optimistic=null;_session?.CancelGesture();Draw();GestureEnded?.Invoke(this,EventArgs.Empty);}
    private static bool IsArrow(VirtualKey key)=>key is VirtualKey.Left or VirtualKey.Right or VirtualKey.Up or VirtualKey.Down;
    private void Key(object sender,KeyRoutedEventArgs e)
    {
        if(_session?.Draft is null || _session.Busy || _session.OperatorTestActive || _session.CompareOriginal) return;
        if(_session.PreviewSample!="current" && !(e.Key==VirtualKey.Escape && _frameStart is not null)) return;
        if(e.Key==VirtualKey.Escape) {if(_nudging) EndNudge(cancel:true);else {Cancel();_guides.ReleasePointerCaptures();}e.Handled=true;return;}
        var dx=e.Key==VirtualKey.Left?-1:e.Key==VirtualKey.Right?1:0;var dy=e.Key==VirtualKey.Up?-1:e.Key==VirtualKey.Down?1:0;if(dx==0 && dy==0) return;
        e.Handled=true;
        if(_before is not null) return; // a pointer drag owns the gesture
        Nudge(dx,dy,Down(VirtualKey.Shift)?10:1);
    }
    // Arrow keys held down repeat: every repeat edits the draft (the outline and preview follow), but the whole burst is one
    // undo step, closed when the last arrow key is released, focus leaves the canvas or Escape cancels it.
    private void Nudge(int dx,int dy,int step)
    {
        if(_session?.Draft is null) return;
        var p=Placement();
        if(!_nudging) {_nudging=true;_session.BeginGesture();}
        if(_session.Draft.Declarative && !Whole) {
            var id=_session.SelectedLayerId;if(_session.TemplateDocument is not { } document || !GraphicsTemplateEditor.Layers(document).Any(n=>n.Id==id)) return;
            var x=LocalNumber(id,"x",0);var y=LocalNumber(id,"y",0);
            _session.SetLayerNumbers(id,new Dictionary<string,double> {{"x",Math.Clamp(x+dx*step/p.Scale,0,8192)},{"y",Math.Clamp(y+dy*step/p.Scale,0,8192)}});
        } else _session.SetPlacement(p with {X=Math.Clamp(p.X+dx*step,-3840,3840),Y=Math.Clamp(p.Y+dy*step,-2160,2160)});
        Draw();
    }
    private void KeyReleased(object sender,KeyRoutedEventArgs e)
    {
        if(!_nudging || !IsArrow(e.Key)) return;
        if(new[] {VirtualKey.Left,VirtualKey.Right,VirtualKey.Up,VirtualKey.Down}.Any(k=>k!=e.Key && Down(k))) return;
        EndNudge();
    }
    private void EndNudge(bool cancel=false)
    {
        if(!_nudging) return;_nudging=false;
        if(cancel) _session?.CancelGesture();else _session?.EndGesture();
        Draw();GestureEnded?.Invoke(this,EventArgs.Empty);
    }
    /// <summary>Headless probe only: start a move drag of a layer as a press on it would, without pointer input
    /// (the probe has no native layout, so the layer's box comes from its local numbers).</summary>
    internal bool ProbeBeginLayerDrag(string id)
    {
        if(_session?.Draft is null || _before is not null || _session.TemplateDocument is not { } document || GraphicsTemplateEditor.Layers(document).FirstOrDefault(l=>l.Id==id) is not { Locked: false }) return false;
        var node=(_session.AuthoringLayout ?? _lastLayout)?.Nodes.FirstOrDefault(n=>n.Id==id) ?? new NativeGraphicsNodeGeometry {Id=id,Visible=true,X=LocalNumber(id,"x",0),Y=LocalNumber(id,"y",0),Width=LocalNumber(id,"width",100),Height=LocalNumber(id,"height",100)};
        _session.SelectLayer(id);_dragLayer=id;_nodeBefore=node;_resize=false;
        _localX=LocalNumber(id,"x",0);_localY=LocalNumber(id,"y",0);_localWidth=LocalNumber(id,"width",node.Width);_localHeight=LocalNumber(id,"height",node.Height);
        var p=Placement();_start=new(0,0);_before=p;_session.BeginGesture();return true;
    }
    internal void ProbeMoveBy(double dx,double dy)=>MoveTo(new(_start.X+dx,_start.Y+dy));
    internal void ProbeRelease()=>EndDrag();
    /// <summary>Headless probe only: one arrow-key press (repeats while held), then the arrow's release.</summary>
    internal void ProbeNudge(int dx,int dy)=>Nudge(dx,dy,1);
    internal void ProbeReleaseArrows()=>EndNudge();
}
